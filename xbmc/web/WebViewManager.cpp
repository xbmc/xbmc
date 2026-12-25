/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebViewManager.h"

#include "ServiceBroker.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/AddonSystemSettings.h"
#include "addons/WebEngine.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/Digest.h"
#include "utils/RandomToken.h"
#include "utils/StringUtils.h"
#include "utils/Utf8Utils.h"
#include "utils/log.h"
#include "web/IWebViewOwner.h"
#include "web/WebApp.h"
#include "web/WebCdm.h"
#include "web/WebInputLimits.h"
#include "web/WebKeySystems.h"
#include "web/WebRemoteKeys.h"
#include "web/WebTextFocus.h"
#include "web/filters/ContentFilterLists.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#if defined(HAVE_GBM) && defined(HAS_GLES)
#include "web/WebPageVideo.h"
#endif

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <typeinfo>
#include <utility>
#include <vector>

using namespace KODI::WEB;
using namespace KODI::WINDOWING;

namespace
{
class CWindowSystemPageLayers : public IWebPageLayers
{
public:
  PageLayerCaps GetCaps() const override
  {
    const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    return winSystem ? winSystem->GetPageLayerCaps() : PageLayerCaps();
  }

  std::shared_ptr<IPageLayer> Create(const PageSource& source) override
  {
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    return winSystem ? winSystem->CreatePageLayer(source) : nullptr;
  }

  std::shared_ptr<IWebPageVideo> CreatePageVideo() override
  {
#if defined(HAVE_GBM) && defined(HAS_GLES)
    if (GetCaps().pageVideoOnVideoLayer)
      return std::make_shared<CWebPageVideo>();
#endif
    return nullptr;
  }
};

CRect ScreenRect()
{
  const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return {};

  const RESOLUTION_INFO info = winSystem->GetGfxContext().GetResInfo();
  return CRect(0.0f, 0.0f, static_cast<float>(info.iScreenWidth),
               static_cast<float>(info.iScreenHeight));
}

constexpr const char* PROFILES_TO_CLEAR = "special://profile/webprofiles-to-clear.txt";
constexpr const char* PROFILES_USED = "special://profile/webprofiles.txt";
constexpr const char* CONTENT_FILTER_LISTS = "special://profile/webdata/filterlists/";
//! Marks the reports of views whose owner takes no page requests
constexpr const char* KEY_SYSTEMS_PROMPT = "__kodi_key_systems__";

std::string KeySystemsForLog(const std::vector<WebKeySystem>& keySystems)
{
  std::vector<std::string> names;
  for (const WebKeySystem& keySystem : keySystems)
    names.push_back(keySystem.name);
  return names.empty() ? "none" : StringUtils::Join(names, ", ");
}

std::set<std::string> LoadProfiles(const char* path)
{
  std::vector<uint8_t> content;
  if (!XFILE::CFile::Exists(path, false) || XFILE::CFile().LoadFile(path, content) <= 0)
    return {};

  const std::vector<std::string> lines =
      StringUtils::Split(std::string(content.begin(), content.end()), '\n');
  std::set<std::string> profiles(lines.begin(), lines.end());
  profiles.erase("");
  return profiles;
}

void SaveProfiles(const char* path, const std::set<std::string>& profiles)
{
  if (profiles.empty())
  {
    XFILE::CFile::Delete(path);
    return;
  }

  const std::string content = StringUtils::Join(profiles, "\n");
  XFILE::CFile file;
  if (!file.OpenForWrite(path, true) ||
      file.Write(content.data(), content.size()) != static_cast<ssize_t>(content.size()))
    CLog::Log(LOGERROR, "CWebViewManager: cannot write {}", path);
}

void AddProfile(const char* path, const std::string& profile)
{
  std::set<std::string> profiles = LoadProfiles(path);
  if (profiles.insert(profile).second)
    SaveProfiles(path, profiles);
}

void RemoveProfile(const char* path, const std::string& profile)
{
  std::set<std::string> profiles = LoadProfiles(path);
  if (profiles.erase(profile) > 0)
    SaveProfiles(path, profiles);
}

// input a page takes passes Kodi's input handling by, which counts input as activity
void ResetIdleTimers()
{
  const auto appPower =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  appPower->ResetSystemIdleTimer();
  appPower->ResetScreenSaver();
}
} // namespace

CWebViewManager::CWebViewManager() : CWebViewManager(ResetIdleTimers)
{
}

CWebViewManager::CWebViewManager(std::function<void()> countActivity)
  : m_countActivity(std::move(countActivity))
{
}

CWebViewManager::~CWebViewManager()
{
  Stop();
}

void CWebViewManager::Start()
{
#if defined(HAS_WEB_BACKEND)
  if (!std::exchange(m_addonEvents, true))
  {
    CServiceBroker::GetAddonMgr().Events().Subscribe(this, [this](const ADDON::AddonEvent& event)
                                                     { OnAddonEvent(event); });
    CServiceBroker::GetSettingsComponent()->GetSettings()->RegisterCallback(
        this, {CSettings::SETTING_WEB_ENGINE});
  }

  ADDON::SetDefaultWebEngine();
  if (!ADDON::GetActiveWebEngine())
  {
    CLog::Log(LOGINFO, "CWebViewManager: no web engine add-on is active");
    return;
  }
  StartBackend();
#endif
}

void CWebViewManager::StartBackend()
{
#if defined(HAS_WEB_BACKEND)
  const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
  {
    CLog::Log(LOGINFO, "CWebViewManager: the window system shows no web pages");
    return;
  }

  const KODI::WINDOWING::PageLayerCaps caps = winSystem->GetPageLayerCaps();
  if (caps.nativeViews.empty() && caps.buffers.empty())
  {
    CLog::Log(LOGINFO, "CWebViewManager: the window system shows no web pages");
    return;
  }

  std::unique_ptr<IWebBackend> backend = CreateWebBackend();
  if (!backend)
    return;
  if (!Start(std::move(backend)))
  {
    CLog::Log(LOGERROR, "CWebViewManager: the web backend did not start");
    return;
  }
  StartContentFilterLists();
#endif
}

void CWebViewManager::StartEngine()
{
#if defined(HAS_WEB_BACKEND)
  if (Backend() || !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                       CSettings::SETTING_WEB_ENABLED))
    return;

  ADDON::SetDefaultWebEngine();
  if (ADDON::GetActiveWebEngine())
    StartBackend();
#endif
}

void CWebViewManager::StartContentFilterLists()
{
  auto lists = std::make_unique<CContentFilterLists>(
      ConfiguredContentFilterLists(), CSpecialProtocol::TranslatePath(CONTENT_FILTER_LISTS),
      [this](const std::string& name, const std::string& file)
      {
        if (const auto backend = Backend())
          backend->SetContentFilterList(name, file);
      },
      m_contentFilterListsChanged);
  lists->RemoveUnconfigured();
  std::vector<std::string> wanted;
  {
    std::unique_lock lock(m_critSection);
    m_contentFilterLists = std::move(lists);
    wanted.assign(m_wantedContentFilterLists.begin(), m_wantedContentFilterLists.end());
  }
  WantContentFilterLists(wanted);

  // the lists of a web app are fetched when it is enabled, not when it opens
  WantContentFilterLists(EnabledWebAppContentFilterLists());
}

void CWebViewManager::OnAddonEvent(const ADDON::AddonEvent& event)
{
  if (typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
      typeid(event) == typeid(ADDON::AddonEvents::Enabled))
    WantContentFilterLists(EnabledWebAppContentFilterLists(event.addonId));

  if (typeid(event) == typeid(ADDON::AddonEvents::Enabled))
  {
    if (CServiceBroker::GetAddonMgr().GetAddonInfo(event.addonId, ADDON::AddonType::WEB_ENGINE))
      StartEngine();
  }
  else if (typeid(event) == typeid(ADDON::AddonEvents::Disabled))
  {
    // the setting cannot keep naming an engine that is disabled
    if (const auto info =
            CServiceBroker::GetAddonMgr().GetAddonInfo(event.addonId, ADDON::AddonType::WEB_ENGINE))
      ADDON::CAddonSystemSettings::GetInstance().UnsetActive(info);
  }
}

void CWebViewManager::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting->GetId() == CSettings::SETTING_WEB_ENGINE)
    StartEngine();
}

void CWebViewManager::WantContentFilterLists(const std::vector<std::string>& names)
{
  std::unique_lock lock(m_critSection);
  m_wantedContentFilterLists.insert(names.begin(), names.end());
  if (!m_contentFilterLists)
    return;
  for (const std::string& name : names)
    m_contentFilterLists->Want(name);
}

ContentFilterListState CWebViewManager::GetContentFilterListState(const std::string& name) const
{
  std::unique_lock lock(m_critSection);
  return m_contentFilterLists ? m_contentFilterLists->GetState(name)
                              : ContentFilterListState::UNKNOWN;
}

ContentFilterListProgress CWebViewManager::GetContentFilterListProgress(
    const std::string& name) const
{
  std::unique_lock lock(m_critSection);
  return m_contentFilterLists ? m_contentFilterLists->GetProgress(name)
                              : ContentFilterListProgress{};
}

bool CWebViewManager::Start(std::unique_ptr<IWebBackend> backend)
{
  return Start(std::move(backend), std::make_shared<CWindowSystemPageLayers>());
}

bool CWebViewManager::Start(std::unique_ptr<IWebBackend> backend,
                            std::shared_ptr<IWebPageLayers> pageLayers)
{
  if (!backend || !pageLayers)
    return false;
  if (!pageLayers->GetCaps().Takes(backend->GetPageSource()))
  {
    CLog::Log(LOGINFO, "CWebViewManager: no page layer takes what the web backend hands over");
    return false;
  }
  if (!backend->Start(*this))
    return false;

  std::shared_ptr<IWebBackend> started;
  std::set<std::string> profiles;
  bool prepareEngine = false;
  {
    std::unique_lock lock(m_critSection);
    m_backend = std::move(backend);
    m_pageLayers = std::move(pageLayers);
    started = m_backend;
    profiles = LoadProfiles(PROFILES_TO_CLEAR);
    m_profilesClearing = profiles;
    prepareEngine = std::exchange(m_prepareEngine, false);
  }

  // before the clears: an engine a clear starts without the CDM would end at the hand-over
  UpdateCdm();
  for (const std::string& profile : profiles)
    started->ClearStorage(profile);

  if (prepareEngine)
    started->PrepareEngine(nullptr);

  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
    winSystem->RegisterRenderLoop(this);
  return true;
}

void CWebViewManager::UpdateCdm()
{
  const auto backend = Backend();
  if (!backend)
    return;

  const std::string directory = WidevineCdmDirectory();
  {
    std::unique_lock lock(m_critSection);
    m_handedCdm = WidevineCdmIn(directory);
  }
  backend->SetCdmDirectory(directory);
}

bool CWebViewManager::IsCdmCurrent() const
{
  if (!HasCapability(WebCapability::CDM_FROM_KODI))
    return true;

  const std::string installed = WidevineCdmIn(WidevineCdmDirectory());
  std::unique_lock lock(m_critSection);
  return installed == m_handedCdm;
}

void CWebViewManager::Stop()
{
  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
    winSystem->UnregisterRenderLoop(this);
  if (std::exchange(m_addonEvents, false))
  {
    CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
    CServiceBroker::GetSettingsComponent()->GetSettings()->UnregisterCallback(this);
  }

  std::unique_ptr<CContentFilterLists> lists;
  {
    std::unique_lock lock(m_critSection);
    lists = std::move(m_contentFilterLists);
  }
  // before the backend goes, which the lists are handed to
  lists.reset();

  std::shared_ptr<IWebBackend> backend;
  std::map<WebViewId, std::shared_ptr<IWebViewOwner>> owners;
  std::shared_ptr<IPageLayer> pageLayer;
  {
    std::unique_lock shownLock(m_shownViewSection);
    std::unique_lock lock(m_critSection);
    backend = std::move(m_backend);
    m_backend.reset();
    m_prepareEngine = false;
    m_pageLayers.reset();
    pageLayer = std::move(m_pageLayer);
    m_pageRect.reset();
    owners.swap(m_owners);
    m_viewProfiles.clear();
    m_heldViews.clear();
    m_profilesWaiting.clear();
    m_profilesClearing.clear();
    m_visibleViews.clear();
    m_shownView = INVALID_WEB_VIEW;
    m_videoLayerOffers.clear();
    m_playerView = INVALID_WEB_VIEW;
    m_videoLayerView = INVALID_WEB_VIEW;
    m_createdViews.clear();
    m_mediaStates.clear();
    m_keySystems.clear();
    m_engineKeySystems.clear();
    m_keySystemsSecrets.clear();
    m_navigation.clear();
    m_textFields.clear();
    m_refusedInputs.clear();
    m_ownerPageRequests.clear();
  }
  m_pointerAreas.clear();
  m_takesKeys.clear();
  UpdateVideoLayer();

  std::vector<std::shared_ptr<IWebPageVideo>> videos;
  {
    std::unique_lock lock(m_pageVideoSection);
    if (m_pageVideo)
      videos.push_back(std::move(m_pageVideo));
    m_pageVideo.reset();
    m_pageVideoView = INVALID_WEB_VIEW;
    for (LeavingVideo& leaving : m_leavingVideos)
      videos.push_back(std::move(leaving.video));
    m_leavingVideos.clear();
  }
  for (const std::shared_ptr<IWebPageVideo>& video : videos)
    video->Stop();

  if (backend)
    backend->Stop();
  // the backend may report the engine stale until its Stop() returned
  {
    std::unique_lock lock(m_critSection);
    m_engineStale = false;
  }
  if (pageLayer)
    pageLayer->SetVisible(false);

  for (const auto& [view, owner] : owners)
    owner->OnViewClosed(view);
}

bool CWebViewManager::HasBackend() const
{
  return Backend() != nullptr;
}

bool CWebViewManager::HasCapability(WebCapability capability) const
{
  std::shared_ptr<IWebBackend> backend;
  std::shared_ptr<IWebPageLayers> pageLayers;
  {
    std::unique_lock lock(m_critSection);
    backend = m_backend;
    pageLayers = m_pageLayers;
  }
  if (!backend || !backend->HasCapability(capability))
    return false;
  return capability != WebCapability::VIDEO_LAYER || pageLayers->GetCaps().pageVideoOnVideoLayer;
}

bool CWebViewManager::CanShowViews() const
{
  std::shared_ptr<IWebBackend> backend;
  std::shared_ptr<IWebPageLayers> pageLayers;
  {
    std::unique_lock lock(m_critSection);
    backend = m_backend;
    pageLayers = m_pageLayers;
  }
  return backend && pageLayers && pageLayers->GetCaps().Takes(backend->GetPageSource());
}

std::string CWebViewManager::GetEngineProduct() const
{
  const auto backend = Backend();
  return backend ? backend->GetEngineProduct() : std::string();
}

std::string CWebViewManager::GetOwnedSchemeUrl(const std::string& scheme,
                                               const std::string& path) const
{
  const auto backend = Backend();
  return backend ? backend->GetOwnedSchemeUrl(scheme, path) : std::string();
}

void CWebViewManager::PrepareEngine(CEvent* cancel)
{
  std::shared_ptr<IWebBackend> backend;
  {
    std::unique_lock lock(m_critSection);
    if (!m_backend)
    {
      m_prepareEngine = true;
      return;
    }
    backend = m_backend;
  }
  backend->PrepareEngine(cancel);
}

void CWebViewManager::AwaitEngine(CEvent& cancel)
{
  if (const auto backend = Backend())
    backend->AwaitEngine(cancel);
}

WebViewId CWebViewManager::OpenView(const WebViewSetup& ownerSetup,
                                    const std::shared_ptr<IWebViewOwner>& owner)
{
  if (!CanShowViews())
  {
    if (HasBackend())
      CLog::Log(LOGERROR, "CWebViewManager: no page layer takes what the web backend hands over");
    return INVALID_WEB_VIEW;
  }

  const auto platform = Backend();
  const std::vector<WebKeySystem> platformKeySystems =
      platform ? platform->GetPlatformKeySystems() : std::vector<WebKeySystem>();

  WebViewSetup setup = ownerSetup;
  if (setup.pageRequestPrompt.empty())
    setup.pageRequestPrompt = KEY_SYSTEMS_PROMPT;
  setup.documentStartScripts.insert(setup.documentStartScripts.begin(),
                                    {TextFocusReportScript(setup.pageRequestPrompt), true});
  if (!setup.encryptedMedia)
    setup.documentStartScripts.insert(setup.documentStartScripts.begin(),
                                      {WithheldEncryptedMediaScript(), true});
  const std::string keySystemsSecret = KODI::UTILITY::RandomToken();
  if (platformKeySystems.empty())
    setup.documentStartScripts.insert(
        setup.documentStartScripts.begin(),
        {KeySystemsProbeScript(setup.pageRequestPrompt, keySystemsSecret), false});

  std::shared_ptr<IWebBackend> backend;
  WebViewId view = INVALID_WEB_VIEW;
  bool clearing = false;
  bool held = false;
  {
    std::unique_lock lock(m_critSection);
    if (!m_backend || !owner)
      return INVALID_WEB_VIEW;

    backend = m_backend;
    view = ++m_lastView;
    m_owners.emplace(view, owner);
    m_keySystemsSecrets.emplace(view, keySystemsSecret);
    if (!ownerSetup.pageRequestPrompt.empty())
      m_ownerPageRequests.insert(view);
    if (!platformKeySystems.empty() || !setup.encryptedMedia)
      m_platformKeySystems.emplace(view, setup.encryptedMedia ? platformKeySystems
                                                              : std::vector<WebKeySystem>());
    if (m_contentFilterLists)
    {
      for (const std::string& list : setup.contentFilterLists)
        m_contentFilterLists->Revalidate(list);
    }
    if (!setup.storageProfile.empty())
      AddProfile(PROFILES_USED, setup.storageProfile);

    clearing = m_profilesClearing.contains(setup.storageProfile);
    held = clearing || m_profilesWaiting.contains(setup.storageProfile) || m_engineStopping;
    if (held)
    {
      if (clearing || m_profilesWaiting.contains(setup.storageProfile))
        CLog::LogF(LOGDEBUG, "view {} waits until the data of storage profile '{}' is discarded",
                   view, setup.storageProfile);
      else
        CLog::LogF(LOGDEBUG, "view {} waits until the stale web engine has ended", view);
      m_heldViews.emplace(view, setup);
    }
    else
      m_viewProfiles.emplace(view, setup.storageProfile);
  }

  // an engine that ended before it answered left the clear to the next, which nothing else starts
  if (clearing)
    backend->ResumeStorageClears();
  if (held)
    return view;

  CLog::LogF(LOGDEBUG, "view {} for storage profile '{}'", view, setup.storageProfile);
  backend->OpenView(view, setup);
  return view;
}

void CWebViewManager::CloseView(WebViewId view)
{
  const ReleasedView released = ReleaseView(view);
  if (released.pageLayer)
    released.pageLayer->SetVisible(false);
  if (!released.opened)
    return;

  if (const auto backend = Backend())
    backend->CloseView(view);
  UpdateVideoLayer();
  ClearReleasedProfile(released.profileToClear);
}

bool CWebViewManager::IsViewOpen(WebViewId view) const
{
  return OwnerOf(view) != nullptr;
}

void CWebViewManager::SetViewVisible(WebViewId view, bool visible)
{
  std::shared_ptr<IWebBackend> backend;
  std::shared_ptr<IWebPageLayers> pageLayers;
  {
    std::unique_lock lock(m_critSection);
    if (!m_backend || !m_owners.contains(view))
      return;
    if (visible && m_shownView == view && m_pageLayer)
      return;
    backend = m_backend;
    pageLayers = m_pageLayers;
  }

  // a window system may wait for Kodi's render thread to make or drop a layer, so neither happens
  // within a section of the manager
  std::shared_ptr<IPageLayer> layer;
  if (visible)
  {
    layer = pageLayers->Create(backend->GetPageSource());
    if (layer)
      layer->SetVisible(true);
    else
      CLog::Log(LOGERROR, "CWebViewManager: the window system has no page layer for view {}", view);
  }

  const std::shared_ptr<IPageLayer> unused = ChangeShownView(*backend, view, visible, layer);
  if (unused)
    unused->SetVisible(false);
  UpdateVideoLayer();
}

// returns the layer the backend no longer shows a page in, if any
std::shared_ptr<IPageLayer> CWebViewManager::ChangeShownView(
    IWebBackend& backend, WebViewId view, bool visible, const std::shared_ptr<IPageLayer>& layer)
{
  std::unique_lock shownLock(m_shownViewSection);
  WebViewId hidden = INVALID_WEB_VIEW;
  std::shared_ptr<IPageLayer> hiddenLayer;
  {
    std::unique_lock lock(m_critSection);
    if (!m_owners.contains(view) || (visible && m_shownView == view && m_pageLayer))
      return layer;

    if (visible)
      m_visibleViews.insert(view);
    else
      m_visibleViews.erase(view);
    if (visible || m_shownView == view)
    {
      if (m_pageLayer)
        hidden = m_shownView;
      hiddenLayer = std::exchange(m_pageLayer, layer);
      m_pageRect.reset();
      m_shownView = visible ? view : INVALID_WEB_VIEW;
    }
  }

  if (hiddenLayer)
    backend.SetViewVisible(hidden, nullptr);
  if (layer)
  {
    CLog::Log(LOGDEBUG, "CWebViewManager: view {} is shown in a page layer", view);
    backend.SetViewVisible(view, layer);
  }
  else if (hidden != view)
    backend.SetViewVisible(view, nullptr);
  return hiddenLayer;
}

WebViewId CWebViewManager::GetShownView() const
{
  std::unique_lock lock(m_critSection);
  return m_shownView;
}

void CWebViewManager::OnPageLayersLost()
{
  WebViewId view = INVALID_WEB_VIEW;
  {
    std::unique_lock lock(m_critSection);
    if (!m_pageLayer)
      return;
    view = m_shownView;
  }
  CLog::Log(LOGINFO, "CWebViewManager: the page layers were lost, view {} is shown in a new one",
            view);
  SetViewVisible(view, false);
  SetViewVisible(view, true);
}

void CWebViewManager::PlacePageLayer()
{
  std::shared_ptr<IPageLayer> layer;
  std::shared_ptr<IWebViewOwner> owner;
  WebViewId view = INVALID_WEB_VIEW;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_owners.find(m_shownView);
    if (!m_pageLayer || it == m_owners.end())
      return;
    layer = m_pageLayer;
    owner = it->second;
    view = m_shownView;
  }

  layer->UpdateVisibility();

  CRect rect = owner->OnViewPageRect(view);
  if (rect.IsEmpty())
    rect = ScreenRect();
  {
    std::unique_lock lock(m_critSection);
    if (layer != m_pageLayer || m_pageRect == rect)
      return;
    m_pageRect = rect;
  }
  CLog::Log(LOGDEBUG, "CWebViewManager: the page of view {} is at {:.0f},{:.0f} {:.0f}x{:.0f}",
            view, rect.x1, rect.y1, rect.Width(), rect.Height());
  layer->SetDestination(rect);
  if (const std::shared_ptr<IWebBackend> backend = Backend())
    backend->SetViewPageRect(view, rect);
}

void CWebViewManager::OfferVideoLayer(WebViewId view, bool offered)
{
  {
    std::unique_lock lock(m_critSection);
    if (offered && m_owners.contains(view))
      m_videoLayerOffers.insert(view);
    else
      m_videoLayerOffers.erase(view);
  }
  UpdateVideoLayer();
}

void CWebViewManager::SetPlayerView(WebViewId view)
{
  {
    std::unique_lock lock(m_critSection);
    m_playerView = m_owners.contains(view) ? view : INVALID_WEB_VIEW;
  }
  UpdateVideoLayer();
}

void CWebViewManager::UpdateVideoLayer()
{
  std::unique_lock grantLock(m_videoLayerSection);
  std::shared_ptr<IWebBackend> backend;
  std::shared_ptr<IWebPageLayers> pageLayers;
  WebViewId granted = INVALID_WEB_VIEW;
  WebViewId held = INVALID_WEB_VIEW;
  {
    std::unique_lock lock(m_critSection);
    backend = m_backend;
    pageLayers = m_pageLayers;
    if (m_videoLayerOffers.contains(m_playerView) && m_createdViews.contains(m_playerView))
      granted = m_playerView;
    else if (m_videoLayerOffers.contains(m_shownView))
      granted = m_shownView;
    held = m_videoLayerView;
  }
  if (!backend)
  {
    m_videoLayerGrant = INVALID_WEB_VIEW;
    return;
  }
  if (!HasCapability(WebCapability::VIDEO_LAYER))
    granted = INVALID_WEB_VIEW;
  if (granted == m_videoLayerGrant)
    return;

  std::shared_ptr<IWebPageVideo> video;
  if (granted != INVALID_WEB_VIEW)
    video = pageLayers->CreatePageVideo();
  if (!video)
    granted = INVALID_WEB_VIEW;
  if (granted == m_videoLayerGrant)
    return;

  const WebViewId withdrawn = std::exchange(m_videoLayerGrant, granted);
  {
    std::unique_lock lock(m_pageVideoSection);
    if (m_pageVideo)
      m_leavingVideos.push_back({m_pageVideoView, std::move(m_pageVideo), m_pageVideoView == held});
    m_pageVideo = std::move(video);
    m_pageVideoView = granted;
  }
  if (withdrawn != INVALID_WEB_VIEW)
  {
    CLog::Log(LOGDEBUG, "CWebViewManager: Kodi's video layer is withdrawn from view {}", withdrawn);
    backend->SetViewVideoLayer(withdrawn, false);
  }
  if (granted != INVALID_WEB_VIEW)
  {
    CLog::Log(LOGDEBUG, "CWebViewManager: Kodi's video layer is granted to view {}", granted);
    backend->SetViewVideoLayer(granted, true);
  }
}

WebMediaPath CWebViewManager::GetViewMediaPath(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  return view != INVALID_WEB_VIEW && view == m_videoLayerView ? WebMediaPath::VIDEO_LAYER
                                                              : WebMediaPath::ENGINE;
}

std::optional<WebVideoPicture> CWebViewManager::GetViewVideoPicture(WebViewId view) const
{
  const std::shared_ptr<IWebPageVideo> video = PageVideoOf(view);
  return video ? video->GetPicture() : std::nullopt;
}

void CWebViewManager::UpdatePageVideo()
{
  std::shared_ptr<IWebPageVideo> video;
  WebViewId view = INVALID_WEB_VIEW;
  std::vector<std::shared_ptr<IWebPageVideo>> leaving;
  {
    std::unique_lock lock(m_pageVideoSection);
    video = m_pageVideo;
    view = m_pageVideoView;
    for (const LeavingVideo& left : m_leavingVideos)
      leaving.push_back(left.video);
  }

  if (video)
  {
    CRect pageRect;
    {
      std::unique_lock lock(m_critSection);
      if (view == m_shownView && m_pageRect)
        pageRect = *m_pageRect;
    }
    float width = 0.0f;
    float height = 0.0f;
    GetViewSize(view, width, height);
    video->FrameMove(pageRect, CSize(width, height));
  }

  std::set<const IWebPageVideo*> left;
  for (const std::shared_ptr<IWebPageVideo>& leavingVideo : leaving)
  {
    leavingVideo->Stop();
    if (leavingVideo->HasLeft())
      left.insert(leavingVideo.get());
  }
  if (left.empty())
    return;

  std::vector<WebViewId> told;
  {
    std::unique_lock lock(m_pageVideoSection);
    std::erase_if(m_leavingVideos,
                  [&left, &told](const LeavingVideo& leavingVideo)
                  {
                    if (!left.contains(leavingVideo.video.get()))
                      return false;
                    if (leavingVideo.held)
                      told.push_back(leavingVideo.view);
                    return true;
                  });
  }
  for (const WebViewId leftView : told)
  {
    const auto owner = OwnerOf(leftView);
    if (!owner)
      continue;
    CLog::Log(LOGINFO, "CWebViewManager: the video of view {} left Kodi's video layer", leftView);
    owner->OnViewVideoLayer(leftView, false);
  }
}

bool CWebViewManager::GetViewSize(WebViewId view, float& width, float& height) const
{
  const auto backend = Backend();
  return backend && backend->GetViewSize(view, width, height);
}

void CWebViewManager::LoadUrl(WebViewId view, const std::string& url)
{
  if (const auto backend = Backend())
    backend->LoadUrl(view, url);
}

void CWebViewManager::Navigate(WebViewId view, WebNavigation navigation)
{
  if (const auto backend = Backend())
    backend->Navigate(view, navigation);
}

WebNavigationState CWebViewManager::GetViewNavigation(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  const auto it = m_navigation.find(view);
  return it != m_navigation.end() ? it->second : WebNavigationState();
}

void CWebViewManager::RunScript(WebViewId view, const std::string& script)
{
  if (const auto backend = Backend())
    backend->RunScript(view, script);
}

void CWebViewManager::SendKey(WebViewId view, WebRemoteKey key, bool down)
{
  if (const auto backend = Backend())
    backend->SendKey(view, key, down);
}

bool CWebViewManager::SendKeyInPlaceOf(WebViewId view, const WebKey& key, bool down, bool keptPress)
{
  const std::optional<WebRemoteKey> remoteKey = WebRemoteKeyFor(key.keysym.sym);
  if (!remoteKey)
    return false;

  if (down || keptPress)
    SendKey(view, *remoteKey, true);
  if (!down)
    SendKey(view, *remoteKey, false);
  return true;
}

bool CWebViewManager::SetViewMediaPaused(WebViewId view, bool paused)
{
  const auto backend = Backend();
  return backend && backend->SetViewMediaPaused(view, paused);
}

void CWebViewManager::UpdatePointerAreas()
{
  std::shared_ptr<IWebBackend> backend;
  std::map<WebViewId, std::shared_ptr<IWebViewOwner>> shown;
  {
    std::unique_lock lock(m_critSection);
    backend = m_backend;
    for (const WebViewId view : m_visibleViews)
    {
      const auto owner = m_owners.find(view);
      if (owner != m_owners.end() && m_createdViews.contains(view))
        shown.emplace(view, owner->second);
    }
  }
  if (!backend)
  {
    m_pointerAreas.clear();
    return;
  }

  std::erase_if(m_pointerAreas,
                [&shown, &backend](const auto& told)
                {
                  if (shown.contains(told.first))
                    return false;
                  backend->SetViewPointerArea(told.first, {});
                  return true;
                });

  for (const auto& [view, owner] : shown)
  {
    const std::optional<CRect> area = owner->OnViewPointerArea(view);
    const auto told = m_pointerAreas.find(view);
    if (area ? told != m_pointerAreas.end() && told->second == *area : told == m_pointerAreas.end())
      continue;

    if (area)
      m_pointerAreas[view] = *area;
    else
      m_pointerAreas.erase(told);
    backend->SetViewPointerArea(view, area);
  }
}

void CWebViewManager::UpdateTakesKeys()
{
  std::shared_ptr<IWebBackend> backend;
  std::pair<WebViewId, std::shared_ptr<IWebViewOwner>> shown;
  std::set<WebViewId> created;
  {
    std::unique_lock lock(m_critSection);
    backend = m_backend;
    created = m_createdViews;
    if (m_shownView != INVALID_WEB_VIEW && m_createdViews.contains(m_shownView))
    {
      const auto owner = m_owners.find(m_shownView);
      if (owner != m_owners.end())
        shown = {m_shownView, owner->second};
    }
  }
  if (!backend)
  {
    m_takesKeys.clear();
    return;
  }

  const WebViewId view = shown.first;
  std::erase_if(m_takesKeys,
                [&created](const auto& told) { return !created.contains(told.first); });

  if (view == INVALID_WEB_VIEW)
    return;

  const bool takesKeys = shown.second->OnViewTakesKeys(view);
  const auto told = m_takesKeys.find(view);
  if (takesKeys ? told == m_takesKeys.end() : told != m_takesKeys.end())
    return;

  if (!takesKeys)
    m_takesKeys[view] = false;
  else
    m_takesKeys.erase(told);
  backend->SetViewTakesKeys(view, takesKeys);
}

WebMediaState CWebViewManager::GetPlayingMedia() const
{
  std::unique_lock lock(m_critSection);
  WebMediaState playing;
  for (const WebViewId view : m_visibleViews)
  {
    const auto media = m_mediaStates.find(view);
    if (media == m_mediaStates.end() || !media->second.playing)
      continue;

    playing.video |= media->second.video;
    playing.audio |= media->second.audio;
    playing.playing = true;
  }
  return playing;
}

void CWebViewManager::ClearStorage(const std::string& profile)
{
  std::shared_ptr<IWebBackend> backend;
  {
    std::unique_lock lock(m_critSection);
    AddProfile(PROFILES_TO_CLEAR, profile);
    if (!m_backend || m_profilesClearing.contains(profile))
      return;

    if (IsProfileOpen(profile))
    {
      m_profilesWaiting.insert(profile);
      return;
    }
    m_profilesClearing.insert(profile);
    backend = m_backend;
  }

  backend->ClearStorage(profile);
}

void CWebViewManager::ClearStorageStartingWith(std::string_view prefix)
{
  std::set<std::string> profiles;
  {
    std::unique_lock lock(m_critSection);
    profiles = LoadProfiles(PROFILES_USED);
  }

  for (const std::string& profile : profiles)
  {
    if (profile.starts_with(prefix))
      ClearStorage(profile);
  }
}

void CWebViewManager::OnEngineAbilities(const WebEngineAbilities& abilities)
{
  CLog::Log(LOGINFO,
            "CWebViewManager: web engine with encrypted media {}, Kodi's CDM {}, uplinks {}, "
            "video to Kodi {}, audio to Kodi {}",
            abilities.encryptedMedia, abilities.cdmFromKodi, abilities.uplink,
            abilities.videoToKodi, abilities.audioToKodi);
  {
    std::unique_lock lock(m_critSection);
    m_engineStale = false;
  }
  UpdateVideoLayer();
}

void CWebViewManager::OnEngineStale()
{
  {
    std::unique_lock lock(m_critSection);
    m_engineStale = true;
  }
  StopStaleEngine();
}

// A page running in the engine keeps it, and so does a clear it was asked for, so the engine ends
// once no view and no clear is left, and the next view starts it again. A view opened while it
// ends would end with it, so it waits for the end.
void CWebViewManager::StopStaleEngine()
{
  std::shared_ptr<IWebBackend> backend;
  {
    std::unique_lock lock(m_critSection);
    if (!m_engineStale || !m_owners.empty() || !m_profilesClearing.empty() || !m_backend)
      return;
    m_engineStale = false;
    m_engineStopping = true;
    backend = m_backend;
  }
  CLog::Log(LOGINFO, "CWebViewManager: ending the web engine, which started with other settings");
  backend->StopEngine();

  std::vector<std::pair<WebViewId, WebViewSetup>> released;
  {
    std::unique_lock lock(m_critSection);
    m_engineStopping = false;
    if (m_backend != backend)
      return;
    released = TakeHeldViews(
        [this](const WebViewSetup& setup)
        {
          return !m_profilesClearing.contains(setup.storageProfile) &&
                 !m_profilesWaiting.contains(setup.storageProfile);
        });
  }
  for (const auto& [view, setup] : released)
    backend->OpenView(view, setup);
}

void CWebViewManager::OnViewCreated(WebViewId view)
{
  bool player = false;
  {
    std::unique_lock lock(m_critSection);
    if (m_owners.contains(view))
      m_createdViews.insert(view);
    player = view == m_playerView;
  }
  if (player)
    UpdateVideoLayer();
  if (const auto owner = OwnerOf(view))
    owner->OnViewCreated(view);
}

void CWebViewManager::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  CLog::Log(LOGERROR, "CWebViewManager: view {} is unavailable: {}", view, reason);
  const ReleasedView released = ReleaseView(view);
  if (released.pageLayer)
    released.pageLayer->SetVisible(false);
  UpdateVideoLayer();
  if (released.owner)
    released.owner->OnViewUnavailable(view, reason);
  ClearReleasedProfile(released.profileToClear);
  StopStaleEngine();
}

void CWebViewManager::OnViewClosed(WebViewId view)
{
  const ReleasedView released = ReleaseView(view);
  if (released.pageLayer)
    released.pageLayer->SetVisible(false);
  UpdateVideoLayer();
  if (released.owner)
    released.owner->OnViewClosed(view);
  ClearReleasedProfile(released.profileToClear);
  StopStaleEngine();
}

void CWebViewManager::OnViewExit(WebViewId view)
{
  if (const auto owner = OwnerOf(view))
    owner->OnViewExit(view);
}

void CWebViewManager::OnViewNewDocument(WebViewId view, const std::string& url)
{
  TakeTextField(view, std::nullopt);
  std::optional<std::vector<WebKeySystem>> platformKeySystems;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_platformKeySystems.find(view);
    if (it != m_platformKeySystems.end())
      platformKeySystems = it->second;
  }
  if (platformKeySystems)
    TakeKeySystems(view, *platformKeySystems);
  if (const auto owner = OwnerOf(view))
    owner->OnViewNewDocument(view, url);
}

void CWebViewManager::OnViewUrl(WebViewId view, const std::string& url)
{
  if (url.size() > MAX_URL_BYTES)
    LogRefusal(view, "URL", url.size());
  std::unique_lock lock(m_critSection);
  if (m_owners.contains(view))
    m_navigation[view].url = url.size() <= MAX_URL_BYTES ? url : std::string();
}

void CWebViewManager::OnViewTitle(WebViewId view, const std::string& title)
{
  size_t end = title.size();
  if (end > MAX_TITLE_BYTES)
  {
    end = CUtf8Utils::RFindValidUtf8Char(title, MAX_TITLE_BYTES);
    if (end == std::string::npos)
      end = 0;
  }
  std::unique_lock lock(m_critSection);
  if (m_owners.contains(view))
    m_navigation[view].title = title.substr(0, end);
}

void CWebViewManager::OnViewHistory(WebViewId view, bool canGoBack, bool canGoForward)
{
  std::unique_lock lock(m_critSection);
  if (!m_owners.contains(view))
    return;

  WebNavigationState& navigation = m_navigation[view];
  navigation.canGoBack = canGoBack;
  navigation.canGoForward = canGoForward;
}

void CWebViewManager::OnViewPageRequest(WebViewId view,
                                        WebRequestId request,
                                        const std::string& body)
{
  if (body.size() > MAX_PAGE_REQUEST_BYTES)
  {
    LogRefusal(view, "page request", body.size());
    if (const auto backend = Backend())
      backend->AnswerPageRequest(view, request, {});
    return;
  }
  std::string keySystemsSecret;
  {
    std::unique_lock lock(m_critSection);
    const auto secret = m_keySystemsSecrets.find(view);
    if (secret != m_keySystemsSecrets.end())
      keySystemsSecret = secret->second;
  }

  std::optional<std::vector<WebKeySystem>> keySystems;
  std::optional<WebTextField> textField;
  std::optional<size_t> refusedTextSize;
  const bool textFocus = ParseTextFocusReport(body, textField, &refusedTextSize);
  if (refusedTextSize)
    LogRefusal(view, "text field", *refusedTextSize);
  const bool report = textFocus || ParseKeySystemsReport(body, keySystemsSecret, keySystems);
  if (textFocus)
    TakeTextField(view, textField);
  else if (keySystems)
  {
    std::unique_lock lock(m_critSection);
    m_engineKeySystems = *keySystems;
    lock.unlock();
    TakeKeySystems(view, *keySystems);
  }

  std::shared_ptr<IWebViewOwner> owner;
  if (!report)
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_owners.find(view);
    if (it != m_owners.end() && m_ownerPageRequests.contains(view))
      owner = it->second;
  }

  const std::string answer = owner ? owner->OnViewPageRequest(view, body) : std::string();
  if (const auto backend = Backend())
    backend->AnswerPageRequest(view, request, answer);
}

void CWebViewManager::TakeKeySystems(WebViewId view, const std::vector<WebKeySystem>& keySystems)
{
  std::shared_ptr<IWebViewOwner> owner;
  std::vector<WebKeySystem> reported = keySystems;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_owners.find(view);
    if (it == m_owners.end())
      return;

    const auto withheld = m_platformKeySystems.find(view);
    if (withheld != m_platformKeySystems.end() && withheld->second.empty())
      reported.clear();

    const auto known = m_keySystems.find(view);
    if (known != m_keySystems.end() && known->second == reported)
      return;

    CLog::Log(LOGDEBUG, "CWebViewManager: key systems of view {}: {}", view,
              KeySystemsForLog(reported));
    m_keySystems[view] = reported;
    owner = it->second;
  }
  owner->OnViewKeySystems(view, reported);
}

void CWebViewManager::TakeTextField(WebViewId view, std::optional<WebTextField> field)
{
  if (field && field->editable && !field->reachable)
    field->editable = HasCapability(WebCapability::TEXT_ENTRY_IN_ANY_FRAME);

  std::shared_ptr<IWebViewOwner> owner;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_owners.find(view);
    if (it == m_owners.end())
      return;

    const auto known = m_textFields.find(view);
    const bool had = known != m_textFields.end();
    if (!field && !had)
      return;
    if (field)
    {
      WebTextField state = *field;
      state.activated = false;
      if (had && known->second == state && !field->activated)
        return;
      m_textFields.insert_or_assign(view, std::move(state));
    }
    else
    {
      m_textFields.erase(known);
    }
    if (had != field.has_value())
      CLog::Log(LOGDEBUG, "CWebViewManager: a text field of view {} {} the focus", view,
                field ? "has" : "lost");
    owner = it->second;
  }
  owner->OnViewTextField(view, field);
}

bool CWebViewManager::HasViewTextFocus(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  return m_textFields.contains(view);
}

std::optional<WebTextField> CWebViewManager::GetViewTextField(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  const auto it = m_textFields.find(view);
  return it != m_textFields.end() ? std::optional<WebTextField>(it->second) : std::nullopt;
}

void CWebViewManager::EnterText(WebViewId view, const std::string& text)
{
  if (const auto backend = Backend())
    backend->EnterText(view, text);
}

void CWebViewManager::KeepTextFieldAbove(WebViewId view, float coveredTop)
{
  if (const auto backend = Backend())
    backend->KeepTextFieldAbove(view, coveredTop);
}

std::vector<WebKeySystem> CWebViewManager::GetViewKeySystems(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  const auto it = m_keySystems.find(view);
  return it != m_keySystems.end() ? it->second : std::vector<WebKeySystem>();
}

std::vector<WebKeySystem> CWebViewManager::GetEngineKeySystems() const
{
  const auto backend = Backend();
  if (backend)
  {
    const std::vector<WebKeySystem> platform = backend->GetPlatformKeySystems();
    if (!platform.empty())
      return platform;
  }
  std::unique_lock lock(m_critSection);
  return m_engineKeySystems;
}

void CWebViewManager::OnViewDocumentRequest(WebViewId view,
                                            WebRequestId request,
                                            const WebDocumentRequest& document)
{
  const auto owner = OwnerOf(view);
  if (document.url.size() > MAX_URL_BYTES)
    LogRefusal(view, "document URL", document.url.size());
  if (document.mimeType.size() > MAX_MIME_TYPE_BYTES)
    LogRefusal(view, "document MIME type", document.mimeType.size());
  if (document.cookies.size() > MAX_COOKIE_HEADER_BYTES)
    LogRefusal(view, "cookies", document.cookies.size());
  const auto answer = owner && document.url.size() <= MAX_URL_BYTES &&
                              document.mimeType.size() <= MAX_MIME_TYPE_BYTES &&
                              document.cookies.size() <= MAX_COOKIE_HEADER_BYTES
                          ? owner->OnViewDocumentRequest(view, document)
                          : std::nullopt;
  if (const auto backend = Backend())
    backend->AnswerDocumentRequest(view, request, answer);
}

void CWebViewManager::OnViewResourceRequest(WebViewId view,
                                            WebRequestId request,
                                            const std::string& url)
{
  const auto owner = OwnerOf(view);
  const bool allowed = owner && owner->ResourceUrlWithinBounds(url);
  if (owner && !allowed)
    LogRefusal(view, "resource URL", url.size());
  const auto answer = allowed ? owner->OnViewResourceRequest(view, url) : std::nullopt;
  if (const auto backend = Backend())
    backend->AnswerResourceRequest(view, request, answer);
}

WebKeyTarget CWebViewManager::OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat)
{
  const auto owner = OwnerOf(view);
  const WebKeyTarget target =
      owner ? owner->OnViewKey(view, key, down, repeat) : WebKeyTarget::KODI;
  if (target != WebKeyTarget::KODI)
    m_countActivity();
  return target;
}

void CWebViewManager::OnViewKeyHeld(WebViewId view)
{
  if (const auto owner = OwnerOf(view))
    owner->OnViewKeyHeld(view);
}

void CWebViewManager::OnViewInput(WebViewId view)
{
  if (OwnerOf(view))
    m_countActivity();
}

void CWebViewManager::OnViewMediaState(WebViewId view, const WebMediaState& state)
{
  std::shared_ptr<IWebViewOwner> owner;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_owners.find(view);
    if (it == m_owners.end())
      return;

    const auto known = m_mediaStates.find(view);
    if (known != m_mediaStates.end() && known->second == state)
      return;

    CLog::Log(LOGDEBUG, "CWebViewManager: the media state of view {} changed", view);
    m_mediaStates[view] = state;
    owner = it->second;
  }
  owner->OnViewMediaState(view, state);
}

void CWebViewManager::OnStorageCleared(const std::string& profile)
{
  CLog::Log(LOGINFO, "CWebViewManager: the data of storage profile '{}' is discarded", profile);
  std::vector<std::pair<WebViewId, WebViewSetup>> released;
  std::shared_ptr<IWebBackend> backend;
  {
    std::unique_lock lock(m_critSection);
    RemoveProfile(PROFILES_TO_CLEAR, profile);
    if (std::ranges::none_of(m_heldViews, [&profile](const auto& held)
                             { return held.second.storageProfile == profile; }))
      RemoveProfile(PROFILES_USED, profile);
    m_profilesClearing.erase(profile);
    // a stale engine that is ending opens them once it has ended
    if (!m_engineStopping)
      released = TakeHeldViews([&profile](const WebViewSetup& setup)
                               { return setup.storageProfile == profile; });
    backend = m_backend;
  }

  for (const auto& [view, setup] : released)
    backend->OpenView(view, setup);
  StopStaleEngine();
}

void CWebViewManager::OnContentFilterListPrepared(const std::string& name, bool prepared)
{
  CLog::Log(prepared ? LOGINFO : LOGERROR, "CWebViewManager: content filter list {} {}", name,
            prepared ? "prepared" : "cannot be prepared");
  std::unique_lock lock(m_critSection);
  if (m_contentFilterLists)
    m_contentFilterLists->OnPrepared(name, prepared);
}

void CWebViewManager::OnContentFilterListCompiling(const std::string& name,
                                                   uint64_t done,
                                                   uint64_t total)
{
  std::unique_lock lock(m_critSection);
  if (m_contentFilterLists)
    m_contentFilterLists->OnCompiling(name, done, total);
}

void CWebViewManager::OnViewVideoLayer(WebViewId view, bool held)
{
  // the owner of a view whose page video still leaves the layer hears it in UpdatePageVideo()
  bool leaving = false;
  if (!held)
  {
    std::unique_lock lock(m_pageVideoSection);
    for (LeavingVideo& left : m_leavingVideos)
    {
      if (left.view != view)
        continue;
      left.held = true;
      leaving = true;
    }
  }

  std::shared_ptr<IWebViewOwner> owner;
  {
    std::unique_lock lock(m_critSection);
    if (held && m_owners.contains(view))
      m_videoLayerView = view;
    else if (!held && m_videoLayerView == view)
      m_videoLayerView = INVALID_WEB_VIEW;
    const auto it = m_owners.find(view);
    if (it == m_owners.end() || leaving)
      return;
    owner = it->second;
  }

  CLog::Log(LOGINFO, "CWebViewManager: the video of view {} {} Kodi's video layer", view,
            held ? "goes to" : "leaves");
  owner->OnViewVideoLayer(view, held);
}

void CWebViewManager::OnViewVideoFrame(WebViewId view,
                                       CVideoBuffer* frame,
                                       const WebVideoFormat& format)
{
  if (const auto video = PageVideoOf(view))
    video->AddFrame(frame, format);
  else
    frame->Release();
}

void CWebViewManager::OnViewVideoRect(WebViewId view, const CRect& rect)
{
  if (const auto video = PageVideoOf(view))
    video->SetVideoRect(rect);
}

void CWebViewManager::OnViewVideoClear(WebViewId view)
{
  if (const auto video = PageVideoOf(view))
    video->Clear();
}

std::shared_ptr<IWebPageVideo> CWebViewManager::PageVideoOf(WebViewId view) const
{
  std::unique_lock lock(m_pageVideoSection);
  return view != INVALID_WEB_VIEW && view == m_pageVideoView ? m_pageVideo : nullptr;
}

std::shared_ptr<IWebBackend> CWebViewManager::Backend() const
{
  std::unique_lock lock(m_critSection);
  return m_backend;
}

std::shared_ptr<IWebViewOwner> CWebViewManager::OwnerOf(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  const auto it = m_owners.find(view);
  return it != m_owners.end() ? it->second : nullptr;
}

void CWebViewManager::LogRefusal(WebViewId view, const std::string& kind, size_t size)
{
  bool first;
  {
    std::unique_lock lock(m_critSection);
    first = m_owners.contains(view) && m_refusedInputs[view].insert(kind).second;
  }
  if (first)
    CLog::Log(LOGDEBUG, "CWebViewManager: refusing {} of view {}, size {}", kind, view, size);
}

CWebViewManager::ReleasedView CWebViewManager::ReleaseView(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  ReleasedView released;
  const auto owner = m_owners.find(view);
  if (owner == m_owners.end())
    return released;

  released.owner = std::move(owner->second);
  m_owners.erase(owner);
  m_visibleViews.erase(view);
  if (m_shownView == view)
  {
    m_shownView = INVALID_WEB_VIEW;
    released.pageLayer = std::move(m_pageLayer);
    m_pageRect.reset();
  }
  m_videoLayerOffers.erase(view);
  if (m_playerView == view)
    m_playerView = INVALID_WEB_VIEW;
  if (m_videoLayerView == view)
    m_videoLayerView = INVALID_WEB_VIEW;
  m_createdViews.erase(view);
  m_mediaStates.erase(view);
  m_keySystems.erase(view);
  m_platformKeySystems.erase(view);
  m_keySystemsSecrets.erase(view);
  m_navigation.erase(view);
  m_textFields.erase(view);
  m_refusedInputs.erase(view);
  m_ownerPageRequests.erase(view);
  if (m_heldViews.erase(view) > 0)
    return released;

  released.opened = true;
  const auto profile = m_viewProfiles.find(view);
  if (profile == m_viewProfiles.end())
    return released;

  const std::string name = std::move(profile->second);
  m_viewProfiles.erase(profile);
  if (m_profilesWaiting.contains(name) && !IsProfileOpen(name))
  {
    m_profilesWaiting.erase(name);
    m_profilesClearing.insert(name);
    released.profileToClear = name;
  }
  return released;
}

// with m_critSection held; the views taken are the backend's to open
std::vector<std::pair<WebViewId, WebViewSetup>> CWebViewManager::TakeHeldViews(
    const std::function<bool(const WebViewSetup&)>& released)
{
  std::vector<std::pair<WebViewId, WebViewSetup>> taken;
  for (auto it = m_heldViews.begin(); it != m_heldViews.end();)
  {
    if (!released(it->second))
    {
      ++it;
      continue;
    }
    m_viewProfiles.emplace(it->first, it->second.storageProfile);
    taken.emplace_back(it->first, std::move(it->second));
    it = m_heldViews.erase(it);
  }
  return taken;
}

bool CWebViewManager::IsProfileOpen(const std::string& profile) const
{
  std::unique_lock lock(m_critSection);
  return std::ranges::any_of(m_viewProfiles,
                             [&profile](const auto& view) { return view.second == profile; });
}

void CWebViewManager::ClearReleasedProfile(const std::string& profile)
{
  if (profile.empty())
    return;

  if (const auto backend = Backend())
    backend->ClearStorage(profile);
}

KODI::UTILITY::CDigest KODI::WEB::KodiProfileKeyDigest()
{
  KODI::UTILITY::CDigest digest(KODI::UTILITY::CDigest::Type::SHA1);
  digest.Update(CSpecialProtocol::TranslatePath("special://profile/"));
  return digest;
}

std::string KODI::WEB::StorageProfileKey(const std::string& storageProfile)
{
  KODI::UTILITY::CDigest digest = KodiProfileKeyDigest();
  digest.Update(storageProfile);
  return digest.FinalizeRaw();
}
