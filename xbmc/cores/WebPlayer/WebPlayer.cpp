/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPlayer.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "WebPlayerDefs.h"
#include "addons/Addon.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogProgress.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/KeyboardStat.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "messaging/ApplicationMessenger.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/hbbtv/PVRHbbTV.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "threads/Event.h"
#include "threads/IRunnable.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "web/WebApp.h"
#include "web/WebCdm.h"
#include "web/WebKeySystems.h"
#include "web/WebRemoteKeys.h"
#include "web/WebViewManager.h"
#include "web/filters/ContentFilterLists.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#if defined(TARGET_ANDROID)
#include "platform/android/activity/XBMCApp.h"

#include <android/keycodes.h>
#include <androidjni/View.h>
#elif defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbm.h"
#endif

using namespace KODI::WEB;

namespace
{
// A web app of HbbTV pages is a bookmark of an application, with no broadcast behind it.
bool ViewSetupFor(const std::string& profile,
                  const std::string& url,
                  WebViewSetup& setup,
                  std::shared_ptr<PVR::CPVRGUIHbbTVApplication>& hbbtv)
{
  if (profile == DEFAULT_PROFILE)
  {
    setup.storageProfile = DEFAULT_PROFILE;
    return true;
  }

  ADDON::AddonPtr addon;
  std::shared_ptr<ADDON::CAddon> webapp;
  if (CServiceBroker::GetAddonMgr().GetAddon(profile, addon, ADDON::AddonType::WEBAPP,
                                             ADDON::OnlyEnabled::CHOICE_YES))
    webapp = std::dynamic_pointer_cast<ADDON::CAddon>(addon);
  if (!webapp)
  {
    CLog::Log(LOGERROR, "CWebPlayer: no enabled web app {}", profile);
    return false;
  }

  std::string failed;
  WebViewSetup webApp;
  if (!WebAppViewSetup(*webapp, webApp, failed))
  {
    CLog::Log(LOGERROR, "CWebPlayer: web app {} cannot use its file {}", profile, failed);
    return false;
  }
  if (!WebAppIsHbbTVApplication(*webapp->Type(ADDON::AddonType::WEBAPP)))
  {
    setup = std::move(webApp);
    return true;
  }

  CLog::Log(LOGINFO, "CWebPlayer: web app {} runs as an HbbTV application", profile);
  hbbtv = CServiceBroker::GetPVRManager().Get<PVR::CPVRHbbTV>().CreateApplication(url);
  setup = hbbtv->Setup(PVR::CPVRHbbTV::WebAppStorageProfile(*webapp), webApp);
  return true;
}

// inputstreamhelper's Widevine check, if any, run to its end, then the CDM installed now handed to
// the backend, which may wait for an engine with another CDM to end. Whether the engine takes the
// CDM from Kodi is known once it started.
class CCdmStep : public IRunnable
{
public:
  CCdmStep(std::shared_ptr<CWebViewManager> manager, ADDON::AddonPtr helper, std::string webapp)
    : m_manager(std::move(manager)),
      m_helper(std::move(helper)),
      m_webapp(std::move(webapp))
  {
    if (!m_helper)
      return;
    m_script = m_helper->LibPath();
    m_arguments = {URIUtils::GetFileName(m_script), "check_inputstream", "mpd",
                   KEY_SYSTEM_WIDEVINE};
  }

  void Run() override
  {
    if (m_helper)
    {
      m_manager->AwaitEngine(m_cancelled);
      if (!m_cancelled.Signaled() && m_manager->HasCapability(WebCapability::CDM_FROM_KODI))
      {
        CLog::Log(LOGINFO, "CWebPlayer: {} checks the Widevine CDM for {}", INPUTSTREAMHELPER,
                  m_webapp);
        CScriptInvocationManager::GetInstance().ExecuteSync(m_script, m_helper, m_arguments);
      }
    }
    m_manager->UpdateCdm();
  }

  void Cancel() override
  {
    m_cancelled.Set();
    if (m_helper)
      CScriptInvocationManager::GetInstance().Stop(m_script);
  }

private:
  std::shared_ptr<CWebViewManager> m_manager;
  //! The user stopped waiting, for the engine as for the script
  CEvent m_cancelled{true};
  ADDON::AddonPtr m_helper;
  std::string m_webapp;
  std::string m_script;
  std::vector<std::string> m_arguments;
};

// The keys of the web window's own commands, Kodi's built-in functions and the volume stay with
// Kodi; the page gets every other key, the colour keys included.
bool IsKodiKey(const XBMC_keysym& keysym)
{
  XBMC_keysym translated = keysym;
  const CKey key = KODI::KEYBOARD::CKeyboardStat().TranslateKey(translated);
  CInputManager& input = CServiceBroker::GetInputManager();
  if (input.GetAction(WINDOW_FULLSCREEN_WEB, key, false).GetID() != ACTION_NONE)
    return true;

  if (keysym.unicode >= 0x20 && keysym.unicode != 0x7f)
    return false;

  switch (keysym.sym)
  {
    case XBMCK_RED:
    case XBMCK_GREEN:
    case XBMCK_YELLOW:
    case XBMCK_BLUE:
      return false;
    default:
      break;
  }

  switch (input.GetAction(WINDOW_FULLSCREEN_WEB, key, true).GetID())
  {
    case ACTION_BUILT_IN_FUNCTION:
    case ACTION_VOLUME_UP:
    case ACTION_VOLUME_DOWN:
    case ACTION_MUTE:
      return true;
    default:
      return false;
  }
}

// The key of a remote's OK, as the web window's keymap names it.
bool IsSelectKey(const XBMC_keysym& keysym)
{
  XBMC_keysym translated = keysym;
  const CKey key = KODI::KEYBOARD::CKeyboardStat().TranslateKey(translated);
  switch (CServiceBroker::GetInputManager().GetAction(WINDOW_FULLSCREEN_WEB, key, true).GetID())
  {
    case ACTION_SELECT_ITEM:
    case ACTION_ENTER:
      return true;
    default:
      return false;
  }
}

#if defined(TARGET_ANDROID)
// Android calls a device an alphabetic keyboard when it has the letter keys; a remote control is
// a keyboard source without them.
bool HasLetterKeys(int deviceId)
{
  const CJNIViewInputDevice device = CXBMCApp::GetInputDevice(deviceId);
  if (device.isVirtual() || !device.supportsSource(CJNIViewInputDevice::SOURCE_KEYBOARD))
    return false;

  std::vector<int> letters(AKEYCODE_Z - AKEYCODE_A + 1);
  std::iota(letters.begin(), letters.end(), static_cast<int>(AKEYCODE_A));
  const std::vector<bool> keys = device.hasKeys(letters);
  return keys.size() == letters.size() && std::ranges::all_of(keys, std::identity());
}
#endif

#if defined(TARGET_ANDROID)
// WebView raises the platform's own keyboard for a tap on a field.
constexpr bool TAP_OPENS_KEYBOARD = false;
#else
constexpr bool TAP_OPENS_KEYBOARD = true;
#endif

// A typist with a keyboard of letter keys types into the page directly; a Mac is taken to have one.
bool KeyboardAttached()
{
#if defined(TARGET_DARWIN_OSX)
  return true;
#elif defined(TARGET_ANDROID)
  return std::ranges::any_of(CXBMCApp::GetInputDeviceIds(), HasLetterKeys);
#elif defined(HAVE_GBM)
  const auto* gbm =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  return gbm && gbm->HasKeyboard();
#else
  return false;
#endif
}

//! The shared list a web app still waits for and the message telling why, or one it cannot have
struct ContentFilterListWait
{
  std::string list;
  uint32_t message{0};
  bool failed{false};
};

ContentFilterListWait NextContentFilterListWait(const CWebViewManager& manager,
                                                const std::vector<std::string>& lists)
{
  ContentFilterListWait wait;
  for (const std::string& list : lists)
  {
    switch (manager.GetContentFilterListState(list))
    {
      case ContentFilterListState::PREPARED:
        break;
      case ContentFilterListState::FETCHING:
        // "Fetching the content filter list {0:s}"
        return {list, 40251, false};
      case ContentFilterListState::PREPARING:
        // "Preparing the content filter list {0:s}"
        if (wait.list.empty())
          wait = {list, 40252, false};
        break;
      default:
        return {list, 0, true};
    }
  }
  return wait;
}

uint32_t ContentFilterListStageMessage(uint32_t message, ContentFilterListStage stage)
{
  switch (stage)
  {
    case ContentFilterListStage::CONVERT:
      // "Converting the content filter list {0:s}"
      return 40271;
    case ContentFilterListStage::COMPILE:
      // "Compiling the content filter list {0:s}"
      return 40272;
    default:
      return message;
  }
}

void NotifyMissingContentFilterList(const std::string& app, const std::string& list)
{
  CLog::Log(LOGERROR, "CWebPlayer: {} cannot open without the content filter list {}", app, list);
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  // "The content filter list {0:s} is not available."
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, app,
                                        StringUtils::Format(strings.Get(40253), list));
}
} // unnamed namespace

CWebPlayer::CWebPlayer(IPlayerCallback& callback) : IPlayer(callback), m_media(callback)
{
  m_processInfo.reset(CProcessInfo::CreateInstance());
  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());
}

CWebPlayer::~CWebPlayer()
{
  CloseFile();
}

bool CWebPlayer::OpenFile(const CFileItem& file, const CPlayerOptions& options)
{
  CloseFile();

  std::unique_lock playLock(m_playLock);
  if (m_opening)
    return false;
  playLock.unlock();

  m_manager = CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>();
  if (!m_manager || !m_manager->HasBackend())
  {
    CLog::Log(LOGERROR, "CWebPlayer: no web view backend runs");
    m_manager.reset();
    return false;
  }

  WebViewSetup setup;
  std::shared_ptr<PVR::CPVRGUIHbbTVApplication> hbbtv;
  if (!ViewSetupFor(file.GetProperty(PROPERTY_PROFILE).asString(DEFAULT_PROFILE), file.GetDynPath(),
                    setup, hbbtv))
  {
    m_manager.reset();
    return false;
  }

  m_manager->WantContentFilterLists(setup.contentFilterLists);
  const ContentFilterListWait wait =
      NextContentFilterListWait(*m_manager, setup.contentFilterLists);
  if (wait.failed)
  {
    NotifyMissingContentFilterList(file.GetLabel().empty() ? file.GetDynPath() : file.GetLabel(),
                                   wait.list);
    m_manager.reset();
    return false;
  }

  m_item = std::make_unique<CFileItem>(file);
  m_options = options;
  m_url = file.GetDynPath();
  m_visibility.Reset();
  m_media.Reset();
  m_viewportWidth = setup.viewportWidth;
  m_viewportHeight = setup.viewportHeight;
  {
    std::unique_lock lock(m_pageSection);
    m_pageSize = CSize();
    m_pageRect = CRect();
  }
  m_videoPicture.reset();
  m_showsPageVideo = false;
  m_keyRouter.Reset();

  CVideoSettings videoSettings;
  m_processInfo->SetVideoSettings(videoSettings);
  m_pageGeometry.SetVideoSettings(videoSettings);
  m_pageGeometry.SetViewMode(videoSettings.m_ViewMode);
  m_processInfo->ResetVideoCodecInfo();
  m_processInfo->SetSpeed(0.0f);
  m_processInfo->SetTempo(1.0f);
  m_processInfo->SetFrameAdvance(false);
  m_processInfo->SetStateRealtime(true);

  playLock.lock();
  m_opening = true;
  m_openFailed = false;
  m_closedWhileOpening = false;
  m_startWhenOpen = false;
  playLock.unlock();

  PrepareCdm(file.GetProperty(PROPERTY_PROFILE).asString(DEFAULT_PROFILE), setup);

  playLock.lock();
  const bool closed = m_openFailed;
  playLock.unlock();

  m_hbbtv = std::move(hbbtv);
  m_keyboard = std::make_shared<CWebPlayerKeyboard>(m_manager);
  m_keyboardKey = NO_KEYBOARD_KEY;
  m_owner = std::make_shared<CWebPlayerViewOwner>(static_cast<IWebPlayerView&>(*this), m_hbbtv);
  m_view = closed ? INVALID_WEB_VIEW : m_manager->OpenView(setup, m_owner);
  // the application that is closed leaves its page, which ends the player
  if (m_view != INVALID_WEB_VIEW && m_hbbtv)
    CServiceBroker::GetPVRManager().Get<PVR::CPVRHbbTV>().RunApplication(
        m_view, m_hbbtv,
        [owner = std::weak_ptr<CWebPlayerViewOwner>(m_owner), view = m_view.load()]
        {
          if (const auto viewOwner = owner.lock())
            viewOwner->OnViewExit(view);
        });
  // Kodi plays nothing beside the web player, so the page's video may take the video layer
  if (m_view != INVALID_WEB_VIEW)
  {
    m_manager->SetPlayerView(m_view);
    m_manager->OfferVideoLayer(m_view, true);
  }
  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);
  const bool filtered =
      m_view != INVALID_WEB_VIEW && AwaitContentFilterLists(setup.contentFilterLists);

  playLock.lock();
  m_opening = false;
  if (m_view == INVALID_WEB_VIEW || m_openFailed || !filtered)
  {
    playLock.unlock();
    CLog::Log(LOGERROR, "CWebPlayer: no view for {}", UrlForLog(m_url));
    CloseFile();
    return false;
  }
  m_playing = true;
  m_callback.OnPlayBackStarted(*m_item);
  m_callback.OnPlayBackPaused();
  m_media.Start();
  if (std::exchange(m_startWhenOpen, false))
    Start();
  return true;
}

bool CWebPlayer::CloseFile(bool reopen)
{
  if (!m_manager)
    return true;

  // the dialog OpenFile() waits in runs other playback requests; OpenFile() then ends itself
  std::unique_lock playLock(m_playLock);
  if (m_opening)
  {
    m_openFailed = true;
    m_closedWhileOpening = true;
    EndContentFilterListWait();
    return true;
  }
  const bool closedWhileOpening = std::exchange(m_closedWhileOpening, false);
  playLock.unlock();

  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
  m_showsPageVideo = false;
  m_visibility.End();
  const bool wasPlaying = m_playing.exchange(false);
  m_media.Reset();
  m_manager->CloseView(m_view);
  m_owner->Detach();
  // drops what a media state still in flight stored until Detach()
  m_media.Reset();
  m_owner.reset();
  m_keyboard->End();
  m_keyboard.reset();
  m_hbbtv.reset();
  m_view = INVALID_WEB_VIEW;
  m_manager.reset();

  // by now the cache may serve the player that took over
  if (!closedWhileOpening)
    CServiceBroker::GetDataCacheCore().Reset();

  if (wasPlaying)
    m_callback.OnPlayBackStopped();
  return true;
}

void CWebPlayer::SetRenderViewMode(int mode, float par, float shift, bool stretch)
{
  m_processInfo->GetVideoSettingsLocked().SetViewMode(mode, par, shift, stretch);
  m_pageGeometry.SetVideoSettings(m_processInfo->GetVideoSettings());
  m_pageGeometry.SetViewMode(mode);
}

float CWebPlayer::GetRenderAspectRatio() const
{
  std::unique_lock lock(m_pageSection);
  return m_pageSize.Height() > 0.0f ? m_pageSize.Width() / m_pageSize.Height() : 1.0f;
}

// the page is the picture, which the view window holds
void CWebPlayer::GetRects(CRect& source, CRect& dest, CRect& view) const
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RESOLUTION_INFO resolution = gfx.GetResInfo();
  view = gfx.GetViewWindow();
  std::unique_lock lock(m_pageSection);
  source = CRect(0.0f, 0.0f, m_pageSize.Width(), m_pageSize.Height());
  dest = ScreenPixelsToGui(m_pageRect, resolution);
}

bool CWebPlayer::Supports(ERENDERFEATURE feature) const
{
  return m_pageGeometry.Supports(feature);
}

CVideoSettings CWebPlayer::GetVideoSettings() const
{
  return m_processInfo->GetVideoSettings();
}

void CWebPlayer::SetVideoSettings(CVideoSettings& settings)
{
  m_processInfo->SetVideoSettings(settings);
  m_pageGeometry.SetVideoSettings(settings);
}

bool CWebPlayer::OnAction(const CAction& action)
{
  // Kodi keeps drawing its pointer over the page that takes it, and does nothing else with it.
  if (action.IsMouse() || action.IsGesture())
    return !KodiTakesKeys();

  if (m_hbbtv)
    return m_hbbtv->OnAction(action);

  const std::optional<WebRemoteKey> key = WebRemoteKeyFor(action);
  if (!key || !m_manager)
    return false;

  switch (m_keyRouter.OnRemoteKey(WebKeyFor(*key)))
  {
    case WebKeyTarget::PAGE:
      m_manager->SendKey(m_view, *key, true);
      m_manager->SendKey(m_view, *key, false);
      return true;
    case WebKeyTarget::KODI:
      return false;
    default:
      return true;
  }
}

bool CWebPlayer::ShowsPageVideo() const
{
  return m_showsPageVideo;
}

bool CWebPlayer::RequestPageMediaPaused(bool paused)
{
  return m_manager && m_view != INVALID_WEB_VIEW && m_manager->SetViewMediaPaused(m_view, paused);
}

void CWebPlayer::FrameMove()
{
  m_visibility.Update(CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() ==
                      WINDOW_FULLSCREEN_WEB);
  PlacePage();
  UpdateVideoInfo();
  m_owner->SetPointerArea(PointerArea());
  m_owner->SetTakesKeys(!KodiTakesKeys() || m_keyboard->IsOpen());
}

// while the page's video is on the video layer, Kodi's stream information describes it
void CWebPlayer::UpdateVideoInfo()
{
  if (!m_manager)
    return;

  const std::optional<WebVideoPicture> picture = m_manager->GetViewVideoPicture(m_view);
  if (picture == m_videoPicture)
    return;

  m_videoPicture = picture;
  m_showsPageVideo = picture.has_value();
  if (!picture)
  {
    m_processInfo->ResetVideoCodecInfo();
    return;
  }
  CLog::Log(LOGINFO, "CWebPlayer: the video of the page shows pictures of {}x{}", picture->width,
            picture->height);
  m_processInfo->SetVideoDimensions(static_cast<int>(picture->width),
                                    static_cast<int>(picture->height));
  m_processInfo->SetVideoDAR(picture->aspect);
  m_processInfo->SetVideoDecoderName("web", true);
  m_processInfo->SetVideoPixelFormat("drm_prime");
  m_processInfo->SetVideoInterlaced(false);
  m_processInfo->SetVideoDeintMethod("none");
}

// The page is a picture of the viewport it is written for, else of the screen, as the engine lays
// it out.
void CWebPlayer::PlacePage()
{
  if (!m_manager || m_view == INVALID_WEB_VIEW)
    return;

  unsigned int width = m_viewportWidth;
  unsigned int height = m_viewportHeight;
  if (width == 0 || height == 0)
  {
    const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
    width = static_cast<unsigned int>(std::max(info.iScreenWidth, 0));
    height = static_cast<unsigned int>(std::max(info.iScreenHeight, 0));
  }
  const CRect rect = m_pageGeometry.GetPageRect(width, height);
  const CSize size(static_cast<float>(width), static_cast<float>(height));
  {
    std::unique_lock lock(m_pageSection);
    if (rect.IsEmpty() || (rect == m_pageRect && size == m_pageSize))
      return;
    m_pageSize = size;
    m_pageRect = rect;
  }

  CLog::Log(LOGDEBUG, "CWebPlayer: the page of {}x{} is at {:.0f},{:.0f} {:.0f}x{:.0f}", width,
            height, rect.x1, rect.y1, rect.Width(), rect.Height());
  m_owner->SetPageRect(rect);
}

void CWebPlayer::ShowView(bool shown)
{
  m_manager->SetViewVisible(m_view, shown);
}

void CWebPlayer::OnViewCreated(WebViewId view)
{
  CLog::Log(LOGINFO, "CWebPlayer: view {} loads {}", view, UrlForLog(m_url));
  m_view = view;
  // an HbbTV application loads its own documents
  if (!m_hbbtv)
    m_manager->LoadUrl(view, m_url);
  m_visibility.ViewCreated();
  // the page layer shows the page as soon as the engine draws
  Start();
}

void CWebPlayer::OnViewEnded(bool error)
{
  m_visibility.End();
  std::unique_lock lock(m_playLock);
  m_media.Reset();
  if (m_opening)
  {
    m_openFailed = true;
    EndContentFilterListWait();
    return;
  }
  if (!m_playing.exchange(false))
    return;

  CLog::Log(LOGINFO, "CWebPlayer: the view of {} ended", UrlForLog(m_url));
  if (error)
    m_callback.OnPlayBackError();
  else
    m_callback.OnPlayBackEnded();
}

WebKeyTarget CWebPlayer::OnViewKey(const WebKey& key, bool down, bool repeat)
{
  return m_keyRouter.OnKey(key, down, repeat);
}

void CWebPlayer::OnViewKeyHeld()
{
  m_keyRouter.OnKeyHeld();
}

std::optional<CRect> CWebPlayer::PointerArea() const
{
  if (KodiTakesKeys())
    return {};

  const RESOLUTION_INFO resolution = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  std::unique_lock lock(m_pageSection);
  return ScreenPixelsToGui(m_pageRect, resolution);
}

bool CWebPlayer::KodiTakesKeys() const
{
  return CServiceBroker::GetGUI()->GetWindowManager().GetMediaWindowWithInput() !=
         WINDOW_FULLSCREEN_WEB;
}

bool CWebPlayer::PageWantsKey(const WebKey& key) const
{
  return !IsKodiKey(key.keysym);
}

bool CWebPlayer::PageHasTextFocus() const
{
  return m_manager && m_manager->HasViewTextFocus(m_view);
}

bool CWebPlayer::DeliverKey(const WebKey& key, bool down, bool keptPress)
{
  if (!keptPress && key.code == m_keyboardKey)
  {
    if (!down)
    {
      m_keyboardKey = NO_KEYBOARD_KEY;
      if (const std::optional<WebTextField> field = FieldForKeyboard())
        OpenKeyboard(*field);
    }
    return true;
  }

  if (!IsSelectKey(key.keysym))
    return false;
  const std::optional<WebTextField> field = FieldForKeyboard();
  if (!field)
    return false;

  if (down)
    m_keyboardKey = key.code;
  else
    OpenKeyboard(*field);
  return true;
}

std::optional<WebTextField> CWebPlayer::FieldForKeyboard() const
{
  if (!m_manager)
    return {};
  const std::optional<WebTextField> field = m_manager->GetViewTextField(m_view);
  if (!field || !field->editable || KeyboardAttached())
    return {};
  return field;
}

void CWebPlayer::OpenKeyboard(const WebTextField& field)
{
  const RESOLUTION_INFO resolution = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  CRect page;
  {
    std::unique_lock lock(m_pageSection);
    page = ScreenPixelsToGui(m_pageRect, resolution);
  }
  m_keyboard->Open(m_view, field, page);
}

void CWebPlayer::OnViewTextField(const std::optional<WebTextField>& field)
{
  if (!field)
  {
    m_keyboard->Close();
    return;
  }
  if (TAP_OPENS_KEYBOARD && field->activated && field->editable && !KeyboardAttached())
    OpenKeyboard(*field);
}

void CWebPlayer::OnViewMediaState(const WebMediaState& state)
{
  m_media.Update(state);
}

// Kodi takes OnAVStarted() only after OnPlayBackStarted(), which OpenFile() reports at its end.
void CWebPlayer::Start()
{
  std::unique_lock lock(m_playLock);
  if (m_opening)
  {
    m_startWhenOpen = true;
    return;
  }
  lock.unlock();

  if (!m_visibility.Start(CServiceBroker::GetWinSystem()->GetPageLayerCaps().behindWindows,
                          m_options.fullscreen))
    return;

  if (m_options.fullscreen)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
  m_callback.OnAVStarted(*m_item);
}

// A web app opens only with its shared content filter lists; the user waits while they are fetched
// and prepared, or cancels.
// inputstreamhelper offers the Widevine CDM a web app may use before the engine starts with it,
// and the app opens whatever the user decides; a CDM may also have come or gone otherwise
void CWebPlayer::PrepareCdm(const std::string& profile, const WebViewSetup& setup)
{
  ADDON::CAddonMgr& addons = CServiceBroker::GetAddonMgr();
  ADDON::AddonPtr webapp;
  ADDON::AddonPtr helper;
  const bool wanted =
      addons.GetAddon(profile, webapp, ADDON::AddonType::WEBAPP, ADDON::OnlyEnabled::CHOICE_YES) &&
      WebAppWantsCdm(*webapp, setup) &&
      addons.GetAddon(INPUTSTREAMHELPER, helper, ADDON::AddonType::SCRIPT,
                      ADDON::OnlyEnabled::CHOICE_YES);
  if (!wanted && m_manager->IsCdmCurrent())
    return;

  // the busy dialog keeps Kodi drawing and steps back for the script's own dialogs
  CCdmStep step(m_manager, std::move(helper), profile);
  if (!CGUIDialogBusy::Wait(&step, 0, true))
    CLog::Log(LOGINFO, "CWebPlayer: the Widevine CDM check was cancelled");
}

bool CWebPlayer::AwaitContentFilterLists(const std::vector<std::string>& lists)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const std::string heading = m_item->GetLabel().empty() ? m_url : m_item->GetLabel();
  CGUIDialogProgress* dialog = nullptr;
  ContentFilterListWait wait;

  while (!(wait = NextContentFilterListWait(*m_manager, lists)).list.empty() && !wait.failed)
  {
    std::unique_lock lock(m_playLock);
    if (m_openFailed)
      break;
    lock.unlock();

    if (!dialog)
    {
      dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(
          WINDOW_DIALOG_PROGRESS);
      if (!dialog)
        return false;
      dialog->SetHeading(CVariant{heading});
      dialog->SetLine(1, CVariant{""});
      dialog->SetLine(2, CVariant{""});
      dialog->ShowProgressBar(false);
      dialog->SetCanCancel(true);
      lock.lock();
      m_filterDialog = dialog;
      lock.unlock();
      dialog->Open();
    }
    const ContentFilterListProgress progress = m_manager->GetContentFilterListProgress(wait.list);
    const uint32_t message = ContentFilterListStageMessage(wait.message, progress.stage);
    dialog->SetLine(0, CVariant{StringUtils::Format(strings.Get(message), wait.list)});
    if (lists.size() > 1)
    {
      const auto position = std::ranges::find(lists, wait.list) - lists.begin() + 1;
      // "List {0:d} of {1:d}"
      dialog->SetLine(1, CVariant{StringUtils::Format(strings.Get(40273), position, lists.size())});
    }
    dialog->ShowProgressBar(progress.total > 0);
    if (progress.total > 0)
      dialog->SetPercentage(static_cast<int>(progress.done * 100 / progress.total));
    if (!dialog->WaitOnEvent(m_manager->ContentFilterListsChanged()))
      break;
  }
  if (dialog)
    dialog->Close();

  std::unique_lock lock(m_playLock);
  m_filterDialog = nullptr;
  if (m_openFailed)
    return false;
  lock.unlock();

  if (wait.failed)
  {
    NotifyMissingContentFilterList(heading, wait.list);
    return false;
  }
  return wait.list.empty();
}

// With m_playLock held. A window that follows a stop is refused while the dialog is modal.
void CWebPlayer::EndContentFilterListWait()
{
  if (m_manager)
    m_manager->ContentFilterListsChanged().Set();
  if (m_filterDialog)
    m_filterDialog->Close(true, 0, true, false);
}
