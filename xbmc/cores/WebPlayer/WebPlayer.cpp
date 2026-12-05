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
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogProgress.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "input/keyboard/XBMC_keyboard.h"
#include "input/touch/generic/GenericTouchInputHandler.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureRequest.h"
#include "rendering/capture/CaptureService.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "threads/IRunnable.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#if defined(HAS_GLES)
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMECaptureGLES.h"
#endif

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace KODI::WEB;

namespace
{

constexpr int RENDER_BUFFERS = 3;

void UnpremultiplyRow(const uint8_t* src, uint8_t* dst, unsigned int width)
{
  for (unsigned int x = 0; x < width; ++x, src += 4, dst += 4)
  {
    const unsigned int alpha = src[3];
    for (unsigned int channel = 0; channel < 3; ++channel)
      dst[channel] =
          alpha ? static_cast<uint8_t>(std::min(255U, (src[channel] * 255U + alpha / 2) / alpha))
                : 0;
    dst[3] = src[3];
  }
}

// Wayland buffers carry premultiplied alpha, image files straight alpha
class CStraightAlphaPixels : public KODI::RENDERING::CAPTURE::ICapturePixels
{
public:
  explicit CStraightAlphaPixels(KODI::RENDERING::CAPTURE::CaptureResult capture)
    : m_capture(std::move(capture))
  {
  }

  const uint8_t* Lock() override
  {
    std::call_once(m_once, [this] { Convert(); });
    return m_pixels.get();
  }

private:
  void Convert()
  {
    using namespace KODI::RENDERING::CAPTURE;

    CScopedCapturePixels lock(*m_capture.pixels);
    if (!lock.data())
      return;

    const uint8_t* src0 = CaptureSrcRow0(lock.data(), m_capture.stride, m_capture.height);
    const size_t row = static_cast<size_t>(m_capture.width) * 4;
    auto pixels = std::make_unique<uint8_t[]>(row * m_capture.height);
    for (unsigned int y = 0; y < m_capture.height; ++y)
      UnpremultiplyRow(src0 + static_cast<ptrdiff_t>(y) * m_capture.stride, pixels.get() + y * row,
                       m_capture.width);
    m_pixels = std::move(pixels);
  }

  KODI::RENDERING::CAPTURE::CaptureResult m_capture;
  std::once_flag m_once;
  std::unique_ptr<uint8_t[]> m_pixels;
};

bool CapturePage(CVideoBufferDRMPRIME* page,
                 const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                 KODI::RENDERING::CAPTURE::CaptureResult& result)
{
#if defined(HAS_GLES)
  return page && CaptureDRMPRIMEVideo(page, spec, result);
#else
  return false;
#endif
}

// The web window's keymap section claims keys for Kodi outright. Of the
// others, a key bound globally to a Kodi command or to the volume stays
// with Kodi as well, unless it types a character into the page or is one of
// the colour keys, which TV pages use for their own menus.
bool IsKodiKey(const XBMC_keysym& keysym, const CKey& key)
{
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

bool IsSelectKey(const CKey& key)
{
  CInputManager& input = CServiceBroker::GetInputManager();
  switch (input.GetAction(WINDOW_FULLSCREEN_WEB, key, true).GetID())
  {
    case ACTION_SELECT_ITEM:
    case ACTION_ENTER:
      return true;
    default:
      return false;
  }
}

// the shared list a web app still waits for, and the message telling why, or
// one it cannot have
struct FilterListWait
{
  std::string list;
  uint32_t message{0};
  bool failed{false};
};

FilterListWait NextFilterListWait(const CWebClientManager& manager,
                                  const std::set<std::string>& lists)
{
  FilterListWait wait;
  for (const auto& list : lists)
  {
    switch (manager.FilterListState(list))
    {
      case CWebFilterLists::ListState::PREPARED:
        break;
      case CWebFilterLists::ListState::FETCHING:
        // "Fetching the content filter list {0:s}"
        return {list, 40251, false};
      case CWebFilterLists::ListState::PREPARING:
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

uint32_t FilterListStageMessage(uint32_t message, CWebFilterLists::Stage stage)
{
  switch (stage)
  {
    case CWebFilterLists::Stage::CONVERT:
      // "Converting the content filter list {0:s}"
      return 40271;
    case CWebFilterLists::Stage::COMPILE:
      // "Compiling the content filter list {0:s}"
      return 40272;
    default:
      return message;
  }
}

// inputstreamhelper's Widevine check, run to its end
class CCdmCheck : public IRunnable
{
public:
  explicit CCdmCheck(ADDON::AddonPtr helper)
    : m_helper(std::move(helper)),
      m_script(m_helper->LibPath()),
      m_arguments{URIUtils::GetFileName(m_script), "check_inputstream", "mpd", "com.widevine.alpha"}
  {
  }

  void Run() override
  {
    CScriptInvocationManager::GetInstance().ExecuteSync(m_script, m_helper, m_arguments);
  }

  void Cancel() override { CScriptInvocationManager::GetInstance().Stop(m_script); }

private:
  ADDON::AddonPtr m_helper;
  std::string m_script;
  std::vector<std::string> m_arguments;
};

} // unnamed namespace

CWebPlayer::CWebPlayer(IPlayerCallback& callback)
  : IPlayer(callback),
    m_renderManager(m_clock, this)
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

  m_manager = CServiceBroker::GetAppComponents().GetComponent<CWebClientManager>();
  if (!m_manager || !m_manager->IsEnabled())
  {
    CLog::Log(LOGERROR, "CWebPlayer::{}: the web client is disabled", __FUNCTION__);
    return false;
  }

  m_item = std::make_unique<CFileItem>(file);
  m_options = options;
  m_stop = false;
  m_configured = false;
  m_started = false;
  m_videoFrames = false;
  m_videoDeclined = false;
  m_shown = false;
  m_mediaVideo = false;
  m_mediaAudio = false;
  m_mediaPlaying = false;
  m_viewAvailable = false;
  m_url = file.GetDynPath();
  m_profile = file.GetProperty(PROPERTY_PROFILE).asString(DEFAULT_PROFILE);
  m_fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();

  CVideoSettings videoSettings;
  m_processInfo->SetVideoSettings(videoSettings);
  m_processInfo->ResetVideoCodecInfo();
  m_processInfo->SetSpeed(0.0f);
  m_processInfo->SetTempo(1.0f);
  m_processInfo->SetFrameAdvance(false);
  m_processInfo->SetStateRealtime(true);
  m_host = m_manager->GetHost();

  m_clock.SetSpeed(DVD_PLAYSPEED_NORMAL);
  m_clock.Discontinuity(0.0);
  m_renderManager.PreInit();

  playLock.lock();
  m_opening = true;
  m_openFailed = false;
  m_closedWhileOpening = false;
  playLock.unlock();

  CheckCdm();

  playLock.lock();
  const bool closed = m_closedWhileOpening;
  playLock.unlock();

  if (closed || !m_manager->RequestView(m_profile, *this) || !AwaitFilterLists())
  {
    playLock.lock();
    m_opening = false;
    playLock.unlock();
    CloseFile();
    return false;
  }

  if (m_manager->ShowsVideoOnPlane())
    m_bridge = m_host->CreatePresenter();
  if (m_bridge)
    m_manager->SetVideoObserver(this);

  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);
  CServiceBroker::GetInputManager().RegisterKeyboardEventHandler(this);
  CServiceBroker::GetInputManager().RegisterMouseDriverHandler(this);
  CGenericTouchInputHandler::GetInstance().RegisterEventHandler(this);

  playLock.lock();
  m_opening = false;
  if (m_openFailed)
  {
    playLock.unlock();
    CLog::Log(LOGERROR, "CWebPlayer::{}: the web client failed while opening {}", __FUNCTION__,
              UrlForLog(m_url));
    CloseFile();
    return false;
  }
  m_playing = true;
  m_callback.OnPlayBackStarted(*m_item);
  if (!m_mediaPlaying)
    m_callback.OnPlayBackPaused();
  return true;
}

bool CWebPlayer::HasVideo() const
{
  return m_mediaVideo;
}

bool CWebPlayer::HasAudio() const
{
  return m_mediaAudio;
}

bool CWebPlayer::CloseFile(bool reopen)
{
  if (!m_manager)
    return true;

  // the dialogs OpenFile() waits in run other playback requests; it then ends itself
  std::unique_lock playLock(m_playLock);
  if (m_opening)
  {
    m_openFailed = true;
    m_closedWhileOpening = true;
    EndFilterListWait();
    return true;
  }
  const bool closedWhileOpening = std::exchange(m_closedWhileOpening, false);
  playLock.unlock();

  // before m_manager goes: the touch input thread reaches the client through it
  CGenericTouchInputHandler::GetInstance().UnregisterEventHandler(this);
  m_touchInput = false;
  m_touchPoints.clear();
  m_droppedTouches.clear();

  const bool wasPlaying = m_playing.exchange(false);
  m_stop = true;
  m_manager->SetVideoObserver(nullptr);
  m_manager->ReleaseView(*this);
  m_viewAvailable = false;
  m_manager.reset();

  CServiceBroker::GetInputManager().UnregisterKeyboardEventHandler(this);
  CServiceBroker::GetInputManager().UnregisterMouseDriverHandler(this);
  m_inputActive = false;
  m_pointerOnPage = false;
  m_pressedKeys.clear();
  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
  m_renderManager.UnInit();
  CVideoBufferDRMPRIME* page = nullptr;
  {
    std::unique_lock lock(m_frameLock);
    std::unique_lock pageLock(m_pageLock);
    page = std::exchange(m_page, nullptr);
    m_videoFrames = false;
  }
  if (page)
    page->Release();
  m_renderManager.SetPictureGeometry(0, 0);
  m_bridge.reset();
  m_host = nullptr;
  // by now the cache may serve the player that took over
  if (!closedWhileOpening)
    CServiceBroker::GetDataCacheCore().Reset();

  if (wasPlaying)
    m_callback.OnPlayBackStopped();
  return true;
}

void CWebPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  m_renderManager.Render(clear, 0, alpha, gui);
  ServiceWebCaptures();
}

bool CWebPlayer::CompositeVideoCapture(RENDERING::CAPTURE::CaptureResult& result)
{
  return m_renderManager.CompositeVideoCapture(result);
}

CVideoBufferDRMPRIME* CWebPlayer::LatestPage()
{
  std::unique_lock lock(m_pageLock);
  CVideoBufferDRMPRIME* page = m_page;
  if (!page || !m_host)
    return nullptr;

  page->Acquire();
  lock.unlock();
  CVideoBufferDRMPRIME* latest = PageBuffer(SharePage(page));
  page->Release();
  return latest;
}

void CWebPlayer::ServiceWebCaptures()
{
  using namespace RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  const auto requests = captureService->TakeActive(CaptureContent::WEB);
  if (requests.empty())
    return;

  CVideoBufferDRMPRIME* page = LatestPage();
  for (const auto& request : requests)
  {
    CaptureResult result;
    if (!CapturePage(page, request->spec, result))
    {
      captureService->Fail(request);
      continue;
    }
    result.content = CaptureContent::WEB;
    if (result.format == AV_PIX_FMT_RGBA || result.format == AV_PIX_FMT_BGRA)
    {
      result.pixels = std::make_shared<CStraightAlphaPixels>(result);
      result.stride = static_cast<int>(result.width * 4);
    }
    captureService->Complete(request, std::move(result));
  }
  if (page)
    page->Release();
}

void CWebPlayer::FlushRenderer()
{
  m_renderManager.Flush(true, true);
}

void CWebPlayer::SetRenderViewMode(int mode, float par, float shift, bool stretch)
{
  m_processInfo->GetVideoSettingsLocked().SetViewMode(mode, par, shift, stretch);
  m_renderManager.SetVideoSettings(m_processInfo->GetVideoSettings());
  m_renderManager.SetViewMode(mode);
}

float CWebPlayer::GetRenderAspectRatio() const
{
  return m_renderManager.GetAspectRatio();
}

void CWebPlayer::TriggerUpdateResolution()
{
  std::string stereoMode;
  m_renderManager.TriggerUpdateResolution(0, 0, 0, stereoMode);
}

bool CWebPlayer::IsRenderingVideo() const
{
  return m_renderManager.IsConfigured();
}

void CWebPlayer::GetRects(CRect& source, CRect& dest, CRect& view) const
{
  m_renderManager.GetVideoRect(source, dest, view);
}

unsigned int CWebPlayer::GetOrientation() const
{
  return m_renderManager.GetOrientation();
}

bool CWebPlayer::Supports(ERENDERFEATURE feature) const
{
  return m_renderManager.Supports(feature);
}

bool CWebPlayer::Supports(ESCALINGMETHOD method) const
{
  return m_renderManager.Supports(method);
}

CVideoSettings CWebPlayer::GetVideoSettings() const
{
  return m_processInfo->GetVideoSettings();
}

void CWebPlayer::SetVideoSettings(CVideoSettings& settings)
{
  m_processInfo->SetVideoSettings(settings);
  m_renderManager.SetVideoSettings(settings);
}

void CWebPlayer::FrameMove()
{
  m_renderManager.FrameMove();
  DeclineUnshownVideo();
  UpdateInputRouting();
  UpdateVisibility();
}

// a page that got no plane above its video is invisible; drawing its video
// itself, the client brings both back in one buffer
void CWebPlayer::DeclineUnshownVideo()
{
  if (m_videoDeclined || !m_manager || !m_bridge || !m_bridge->LacksPagePlane())
    return;

  CLog::Log(LOGWARNING, "CWebPlayer::{}: the display planes cannot show the page above its video",
            __FUNCTION__);
  m_videoDeclined = true;
  m_manager->DeclineVideo();
}

void CWebPlayer::UpdateVisibility()
{
  const bool shown =
      m_configured && m_manager &&
      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_WEB;
  if (shown == m_shown)
    return;

  m_shown = shown;
  m_manager->SetActive(m_profile, shown);
}

void CWebPlayer::UpdateInputRouting()
{
  const bool active = m_configured && m_manager &&
                      CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindowOrDialog() ==
                          WINDOW_FULLSCREEN_WEB;
  // a touch on a sleeping display wakes it through Kodi
  m_touchInput = active && !DisplayAsleep();
  if (m_touchActivity.exchange(false))
    InputWakesDisplay();

  if (active == m_inputActive)
    return;

  m_inputActive = active;
  m_pointerX = -1;
  m_pointerY = -1;
  if (active)
  {
    // the page saw nothing of the pointer while Kodi had the input
    auto& input = CServiceBroker::GetInputManager();
    if (input.IsMouseActive())
    {
      const MousePosition position = input.GetMousePosition();
      OnPosition(position.x, position.y);
    }
    return;
  }

  // a key still held when Kodi takes the input back must not stay down
  // for the client
  for (const auto& [scancode, keysym] : m_pressedKeys)
    m_manager->GetHost()->Key(keysym, false);
  m_pressedKeys.clear();
  m_selectKeys.clear();
  for (const auto button : m_pressedButtons)
    m_manager->GetHost()->PointerButton(button, false);
  m_pressedButtons.clear();
  if (std::exchange(m_pointerOnPage, false))
    m_manager->GetHost()->PointerLeave();

  std::unique_lock lock(m_touchLock);
  if (!m_touchPoints.empty() && !m_touchCancelled)
    m_manager->GetHost()->TouchCancel();
  m_touchCancelled = true;
}

// input the page takes never reaches CInputManager, which counts it as
// activity and lets it wake the display; true when it woke the display
bool CWebPlayer::InputWakesDisplay() const
{
  const auto appPower =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  appPower->ResetSystemIdleTimer();
  appPower->ResetScreenSaver();
  return appPower->WakeUpScreenSaverAndDPMS();
}

bool CWebPlayer::DisplayAsleep() const
{
  const auto appPower =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  return appPower->IsDPMSActive() || appPower->IsInScreenSaver();
}

bool CWebPlayer::OnKeyboardEvent(const XBMC_keysym& keysym, const CKey& key, bool pressed)
{
  if (!m_inputActive || IsKodiKey(keysym, key))
    return false;

  // the key that wakes the display does nothing else, its release included
  if (pressed)
  {
    if (InputWakesDisplay())
      return true;
    if (m_selectKeys.contains(keysym.scancode))
      return true;
    // the keyboard opens on release, so that the dialog sees nothing of
    // the key that opened it
    if (!m_pressedKeys.contains(keysym.scancode) && IsSelectKey(key) && m_manager->WantsKeyboard())
    {
      m_selectKeys.insert(keysym.scancode);
      return true;
    }
    m_pressedKeys.emplace(keysym.scancode, keysym);
  }
  else if (m_selectKeys.erase(keysym.scancode) > 0)
  {
    m_manager->OpenKeyboard();
    return true;
  }
  else if (m_pressedKeys.erase(keysym.scancode) == 0)
    return true;
  m_manager->GetHost()->Key(keysym, pressed);
  return true;
}

bool CWebPlayer::OnPosition(int x, int y)
{
  // whether motion wakes the display is Kodi's decision
  if (!m_inputActive || DisplayAsleep())
    return false;

  // an air mouse lying still keeps reporting the same position
  if (x == m_pointerX && y == m_pointerY)
    return false;
  m_pointerX = x;
  m_pointerY = y;

  // Kodi keeps drawing the pointer, so the event goes on to the GUI
  const PagePoint mapped = ToPage(static_cast<float>(x), static_cast<float>(y));
  if (mapped.inside)
  {
    m_pointerOnPage = true;
    m_manager->GetHost()->PointerMotion(static_cast<int32_t>(mapped.point.x),
                                        static_cast<int32_t>(mapped.point.y));
    return false;
  }

  if (!std::exchange(m_pointerOnPage, false))
    return false;

  // the page never sees the release of a button held past its edge
  m_pressedButtons.clear();
  m_manager->GetHost()->PointerLeave();
  return false;
}

PagePoint CWebPlayer::ToPage(float x, float y) const
{
  CRect page;
  CRect dest;
  CRect view;
  m_renderManager.GetVideoRect(page, dest, view);

  const RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  const float scaleX = static_cast<float>(info.iScreenWidth) / static_cast<float>(info.iWidth);
  const float scaleY = static_cast<float>(info.iScreenHeight) / static_cast<float>(info.iHeight);
  dest = CRect(dest.x1 * scaleX, dest.y1 * scaleY, dest.x2 * scaleX, dest.y2 * scaleY);

  const CRect planes = m_bridge ? m_bridge->PageRect() : CRect();
  if (!planes.IsEmpty())
    dest = planes;

  return MapToPage(CPoint(x * scaleX, y * scaleY), dest, CSize(page.Width(), page.Height()));
}

bool CWebPlayer::OnButtonPress(MOUSE::BUTTON_ID button)
{
  if (!m_inputActive)
    return false;

  if (InputWakesDisplay())
    return true;

  // a press without motion acts where Kodi has the pointer
  if (!m_pointerOnPage)
  {
    const MousePosition position = CServiceBroker::GetInputManager().GetMousePosition();
    OnPosition(position.x, position.y);
  }
  if (!m_pointerOnPage)
    return true;
  m_pressedButtons.insert(button);

  switch (button)
  {
    case MOUSE::BUTTON_ID::LEFT:
    case MOUSE::BUTTON_ID::RIGHT:
    case MOUSE::BUTTON_ID::MIDDLE:
    case MOUSE::BUTTON_ID::BUTTON4:
    case MOUSE::BUTTON_ID::BUTTON5:
      m_manager->GetHost()->PointerButton(button, true);
      return true;
    case MOUSE::BUTTON_ID::WHEEL_UP:
      m_manager->GetHost()->PointerAxis(-120);
      return true;
    case MOUSE::BUTTON_ID::WHEEL_DOWN:
      m_manager->GetHost()->PointerAxis(120);
      return true;
    default:
      return false;
  }
}

void CWebPlayer::OnButtonRelease(MOUSE::BUTTON_ID button)
{
  if (!m_inputActive || m_pressedButtons.erase(button) == 0)
    return;

  switch (button)
  {
    case MOUSE::BUTTON_ID::LEFT:
    case MOUSE::BUTTON_ID::RIGHT:
    case MOUSE::BUTTON_ID::MIDDLE:
    case MOUSE::BUTTON_ID::BUTTON4:
    case MOUSE::BUTTON_ID::BUTTON5:
      m_manager->GetHost()->PointerButton(button, false);
      break;
    default:
      break;
  }
}

bool CWebPlayer::OnTouchEvent(TouchInput event, float x, float y, int64_t time, int32_t pointer)
{
  const PagePoint mapped = ToPage(x, y);
  std::unique_lock lock(m_touchLock);
  IWebHost* host = m_manager->GetHost();
  const auto surfaceX = static_cast<int32_t>(std::lround(mapped.point.x));
  const auto surfaceY = static_cast<int32_t>(std::lround(mapped.point.y));

  switch (event)
  {
    case TouchInputDown:
      if (m_touchPoints.empty())
      {
        if (!m_touchInput)
          return false;
        m_touchCancelled = false;
      }
      if (!mapped.inside)
      {
        m_droppedTouches.insert(pointer);
        return true;
      }
      m_touchPoints.insert(pointer);
      if (m_touchCancelled)
        return true;
      host->TouchDown(pointer, surfaceX, surfaceY);
      break;
    case TouchInputMove:
      if (m_droppedTouches.contains(pointer))
        return true;
      if (!m_touchPoints.contains(pointer))
        return false;
      if (m_touchCancelled)
        return true;
      host->TouchMotion(pointer, surfaceX, surfaceY);
      break;
    case TouchInputUp:
      if (m_droppedTouches.erase(pointer) > 0)
        return true;
      if (m_touchPoints.erase(pointer) == 0)
        return false;
      if (m_touchCancelled)
        return true;
      host->TouchUp(pointer);
      break;
    case TouchInputAbort:
      if (!m_droppedTouches.empty())
      {
        m_droppedTouches.clear();
        if (m_touchPoints.empty())
          return true;
      }
      if (m_touchPoints.empty())
        return false;
      m_touchPoints.clear();
      if (!m_touchCancelled)
        host->TouchCancel();
      return true;
    default:
      return false;
  }

  host->TouchFrame();
  m_touchActivity = true;
  return true;
}

void CWebPlayer::OnWebViewAvailable(const std::string& profile)
{
  CLog::Log(LOGINFO, "CWebPlayer::{}: view for profile \"{}\" loads {}", __FUNCTION__, profile,
            UrlForLog(m_url));
  m_viewAvailable = true;
  m_manager->LoadUrl(profile, m_url);
  m_manager->SetActive(profile, true);
}

void CWebPlayer::OnWebViewUnavailable(const std::string& profile, const std::string& message)
{
  CLog::Log(LOGERROR, "CWebPlayer::{}: no view for profile \"{}\": {}", __FUNCTION__, profile,
            message);
  StopFromClient();
}

void CWebPlayer::OnWebViewGone(const std::string& profile)
{
  CLog::Log(LOGINFO, "CWebPlayer::{}: the view for profile \"{}\" is gone", __FUNCTION__, profile);
  m_viewAvailable = false;
  StopFromClient();
}

void CWebPlayer::OnWebViewUnmapped(const std::string& profile)
{
  CLog::Log(LOGINFO, "CWebPlayer::{}: the client surface is gone", __FUNCTION__);
}

void CWebPlayer::OnWebViewUrl(const std::string& profile, const std::string& url)
{
  CLog::Log(LOGDEBUG, "CWebPlayer::{}: {}: {}", __FUNCTION__, profile, UrlForLog(url));
}

void CWebPlayer::OnWebViewTitle(const std::string& profile, const std::string& title)
{
  CLog::Log(LOGDEBUG, "CWebPlayer::{}: {}: the title changed", __FUNCTION__, profile);
}

void CWebPlayer::OnWebViewProgress(const std::string& profile, uint32_t percent)
{
  CLog::Log(LOGDEBUG, "CWebPlayer::{}: {}: {} percent", __FUNCTION__, profile, percent);
}

void CWebPlayer::OnWebViewNavigationState(const std::string& profile,
                                          bool canGoBack,
                                          bool canGoForward)
{
  CLog::Log(LOGDEBUG, "CWebPlayer::{}: {}: back {} forward {}", __FUNCTION__, profile, canGoBack,
            canGoForward);
}

void CWebPlayer::OnWebViewError(const std::string& profile,
                                WebViewError code,
                                const std::string& message)
{
  if (code == WebViewError::CONFIG_FAILED)
    StopFromClient();
}

void CWebPlayer::OnWebViewExit(const std::string& profile)
{
  CLog::Log(LOGINFO, "CWebPlayer::{}: the page of profile \"{}\" asks to leave", __FUNCTION__,
            profile);
  StopFromClient();
}

void CWebPlayer::OnWebAppUninstalled(const std::string& profile)
{
  CLog::Log(LOGINFO, "CWebPlayer::{}: the web app of profile \"{}\" is uninstalled", __FUNCTION__,
            profile);
  StopFromClient();
}

void CWebPlayer::OnWebViewMediaState(const std::string& profile,
                                     bool video,
                                     bool audio,
                                     bool paused)
{
  CLog::Log(LOGDEBUG, "CWebPlayer::{}: {}: video {} audio {} paused {}", __FUNCTION__, profile,
            video, audio, paused);
  const bool playing = (video || audio) && !paused;

  std::unique_lock lock(m_playLock);
  const bool streamsChanged = m_mediaVideo != video || m_mediaAudio != audio;
  const bool playingChanged = m_mediaPlaying != playing;
  m_mediaVideo = video;
  m_mediaAudio = audio;
  m_mediaPlaying = playing;
  if (!m_playing)
    return;

  CServiceBroker::GetDataCacheCore().SetSpeed(1.0f, playing ? 1.0f : 0.0f);
  if (streamsChanged)
    m_callback.OnAVChange();
  if (!playingChanged)
    return;
  if (playing)
    m_callback.OnPlayBackResumed();
  else
    m_callback.OnPlayBackPaused();
}

void CWebPlayer::OnWebViewFrame(const std::string& profile, CVideoBuffer* frame)
{
  if (!m_viewAvailable || m_stop || !m_host)
  {
    frame->Release();
    return;
  }

  auto* page = static_cast<CVideoBufferDRMPRIME*>(frame);
  std::unique_lock lock(m_frameLock);
  KeepPage(page);
  if (m_videoFrames && m_bridge)
  {
    m_renderManager.SetPictureGeometry(page->GetWidth(), page->GetHeight());
    m_bridge->SetPage(PageBuffer(page));
    return;
  }

  ShowPage(page);
}

CVideoBufferDRMPRIME* CWebPlayer::SharePage(CVideoBufferDRMPRIME* page)
{
  return static_cast<CVideoBufferDRMPRIME*>(m_host->ShareFrame(page));
}

// the last page is kept, to be shown again when its video leaves the video plane
void CWebPlayer::KeepPage(CVideoBufferDRMPRIME* page)
{
  CVideoBufferDRMPRIME* kept = SharePage(page);
  std::unique_lock lock(m_pageLock);
  std::swap(m_page, kept);
  lock.unlock();
  if (kept)
    kept->Release();
}

// a page described as a picture, which takes over the caller's reference to it
void CWebPlayer::PagePicture(CVideoBufferDRMPRIME* page, VideoPicture& picture)
{
  picture.Reset();
  picture.videoBuffer = page;
  picture.iWidth = page->GetWidth();
  picture.iHeight = page->GetHeight();
  picture.iDisplayWidth = picture.iWidth;
  picture.iDisplayHeight = picture.iHeight;
  picture.pixelFormat = AV_PIX_FMT_DRM_PRIME;
  picture.color_space = AVCOL_SPC_BT709;
  picture.color_range = 1;
  picture.color_primaries = AVCOL_PRI_BT709;
  picture.color_transfer = AVCOL_TRC_BT709;
  picture.chroma_position = AVCHROMA_LOC_UNSPECIFIED;
  picture.pts = m_clock.GetClock();
  picture.dts = DVD_NOPTS_VALUE;
  page->SetPictureParams(picture);
}

CVideoBufferDRMPRIME* CWebPlayer::PageBuffer(CVideoBufferDRMPRIME* page)
{
  VideoPicture picture;
  PagePicture(page, picture);
  page->Acquire();
  return page;
}

void CWebPlayer::ShowPage(CVideoBufferDRMPRIME* page)
{
  VideoPicture picture;
  PagePicture(page, picture);
  ShowPicture(picture);
}

void CWebPlayer::OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format)
{
  std::unique_lock lock(m_frameLock);
  if (m_stop || !m_host || !m_bridge)
  {
    frame->Release();
    return;
  }

  if (!m_videoFrames)
  {
    CLog::Log(LOGINFO, "CWebPlayer::{}: the page's video goes to the video plane", __FUNCTION__);
    m_videoFrames = true;
    if (m_page)
    {
      m_renderManager.SetPictureGeometry(m_page->GetWidth(), m_page->GetHeight());
      m_bridge->SetPage(PageBuffer(SharePage(m_page)));
    }
  }

  auto* video = static_cast<CVideoBufferDRMPRIME*>(frame);
  VideoPicture picture;
  picture.Reset();
  picture.videoBuffer = video;
  picture.iWidth = video->GetWidth();
  picture.iHeight = video->GetHeight();
  picture.iDisplayWidth = DisplayWidth(picture.iWidth, format.parN, format.parD);
  picture.iDisplayHeight = picture.iHeight;
  picture.pixelFormat = AV_PIX_FMT_DRM_PRIME;
  picture.color_space = format.colorSpace;
  picture.color_range = format.fullRange ? 1 : 0;
  picture.color_primaries = format.primaries;
  picture.color_transfer = format.transfer;
  picture.chroma_position = AVCHROMA_LOC_UNSPECIFIED;
  picture.pts = m_clock.GetClock();
  picture.dts = DVD_NOPTS_VALUE;
  video->SetPictureParams(picture);
  ShowPicture(picture);
}

void CWebPlayer::OnWebVideoClear()
{
  std::unique_lock lock(m_frameLock);
  if (!m_videoFrames)
    return;

  CLog::Log(LOGINFO, "CWebPlayer::{}: the page's video leaves the video plane", __FUNCTION__);
  m_videoFrames = false;
  m_bridge->ClearPage();
  if (m_page && !m_stop && m_host)
    ShowPage(SharePage(m_page));
  m_renderManager.SetPictureGeometry(0, 0);
}

void CWebPlayer::OnWebVideoRect(const CRect& rect)
{
  std::unique_lock lock(m_frameLock);
  if (m_bridge)
    m_bridge->SetVideoRect(rect);
}

void CWebPlayer::ShowPicture(VideoPicture& picture)
{
  auto* buffer = static_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  const AVDRMFrameDescriptor* descriptor = buffer->GetDescriptor();
  const uint32_t format = descriptor->layers[0].format;

  const float dar = static_cast<float>(picture.iDisplayWidth) / picture.iDisplayHeight;
  if (!m_configured || format != m_configuredFormat || picture.iWidth != m_configuredWidth ||
      picture.iHeight != m_configuredHeight || dar != m_configuredDar)
  {
    CLog::Log(LOGINFO, "CWebPlayer::{}: frames {}x{} format {:#x} modifier {:#x} planes {}",
              __FUNCTION__, picture.iWidth, picture.iHeight, format,
              descriptor->objects[0].format_modifier, descriptor->layers[0].nb_planes);
    m_processInfo->SetVideoDimensions(picture.iWidth, picture.iHeight);
    m_processInfo->SetVideoDAR(dar);
    m_processInfo->SetVideoDecoderName("wayland", true);
    m_processInfo->SetVideoPixelFormat("drm_prime");
    m_processInfo->SetVideoFps(m_fps);
    m_processInfo->SetVideoInterlaced(false);
    m_processInfo->SetVideoDeintMethod("none");
    m_configuredFormat = format;
    m_configuredWidth = picture.iWidth;
    m_configuredHeight = picture.iHeight;
    m_configuredDar = dar;
  }

  // the renderer may also give way to another one for pictures of the same kind
  if (!ConfigureRenderer(picture))
    return;

  if (!m_renderManager.AddVideoPicture(picture, m_stop, VS_INTERLACEMETHOD_NONE, false))
    CLog::Log(LOGDEBUG, "CWebPlayer::{}: frame dropped, no free render buffer", __FUNCTION__);
}

bool CWebPlayer::ConfigureRenderer(const VideoPicture& picture)
{
  if (!m_renderManager.Configure(picture, m_fps, 0, RENDER_BUFFERS))
  {
    CLog::Log(LOGERROR, "CWebPlayer::{}: no renderer for the client's {}x{} buffers", __FUNCTION__,
              picture.iWidth, picture.iHeight);
    m_stop = true;
    StopFromClient(true);
    return false;
  }

  m_configured = true;
  if (m_started)
    return true;

  m_started = true;
  m_renderManager.ShowVideo(true);
  if (m_options.fullscreen)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
  m_callback.OnAVStarted(*m_item);
  return true;
}

// inputstreamhelper offers to install the Widevine CDM a web app needs before
// the client starts with it; the app opens whatever the user decides
void CWebPlayer::CheckCdm()
{
  ADDON::AddonPtr helper;
  if (m_manager->WantsCdm(m_profile) &&
      CServiceBroker::GetAddonMgr().GetAddon(INPUTSTREAMHELPER, helper, ADDON::AddonType::SCRIPT,
                                             ADDON::OnlyEnabled::CHOICE_YES))
  {
    CLog::Log(LOGINFO, "CWebPlayer::{}: {} checks the Widevine CDM for {}", __FUNCTION__,
              INPUTSTREAMHELPER, m_profile);

    // the busy dialog keeps Kodi drawing and steps back for the script's own dialogs
    CCdmCheck check(std::move(helper));
    if (!CGUIDialogBusy::Wait(&check, 0, true))
      CLog::Log(LOGINFO, "CWebPlayer::{}: the Widevine CDM check was cancelled", __FUNCTION__);
  }

  // a CDM may also have come or gone since the client started
  m_manager->UseCdm();
}

// a web app never opens without its shared content filter lists; the user
// waits while they are fetched and prepared, or cancels
bool CWebPlayer::AwaitFilterLists()
{
  const std::set<std::string> lists = m_manager->WantFilterLists(m_profile);
  const auto& localizeStrings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  CGUIDialogProgress* dialog = nullptr;
  FilterListWait wait;

  while (!(wait = NextFilterListWait(*m_manager, lists)).list.empty() && !wait.failed)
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
      dialog->SetHeading(CVariant{m_item->GetLabel().empty() ? m_profile : m_item->GetLabel()});
      dialog->SetLine(1, CVariant{""});
      dialog->SetLine(2, CVariant{""});
      dialog->ShowProgressBar(false);
      dialog->SetCanCancel(true);
      lock.lock();
      m_filterDialog = dialog;
      lock.unlock();
      dialog->Open();
    }
    const CWebFilterLists::Progress progress = m_manager->FilterListProgress(wait.list);
    const uint32_t message = FilterListStageMessage(wait.message, progress.stage);
    dialog->SetLine(0, CVariant{StringUtils::Format(localizeStrings.Get(message), wait.list)});
    if (lists.size() > 1)
    {
      const auto position = std::distance(lists.begin(), lists.find(wait.list)) + 1;
      // "List {0:d} of {1:d}"
      const std::string count =
          StringUtils::Format(localizeStrings.Get(40273), position, lists.size());
      dialog->SetLine(1, CVariant{count});
    }
    dialog->ShowProgressBar(progress.total > 0);
    if (progress.total > 0)
      dialog->SetPercentage(static_cast<int>(progress.done * 100 / progress.total));
    if (!dialog->WaitOnEvent(m_manager->FilterListsChanged()))
      break;
  }
  if (dialog)
    dialog->Close();

  std::unique_lock lock(m_playLock);
  m_filterDialog = nullptr;
  const bool cancelled = m_openFailed;
  lock.unlock();
  if (cancelled)
    return false;

  if (wait.failed)
  {
    CLog::Log(LOGERROR, "CWebPlayer::{}: {} cannot open without the content filter list {}",
              __FUNCTION__, m_profile, wait.list);
    m_manager->NotifyFilterListMissing(m_profile, wait.list);
    return false;
  }
  lock.lock();
  return wait.list.empty() && !m_openFailed;
}

// with m_playLock held; a window that follows the stop is refused while the
// dialog is modal
void CWebPlayer::EndFilterListWait()
{
  if (m_manager)
    m_manager->FilterListsChanged().Set();
  if (m_filterDialog)
    m_filterDialog->Close(true, 0, true, false);
}

void CWebPlayer::StopFromClient(bool error)
{
  std::unique_lock lock(m_playLock);
  if (m_opening)
  {
    m_openFailed = true;
    EndFilterListWait();
    return;
  }
  if (!m_playing.exchange(false))
    return;

  if (error)
    m_callback.OnPlayBackError();
  else
    m_callback.OnPlayBackEnded();
}

void CWebPlayer::GetDebugInfo(DEBUG_INFO_PLAYER& info)
{
  info.video = "web client frames through the Wayland host";
}

void CWebPlayer::UpdateClockSync(bool enabled)
{
  m_processInfo->SetRenderClockSync(enabled);
}

void CWebPlayer::UpdateRenderInfo(CRenderInfo& info)
{
  m_processInfo->UpdateRenderInfo(info);
}

void CWebPlayer::UpdateRenderBuffers(int queued, int discard, int free)
{
  m_processInfo->UpdateRenderBuffers(queued, discard, free);
}

void CWebPlayer::UpdateGuiRender(bool gui)
{
  m_processInfo->SetGuiRender(gui);
}

void CWebPlayer::UpdateVideoRender(bool video)
{
  m_processInfo->SetVideoRender(video);
}
