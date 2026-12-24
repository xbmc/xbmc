/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRHbbTV.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "addons/Addon.h"
#include "addons/addoninfo/AddonType.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_general.h"
#include "application/ApplicationComponents.h"
#include "filesystem/File.h"
#include "jobs/JobManager.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/hbbtv/AITParser.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "web/WebApp.h"
#include "web/WebViewManager.h"
#include "web/filters/ContentFilterLists.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace PVR;
using namespace KODI::WEB;

namespace
{
constexpr std::string_view STORAGE_PROFILE_PREFIX = "hbbtv.";

CWebViewManager& Views()
{
  return *CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>();
}

std::vector<std::string> ContentFilterLists()
{
  std::vector<std::string> lists;
  for (const CVariant& list : CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(
           CSettings::SETTING_PVRPLAYBACK_HBBTVCONTENTFILTERLISTS))
    lists.emplace_back(list.asString());
  return lists;
}

// A view waits for a list until the backend has its rules, which an application started while a
// list is fetched the first time, or cannot be fetched, would wait for without end.
std::vector<std::string> HandedContentFilterLists(const std::vector<std::string>& lists)
{
  std::vector<std::string> handed;
  for (const std::string& list : lists)
  {
    if (std::ranges::find(handed, list) != handed.end())
      continue;
    const ContentFilterListState state = Views().GetContentFilterListState(list);
    if (state == ContentFilterListState::PREPARING || state == ContentFilterListState::PREPARED)
      handed.emplace_back(list);
    else
      CLog::LogFC(LOGWARNING, LOGPVR, "HbbTV application starts without content filter list {}",
                  list);
  }
  return handed;
}

// An application is the same however it starts: the enabled web app that names it, else the one
// of its page, is its view as the web app opens it, see CPVRGUIHbbTVApplication::Setup().
std::optional<WebViewSetup> WebAppOfApplication(
    const std::string& url, const std::optional<CPVRHbbTVApplication>& signalled)
{
  std::shared_ptr<ADDON::CAddon> webapp;
  if (signalled)
    webapp = EnabledWebAppOfHbbTVApplication(signalled->organisationId, signalled->applicationId);
  if (!webapp)
    webapp = EnabledWebAppOfPage(url);
  if (!webapp)
    return {};

  WebViewSetup webAppSetup;
  std::string failed;
  if (!WebAppViewSetup(*webapp, webAppSetup, failed))
  {
    CLog::LogFC(LOGERROR, LOGPVR, "HbbTV application starts without web app {}: {} cannot be used",
                webapp->ID(), failed);
    return {};
  }

  CLog::LogFC(LOGINFO, LOGPVR, "HbbTV application takes the view setup of web app {}",
              webapp->ID());
  return webAppSetup;
}

WebViewSetup ViewSetupOfPVRSettings()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  WebViewSetup setup;
  setup.softwareVideoDecoding =
      settings->GetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING);
  setup.uplink = settings->GetString(CSettings::SETTING_PVRPLAYBACK_HBBTVUPLINKADDRESS);
  return setup;
}
} // namespace

void CPVRHbbTV::OnSection(const CAITSection& section)
{
  TakeSection(section, std::nullopt);
}

void CPVRHbbTV::TakeSection(const CAITSection& section, std::optional<unsigned int> channelTable)
{
  if (!section.currentNext)
    return;

  {
    std::unique_lock lock(m_critSection);
    if (channelTable && *channelTable != m_channelTable)
      return;
    if (m_version != section.version)
    {
      m_sections.clear();
      m_version = section.version;
    }
    m_sections[section.sectionNumber] = section.applications;
  }

  for (const auto& app : section.applications)
    CLog::LogFC(LOGDEBUG, LOGPVR, "HbbTV application org {:#010x} id {:#06x} control {} '{}' {}",
                app.organisationId, app.applicationId, app.controlCode, app.name, app.url);

  if (!section.applications.empty())
    PrepareEngine(nullptr);

  // The autostart application may arrive with a later section of the table.
  Autostart();
}

void CPVRHbbTV::PrepareEngine(CEvent* cancel)
{
  // Starting the engine costs seconds of CPU time on slow devices. Doing it while a channel
  // starts playing makes the picture stutter, so warm it up before.
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV))
    return;

  Views().WantContentFilterLists(ContentFilterLists());
  Views().PrepareEngine(cancel);
}

void CPVRHbbTV::OnPlaybackStarted(const CFileItem& item)
{
  if (EndChannelTable())
    Clear();

  const std::string url = item.HasPVRChannelInfoTag()
                              ? item.GetProperty(PVR_STREAM_PROPERTY_AITURL).asString()
                              : std::string();
  unsigned int channelTable;
  {
    std::unique_lock lock(m_critSection);
    m_avStarted = false;
    m_channelTableInForce = !url.empty();
    channelTable = m_channelTable;
  }
  if (url.empty())
    return;

  CServiceBroker::GetJobManager()->Submit(
      [url, channelTable]
      { CServiceBroker::GetPVRManager().Get<CPVRHbbTV>().LoadChannelTable(url, channelTable); });
}

void CPVRHbbTV::OnPlaybackStopped()
{
  if (EndChannelTable())
    Clear();
  else
    CloseChannelApplication();
}

bool CPVRHbbTV::EndChannelTable()
{
  std::unique_lock lock(m_critSection);
  ++m_channelTable;
  return std::exchange(m_channelTableInForce, false);
}

void CPVRHbbTV::LoadChannelTable(const std::string& url, unsigned int channelTable)
{
  std::vector<uint8_t> data;
  XFILE::CFile file;
  if (file.LoadFile(url, data) <= 0)
  {
    CLog::LogF(LOGERROR, "cannot load the AIT of the channel from {}", CURL::GetRedacted(url));
    return;
  }

  const std::string_view xml(reinterpret_cast<const char*>(data.data()), data.size());
  CAITSection section;
  if (!CAITParser::ParseXML(xml, section))
  {
    CLog::LogF(LOGERROR, "the AIT of the channel at {} is no XML AIT", CURL::GetRedacted(url));
    return;
  }
  TakeSection(section, channelTable);
}

void CPVRHbbTV::OnAVStarted()
{
  {
    std::unique_lock lock(m_critSection);
    m_avStarted = true;
  }
  Autostart();
}

void CPVRHbbTV::Autostart()
{
  {
    std::unique_lock lock(m_critSection);
    if (m_autostartDone || !m_avStarted)
      return;
  }
  if (IsApplicationRunning() || !GetAutostartApplication() ||
      !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_PVRPLAYBACK_AUTOSTARTHBBTV))
    return;

  {
    std::unique_lock lock(m_critSection);
    if (std::exchange(m_autostartDone, true))
      return;
  }
  // Not on the AIT stream's thread, which its player stops and waits for
  QueueAutostartApplication();
}

void CPVRHbbTV::Clear()
{
  {
    std::unique_lock lock(m_critSection);
    m_version.reset();
    m_sections.clear();
    m_autostartDone = false;
  }
  CloseChannelApplication();
}

void CPVRHbbTV::CloseChannelApplication()
{
  bool channelApplication = false;
  {
    std::unique_lock lock(m_critSection);
    channelApplication = !m_endApplication;
  }
  if (channelApplication)
    CloseApplication();
}

bool CPVRHbbTV::HasApplications() const
{
  std::unique_lock lock(m_critSection);
  for (const auto& [number, apps] : m_sections)
  {
    if (!apps.empty())
      return true;
  }
  return false;
}

std::vector<CPVRHbbTVApplication> CPVRHbbTV::GetApplications() const
{
  std::unique_lock lock(m_critSection);
  std::vector<CPVRHbbTVApplication> result;
  for (const auto& [number, apps] : m_sections)
    result.insert(result.end(), apps.begin(), apps.end());
  return result;
}

std::optional<CPVRHbbTVApplication> CPVRHbbTV::GetAutostartApplication() const
{
  std::optional<CPVRHbbTVApplication> result;
  for (const auto& app : GetApplications())
  {
    if (app.controlCode != static_cast<uint8_t>(HbbTVControlCode::AUTOSTART) || app.url.empty())
      continue;
    if (!result || app.priority > result->priority)
      result = app;
  }
  return result;
}

bool CPVRHbbTV::LaunchApplication(const std::string& url)
{
  std::optional<CPVRHbbTVApplication> signalled;
  for (const auto& app : GetApplications())
  {
    if (app.url == url)
    {
      signalled = app;
      break;
    }
  }
  return Launch(url, signalled);
}

bool CPVRHbbTV::Launch(const std::string& url, const std::optional<CPVRHbbTVApplication>& signalled)
{
  if (!Views().HasBackend())
  {
    CLog::LogFC(LOGWARNING, LOGPVR, "HbbTV applications are not supported on this platform");
    return false;
  }

  CloseApplication();

  std::vector<WebKeySystem> keySystems;
  {
    std::unique_lock lock(m_critSection);
    keySystems = m_keySystems;
  }
  const WebViewSetup webApp =
      ApplicationViewSetup(WebAppOfApplication(url, signalled), ViewSetupOfPVRSettings());
  auto application = std::make_shared<CPVRGUIHbbTVApplication>(
      url,
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_PVRPLAYBACK_HBBTVENCRYPTEDMEDIA),
      std::move(keySystems));
  WebViewSetup setup =
      application->Setup(StorageProfile(signalled ? signalled->organisationId : 0), webApp);
  const std::vector<std::string> lists = ContentFilterLists();
  setup.contentFilterLists.insert(setup.contentFilterLists.begin(), lists.begin(), lists.end());
  Views().WantContentFilterLists(setup.contentFilterLists);
  setup.contentFilterLists = HandedContentFilterLists(setup.contentFilterLists);
  const WebViewId view = Views().OpenView(setup, application);
  if (view == INVALID_WEB_VIEW)
    return false;

  std::unique_lock lock(m_critSection);
  m_view = view;
  m_application = std::move(application);
  return true;
}

std::shared_ptr<CPVRGUIHbbTVApplication> CPVRHbbTV::CreateApplication(const std::string& url)
{
  CloseApplication();

  std::unique_lock lock(m_critSection);
  return std::make_shared<CPVRGUIHbbTVApplication>(url, true, m_keySystems, nullptr);
}

void CPVRHbbTV::RunApplication(WebViewId view,
                               std::shared_ptr<CPVRGUIHbbTVApplication> application,
                               std::function<void()> end)
{
  std::unique_lock lock(m_critSection);
  m_view = view;
  m_application = std::move(application);
  m_endApplication = std::move(end);
}

bool CPVRHbbTV::LaunchAutostartApplication()
{
  const auto app = GetAutostartApplication();
  if (!app)
  {
    CLog::Log(LOGINFO, "The playing channel signals no HbbTV autostart application");
    return false;
  }
  CLog::Log(LOGINFO, "Starting HbbTV application '{}'", app->name);
  return Launch(app->url, app);
}

bool CPVRHbbTV::CanLaunchAutostartApplication() const
{
  return IsEnabled() && !IsApplicationRunning() && GetAutostartApplication();
}

bool CPVRHbbTV::LaunchAutostartApplicationIfIdle()
{
  if (!CanLaunchAutostartApplication())
    return false;
  return LaunchAutostartApplication();
}

void CPVRHbbTV::QueueAutostartApplication()
{
  CServiceBroker::GetJobManager()->Submit(
      [] { CServiceBroker::GetPVRManager().Get<CPVRHbbTV>().LaunchAutostartApplicationIfIdle(); });
}

bool CPVRHbbTV::IsEnabled() const
{
  return Views().HasBackend() && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                                     CSettings::SETTING_PVRPLAYBACK_ENABLEHBBTV);
}

void CPVRHbbTV::CloseApplication()
{
  WebViewId view = INVALID_WEB_VIEW;
  std::shared_ptr<CPVRGUIHbbTVApplication> application;
  std::function<void()> end;
  {
    std::unique_lock lock(m_critSection);
    std::swap(view, m_view);
    std::swap(application, m_application);
    std::swap(end, m_endApplication);
    if (application)
      m_keySystems = application->ReportedKeySystems().value_or(m_keySystems);
  }
  if (end)
  {
    if (Views().IsViewOpen(view))
      end();
  }
  else if (view != INVALID_WEB_VIEW)
    Views().CloseView(view);
  if (application)
    application->ResetBroadcastPresentation();
}

bool CPVRHbbTV::IsApplicationRunning() const
{
  return GetApplicationView() != INVALID_WEB_VIEW;
}

WebViewId CPVRHbbTV::GetApplicationView() const
{
  std::unique_lock lock(m_critSection);
  return Views().IsViewOpen(m_view) ? m_view : INVALID_WEB_VIEW;
}

std::shared_ptr<CPVRGUIHbbTVApplication> CPVRHbbTV::GetApplication() const
{
  std::unique_lock lock(m_critSection);
  return Views().IsViewOpen(m_view) ? m_application : nullptr;
}

std::string CPVRHbbTV::StorageProfile(uint32_t organisationId)
{
  return StringUtils::Format("{}{:08x}", STORAGE_PROFILE_PREFIX, organisationId);
}

std::string CPVRHbbTV::WebAppStorageProfile(const ADDON::CAddon& webapp)
{
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  const std::optional<uint32_t> organisation =
      type ? WebAppHbbTVApplicationIds(*type).organisation : std::nullopt;
  return organisation ? StorageProfile(*organisation) : webapp.ID();
}

WebViewSetup CPVRHbbTV::ApplicationViewSetup(const std::optional<WebViewSetup>& webApp,
                                             const WebViewSetup& pvrSettings)
{
  if (!webApp)
    return pvrSettings;

  WebViewSetup setup = *webApp;
  if (setup.uplink.empty())
    setup.uplink = pvrSettings.uplink;
  return setup;
}

void CPVRHbbTV::ClearStoredData()
{
  CloseApplication();
  Views().ClearStorageStartingWith(STORAGE_PROFILE_PREFIX);
}
