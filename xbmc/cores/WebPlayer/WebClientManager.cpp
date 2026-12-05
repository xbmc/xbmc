/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebClientManager.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIDialogWebKeyboard.h"
#include "ServiceBroker.h"
#include "WebApp.h"
#include "WebPlayerDefs.h"
#include "addons/Addon.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/LanguageResource.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "jobs/JobManager.h"
#include "language/Language.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <typeinfo>
#include <utility>

#include <unistd.h>

using namespace KODI::WEB;

namespace
{

constexpr const char* PROFILE_ROOT = "special://profile/webprofiles/";
// the profiles whose storage a client has yet to discard, one per line
constexpr const char* PROFILES_TO_CLEAR = "special://profile/webprofiles-to-clear.txt";

void OnWebKeyboardText(CGUIKeyboard*, const std::string& text)
{
  if (auto manager = CServiceBroker::GetAppComponents().GetComponent<CWebClientManager>())
    manager->OnKeyboardText(text);
}

// the line of the page that is shown at a line of the GUI
int PageLine(int y)
{
  CRect page;
  CRect dest;
  CRect view;
  CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->GetRects(page, dest, view);
  if (dest.IsEmpty())
    return y;

  const CPoint point(dest.x1, static_cast<float>(y));
  const CSize pageSize(page.Width(), page.Height());
  return static_cast<int>(std::lround(MapToPage(point, dest, pageSize).point.y));
}

std::string CdmDirectory()
{
  ADDON::AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon("inputstream.adaptive", addon,
                                              ADDON::AddonType::INPUTSTREAM,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return {};

  const std::string path = addon->GetSetting("DECRYPTERPATH");
  return path.empty() ? path : CSpecialProtocol::TranslatePath(path);
}

// names the CDM the client loads from the directory, the names it looks for;
// a library replaced in place gets another name
std::string CdmIn(const std::string& directory)
{
  if (directory.empty())
    return {};

  for (const char* name : {"libwidevinecdm-vendor.so", "libwidevinecdm.so"})
  {
    const std::string file = URIUtils::AddFileToFolder(directory, name);
    struct __stat64 info = {};
    if (XFILE::CFile::Stat(file, &info) == 0)
      return StringUtils::Format("{} {} {}", file, info.st_size, info.st_mtime);
  }
  return {};
}

std::string WebAppName(const std::string& profile)
{
  ADDON::AddonPtr addon;
  return CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::OnlyEnabled::CHOICE_YES)
             ? addon->Name()
             : profile;
}

void NotifyOpenError(const std::string& profile, const std::string& reason)
{
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  // "Error opening {0:s}"
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Error,
      StringUtils::Format(localizeStrings.Get(13329), WebAppName(profile)), reason);
}

void NotifyViewLost(const std::string& profile)
{
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, WebAppName(profile),
                                        localizeStrings.Get(40275));
}

bool IsWebApp(const std::string& profile)
{
  ADDON::AddonPtr addon;
  return CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::AddonType::WEBAPP,
                                                ADDON::OnlyEnabled::CHOICE_YES);
}

bool WebAppSettingsLoad(const std::string& profile)
{
  ADDON::AddonPtr addon;
  return !CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::AddonType::WEBAPP,
                                                 ADDON::OnlyEnabled::CHOICE_YES) ||
         addon->HasSettings();
}

const ADDON::CAddonType* WebAppType(const std::shared_ptr<ADDON::CAddon>& webapp)
{
  return webapp ? webapp->Type(ADDON::AddonType::WEBAPP) : nullptr;
}

// an app that can do without encrypted media gets it only if the user allows it
bool EncryptedMediaWithheld(const ADDON::AddonPtr& webapp)
{
  const ADDON::CAddonType* type = WebAppType(std::dynamic_pointer_cast<ADDON::CAddon>(webapp));
  bool allowed = false;
  return type && KODI::WEB::WebAppEncryptedMediaOptional(*type) &&
         !(webapp->GetSettingBool(SETTING_ENCRYPTED_MEDIA, allowed) && allowed);
}

struct WebAppFile
{
  std::string path;
  std::string name;
  bool script;
};

ADDON::AddonPtr FileOwnerOf(const ADDON::AddonPtr& webapp, const std::string& id)
{
  if (id.empty())
    return webapp;

  const auto& dependencies = webapp->GetDependencies();
  if (std::none_of(dependencies.begin(), dependencies.end(),
                   [&id](const ADDON::DependencyInfo& dependency) { return dependency.id == id; }))
    return nullptr;

  ADDON::AddonPtr module;
  if (!CServiceBroker::GetAddonMgr().GetAddon(id, module, ADDON::AddonType::WEBAPP_MODULE,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return nullptr;
  return module;
}

std::string WebAppFileError(const IWebHost& host,
                            const ADDON::AddonPtr& owner,
                            const std::string& path,
                            const std::string& name,
                            std::set<std::string>* names)
{
  if (!owner)
    return "is in no web app module the app imports";
  if (!XFILE::CFile::Exists(path))
    return "does not exist";
  if (!host.IsValidName(name))
    return "cannot name a file of the web client";
  // the web client replaces a content filter by one of the same name
  if (names && !names->insert(name).second)
    return "has the name of another file of the app";
  return {};
}

//! The user scripts and content filter files of a web app, with the names the client knows them by
bool WebAppFilesOf(const IWebHost& host,
                   const ADDON::AddonPtr& webapp,
                   const ADDON::CAddonType& type,
                   std::vector<WebAppFile>& files,
                   std::string& failed)
{
  std::set<std::string> filterNames;
  for (const auto& [element, values] : type.GetValues())
  {
    const bool script = element == "userscript";
    if (!script && (element != "contentfilter" || !values.GetValue("contentfilter@list").empty()))
      continue;

    const std::string file = values.GetValue(element).asString();
    const std::string id = values.GetValue(element + "@addon").asString();
    const ADDON::AddonPtr owner = FileOwnerOf(webapp, id);
    const std::string path = owner ? URIUtils::AddFileToFolder(owner->Path(), file) : file;
    const std::string name =
        id.empty() ? URIUtils::GetFileName(file) : id + "." + URIUtils::GetFileName(file);
    const std::string error =
        WebAppFileError(host, owner, path, name, script ? nullptr : &filterNames);
    if (!error.empty())
    {
      failed = id.empty() ? file : id + "/" + file;
      CLog::Log(LOGERROR, "CWebClientManager::{}: {}: {} {}", __FUNCTION__, webapp->ID(), failed,
                error);
      return false;
    }
    files.push_back({path, name, script});
  }
  return true;
}

bool WebAppFilesUsable(const IWebHost& host, const std::string& profile, std::string& failed)
{
  ADDON::AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::AddonType::WEBAPP,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return true;

  const ADDON::CAddonType* type = WebAppType(std::dynamic_pointer_cast<ADDON::CAddon>(addon));
  std::vector<WebAppFile> files;
  return !type || WebAppFilesOf(host, addon, *type, files, failed);
}

std::set<std::string> ProfilesToClear()
{
  std::vector<uint8_t> content;
  if (!XFILE::CFile::Exists(PROFILES_TO_CLEAR, false) ||
      XFILE::CFile().LoadFile(PROFILES_TO_CLEAR, content) <= 0)
    return {};

  const std::vector<std::string> lines =
      StringUtils::Split(std::string(content.begin(), content.end()), '\n');
  std::set<std::string> profiles(lines.begin(), lines.end());
  profiles.erase("");
  return profiles;
}

void SaveProfilesToClear(const std::set<std::string>& profiles)
{
  if (profiles.empty())
  {
    XFILE::CFile::Delete(PROFILES_TO_CLEAR);
    return;
  }

  const std::string content = StringUtils::Join(profiles, "\n");
  XFILE::CFile file;
  if (!file.OpenForWrite(PROFILES_TO_CLEAR, true) ||
      file.Write(content.data(), content.size()) != static_cast<ssize_t>(content.size()))
    CLog::Log(LOGERROR, "CWebClientManager::{}: cannot write {}", __FUNCTION__, PROFILES_TO_CLEAR);
}

void AddFilterListsOf(const ADDON::AddonPtr& addon, std::set<std::string>& lists)
{
  const ADDON::CAddonType* type = WebAppType(std::dynamic_pointer_cast<ADDON::CAddon>(addon));
  if (!type)
    return;

  for (const auto& [element, values] : type->GetValues())
  {
    const std::string list = values.GetValue("contentfilter@list").asString();
    if (element == "contentfilter" && !list.empty())
      lists.insert(list);
  }
}

std::set<std::string> FilterListsOfEnabledWebApps()
{
  std::set<std::string> lists;
  ADDON::VECADDONS addons;
  CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::WEBAPP);
  for (const auto& addon : addons)
    AddFilterListsOf(addon, lists);
  return lists;
}

std::set<std::string> FilterListsOfWebApp(const std::string& id)
{
  std::set<std::string> lists;
  ADDON::AddonPtr addon;
  if (CServiceBroker::GetAddonMgr().GetAddon(id, addon, ADDON::AddonType::WEBAPP,
                                             ADDON::OnlyEnabled::CHOICE_YES))
    AddFilterListsOf(addon, lists);
  return lists;
}

// the command is run as execvpe() runs it: a name with a slash as a path,
// any other through PATH
bool ClientCommandExists(const std::string& command)
{
  if (command.empty())
    return false;
  if (command.find('/') != std::string::npos)
    return access(command.c_str(), X_OK) == 0;

  // without PATH, execvpe() searches a default of the C library's own
  const char* path = getenv("PATH");
  if (!path)
    return true;
  for (const auto& dir : StringUtils::Split(path, ':'))
  {
    if (!dir.empty() && access((dir + "/" + command).c_str(), X_OK) == 0)
      return true;
  }
  return false;
}

bool WebAppsEnabled()
{
  ADDON::VECADDONS addons;
  return CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::WEBAPP) &&
         !addons.empty();
}

// web apps run at the screen's resolution, whatever size the GUI renders at
WebOutputMode OutputMode()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO res = gfx.GetResInfo();
  WebOutputMode mode;
  mode.width = res.iScreenWidth;
  mode.height = res.iScreenHeight;
  mode.refreshMilliHz = static_cast<int32_t>(std::lround(gfx.GetFPS() * 1000.0f));
  return mode;
}

} // unnamed namespace

CWebClientManager::~CWebClientManager()
{
  Stop();
}

void CWebClientManager::Start()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings->GetBool(CSettings::SETTING_WEB_ENABLED) || IsEnabled())
    return;

  if (!StartHost(CreateWebHost(), OutputMode()))
    return;

  m_registered = true;
  const std::set<std::string> lists = FilterListsOfEnabledWebApps();
  std::unique_lock lock(m_lock);
  m_host->SetLayoutDirection(KODI::LANGUAGE::CLanguage::GetInstance().UI().IsRightToLeft());

  m_filterLists = std::make_unique<CWebFilterLists>(*m_host, m_filterListsChanged);
  m_filterLists->Start(lists);
  lock.unlock();
  // a web app's lists are fetched when it is installed, not when it opens
  CServiceBroker::GetAddonMgr().Events().Subscribe(this, [this](const ADDON::AddonEvent& event)
                                                   { OnAddonEvent(event); });

  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);
  CServiceBroker::GetWinSystem()->Register(this);
  settings->RegisterCallback(
      this, {CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER, CSettings::SETTING_LOCALE_LANGUAGE});
  lock.lock();
  if (m_state == State::ABSENT)
    SpawnIfPreloaded();
}

bool CWebClientManager::StartHost(std::unique_ptr<IWebHost> host, const WebOutputMode& mode)
{
  if (!host->HasCapability(WebCapability::VIEW_FRAMES))
  {
    CLog::Log(LOGINFO, "CWebClientManager::{}: web apps need the GBM or Wayland windowing",
              __FUNCTION__);
    return false;
  }

  if (!host->Start(*this, mode))
    return false;

  std::unique_lock lock(m_lock);
  m_host = std::move(host);

  std::set<std::string> profiles = ProfilesToClear();
  if (std::erase_if(profiles,
                    [this](const auto& profile) { return !m_host->IsValidName(profile); }))
    SaveProfilesToClear(profiles);
  for (const auto& profile : profiles)
    m_host->ClearProfile(profile);
  return true;
}

bool CWebClientManager::IsEnabled() const
{
  std::unique_lock lock(m_lock);
  return m_host != nullptr;
}

IWebHost* CWebClientManager::GetHost() const
{
  std::unique_lock lock(m_lock);
  return m_host.get();
}

void CWebClientManager::SpawnIfPreloaded()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  // a preloaded client is wasted memory where no web app could use it
  if (settings->GetBool(CSettings::SETTING_WEB_PRELOAD) && WebAppsEnabled() &&
      ClientCommandExists(settings->GetString(CSettings::SETTING_WEB_CLIENTCOMMAND)))
    Spawn();
}

void CWebClientManager::Stop()
{
  std::unique_lock lock(m_lock);
  // other threads find no host from here on
  std::unique_ptr<IWebHost> host = std::move(m_host);
  std::unique_ptr<CWebFilterLists> filterLists = std::move(m_filterLists);
  // a view that goes with the host is no loss to notify of
  const std::string profile = m_observedProfile;
  CObserverCall observer = ObserverLosingView(profile);
  lock.unlock();
  if (!host)
    return;

  if (m_registered)
  {
    if (const auto settingsComponent = CServiceBroker::GetSettingsComponent())
      settingsComponent->GetSettings()->UnregisterCallback(this);
    CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
    CServiceBroker::GetWinSystem()->Unregister(this);
    CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
    m_registered = false;
  }
  // destroyed while the host still runs: its fetch thread posts to the host
  filterLists.reset();
  host->Stop();
  host.reset();
  if (observer)
    observer->OnWebViewGone(profile);

  lock.lock();
  m_state = State::ABSENT;
  m_restarting = false;
  m_restartWhenIdle = false;
  m_wantPending = false;
  m_views.clear();
  m_closing.clear();
  m_observer = nullptr;
}

void CWebClientManager::OnAddonEvent(const ADDON::AddonEvent& event)
{
  if (typeid(event) != typeid(ADDON::AddonEvents::ReInstalled) &&
      typeid(event) != typeid(ADDON::AddonEvents::Enabled))
    return;

  const std::set<std::string> lists = FilterListsOfWebApp(event.addonId);
  std::unique_lock lock(m_lock);
  if (!m_filterLists)
    return;
  for (const auto& list : lists)
    m_filterLists->Want(list);
  if (m_state == State::ABSENT)
    SpawnIfPreloaded();
}

std::set<std::string> CWebClientManager::WantFilterLists(const std::string& profile)
{
  const std::set<std::string> lists = FilterListsOfWebApp(profile);
  std::unique_lock lock(m_lock);
  if (m_filterLists)
  {
    for (const auto& list : lists)
      m_filterLists->Want(list);
  }
  return lists;
}

CWebFilterLists::ListState CWebClientManager::FilterListState(const std::string& name) const
{
  std::unique_lock lock(m_lock);
  return m_filterLists ? m_filterLists->State(name) : CWebFilterLists::ListState::UNKNOWN;
}

void CWebClientManager::NotifyFilterListMissing(const std::string& profile, const std::string& list)
{
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  NotifyOpenError(profile, StringUtils::Format(localizeStrings.Get(40253), list));
}

void CWebClientManager::OnFilterListPrepared(const std::string& name, bool prepared)
{
  std::unique_lock lock(m_lock);
  if (m_filterLists)
    m_filterLists->OnPrepared(name, prepared);
}

CWebFilterLists::Progress CWebClientManager::FilterListProgress(const std::string& name) const
{
  std::unique_lock lock(m_lock);
  return m_filterLists ? m_filterLists->GetProgress(name) : CWebFilterLists::Progress{};
}

void CWebClientManager::OnFilterListProgress(const std::string& name,
                                             WebFilterListStage stage,
                                             uint32_t done,
                                             uint32_t total)
{
  const CWebFilterLists::Stage listStage = stage == WebFilterListStage::CONVERT
                                               ? CWebFilterLists::Stage::CONVERT
                                               : CWebFilterLists::Stage::COMPILE;

  std::unique_lock lock(m_lock);
  if (m_filterLists)
    m_filterLists->OnProgress(name, listStage, done, total);
}

bool CWebClientManager::ShowsVideoOnPlane() const
{
  std::unique_lock lock(m_lock);
  return m_host && m_host->HasCapability(WebCapability::VIDEO_ON_PLANE);
}

void CWebClientManager::DeclineVideo()
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->DeclineVideo();
}

void CWebClientManager::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  // CLanguage may learn of the new language after this callback, so ask its language pack
  if (setting->GetId() == CSettings::SETTING_LOCALE_LANGUAGE)
  {
    const std::string& language =
        std::static_pointer_cast<const CSettingString>(setting)->GetValue();
    ADDON::AddonPtr addon;
    const bool rightToLeft =
        CServiceBroker::GetAddonMgr().GetAddon(ADDON::CLanguageResource::GetAddonId(language),
                                               addon, ADDON::AddonType::RESOURCE_LANGUAGE,
                                               ADDON::OnlyEnabled::CHOICE_YES) &&
        std::static_pointer_cast<ADDON::CLanguageResource>(addon)->GetLanguage().IsRightToLeft();
    std::unique_lock lock(m_lock);
    if (m_host)
      m_host->SetLayoutDirection(rightToLeft);
    return;
  }

  if (setting->GetId() != CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER)
    return;

  std::unique_lock lock(m_lock);
  // a client not running picks the setting up when it starts
  if (!m_host || (m_state != State::READY && m_state != State::STARTING) ||
      !m_host->EngineOutdated())
    return;

  if (m_observer)
  {
    m_restartWhenIdle = true;
    return;
  }
  RestartClient("the video setting");
}

// m_lock held
void CWebClientManager::RestartClient(std::string_view reason)
{
  CLog::Log(LOGINFO, "CWebClientManager::{}: restarting the web client for {}", __FUNCTION__,
            reason);
  m_restartWhenIdle = false;
  m_restarting = true;
  m_host->StopEngine();
}

// m_lock held
void CWebClientManager::Spawn()
{
  if (!m_host)
    return;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string command = settings->GetString(CSettings::SETTING_WEB_CLIENTCOMMAND);
  CLog::Log(LOGINFO, "CWebClientManager::{}: starting {}", __FUNCTION__, command);
  m_state = State::STARTING;
  const std::string cdm = CdmDirectory();
  m_clientCdm = CdmIn(cdm);
  m_host->StartEngine(cdm);
}

CWebClientManager::State CWebClientManager::GetState() const
{
  std::unique_lock lock(m_lock);
  return m_state;
}

bool CWebClientManager::RequestView(const std::string& profile, IWebViewObserver& observer)
{
  std::unique_lock lock(m_lock);
  if (!m_host)
    return false;

  if (!m_host->IsValidName(profile))
  {
    CLog::Log(LOGERROR, "CWebClientManager::{}: \"{}\" cannot name a web profile", __FUNCTION__,
              profile);
    return false;
  }
  lock.unlock();

  // looked up before the checks, which pass for a profile that is no web app
  const bool webApp = IsWebApp(profile);

  // a web app opened without its settings would ignore the uplink it is meant to use
  if (!WebAppSettingsLoad(profile))
  {
    const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    NotifyOpenError(profile, localizeStrings.Get(40258));
    return false;
  }

  std::string failed;
  lock.lock();
  const bool usable = m_host && WebAppFilesUsable(*m_host, profile, failed);
  lock.unlock();
  if (!usable)
  {
    const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    NotifyOpenError(profile, StringUtils::Format(localizeStrings.Get(40260), failed));
    return false;
  }

  const std::string uplink = UplinkOf(profile);

  lock.lock();
  if (!m_host)
    return false;

  m_observer = &observer;
  m_observedProfile = profile;
  m_observedWebApp = webApp;
  m_viewLost = false;
  m_shown = ViewState{};
  m_shown.profile = profile;
  m_wantPending = false;

  // the client restarting asks for the view once it is up again
  if (m_restarting)
  {
    m_uplinks[profile] = uplink;
    m_wantPending = true;
    return true;
  }

  const auto view = m_views.find(profile);
  if (view != m_views.end() && view->second && m_uplinks[profile] == uplink)
  {
    SendSoftwareVideoDecoding(profile);
    lock.unlock();
    observer.OnWebViewAvailable(profile);
    return true;
  }

  m_uplinks[profile] = uplink;
  if (m_closing.count(profile))
    return true;

  // the uplink is fixed when the client creates the view's session
  if (view != m_views.end())
  {
    CloseView(profile);
    return true;
  }

  switch (m_state)
  {
    case State::READY:
      m_host->WantView(profile, uplink);
      break;
    case State::STARTING:
      m_wantPending = true;
      break;
    case State::ABSENT:
    case State::FAILED:
      m_wantPending = true;
      Spawn();
      break;
  }
  return true;
}

void CWebClientManager::ReleaseView(IWebViewObserver& observer)
{
  std::unique_lock lock(m_lock);
  if (m_observer != &observer)
    return;

  m_observer = nullptr;
  m_wantPending = false;
  // the observer is torn down next: calls into it still running finish first
  m_observerCallsDone.wait(lock, [this] { return m_observerCalls == 0; });
  CloseView(m_observedProfile);
  RestartIfDue();
}

// m_lock held
bool CWebClientManager::RestartIfDue()
{
  if (!m_host || m_state != State::READY || m_observer || !m_restartWhenIdle ||
      !m_host->EngineOutdated())
    return false;

  RestartClient("the video setting");
  return true;
}

// the client destroys the view later; a request for the profile waits for that
void CWebClientManager::CloseView(const std::string& profile)
{
  const auto view = m_views.find(profile);
  if (view == m_views.end() || !m_host)
    return;

  m_closing.insert(profile);
  m_views.erase(view);
  m_host->CloseView(profile);
}

bool CWebClientManager::GetShownView(ViewState& state) const
{
  std::unique_lock lock(m_lock);
  if (!m_observer)
    return false;

  state = m_shown;
  return true;
}

void CWebClientManager::SetVideoObserver(IWebVideoObserver* observer)
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->SetVideoObserver(observer);
}

void CWebClientManager::LoadUrl(const std::string& profile, const std::string& url)
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->LoadUrl(profile, url);
}

void CWebClientManager::Navigate(const std::string& profile, WebNavigation action)
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->Navigate(profile, action);
}

void CWebClientManager::SetActive(const std::string& profile, bool active)
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->SetActive(profile, active);
}

void CWebClientManager::FrameMove()
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->FrameDone();
}

void CWebClientManager::OnResetDisplay()
{
  std::unique_lock lock(m_lock);
  if (m_host)
    m_host->SetOutputMode(OutputMode());
}

CWebClientManager::CObserverCall::CObserverCall(CWebClientManager& manager,
                                                IWebViewObserver* observer)
  : m_manager(manager),
    m_observer(observer)
{
  if (m_observer)
    ++m_manager.m_observerCalls;
}

CWebClientManager::CObserverCall::~CObserverCall()
{
  if (!m_observer)
    return;

  std::unique_lock lock(m_manager.m_lock);
  if (--m_manager.m_observerCalls == 0)
    m_manager.m_observerCallsDone.notifyAll();
}

CWebClientManager::CObserverCall CWebClientManager::ObserverOf(const std::string& profile)
{
  return CObserverCall(*this, m_observer && m_observedProfile == profile ? m_observer : nullptr);
}

CWebClientManager::CObserverCall CWebClientManager::ObserverLosingView(const std::string& profile)
{
  if (m_viewLost || !m_observer || m_observedProfile != profile)
    return CObserverCall(*this, nullptr);

  m_viewLost = true;
  return CObserverCall(*this, m_observer);
}

// m_lock held
CWebClientManager::CObserverCall CWebClientManager::ObserverOfFrames(const std::string& profile)
{
  const auto view = m_views.find(profile);
  return view != m_views.end() && view->second ? ObserverOf(profile)
                                               : CObserverCall(*this, nullptr);
}

void CWebClientManager::OnViewLost(const std::string& profile)
{
  std::unique_lock lock(m_lock);
  const auto view = m_views.find(profile);
  if (view != m_views.end())
    view->second = false;
}

void CWebClientManager::OnViewUnmapped(const std::string& profile)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOfFrames(profile);
  lock.unlock();
  if (observer)
    observer->OnWebViewUnmapped(profile);
}

void CWebClientManager::OnViewFrame(const std::string& profile, CVideoBuffer* frame)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOfFrames(profile);
  lock.unlock();
  if (observer)
    observer->OnWebViewFrame(profile, frame);
  else
    frame->Release();
}

void CWebClientManager::OnEngineExited(bool started, const std::string& description)
{
  std::unique_lock lock(m_lock);
  if (!started)
    CLog::Log(LOGERROR, "CWebClientManager::{}: the web client could not be started", __FUNCTION__);
  else
    CLog::Log(m_restarting ? LOGINFO : LOGWARNING, "CWebClientManager::{}: the web client {}",
              __FUNCTION__, description);
  const bool waiting =
      m_observer && !m_viewLost && m_views.find(m_observedProfile) == m_views.end();
  const bool starting = !started || m_state == State::STARTING;
  m_views.clear();
  m_closing.clear();
  if (m_filterLists)
    m_filterLists->ClientGone();
  if (m_restarting)
  {
    m_restarting = false;
    m_state = State::ABSENT;
    if (m_wantPending)
    {
      Spawn();
      return;
    }
    SpawnIfPreloaded();
    return;
  }

  const std::string profile = m_observedProfile;
  CObserverCall observer = ObserverLosingView(profile);
  m_wantPending = false;
  m_state = State::FAILED;
  lock.unlock();

  if (!observer)
    return;

  if (waiting)
  {
    const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    NotifyOpenError(profile, localizeStrings.Get(starting ? 40274 : 40275));
    observer->OnWebViewUnavailable(profile, description);
    return;
  }
  NotifyViewLost(profile);
  observer->OnWebViewGone(profile);
}

void CWebClientManager::OnEngineReady()
{
  std::unique_lock lock(m_lock);
  m_state = State::READY;
  if (RestartIfDue())
    return;
  // a view the client created on its own before ready answers the request
  const bool want = m_wantPending && m_views.find(m_observedProfile) == m_views.end();
  m_wantPending = false;
  if (want && m_host)
    m_host->WantView(m_observedProfile, m_uplinks[m_observedProfile]);
}

void CWebClientManager::OnWebAppUninstalled(const std::string& profile, bool removeData)
{
  std::unique_lock lock(m_lock);
  if (profile == DEFAULT_PROFILE)
    return;

  if (removeData)
  {
    std::set<std::string> profiles = ProfilesToClear();
    if (profiles.insert(profile).second)
      SaveProfilesToClear(profiles);
  }
  if (!m_host || !m_host->IsValidName(profile))
    return;

  if (removeData)
    m_host->ClearProfile(profile);
  CObserverCall observer = ObserverOf(profile);
  lock.unlock();
  if (observer)
    observer->OnWebAppUninstalled(profile);
}

void CWebClientManager::OnProfileCleared(const std::string& profile)
{
  std::unique_lock lock(m_lock);
  std::set<std::string> profiles = ProfilesToClear();
  if (profiles.erase(profile))
    SaveProfilesToClear(profiles);
}

std::string CWebClientManager::UplinkOf(const std::string& profile) const
{
  ADDON::AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::AddonType::WEBAPP,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return {};

  return addon->GetSetting("uplinkaddress");
}

bool CWebClientManager::WantsCdm(const std::string& profile) const
{
  ADDON::AddonPtr webapp;
  if (!CServiceBroker::GetAddonMgr().GetAddon(profile, webapp, ADDON::AddonType::WEBAPP,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return false;

  const auto& dependencies = webapp->GetDependencies();
  if (EncryptedMediaWithheld(webapp) ||
      std::none_of(dependencies.begin(), dependencies.end(),
                   [](const auto& dependency) { return dependency.id == INPUTSTREAMHELPER; }))
    return false;

  ADDON::AddonPtr helper;
  if (!CServiceBroker::GetAddonMgr().GetAddon(INPUTSTREAMHELPER, helper,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return false;

  return CdmIn(CdmDirectory()).empty();
}

void CWebClientManager::UseCdm()
{
  std::unique_lock lock(m_lock);
  if (!m_host || m_restarting || (m_state != State::READY && m_state != State::STARTING))
    return;

  if (CdmIn(CdmDirectory()) != m_clientCdm)
    RestartClient("the Widevine CDM");
}

// m_lock held
void CWebClientManager::SendSoftwareVideoDecoding(const std::string& profile)
{
  ADDON::AddonPtr addon;
  bool allowed = false;
  if (CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::AddonType::WEBAPP,
                                             ADDON::OnlyEnabled::CHOICE_YES) &&
      addon->GetSettingBool("softwarevideodecoding", allowed))
    m_host->SetSoftwareVideoDecoding(profile, allowed);
}

// m_lock held
bool CWebClientManager::ConfigureViewFromAddon(const std::string& profile, std::string& failed)
{
  ADDON::AddonPtr addon;
  const bool found = CServiceBroker::GetAddonMgr().GetAddon(
      profile, addon, ADDON::AddonType::WEBAPP, ADDON::OnlyEnabled::CHOICE_YES);
  const auto webapp = found ? std::dynamic_pointer_cast<ADDON::CAddon>(addon) : nullptr;
  const ADDON::CAddonType* type = WebAppType(webapp);
  if (!type)
  {
    CLog::Log(LOGERROR, "CWebClientManager::{}: the web app {} is gone", __FUNCTION__, profile);
    failed = "addon.xml";
    return false;
  }

  const std::string identity = webapp->GetSetting("identity");
  const std::string userAgent = identity == "custom"
                                    ? webapp->GetSetting("useragent")
                                    : KODI::WEB::WebAppElement(*type, "useragent", identity);
  if (!userAgent.empty())
    m_host->SetUserAgent(profile, userAgent);

  SendSoftwareVideoDecoding(profile);

  std::vector<WebAppFile> files;
  if (!WebAppFilesOf(*m_host, addon, *type, files, failed))
    return false;

  for (const auto& [element, values] : type->GetValues())
  {
    const std::string list = values.GetValue("contentfilter@list").asString();
    if (element == "viewport")
      m_host->SetViewport(profile, std::max(values.GetValue("viewport@width").asInteger(), 0),
                          std::max(values.GetValue("viewport@height").asInteger(), 0));
    else if (element == "contentfilter" && !list.empty())
    {
      if (m_filterLists)
        m_filterLists->Want(list);
      m_host->AddContentFilterList(profile, list);
    }
  }

  if (EncryptedMediaWithheld(addon))
    files.insert(files.begin(),
                 WebAppFile{NO_ENCRYPTED_MEDIA_SCRIPT, "kodi-no-encrypted-media.js", true});
  for (const WebAppFile& file : files)
  {
    if (!SendProfileFile(profile, file.path, file.name, file.script, failed))
      return false;
  }
  return true;
}

// m_lock held
bool CWebClientManager::ConfigureView(const std::string& profile, bool webApp, std::string& failed)
{
  if (webApp || IsWebApp(profile))
    return ConfigureViewFromAddon(profile, failed);

  const std::string root = PROFILE_ROOT + profile + "/";
  if (!XFILE::CDirectory::Exists(root))
    return true;

  std::vector<uint8_t> userAgent;
  if (XFILE::CFile().LoadFile(root + "user-agent", userAgent) > 0)
  {
    std::string value(userAgent.begin(), userAgent.end());
    m_host->SetUserAgent(profile, StringUtils::Trim(value));
  }
  return SendProfileFiles(profile, root + "scripts/", ".js", true, failed) &&
         SendProfileFiles(profile, root + "filters/", ".txt", false, failed);
}

bool CWebClientManager::SendProfileFiles(const std::string& profile,
                                         const std::string& path,
                                         const std::string& extension,
                                         bool scripts,
                                         std::string& failed)
{
  if (!XFILE::CDirectory::Exists(path))
    return true;

  CFileItemList items;
  if (!XFILE::CDirectory::GetDirectory(path, items, extension, XFILE::DIR_FLAG_NO_FILE_DIRS))
  {
    CLog::Log(LOGERROR, "CWebClientManager::{}: cannot list {}", __FUNCTION__, path);
    failed = path;
    return false;
  }

  std::vector<std::string> files;
  for (const auto& item : items)
  {
    if (!item->IsFolder())
      files.push_back(item->GetPath());
  }
  std::sort(files.begin(), files.end());

  for (const std::string& file : files)
  {
    if (!SendProfileFile(profile, file, URIUtils::GetFileName(file), scripts, failed))
      return false;
  }
  return true;
}

bool CWebClientManager::SendProfileFile(const std::string& profile,
                                        const std::string& file,
                                        const std::string& name,
                                        bool script,
                                        std::string& failed)
{
  if (script ? m_host->AddUserScript(profile, name, file)
             : m_host->AddContentFilter(profile, name, file))
    return true;

  failed = name;
  return false;
}

void CWebClientManager::OnViewCreated(const std::string& profile)
{
  std::unique_lock lock(m_lock);
  if (!m_host)
    return;

  m_views[profile] = true;
  CObserverCall observer = ObserverOf(profile);
  // the player that asked for the view has stopped since
  if (!observer)
  {
    CloseView(profile);
    return;
  }
  m_wantPending = false;
  std::string failed;
  const bool configured = ConfigureView(profile, m_observedWebApp, failed);
  lock.unlock();

  if (configured)
  {
    observer->OnWebViewAvailable(profile);
    return;
  }

  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  OnViewError(profile, WebViewError::CONFIG_FAILED,
              StringUtils::Format(localizeStrings.Get(40260), failed));
}

void CWebClientManager::OnViewUnavailable(const std::string& profile, const std::string& message)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverLosingView(profile);
  lock.unlock();
  if (!observer)
    return;

  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  NotifyOpenError(profile, StringUtils::Format(localizeStrings.Get(40276), message));
  observer->OnWebViewUnavailable(profile, message);
}

void CWebClientManager::OnViewUrl(const std::string& profile, const std::string& url)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  if (observer)
    m_shown.url = url;
  lock.unlock();
  if (observer)
    observer->OnWebViewUrl(profile, url);
}

void CWebClientManager::OnViewTitle(const std::string& profile, const std::string& title)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  if (observer)
    m_shown.title = title;
  lock.unlock();
  if (observer)
    observer->OnWebViewTitle(profile, title);
}

void CWebClientManager::OnViewProgress(const std::string& profile, uint32_t percent)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  lock.unlock();
  if (observer)
    observer->OnWebViewProgress(profile, percent);
}

void CWebClientManager::OnViewNavigationState(const std::string& profile,
                                              bool canGoBack,
                                              bool canGoForward)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  if (observer)
  {
    m_shown.canGoBack = canGoBack;
    m_shown.canGoForward = canGoForward;
  }
  lock.unlock();
  if (observer)
    observer->OnWebViewNavigationState(profile, canGoBack, canGoForward);
}

void CWebClientManager::OnViewError(const std::string& profile,
                                    WebViewError code,
                                    const std::string& message)
{
  if (code == WebViewError::CONFIG_FAILED)
    NotifyOpenError(profile, message);

  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  lock.unlock();
  if (observer)
    observer->OnWebViewError(profile, code, message);
}

void CWebClientManager::OnViewExit(const std::string& profile)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  lock.unlock();
  if (observer)
    observer->OnWebViewExit(profile);
}

void CWebClientManager::OnViewMediaState(const std::string& profile,
                                         bool video,
                                         bool audio,
                                         bool paused)
{
  std::unique_lock lock(m_lock);
  CObserverCall observer = ObserverOf(profile);
  lock.unlock();
  if (observer)
    observer->OnWebViewMediaState(profile, video, audio, paused);
}

void CWebClientManager::OnViewDestroyed(const std::string& profile)
{
  std::unique_lock lock(m_lock);
  m_views.erase(profile);
  const bool closed = m_closing.erase(profile) > 0;
  CObserverCall observer = closed ? ObserverOf(profile) : ObserverLosingView(profile);
  if (closed && observer && m_host)
    m_host->WantView(profile, m_uplinks[profile]);
  lock.unlock();
  if (!closed && observer)
  {
    NotifyViewLost(profile);
    observer->OnWebViewGone(profile);
  }
}

void CWebClientManager::OnTextInputEnabled(const TextInputState& state)
{
  std::unique_lock lock(m_lock);
  m_textInputActive = true;
  m_textInput = state;
}

// m_lock held
bool CWebClientManager::HasPhysicalKeyboard() const
{
  return m_host && m_host->HasCapability(WebCapability::PHYSICAL_KEYBOARD);
}

bool CWebClientManager::WantsKeyboard() const
{
  std::unique_lock lock(m_lock);
  // a typist with a real keyboard types into the page directly
  return m_textInputActive && !HasPhysicalKeyboard();
}

bool CWebClientManager::OpenKeyboard()
{
  std::unique_lock lock(m_lock);
  return OpenKeyboard(lock, m_textInput.surrounding);
}

void CWebClientManager::OnTextFieldActivated(const std::string& profile, const std::string& text)
{
  std::unique_lock lock(m_lock);
  OpenKeyboard(lock, text);
}

bool CWebClientManager::OpenKeyboard(std::unique_lock<CCriticalSection>& lock,
                                     const std::string& fieldText)
{
  if (!m_textInputActive || HasPhysicalKeyboard())
    return false;
  if (m_keyboardOpen)
    return true;

  const bool hidden = m_textInput.hidden;
  const std::string text = hidden ? std::string() : fieldText;
  m_keyboardOpen = true;
  m_keyboardText = text;
  m_coveredTop = std::numeric_limits<int32_t>::max();
  m_scrolledCaretY = std::numeric_limits<int32_t>::min();
  lock.unlock();

  CServiceBroker::GetJobManager()->AddJob(new CWebKeyboardJob(*this, text, hidden), nullptr);
  return true;
}

void CWebClientManager::OnTextInputUpdated(const TextInputState& state)
{
  std::unique_lock lock(m_lock);
  m_textInput = state;
  lock.unlock();
  EnsureCaretVisible();
}

void CWebClientManager::OnTextInputDisabled()
{
  std::unique_lock lock(m_lock);
  m_textInputActive = false;
  const bool open = m_keyboardOpen;
  lock.unlock();
  if (!open)
    return;

  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogWebKeyboard>(
      WINDOW_DIALOG_WEB_KEYBOARD);
  if (dialog)
    dialog->Close(false, 0, true, false);
}

void CWebClientManager::OnKeyboardOpening(int coveredTop)
{
  std::unique_lock lock(m_lock);
  m_coveredTop = coveredTop;
  lock.unlock();
  EnsureCaretVisible();
}

void CWebClientManager::OnKeyboardText(const std::string& text)
{
  std::unique_lock lock(m_lock);
  if (!m_keyboardOpen || text == m_keyboardText)
    return;
  m_keyboardText = text;
  if (m_host)
    m_host->TextInputCommit(text);
}

void CWebClientManager::OnKeyboardDone()
{
  std::unique_lock lock(m_lock);
  m_keyboardOpen = false;
}

void CWebClientManager::EnsureCaretVisible()
{
  std::unique_lock lock(m_lock);
  if (!m_keyboardOpen || !m_textInputActive || m_textInput.caretHeight <= 0)
    return;

  // keep one caret height of the page visible above the keys; scroll once
  // per caret position, as a page that cannot scroll reports the same one
  const int32_t limit = m_coveredTop - m_textInput.caretHeight;
  const int32_t caretBottom = m_textInput.caretY + m_textInput.caretHeight;
  if (caretBottom <= limit || m_textInput.caretY == m_scrolledCaretY)
    return;
  m_scrolledCaretY = m_textInput.caretY;
  if (m_host)
    m_host->PointerScroll(m_textInput.caretX, m_textInput.caretY, caretBottom - limit);
}

bool CWebKeyboardJob::DoWork()
{
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogWebKeyboard>(
      WINDOW_DIALOG_WEB_KEYBOARD);
  if (dialog && dialog->Initialize())
  {
    m_manager.OnKeyboardOpening(PageLine(dialog->GetCoveredTop()));
    std::string typed;
    dialog->ShowAndGetInput(OnWebKeyboardText, m_text, typed, "", m_hidden);
  }
  m_manager.OnKeyboardDone();
  return true;
}
