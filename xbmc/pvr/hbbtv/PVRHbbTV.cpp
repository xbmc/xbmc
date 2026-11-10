/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRHbbTV.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "jobs/JobManager.h"
#include "pvr/PVRManager.h"
#include "pvr/hbbtv/AITParser.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "web/IWebViewOwner.h"
#include "web/WebViewManager.h"

#include <mutex>
#include <utility>

using namespace PVR;
using namespace KODI::WEB;

namespace
{
CWebViewManager& Views()
{
  return *CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>();
}

class CApplicationView : public IWebViewOwner
{
public:
  explicit CApplicationView(std::string url) : m_url(std::move(url)) {}

  void OnViewCreated(WebViewId view) override { Views().LoadUrl(view, m_url); }

private:
  const std::string m_url;
};
} // namespace

void CPVRHbbTV::OnSection(const CAITSection& section)
{
  if (!section.currentNext)
    return;

  {
    std::unique_lock lock(m_critSection);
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

  Views().PrepareEngine(cancel);
}

void CPVRHbbTV::OnPlaybackStarted()
{
  std::unique_lock lock(m_critSection);
  m_avStarted = false;
}

void CPVRHbbTV::OnPlaybackStopped()
{
  CloseApplication();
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
  uint32_t organisationId = 0;
  for (const auto& app : GetApplications())
  {
    if (app.url == url)
    {
      organisationId = app.organisationId;
      break;
    }
  }
  return Launch(url, organisationId);
}

bool CPVRHbbTV::Launch(const std::string& url, uint32_t organisationId)
{
  if (!Views().HasBackend())
  {
    CLog::LogFC(LOGWARNING, LOGPVR, "HbbTV applications are not supported on this platform");
    return false;
  }

  CloseApplication();

  WebViewSetup setup;
  setup.storageProfile = StorageProfile(organisationId);
  setup.transparent = true;

  const WebViewId view = Views().OpenView(setup, std::make_shared<CApplicationView>(url));
  if (view == INVALID_WEB_VIEW)
    return false;

  std::unique_lock lock(m_critSection);
  m_view = view;
  return true;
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
  return Launch(app->url, app->organisationId);
}

void CPVRHbbTV::CloseApplication()
{
  WebViewId view = INVALID_WEB_VIEW;
  {
    std::unique_lock lock(m_critSection);
    std::swap(view, m_view);
  }
  if (view != INVALID_WEB_VIEW)
    Views().CloseView(view);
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

std::string CPVRHbbTV::StorageProfile(uint32_t organisationId)
{
  return StringUtils::Format("hbbtv.{:08x}", organisationId);
}
