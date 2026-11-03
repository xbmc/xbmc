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
#include "application/ApplicationComponents.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <mutex>

using namespace KODI::WEB;

namespace
{

constexpr int RENDER_BUFFERS = 3;

} // unnamed namespace

CWebPlayer::CWebPlayer(IPlayerCallback& callback)
  : IPlayer(callback),
    m_renderManager(m_clock, this)
{
}

CWebPlayer::~CWebPlayer()
{
  CloseFile();
}

bool CWebPlayer::OpenFile(const CFileItem& file, const CPlayerOptions& options)
{
  CloseFile();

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
  m_shown = false;
  m_mediaVideo = false;
  m_mediaAudio = false;
  m_mediaPlaying = false;
  m_viewAvailable = false;
  m_url = file.GetDynPath();
  m_profile = file.GetProperty(PROPERTY_PROFILE).asString(DEFAULT_PROFILE);
  m_fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();

  m_processInfo.reset(CProcessInfo::CreateInstance());
  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());
  m_processInfo->SetSpeed(0.0f);
  m_processInfo->SetTempo(1.0f);
  m_processInfo->SetFrameAdvance(false);
  m_processInfo->SetStateRealtime(true);
  m_host = m_manager->GetHost();

  m_clock.SetSpeed(DVD_PLAYSPEED_NORMAL);
  m_clock.Discontinuity(0.0);
  m_renderManager.PreInit();

  std::unique_lock playLock(m_playLock);
  m_opening = true;
  m_openFailed = false;
  playLock.unlock();

  if (!m_manager->RequestView(m_profile, *this))
  {
    playLock.lock();
    m_opening = false;
    playLock.unlock();
    CloseFile();
    return false;
  }

  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);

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

  const bool wasPlaying = m_playing.exchange(false);
  m_stop = true;
  m_manager->ReleaseView(*this);
  m_viewAvailable = false;
  m_manager.reset();

  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
  m_renderManager.UnInit();
  m_host = nullptr;
  CServiceBroker::GetDataCacheCore().Reset();
  m_processInfo.reset();

  if (wasPlaying)
    m_callback.OnPlayBackStopped();
  return true;
}

void CWebPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  m_renderManager.Render(clear, 0, alpha, gui);
}

bool CWebPlayer::CompositeVideoCapture(RENDERING::CAPTURE::CaptureResult& result)
{
  return m_renderManager.CompositeVideoCapture(result);
}

void CWebPlayer::FlushRenderer()
{
  m_renderManager.Flush(true, true);
}

void CWebPlayer::SetRenderViewMode(int mode, float par, float shift, bool stretch)
{
  if (!m_processInfo)
    return;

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
  return m_processInfo ? m_processInfo->GetVideoSettings() : CVideoSettings();
}

void CWebPlayer::SetVideoSettings(CVideoSettings& settings)
{
  if (!m_processInfo)
    return;

  m_processInfo->SetVideoSettings(settings);
  m_renderManager.SetVideoSettings(settings);
}

void CWebPlayer::FrameMove()
{
  m_renderManager.FrameMove();
  UpdateVisibility();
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
  ShowPage(page);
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

void CWebPlayer::ShowPage(CVideoBufferDRMPRIME* page)
{
  VideoPicture picture;
  PagePicture(page, picture);
  ShowPicture(picture);
}

void CWebPlayer::ShowPicture(VideoPicture& picture)
{
  auto* buffer = static_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  const AVDRMFrameDescriptor* descriptor = buffer->GetDescriptor();
  const uint32_t format = descriptor->layers[0].format;

  if (!m_configured || format != m_configuredFormat || picture.iWidth != m_configuredWidth ||
      picture.iHeight != m_configuredHeight)
  {
    CLog::Log(LOGINFO, "CWebPlayer::{}: frames {}x{} format {:#x} modifier {:#x} planes {}",
              __FUNCTION__, picture.iWidth, picture.iHeight, format,
              descriptor->objects[0].format_modifier, descriptor->layers[0].nb_planes);
    m_processInfo->SetVideoDimensions(picture.iWidth, picture.iHeight);
    m_processInfo->SetVideoDAR(static_cast<float>(picture.iWidth) / picture.iHeight);
    m_processInfo->SetVideoDecoderName("wayland", true);
    m_processInfo->SetVideoPixelFormat("drm_prime");
    m_processInfo->SetVideoFps(m_fps);
    m_processInfo->SetVideoInterlaced(false);
    m_processInfo->SetVideoDeintMethod("none");
    m_configuredFormat = format;
    m_configuredWidth = picture.iWidth;
    m_configuredHeight = picture.iHeight;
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

void CWebPlayer::StopFromClient(bool error)
{
  std::unique_lock lock(m_playLock);
  if (m_opening)
  {
    m_openFailed = true;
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
