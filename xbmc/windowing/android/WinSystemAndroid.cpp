/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemAndroid.h"

#include "OSScreenSaverAndroid.h"
#include "ServiceBroker.h"
#include "WinEventsAndroid.h"
#include "addons/interfaces/platform/android/System.h"
#include "cores/RetroPlayer/process/android/RPProcessInfoAndroid.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererFBO.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererOpenGLES.h"
#include "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodecAndroidMediaCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecAndroidMediaCodec.h"
#include "cores/VideoPlayer/Process/android/ProcessInfoAndroid.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererMediaCodec.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererMediaCodecSurface.h"
#include "guilib/DispResource.h"
#include "rendering/gles/ScreenshotSurfaceGLES.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/HDRCapabilities.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"

#include "platform/android/activity/XBMCApp.h"
#include "platform/android/media/decoderfilter/MediaCodecDecoderFilterManager.h"
#include "platform/android/media/drm/MediaDrmCryptoSession.h"

#include <cmath>
#include <float.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string.h>
#include <utility>

#include <android/native_window.h>

#include "system_egl.h"

#include <EGL/eglplatform.h>

using namespace KODI;
using namespace KODI::WINDOWING;
using namespace std::chrono_literals;

namespace
{
bool IsSameMode(const RESOLUTION_INFO& a, const RESOLUTION_INFO& b)
{
  return a.iScreenWidth == b.iScreenWidth && a.iScreenHeight == b.iScreenHeight &&
         (a.dwFlags & D3DPRESENTFLAG_MODEMASK) == (b.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
         std::fabs(a.fRefreshRate - b.fRefreshRate) < FLT_EPSILON;
}

// The display mode at position res, if it is one of Android's
std::optional<RESOLUTION_INFO> GetDisplayMode(RESOLUTION res)
{
  const CDisplaySettings& displaySettings = CDisplaySettings::GetInstance();
  if (res < RES_CUSTOM || static_cast<size_t>(res) >= displaySettings.ResolutionInfoSize())
    return {};

  return displaySettings.GetResolutionInfo(res);
}

// The position of mode in the list. A mode Android doesn't offer now is added without an id: Kodi
// can still draw with it, but doesn't request it.
RESOLUTION FindOrKeepDisplayMode(RESOLUTION_INFO mode)
{
  CDisplaySettings& displaySettings = CDisplaySettings::GetInstance();
  for (size_t i = RES_CUSTOM; i < displaySettings.ResolutionInfoSize(); ++i)
  {
    if (IsSameMode(displaySettings.GetResolutionInfo(i), mode))
      return static_cast<RESOLUTION>(i);
  }

  CLog::LogF(LOGDEBUG, "Android doesn't offer {} now, keeping it", mode.strMode);
  mode.strId.clear();
  displaySettings.AddResolutionInfo(mode);
  return static_cast<RESOLUTION>(displaySettings.ResolutionInfoSize() - 1);
}
} // unnamed namespace

CWinSystemAndroid::CWinSystemAndroid()
  : m_pageLayers(std::make_unique<CPageLayersAndroid>([this](ANativeWindow* window)
                                                      { SetTopLayerWindow(window); }))
{
  m_displayWidth = 0;
  m_displayHeight = 0;

  m_stereo_mode = RenderStereoMode::OFF;

  m_dispResetTimer = new CTimer(this);

  m_android = nullptr;

  m_winEvents = std::make_unique<CWinEventsAndroid>();
}

CWinSystemAndroid::~CWinSystemAndroid()
{
  delete m_dispResetTimer;
}

bool CWinSystemAndroid::InitWindowSystem()
{
  m_nativeDisplay = EGL_DEFAULT_DISPLAY;

  m_android = new CAndroidUtils();

  m_decoderFilterManager = new(CMediaCodecDecoderFilterManager);
  CServiceBroker::RegisterDecoderFilterManager(m_decoderFilterManager);

  CDVDVideoCodecAndroidMediaCodec::Register();
  CDVDAudioCodecAndroidMediaCodec::Register();

  CLinuxRendererGLES::Register();
  RETRO::CRPProcessInfoAndroid::Register();
  RETRO::CRPProcessInfoAndroid::RegisterRendererFactory(new RETRO::CRendererFactoryOpenGLES);
  RETRO::CRPProcessInfoAndroid::RegisterRendererFactory(new RETRO::CRendererFactoryFBO);
  CRendererMediaCodec::Register();
  CRendererMediaCodecSurface::Register();
  ADDON::Interface_Android::Register();
  DRM::CMediaDrmCryptoSession::Register();
  VIDEOPLAYER::CProcessInfoAndroid::Register();

  CScreenshotSurfaceGLES::Register();

  return CWinSystemBase::InitWindowSystem();
}

bool CWinSystemAndroid::DestroyWindowSystem()
{
  CLog::Log(LOGINFO, "CWinSystemAndroid::{}", __FUNCTION__);

  m_pageLayers->Detach();

  delete m_android;
  m_android = nullptr;

  CServiceBroker::RegisterDecoderFilterManager(nullptr);
  delete m_decoderFilterManager;
  m_decoderFilterManager = nullptr;

  return true;
}

bool CWinSystemAndroid::CreateNewWindow(const std::string& name,
                                        bool fullScreen,
                                        RESOLUTION_INFO& res)
{
  m_nWidth = res.iWidth;
  m_nHeight = res.iHeight;
  m_displayWidth = res.iScreenWidth;
  m_displayHeight = res.iScreenHeight;
  m_fRefreshRate = res.fRefreshRate;

  m_dispResetTimer->Stop();
  m_HdmiModeTriggered = false;

  m_stereo_mode = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode();
  m_bFullScreen = fullScreen;

  m_nativeWindow = CXBMCApp::Get().GetNativeWindow();
  if (!m_nativeWindow)
  {
    CLog::Log(LOGERROR, "CWinSystemAndroid::CreateNewWindow: failed");
    return false;
  }

  m_android->SetNativeResolution(res);

  m_bWindowCreated = true;
  return true;
}

bool CWinSystemAndroid::DestroyWindow()
{
  CLog::Log(LOGINFO, "CWinSystemAndroid::{}", __FUNCTION__);
  m_nativeWindow.reset();
  m_bWindowCreated = false;
  return true;
}

bool CWinSystemAndroid::HasCurrentWindow() const
{
  return m_nativeWindow && CXBMCApp::Get().IsNativeWindow(m_nativeWindow);
}

void CWinSystemAndroid::UpdateResolutions()
{
  UpdateResolutions(true);
}

void CWinSystemAndroid::UpdateResolutions(bool bUpdateDesktopRes)
{
  CWinSystemBase::UpdateResolutions();

  std::vector<RESOLUTION_INFO> resolutions;
  if (!m_android->ProbeResolutions(resolutions) || resolutions.empty())
  {
    CLog::Log(LOGWARNING, "CWinSystemAndroid::{} failed.", __FUNCTION__);
  }

  CDisplaySettings& displaySettings = CDisplaySettings::GetInstance();
  CGraphicContext& gfx = GetGfxContext();

  const RESOLUTION_INFO resWindow = displaySettings.GetResolutionInfo(RES_WINDOW);

  RESOLUTION_INFO resDesktop;
  if (bUpdateDesktopRes)
  {
    RESOLUTION_INFO curDisplay;
    if (m_android->GetNativeResolution(&curDisplay))
    {
      resDesktop = curDisplay;
      if (resDesktop.iWidth > 0 && resDesktop.iHeight > 0 && resDesktop.iScreenWidth > 0 &&
          resDesktop.iScreenHeight > 0 && std::isfinite(resDesktop.fRefreshRate) &&
          resDesktop.fRefreshRate > 0.0f)
      {
        // The current mode may be absent from Android's supported modes.
        gfx.ResetOverscan(resDesktop);
        displaySettings.GetResolutionInfo(RES_DESKTOP) = resDesktop;
      }
    }
  }
  else
  {
    // Do not replace Kodi's desktop res, just update the data.
    resDesktop = displaySettings.GetResolutionInfo(RES_DESKTOP);
  }

  // The current and the video resolution are positions in the list, which is rebuilt below
  const std::optional<RESOLUTION_INFO> currentMode =
      GetDisplayMode(displaySettings.GetCurrentResolution());
  const std::optional<RESOLUTION_INFO> videoMode = GetDisplayMode(gfx.GetVideoResolution());

  displaySettings.ClearCustomResolutions();

  for (auto& res : resolutions)
  {
    gfx.ResetOverscan(res);
    displaySettings.AddResolutionInfo(res);

    if (IsSameMode(resDesktop, res))
      displaySettings.GetResolutionInfo(RES_DESKTOP) = res;

    if (IsSameMode(resWindow, res))
      displaySettings.GetResolutionInfo(RES_WINDOW) = res;
  }

  // Before ApplyModeChange() below: the GUI reads the calibration when it is resized
  displaySettings.ApplyCalibrations();

  if (currentMode)
    displaySettings.SetCurrentResolution(FindOrKeepDisplayMode(*currentMode));

  if (videoMode)
  {
    const RESOLUTION video = FindOrKeepDisplayMode(*videoMode);
    if (video != gfx.GetVideoResolution())
    {
      CLog::LogF(LOGDEBUG, "{} moved from position {} to {}", videoMode->strMode,
                 static_cast<int>(gfx.GetVideoResolution()), static_cast<int>(video));
      gfx.ApplyModeChange(video);
    }

    // Request a kept mode again once Android offers it, possibly under a new id
    const RESOLUTION_INFO resVideo = displaySettings.GetResolutionInfo(video);
    if (videoMode->strId.empty() && !resVideo.strId.empty() && HasCurrentWindow())
      m_android->SetNativeResolution(resVideo);
  }
}

void CWinSystemAndroid::OnTimeout()
{
  m_HdmiModeTriggered = true;
}

void CWinSystemAndroid::InitiateModeChange()
{
  auto delay =
      std::chrono::milliseconds(CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                                    "videoscreen.delayrefreshchange") *
                                100);

  if (delay < 2000ms)
    delay = 2000ms;
  m_dispResetTimer->Stop();
  m_dispResetTimer->Start(delay);

  SetHdmiState(false);
}

void CWinSystemAndroid::SetHdmiState(bool connected)
{
  std::unique_lock lock(m_resourceSection);
  CLog::Log(LOGDEBUG, "CWinSystemAndroid::SetHdmiState: state: {}", static_cast<int>(connected));

  if (connected)
  {
    if (m_dispResetTimer->IsRunning())
    {
      // We stop the timer if OS supports HDMI_AUDIO_PLUG intent
      // and configured delay is smaller than the time HDMI_PLUG took.
      // Note that timer is always started with minimum of 2 seconds
      // regardless if the configured delay is smaller
      if (m_dispResetTimer->GetElapsedMilliseconds() >=
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
              "videoscreen.delayrefreshchange") *
              100)
        m_dispResetTimer->Stop();
      else
        return;
    }

    for (auto resource : m_resources)
      resource->OnResetDisplay();
    m_dispResetTimer->Stop();
    m_HdmiModeTriggered = false;
  }
  else
  {
    for (auto resource : m_resources)
      resource->OnLostDisplay();
  }
}

void CWinSystemAndroid::UpdateDisplayModes()
{
  // re-fetch display modes
  m_android->UpdateDisplayModes();

  // Also without a window, so that the next one is created with the current mode ids
  UpdateResolutions(false);
}

bool CWinSystemAndroid::Minimize()
{
  return CXBMCApp::Get().moveTaskToBack(true);
}

bool CWinSystemAndroid::UseNativeKeyboard()
{
  return !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_INPUT_USEAPPLICATIONKEYBOARD);
}

bool CWinSystemAndroid::Hide()
{
  return false;
}

bool CWinSystemAndroid::Show(bool raise)
{
  return false;
}

void CWinSystemAndroid::Register(IDispResource *resource)
{
  std::unique_lock lock(m_resourceSection);
  m_resources.push_back(resource);
}

void CWinSystemAndroid::Unregister(IDispResource *resource)
{
  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*>::iterator i = find(m_resources.begin(), m_resources.end(), resource);
  if (i != m_resources.end())
    m_resources.erase(i);
}

void CWinSystemAndroid::MessagePush(XBMC_Event *newEvent)
{
  dynamic_cast<CWinEventsAndroid&>(*m_winEvents).MessagePush(newEvent);
}

bool CWinSystemAndroid::MessagePump()
{
  return m_winEvents->MessagePump();
}

bool CWinSystemAndroid::IsHDRDisplay()
{
  return m_android->IsHDRDisplay();
}

std::unique_ptr<WINDOWING::IOSScreenSaver> CWinSystemAndroid::GetOSScreenSaverImpl()
{
  std::unique_ptr<KODI::WINDOWING::IOSScreenSaver> ret(new COSScreenSaverAndroid());
  return ret;
}

CHDRCapabilities CWinSystemAndroid::GetDisplayHDRCapabilities() const
{
  return CAndroidUtils::GetDisplayHDRCapabilities();
}

float CWinSystemAndroid::GetGuiSdrPeakLuminance() const
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int guiSdrPeak = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_GUISDRPEAKLUMINANCE);

  return ((0.7f * guiSdrPeak + 30.0f) / 100.0f);
}

PageLayerCaps CWinSystemAndroid::GetPageLayerCaps() const
{
  return m_pageLayers->GetCaps();
}

std::shared_ptr<IPageLayer> CWinSystemAndroid::CreatePageLayer(const PageSource& source)
{
  return m_pageLayers->Create(source);
}

void CWinSystemAndroid::SetTopLayerSurface(ANativeWindow* window)
{
  m_pageLayers->SetTopLayerWindow(window);
}

void CWinSystemAndroid::SetTopLayerWindow(ANativeWindow* window)
{
  if (window)
    ANativeWindow_release(window);
}
