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
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/pvr/pvr_general.h"
#include "application/ApplicationComponents.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/File.h"
#include "jobs/JobManager.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/hbbtv/AITParser.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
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
std::vector<std::string> HandedContentFilterLists(
    const std::vector<std::string>& lists,
    const std::function<ContentFilterListState(const std::string&)>& stateOf)
{
  std::vector<std::string> handed;
  for (const std::string& list : lists)
  {
    if (std::ranges::find(handed, list) != handed.end())
      continue;
    const ContentFilterListState state = stateOf(list);
    if (state == ContentFilterListState::PREPARING || state == ContentFilterListState::PREPARED)
      handed.emplace_back(list);
    else
      CLog::LogFC(LOGWARNING, LOGPVR, "HbbTV application starts without content filter list {}",
                  list);
  }
  return handed;
}

WebViewSetup ViewSetupOfPVRSettings()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  WebViewSetup setup;
  setup.softwareVideoDecoding =
      settings->GetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING);
  setup.uplink = settings->GetString(CSettings::SETTING_PVRPLAYBACK_HBBTVUPLINKADDRESS);
  setup.contentFilterLists = ContentFilterLists();
  return setup;
}
} // namespace

CPVRHbbTV::LaunchServices CPVRHbbTV::KodiLaunchServices()
{
  LaunchServices services;
  services.enabledWebApps = []
  {
    ADDON::VECADDONS addons;
    CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::WEBAPP);
    return addons;
  };
  services.wantContentFilterLists = [](const std::vector<std::string>& lists)
  { Views().WantContentFilterLists(lists); };
  services.contentFilterListState = [](const std::string& list)
  { return Views().GetContentFilterListState(list); };
  services.cdmCurrent = [] { return Views().IsCdmCurrent(); };
  services.notify =
      [](bool error, const ADDON::CAddon* webapp, uint32_t message, const std::string& subject)
  {
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    // "HbbTV"
    CGUIDialogKaiToast::QueueNotification(error ? CGUIDialogKaiToast::Error
                                                : CGUIDialogKaiToast::Info,
                                          webapp ? webapp->Name() : strings.Get(40265),
                                          StringUtils::Format(strings.Get(message), subject));
  };
  return services;
}

CPVRHbbTV::CPVRHbbTV(LaunchServices services) : m_services(std::move(services))
{
}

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
  CServiceBroker::GetJobManager()->Submit(
      []
      {
        auto& hbbtv = CServiceBroker::GetPVRManager().Get<CPVRHbbTV>();
        if (!hbbtv.IsApplicationRunning())
          hbbtv.LaunchAutostartApplication();
      });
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

  std::vector<std::string> claimants;
  const std::shared_ptr<ADDON::CAddon> webapp =
      CoveringWebApp(url, signalled, m_services.enabledWebApps(), claimants);
  if (!claimants.empty())
  {
    const std::string names = StringUtils::Join(claimants, ", ");
    CLog::LogFC(LOGWARNING, LOGPVR, "HbbTV application starts without the web apps {}", names);
    std::unique_lock lock(m_critSection);
    const bool told = std::exchange(m_claimants, names) == names;
    lock.unlock();
    // "The web apps {0:s} cover the same HbbTV application, which opens without them."
    if (!told)
      m_services.notify(false, nullptr, 40281, names);
  }

  std::optional<HbbTVApplicationView> view =
      ApplicationView(url, webapp, signalled ? signalled->organisationId : 0, true);
  if (!view)
    return false;
  if (webapp)
    CLog::LogFC(LOGINFO, LOGPVR, "HbbTV application takes the view setup of web app {}",
                webapp->ID());

  std::optional<std::vector<std::string>> lists =
      LaunchContentFilterLists(view->setup.contentFilterLists, webapp.get());
  if (!lists)
    return false;
  view->setup.contentFilterLists = std::move(*lists);

  if (webapp && !m_services.cdmCurrent())
  {
    CLog::LogFC(LOGINFO, LOGPVR, "HbbTV application of web app {} waits for the engine's CDM",
                webapp->ID());
    // "Open this application from Web apps once to set up its DRM component."
    m_services.notify(false, webapp.get(), 40280, "");
    return false;
  }

  const WebViewId id = Views().OpenView(view->setup, view->application);
  if (id == INVALID_WEB_VIEW)
    return false;

  std::unique_lock lock(m_critSection);
  m_view = id;
  m_application = std::move(view->application);
  return true;
}

std::optional<std::vector<std::string>> CPVRHbbTV::LaunchContentFilterLists(
    const std::vector<std::string>& lists, const ADDON::CAddon* webapp) const
{
  m_services.wantContentFilterLists(lists);
  if (!webapp)
    return HandedContentFilterLists(lists, m_services.contentFilterListState);

  const ContentFilterListWait wait =
      NextContentFilterListWait(lists, m_services.contentFilterListState);
  if (wait.list.empty())
    return lists;

  CLog::LogFC(LOGWARNING, LOGPVR,
              "HbbTV application of web app {} does not open without the list {}", webapp->ID(),
              wait.list);
  // "The content filter list {0:s} is not available.", "The content filter list {0:s} is being
  // fetched. Start the application again once it is ready."
  m_services.notify(wait.failed, webapp, wait.failed ? 40253 : 40279, wait.list);
  return {};
}

std::optional<HbbTVApplicationView> CPVRHbbTV::ApplicationView(
    const std::string& url,
    const std::shared_ptr<ADDON::CAddon>& webapp,
    uint32_t organisationId,
    bool broadcast)
{
  WebViewSetup webApp = ViewSetupOfPVRSettings();
  bool encryptedMedia = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_PVRPLAYBACK_HBBTVENCRYPTEDMEDIA);
  std::string profile = StorageProfile(organisationId);
  if (webapp)
  {
    webApp = {};
    if (!OpenableWebAppViewSetup(*webapp, webApp))
      return {};
    encryptedMedia = true;
    profile = WebAppStorageProfile(*webapp);
  }

  CloseApplication();
  std::vector<WebKeySystem> keySystems;
  {
    std::unique_lock lock(m_critSection);
    keySystems = m_keySystems;
  }
  HbbTVApplicationView view;
  view.application = std::make_shared<CPVRGUIHbbTVApplication>(
      url, encryptedMedia, std::move(keySystems),
      broadcast
          ? CPVRGUIHbbTVApplication::BroadcastPresenter(CPVRGUIHbbTVApplication::PresentBroadcast)
          : nullptr);
  view.setup = view.application->Setup(profile, webApp);
  return view;
}

std::shared_ptr<ADDON::CAddon> CPVRHbbTV::CoveringWebApp(
    const std::string& url,
    const std::optional<CPVRHbbTVApplication>& signalled,
    const std::vector<std::shared_ptr<ADDON::IAddon>>& webapps,
    std::vector<std::string>& claimants)
{
  std::vector<std::shared_ptr<ADDON::CAddon>> naming;
  std::vector<std::shared_ptr<ADDON::CAddon>> ofPage;
  for (const auto& addon : webapps)
  {
    auto webapp = std::dynamic_pointer_cast<ADDON::CAddon>(addon);
    const ADDON::CAddonType* type = webapp ? webapp->Type(ADDON::AddonType::WEBAPP) : nullptr;
    if (!type || !WebAppIsHbbTVApplication(*type))
      continue;
    const WebAppHbbTVIds ids = WebAppHbbTVApplicationIds(*type);
    if (!ids.valid)
      continue;

    const bool namesIds = ids.organisation || ids.application;
    if (namesIds && signalled &&
        WebAppNamesHbbTVApplication(*type, signalled->organisationId, signalled->applicationId))
      naming.push_back(std::move(webapp));
    else if (!namesIds &&
             std::ranges::any_of(WebAppStartUrls(*webapp), [&url](const std::string& start)
                                 { return IsSamePage(url, start); }))
      ofPage.push_back(std::move(webapp));
  }

  const auto& covering = naming.empty() ? ofPage : naming;
  if (covering.size() == 1)
    return covering.front();
  for (const auto& webapp : covering)
    claimants.push_back(webapp->ID());
  return {};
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

bool CPVRHbbTV::LaunchAutostartApplicationIfIdle()
{
  if (!IsEnabled() || IsApplicationRunning() || !GetAutostartApplication())
    return false;
  return LaunchAutostartApplication();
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
  return webapp.ID();
}

void CPVRHbbTV::ClearStoredData()
{
  CloseApplication();
  Views().ClearStorageStartingWith(STORAGE_PROFILE_PREFIX);
}
