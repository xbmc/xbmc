/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderManager.h"

/* to use the same as player */
#include "../VideoPlayer/DVDClock.h"
#include "DebugFrameTime.h"
#include "DebugInterval.h"
#include "RenderFactory.h"
#include "RenderFlags.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/Application.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/WindowTranslator.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/capture/CaptureBlit.h"
#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CaptureService.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SingleLock.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <cmath>
#include <memory>
#include <mutex>
#include <utility>

using namespace std::chrono_literals;

void CRenderManager::CClockSync::Reset()
{
  m_error = 0;
  m_errCount = 0;
  m_syncOffset = 0;
  m_hasOffset = false;
  m_enabled = false;
}

CRenderManager::CRenderManager(CDVDClock &clock, IRenderMsg *player) :
  m_dvdClock(clock),
  m_playerPort(player)
{
}

CRenderManager::~CRenderManager()
{
  delete m_pRenderer;
}

void CRenderManager::GetVideoRect(CRect& source, CRect& dest, CRect& view) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->GetVideoRect(source, dest, view);
}

float CRenderManager::GetAspectRatio() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetAspectRatio();
  else
    return 1.0f;
}

unsigned int CRenderManager::GetOrientation() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetOrientation();
  else
    return 0;
}

void CRenderManager::SetVideoSettings(const CVideoSettings& settings)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
  {
    m_pRenderer->SetVideoSettings(settings);
  }
}

bool CRenderManager::Configure(const VideoPicture& picture, float fps, unsigned int orientation, int buffers)
{
  bool sizeOnly = false;

  // check if something has changed
  {
    std::unique_lock lock(m_statelock);

    if (!m_bRenderGUI)
      return true;

    const bool liveHDRMetadata = m_pRenderer != nullptr && m_pRenderer->SupportsLiveHDRMetadata();

    if (m_pRenderer != nullptr && m_picture.IsSameParams(picture, liveHDRMetadata) &&
        m_orientation == orientation && m_NumberBuffers == buffers &&
        !m_pRenderer->ConfigChanged(picture))
    {
      // HDR light metadata is deliberately not part of IsSameParams(): a change must never
      // force a reconfigure, but the renderer may push it live.
      if (liveHDRMetadata && (!m_picture.CompareLightMetadata(picture) ||
                              !m_picture.CompareDisplayMetadata(picture, false)))
      {
        if (m_picture.hasDisplayMetadata && picture.hasDisplayMetadata)
        {
          CLog::Log(LOGDEBUG,
                    "CRenderManager::Configure - HDR mastering metadata changed: "
                    "lum min {:.4f} -> {:.4f}, max {:.1f} -> {:.1f}, "
                    "wp x {:.4f} -> {:.4f}, y {:.4f} -> {:.4f}",
                    av_q2d(m_picture.displayMetadata.min_luminance),
                    av_q2d(picture.displayMetadata.min_luminance),
                    av_q2d(m_picture.displayMetadata.max_luminance),
                    av_q2d(picture.displayMetadata.max_luminance),
                    av_q2d(m_picture.displayMetadata.white_point[0]),
                    av_q2d(picture.displayMetadata.white_point[0]),
                    av_q2d(m_picture.displayMetadata.white_point[1]),
                    av_q2d(picture.displayMetadata.white_point[1]));
        }

        if (m_picture.hasLightMetadata && picture.hasLightMetadata)
        {
          CLog::Log(LOGDEBUG, "CRenderManager::Configure - HDR MaxCLL {} -> {}, MaxFALL {} -> {}",
                    m_picture.lightMetadata.MaxCLL, picture.lightMetadata.MaxCLL,
                    m_picture.lightMetadata.MaxFALL, picture.lightMetadata.MaxFALL);
        }

        // only remember the new metadata once it has been applied, so that a failed live update
        // is retried with the next picture
        if (m_pRenderer->UpdateLightMetadata(picture))
          m_picture.SetParams(picture);
      }

      if (m_fps != fps)
      {
        CLog::Log(LOGDEBUG, "CRenderManager::Configure - framerate changed from {:4.2f} to {:4.2f}",
                  m_fps, fps);
        m_fps = fps;
        m_pRenderer->SetFps(fps);
        m_bTriggerUpdateResolution = true;
        // Clear stale vsync/late-frame state from the old framerate; CheckEnableClockSync() will recalibrate on the next FrameMove on the main thread.
        std::unique_lock lock2(m_presentlock);
        m_clockSync.Reset();
        m_dvdClock.SetVsyncAdjust(0);
        m_lateframes = -1;
      }
      return true;
    }

    sizeOnly = m_pRenderer != nullptr && m_picture.IsSameParamsExceptSize(picture) &&
               m_orientation == orientation && m_NumberBuffers == buffers && m_fps == fps &&
               !m_pRenderer->ConfigChanged(picture);
  }

  CLog::Log(LOGDEBUG,
            "CRenderManager::Configure - change configuration. {}x{}. display: {}x{}. framerate: "
            "{:4.2f}.",
            picture.iWidth, picture.iHeight, picture.iDisplayWidth, picture.iDisplayHeight, fps);

  // make sure any queued frame was fully presented
  {
    std::unique_lock lock(m_presentlock);
    XbmcThreads::EndTime<> endtime(5000ms);
    m_forceNext = true;
    while (m_presentstep != PRESENT_IDLE)
    {
      if(endtime.IsTimePast())
      {
        CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for state");
        m_forceNext = false;
        return false;
      }
      m_presentevent.wait(lock, endtime.GetTimeLeft());
    }
    m_forceNext = false;
  }

  {
    std::unique_lock lock(m_statelock);
    m_picture.SetParams(picture);
    m_fps = fps;
    m_orientation = orientation;
    m_NumberBuffers  = buffers;
    m_renderState = STATE_CONFIGURING;
    m_stateEvent.Reset();
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_pConfigPicture = std::make_unique<VideoPicture>();
    m_pConfigPicture->CopyRef(picture);
    m_configSizeOnly = sizeOnly;

    std::unique_lock lock2(m_presentlock);
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  if (!m_stateEvent.Wait(1000ms))
    CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for configure");

  // a configure still in progress holds m_statelock, wait for it and use its result
  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED)
  {
    CLog::Log(LOGWARNING, "CRenderManager::Configure - failed to configure");
    return false;
  }

  return true;
}

bool CRenderManager::Configure()
{
  // lock all interfaces
  std::unique_lock lock(m_statelock);
  std::unique_lock lock2(m_presentlock);
  std::unique_lock lock3(m_datalock);

  const bool keepRenderer =
      m_configSizeOnly && m_pRenderer && m_pRenderer->ChangePictureSize(*m_pConfigPicture);

  if (keepRenderer)
    CLog::Log(LOGDEBUG, "CRenderManager::Configure - renderer kept for the new picture size");
  else if (m_pRenderer)
  {
    m_pRenderer->PrepareForReconfigure();
    DeleteRenderer();
  }

  if (!m_pRenderer)
  {
    CreateRenderer();
    if (!m_pRenderer)
      return false;
  }

  m_pRenderer->SetVideoSettings(m_playerPort->GetVideoSettings());
  bool result = keepRenderer || m_pRenderer->Configure(*m_pConfigPicture, m_fps, m_orientation);
  if (result)
  {
    CRenderInfo info = m_pRenderer->GetRenderInfo();
    int renderbuffers = info.max_buffer_size;
    m_QueueSize = renderbuffers;
    if (m_NumberBuffers > 0)
      m_QueueSize = std::min(m_NumberBuffers, renderbuffers);

    if(m_QueueSize < 2)
    {
      m_QueueSize = 2;
      CLog::Log(LOGWARNING, "CRenderManager::Configure - queue size too small ({}, {}, {})",
                m_QueueSize, renderbuffers, m_NumberBuffers);
    }

    m_pRenderer->SetBufferSize(m_QueueSize);
    m_pRenderer->Update();

    m_playerPort->UpdateRenderInfo(info);
    m_playerPort->UpdateGuiRender(true);
    m_playerPort->UpdateVideoRender(m_pRenderer->VideoBypassesFramebuffer());

    m_queued.clear();
    m_discard.clear();
    m_free.clear();
    m_presentsource = 0;
    m_presentsourcePast = -1;
    for (int i=1; i < m_QueueSize; i++)
      m_free.push_back(i);

    m_bRenderGUI = true;
    // A display mode is chosen by size too, and another size alone is no reason to change it
    if (!keepRenderer)
      m_bTriggerUpdateResolution = true;
    m_presentstep = PRESENT_IDLE;
    m_presentpts = DVD_NOPTS_VALUE;
    m_lateframes = -1;
    m_presentevent.notifyAll();
    m_renderedDebugOverlay = false;
    m_renderDebug = false;
    m_debugRecorder.Pause();
    m_debugRenderer.SetRecording(false);
    m_debugRenderer.Dispose();
    m_debugFrames = {};
    ResetDebugSamples();
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_overlays.Reset();
    OVERLAY::MarkDirty();
    m_overlays.SetStereoMode(m_picture.stereoMode);

    m_renderState = STATE_CONFIGURED;

    CLog::Log(LOGDEBUG, "CRenderManager::Configure - {}", m_QueueSize);
  }
  else
    m_renderState = STATE_UNCONFIGURED;

  m_pConfigPicture.reset();

  m_stateEvent.Set();
  m_playerPort->VideoParamsChange();
  return result;
}

bool CRenderManager::IsConfigured() const
{
  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_CONFIGURED)
    return true;
  else
    return false;
}

void CRenderManager::ShowVideo(bool enable)
{
  m_showVideo = enable;
  if (!enable)
    DiscardBuffer();
}

void CRenderManager::FrameWait(std::chrono::milliseconds duration)
{
  XbmcThreads::EndTime<> timeout{duration};
  std::unique_lock lock(m_presentlock);
  while(m_presentstep == PRESENT_IDLE && !timeout.IsTimePast())
    m_presentevent.wait(lock, timeout.GetTimeLeft());
}

bool CRenderManager::IsPresenting()
{
  if (!IsConfigured())
    return false;

  std::unique_lock lock(m_presentlock);
  if (!m_presentTimer.IsTimePast())
    return true;
  else
    return false;
}

void CRenderManager::FrameMove()
{
  bool firstFrame = false;
  UpdateResolution();

  {
    std::unique_lock lock(m_statelock);

    if (m_renderState == STATE_UNCONFIGURED)
      return;
    else if (m_renderState == STATE_CONFIGURING)
    {
      lock.unlock();
      if (!Configure())
        return;
      UpdateLatencyTweak();
      firstFrame = true;
      FrameWait(50ms);
    }

    CheckEnableClockSync();
  }
  {
    std::unique_lock lock2(m_presentlock);

    if (m_queued.empty())
    {
      m_presentstep = PRESENT_IDLE;
    }
    else
    {
      m_presentTimer.Set(1000ms);
    }

    if (m_presentstep == PRESENT_READY)
      PrepareNextRender();

    m_debugReady = std::min(m_debugReady, static_cast<int>(m_queued.size()));

    if (m_presentstep == PRESENT_FLIP)
    {
      m_presentstep = PRESENT_FRAME;
      m_recordNewPicture = true;
      if (m_renderDebug)
        m_debugCadence.NewPicture(m_fps, CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS());
      m_presentevent.notifyAll();
    }

    // release all previous
    for (std::deque<int>::iterator it = m_discard.begin(); it != m_discard.end(); )
    {
      // renderer may want to keep the frame for postprocessing
      if (!m_pRenderer->NeedBuffer(*it) || !m_bRenderGUI)
      {
        m_pRenderer->ReleaseBuffer(*it);
        m_overlays.Release(*it);
        m_free.push_back(*it);
        it = m_discard.erase(it);
      }
      else
        ++it;
    }

    m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());
    m_bRenderGUI = true;
  }

  m_playerPort->UpdateGuiRender(IsGuiLayer() || !m_pRenderer->VideoBypassesFramebuffer() ||
                                firstFrame);

  m_debugRecorder.Update();

  // Run libass for the current PTS and cache the output for ConvertLibass
  // to use during the render pass. PrepareOverlays MarkDirty's on libass
  // changes and on PGS/DVB/SPU arrival/disappearance.
  m_overlays.PrepareOverlays(m_presentsource);
}

void CRenderManager::PreInit()
{
  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_UNCONFIGURED)
      return;
  }

  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_PREINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to preinit", __FUNCTION__);
    }
  }

  std::unique_lock lock(m_statelock);

  if (!m_pRenderer)
  {
    CreateRenderer();
  }

  UpdateLatencyTweak();

  m_QueueSize   = 2;
  m_QueueSkip   = 0;
  m_presentstep = PRESENT_IDLE;
  m_bRenderGUI = true;

  m_initEvent.Set();
}

void CRenderManager::UnInit()
{
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_UNINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to uninit", __FUNCTION__);
    }
  }

  std::unique_lock lock(m_statelock);

  m_overlays.UnInit();
  m_debugRecorder.Stop();
  m_debugRenderer.SetRecording(false);
  m_debugRenderer.Dispose();
  m_debugFrames = {};
  ResetDebugSamples();

  m_captureBlit.reset();
  DeleteRenderer();

  m_renderState = STATE_UNCONFIGURED;
  m_picture.Reset();
  m_bRenderGUI = false;

  m_initEvent.Set();
}

bool CRenderManager::Flush(bool wait, bool saveBuffers)
{
  if (!m_pRenderer)
    return true;

  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    CLog::Log(LOGDEBUG, "{} - flushing renderer", __FUNCTION__);

// fix deadlock on Windows only when is enabled 'Sync playback to display'
#ifndef TARGET_WINDOWS
    CSingleExit exitlock(CServiceBroker::GetWinSystem()->GetGfxContext());
#endif

    std::unique_lock lock(m_statelock);
    std::unique_lock lock2(m_presentlock);
    std::unique_lock lock3(m_datalock);

    if (m_pRenderer)
    {
      m_overlays.Flush();
      m_debugRenderer.Flush();
      // The lines are gathered again before the next frame, or it would show none
      m_debugInfoTimer.SetExpired();

      if (!m_pRenderer->Flush(saveBuffers))
      {
        m_queued.clear();
        m_discard.clear();
        m_free.clear();
        m_presentsource = 0;
        m_presentsourcePast = -1;
        m_presentstep = PRESENT_IDLE;
        for (int i = 1; i < m_QueueSize; i++)
          m_free.push_back(i);
      }

      m_flushEvent.Set();
    }
  }
  else
  {
    m_flushEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_FLUSH);
    if (wait)
    {
      if (!m_flushEvent.Wait(1000ms))
      {
        CLog::Log(LOGERROR, "{} - timed out waiting for renderer to flush", __FUNCTION__);
        return false;
      }
      else
        return true;
    }
  }
  return true;
}

void CRenderManager::CreateRenderer()
{
  if (!m_pRenderer)
  {
    CVideoBuffer *buffer = nullptr;
    if (m_pConfigPicture)
      buffer = m_pConfigPicture->videoBuffer;

    auto renderers = VIDEOPLAYER::CRendererFactory::GetRenderers();
    for (auto &id : renderers)
    {
      if (id == "default")
        continue;

      m_pRenderer = VIDEOPLAYER::CRendererFactory::CreateRenderer(id, buffer);
      if (m_pRenderer)
      {
        return;
      }
    }
    m_pRenderer = VIDEOPLAYER::CRendererFactory::CreateRenderer("default", buffer);
  }
}

void CRenderManager::DeleteRenderer()
{
  if (m_pRenderer)
  {
    CLog::Log(LOGDEBUG, "{} - deleting renderer", __FUNCTION__);

    delete m_pRenderer;
    m_pRenderer = NULL;
  }
}

bool CRenderManager::CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED || !m_pRenderer)
    return true;

  return m_pRenderer->CompositeVideoCapture(result);
}

void CRenderManager::ServiceVideoCaptures()
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  const auto requests = captureService->TakeActive(CaptureContent::VIDEO);
  if (requests.empty())
    return;

  // the renderer does not draw video into the framebuffer, so the copy-back
  // below would capture the GUI (if any) instead of the video; fail the request
  if (m_pRenderer->VideoBypassesFramebuffer())
  {
    for (const auto& request : requests)
    {
      CaptureResult result;
      if (m_pRenderer->CaptureVideoFrame(request->spec, result))
        captureService->Complete(request, std::move(result));
      else
        captureService->Fail(request);
    }
    return;
  }

  CRect src;
  CRect dst;
  CRect view;
  m_pRenderer->GetVideoRect(src, dst, view);

  // zoom modes push destRect past the output; the copy is clamped to the
  // visible region, so native-size targets must be sized from it too
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect visible{dst};
  visible.Intersect(
      CRect(0.0f, 0.0f, static_cast<float>(gfx.GetWidth()), static_cast<float>(gfx.GetHeight())));

  if (!m_captureBlit)
    m_captureBlit = CCaptureBlit::Create();

  for (const auto& request : requests)
  {
    const unsigned int width =
        request->spec.width ? request->spec.width : static_cast<unsigned int>(visible.Width());
    const unsigned int height =
        request->spec.height ? request->spec.height : static_cast<unsigned int>(visible.Height());

    CaptureResult result;
    if (m_captureBlit->Blit(visible, width, height, request->spec.format) &&
        m_captureBlit->Read(result))
    {
      result.color = GetOutputColorMetadata(*CServiceBroker::GetWinSystem());
      // the presented PQ is the content's during passthrough, so carry its
      // mastering metadata verbatim: the source peak an SDR tonemap needs.
      // NOTE: m_picture, not m_pConfigPicture, which Configure() has already
      // reset by the time this frame reaches CONFIGURED.
      result.hasDisplayMetadata = m_picture.hasDisplayMetadata;
      result.displayMetadata = m_picture.displayMetadata;
      result.hasLightMetadata = m_picture.hasLightMetadata;
      result.lightMetadata = m_picture.lightMetadata;
      result.content = CaptureContent::VIDEO; // this tap delivers video-only
      captureService->Complete(request, std::move(result));
    }
    else
      captureService->Fail(request);
  }
}

void CRenderManager::SetViewMode(int iViewMode)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->SetViewMode(iViewMode);
  m_playerPort->VideoParamsChange();
}

RESOLUTION CRenderManager::GetResolution()
{
  RESOLUTION res = CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution();

  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_UNCONFIGURED)
    return res;

  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF)
    res = CResolutionUtils::ChooseBestResolution(m_fps, m_picture.iWidth, m_picture.iHeight,
                                                 !m_picture.stereoMode.empty());

  return res;
}

void CRenderManager::Render(bool clear, DWORD flags, DWORD alpha, bool gui)
{
  // For the debug recorder: how long the call takes in the GUI pass, and how long of that it waits
  // at its end to get the graphics context back, which exitLock releases meanwhile. Destroyed in
  // reverse order, releaseMark notes the time just before exitLock takes the context back, and
  // recordCall adds both once it has.
  struct RecordCall
  {
    std::chrono::steady_clock::time_point start;
    std::chrono::steady_clock::time_point released;
    bool active;
    ~RecordCall()
    {
      if (auto* record = KODI::DEBUG_FRAME_TIME::Recording(); record && active)
      {
        const auto now = std::chrono::steady_clock::now();
        record->renderManager += now - start;
        record->relock += now - released;
      }
    }
  };
  struct ReleaseMark
  {
    std::chrono::steady_clock::time_point& released;
    ~ReleaseMark() { released = std::chrono::steady_clock::now(); }
  };
  RecordCall recordCall{std::chrono::steady_clock::now(), {}, gui};
  CSingleExit exitLock(CServiceBroker::GetWinSystem()->GetGfxContext());
  const ReleaseMark releaseMark{recordCall.released};

  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_CONFIGURED)
      return;
  }

  if (!gui && m_pRenderer->IsGuiLayer())
    return;

  bool presented = false;
  if (!gui || m_pRenderer->IsGuiLayer())
  {
    const auto videoStart = std::chrono::steady_clock::now();
    SPresent& m = m_Queue[m_presentsource];

    m_pRenderer->SetFrameContentRect(m.contentRect);

    if( m.presentmethod == PRESENT_METHOD_BOB )
      PresentFields(clear, flags, alpha);
    else if( m.presentmethod == PRESENT_METHOD_BLEND )
      PresentBlend(clear, flags, alpha);
    else
      PresentSingle(clear, flags, alpha);

    presented = true;
    if (auto* record = KODI::DEBUG_FRAME_TIME::Recording())
      record->video += std::chrono::steady_clock::now() - videoStart;
  }

  // the just-presented region is video-only: OSD, GUI and subtitles come later
  if (presented)
    ServiceVideoCaptures();

  if (presented && !gui)
  {
    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    m_overlays.SetVideoRect(src, dst, view);
    m_overlays.RenderHDROverlays(m_presentsource);
  }

  if (gui)
  {
    if (!m_pRenderer->IsGuiLayer())
      m_pRenderer->Update();

    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    m_overlays.SetVideoRect(src, dst, view);
    const auto subtitlesStart = std::chrono::steady_clock::now();
    m_overlays.Render(m_presentsource);
    if (auto* record = KODI::DEBUG_FRAME_TIME::Recording())
      record->subtitles += std::chrono::steady_clock::now() - subtitlesStart;

    if (m_renderDebug)
    {
      const auto debugStart = std::chrono::steady_clock::now();
      const auto debugCpuStart = KODI::DEBUG_FRAME_TIME::ThreadCpuTime();
      // Gathered four times a second, in step with the frame size graph, which updates at most
      // that often. In between, the last text is drawn again.
      if (m_debugInfoTimer.IsTimePast())
      {
        m_debugInfoTimer.Set(250ms);
        UpdateDebugMedia();
        // The Video Debug Info has nothing to record
        if (!m_renderDebugVideo)
          UpdateRecording();
        using KODI::DEBUG_FRAME_TIME::FrameRecord;
        FrameRecord* record = KODI::DEBUG_FRAME_TIME::Recording();
        auto partStart = std::chrono::steady_clock::now();
        // Adds the time since the last part's end to \p part when recording
        const auto timePart = [&](std::chrono::nanoseconds FrameRecord::* part)
        {
          const auto now = std::chrono::steady_clock::now();
          if (record)
            record->*part += now - partStart;
          partStart = now;
        };
        if (m_renderDebugVideo)
        {
          DEBUG_INFO_VIDEO video = m_pRenderer->GetDebugInfo(m_presentsource);
          DEBUG_INFO_RENDER render = CServiceBroker::GetWinSystem()->GetDebugInfo();
          timePart(&FrameRecord::gatherPlayer);

          m_debugRenderer.SetInfo(video, render);
          timePart(&FrameRecord::gatherLines);
        }
        else
        {
          DEBUG_INFO_PLAYER info;

          m_playerPort->GetDebugInfo(info);

          // The Video Debug Info's lines, if they are shown with the player's
          constexpr unsigned int RENDERER_LINE = 12;
          if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoDebugLines &
              (1u << RENDERER_LINE))
          {
            const DEBUG_INFO_VIDEO video = m_pRenderer->GetDebugInfo(m_presentsource);
            const DEBUG_INFO_RENDER render = CServiceBroker::GetWinSystem()->GetDebugInfo();
            for (const std::string& line :
                 {video.videoSource, video.metaPrim, video.metaLight, video.shader, video.render,
                  render.renderFlags, render.videoOutput})
            {
              if (!line.empty())
                info.renderer += (info.renderer.empty() ? "" : "\n") + line;
            }
          }

          double refreshrate, clockspeed;
          int missedvblanks;
          info.vsync = StringUtils::Format("VSyncOff: {:.1f} latency: {:.3f}  ",
                                           m_clockSync.m_syncOffset / 1000,
                                           DVD_TIME_TO_MSEC(m_displayLatency) / 1000.0f);
          if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
          {
            info.vsync += StringUtils::Format("VSync: refresh:{:.3f} missed:{} speed:{:.3f}%",
                                              refreshrate, missedvblanks, clockspeed * 100);
            info.vsyncState.refreshRate = refreshrate;
            info.vsyncState.clockSpeed = clockspeed;
            info.vsyncState.missed = missedvblanks;
          }

          DEBUG_INFO_VSYNC& vsync = info.vsyncState;
          if (m_clockSync.m_enabled)
            vsync.offsetMs = static_cast<float>(m_clockSync.m_syncOffset / 1000);
          if (const float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS(); fps > 0)
            vsync.refreshMs = 1000.0f / fps;
          vsync.latencyMs = static_cast<float>(m_displayLatency / DVD_TIME_BASE * 1000);

          // Fed in FrameMove(), which runs on the render thread too
          info.cadence = m_debugCadence.GetSummary();
          info.cadenceState = m_debugCadence.GetState();
          info.pictures = m_debugCadence.TakePictures();
          info.maxReadyPictures = m_QueueSize;
          info.readyPictures = std::min(std::exchange(m_debugReady, INT_MAX), m_QueueSize);
          info.playback = m_debugPlayback;

          if (info.sourceBytes > 0)
          {
            m_debugNetwork.Update(info.sourceBytes, info.sourceTimedBytes, info.sourceReadTime,
                                  info.sourceIdle, info.fileRate);
            info.network = m_debugNetwork.GetSummary();
            info.networkState = m_debugNetwork.GetState();
          }
          else
            m_debugNetwork.Reset();

          timePart(&FrameRecord::gatherPlayer);

          if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoDebugGraph)
            m_playerPort->GetDebugFrames(m_debugFrames);
          timePart(&FrameRecord::gatherFrames);
          m_debugRenderer.SetInfo(info, m_debugFrames);
          timePart(&FrameRecord::gatherLines);
          if (const auto now = std::chrono::steady_clock::now();
              m_debugRecorder.IsRecording() && now >= m_nextRecordSecond)
          {
            m_nextRecordSecond = KODI::DEBUG_INTERVAL::Next(m_nextRecordSecond, now, 1s);
            AddRecordedSecond(info);
            timePart(&FrameRecord::gatherSecond);
          }
        }
        if (record)
          record->gather = std::chrono::steady_clock::now() - debugStart;
      }

      m_debugRenderer.Render(src, dst, view);
      const auto debugTime = std::chrono::steady_clock::now() - debugStart;
      m_debugRenderer.AddOverlayTime(debugTime,
                                     KODI::DEBUG_FRAME_TIME::ThreadCpuTime() - debugCpuStart);
      if (auto* record = KODI::DEBUG_FRAME_TIME::Recording())
      {
        record->overlay += debugTime;
        m_debugRenderer.FillRecord(*record);
      }

      m_debugTimer.Set(1000ms);
      m_renderedDebugOverlay = true;
    }
  }

  const SPresent& m = m_Queue[m_presentsource];

  {
    std::unique_lock lock(m_presentlock);

    if (auto* record = KODI::DEBUG_FRAME_TIME::Recording(); record && gui)
    {
      // 3D videos are rendered once per eye, of which the first one takes the flag
      record->newPicture |= std::exchange(m_recordNewPicture, false);
      record->pts = m.pts / DVD_TIME_BASE;
      record->lateMs = m_recordLateMs;
      record->skipped = m_QueueSkip;
      record->lateFrames = m_lateframes;
      record->queued = static_cast<int>(m_queued.size());
      double refreshrate = 0.0;
      double clockspeed = 0.0;
      if (m_dvdClock.GetClockInfo(record->missedVblanks, clockspeed, refreshrate))
        record->clockSpeed = clockspeed * 100;
    }

    if (m_presentstep == PRESENT_FRAME)
    {
      if (m.presentmethod == PRESENT_METHOD_BOB)
        m_presentstep = PRESENT_FRAME2;
      else
        m_presentstep = PRESENT_IDLE;
    }
    else if (m_presentstep == PRESENT_FRAME2)
      m_presentstep = PRESENT_IDLE;

    if (m_presentstep == PRESENT_IDLE)
    {
      if (!m_queued.empty())
        m_presentstep = PRESENT_READY;
    }

    m_presentevent.notifyAll();
  }
}

bool CRenderManager::IsGuiLayer()
{
  {
    std::unique_lock lock(m_statelock);

    if (!m_pRenderer)
      return false;

    if ((m_pRenderer->IsGuiLayer() && IsPresenting()) || m_renderedDebugOverlay ||
        m_overlays.HasVisibleOverlay(m_presentsource))
      return true;

    if (m_renderDebug && m_debugTimer.IsTimePast())
      return true;
  }
  return false;
}

/* simple present method */
void CRenderManager::PresentSingle(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if (m.presentfield == FS_BOT)
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT, alpha);
  else if (m.presentfield == FS_TOP)
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP, alpha);
  else
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags, alpha);
}

/* new simpler method of handling interlaced material, *
 * we just render the two fields right after each other */
void CRenderManager::PresentFields(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if(m_presentstep == PRESENT_FRAME)
  {
    if( m.presentfield == FS_BOT)
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_FIELD0, alpha);
    else
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_FIELD0, alpha);
  }
  else
  {
    if( m.presentfield == FS_TOP)
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_FIELD1, alpha);
    else
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_FIELD1, alpha);
  }
}

void CRenderManager::PresentBlend(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if( m.presentfield == FS_BOT )
  {
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_NOOSD, alpha);
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, false, flags | RENDER_FLAG_TOP, alpha / 2);
  }
  else
  {
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_NOOSD, alpha);
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, false, flags | RENDER_FLAG_BOT, alpha / 2);
  }
}

void CRenderManager::UpdateLatencyTweak()
{
  float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const bool isHDREnabled = CServiceBroker::GetWinSystem()->GetOSHDRStatus() == HDR_STATUS::HDR_ON;

  float refresh = fps;
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution() == RES_WINDOW)
    refresh = 0; // No idea about refresh rate when windowed, just get the default latency
  m_latencyTweak = static_cast<double>(
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->GetLatencyTweak(refresh,
                                                                                     isHDREnabled));
}

void CRenderManager::UpdateResolution()
{
  if (m_bTriggerUpdateResolution)
  {
    if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() && CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot())
    {
      if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF && m_fps > 0.0f)
      {
        RESOLUTION res = CResolutionUtils::ChooseBestResolution(
            m_fps, m_picture.iWidth, m_picture.iHeight, !m_picture.stereoMode.empty());
        CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(res, false);
        UpdateLatencyTweak();
        if (m_pRenderer)
          m_pRenderer->Update();
      }
      m_bTriggerUpdateResolution = false;
      m_playerPort->VideoParamsChange();
    }
  }
}

void CRenderManager::TriggerUpdateResolution(float fps, int width, int height, std::string &stereomode)
{
  if (width)
  {
    m_fps = fps;
    m_picture.iWidth = width;
    m_picture.iHeight = height;
    m_picture.stereoMode = stereomode;
  }
  m_bTriggerUpdateResolution = true;
}

void CRenderManager::ToggleDebug()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
  {
    m_debugRenderer.Initialize();
    // It may have been last shown with another file
    ResetDebugSamples();
  }
  else
  {
    m_debugRecorder.Pause();
    m_debugRenderer.SetRecording(false);
    m_debugRenderer.Dispose();
    m_debugFrames = {};
  }

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_debugInfoTimer.SetExpired();
  m_renderDebugVideo = false;
}

void CRenderManager::ToggleDebugVideo()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
  {
    m_debugRenderer.Initialize();
    // It may have been last shown with another file
    ResetDebugSamples();
  }
  else
  {
    m_debugRecorder.Pause();
    m_debugRenderer.SetRecording(false);
    m_debugRenderer.Dispose();
    m_debugFrames = {};
  }

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_debugInfoTimer.SetExpired();
  m_renderDebugVideo = true;
}

void CRenderManager::ResetDebugSamples()
{
  m_debugNetwork.Reset();
  m_debugCadence.Reset();
  m_debugReady = INT_MAX;
}

void CRenderManager::UpdateDebugMedia()
{
  auto [path, playback] = m_playerPort->GetDebugMedia();
  if (path == m_debugMediaPath && playback == m_debugPlayback)
    return;

  // The renderer and the overlay stay for the next video if it looks the same. Its recording
  // starts once its stream is open, as the path is empty until then.
  m_debugMediaPath = std::move(path);
  m_debugPlayback = playback;
  ResetDebugSamples();
  m_debugRecorder.Stop();
  m_debugRenderer.SetRecording(false);
}

void CRenderManager::UpdateRecording()
{
  const auto& advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (!advancedSettings->m_videoDebugRecord)
  {
    if (m_debugRecorder.IsRecording())
    {
      m_debugRecorder.Pause();
      m_debugRenderer.SetRecording(false);
    }
    return;
  }

  const std::string settings = StringUtils::Format(
      "settings: lines={:#x} graph={} scale={} mode={} height={}% frametypes={} audio={} "
      "cpugraph={} ram={} frametimegraph={} syncgraph={} networkgraph={} buffergraph={} "
      "picturegraph={} threadgraph={} alarm={} threads={} cores={} "
      "system={} "
      "frames={} "
      "textsize={}% "
      "textpos={} hidelines={} verdictproblems={} graphicssize={}% graphicspos={} "
      "graphicspixels={} graphicsminutes={}",
      advancedSettings->m_videoDebugLines, advancedSettings->m_videoDebugGraph.load(),
      advancedSettings->m_videoDebugGraphLogScale ? "log" : "lin",
      advancedSettings->m_videoDebugGraphSweep ? "sweep" : "scroll",
      advancedSettings->m_videoDebugGraphHeight,
      advancedSettings->m_videoDebugGraphFrameTypes.load(),
      advancedSettings->m_videoDebugGraphAudio.load(), advancedSettings->m_videoDebugThreadsGraph,
      advancedSettings->m_videoDebugCpuGraphMemory, advancedSettings->m_videoDebugSystemGraph,
      advancedSettings->m_videoDebugSyncGraph, advancedSettings->m_videoDebugNetworkGraph,
      advancedSettings->m_videoDebugBufferGraph, advancedSettings->m_videoDebugPictureGraph,
      advancedSettings->m_videoDebugThreadGraph, advancedSettings->m_videoDebugAlarm,
      advancedSettings->m_videoDebugThreads, advancedSettings->m_videoDebugThreadsCores,
      advancedSettings->m_videoDebugSystem, advancedSettings->m_videoDebugFrames,
      advancedSettings->m_videoDebugTextSize, advancedSettings->m_videoDebugTextPosition,
      advancedSettings->m_videoDebugHideLines, advancedSettings->m_videoDebugVerdictProblems,
      advancedSettings->m_videoDebugGraphicsSize, advancedSettings->m_videoDebugGraphicsPosition,
      advancedSettings->m_videoDebugGraphicsPixels, advancedSettings->m_videoDebugGraphicsMinutes);

  if (m_debugMediaPath.empty())
    return;

  if (!m_debugRecorder.IsRecording())
  {
    // Only the name, as an address can hold access tokens
    std::string file = m_debugMediaPath;
    if (URIUtils::IsStack(file))
      file = XFILE::CStackDirectory::GetFirstStackedFile(file);
    auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
    auto& data = CServiceBroker::GetDataCacheCore();
    const DEBUG_INFO_VIDEO video = m_pRenderer->GetDebugInfo(m_presentsource);
    const DEBUG_INFO_RENDER render = CServiceBroker::GetWinSystem()->GetDebugInfo();
    std::vector<std::string> header = {
        StringUtils::Format("device={} {}, Kodi {}", CSysInfo::GetManufacturerName(),
                            CSysInfo::GetModelName(), CSysInfo::GetVersion()),
        StringUtils::Format("gui={}x{} refresh={:.3f} budget={:.1f}ms", gfx.GetWidth(),
                            gfx.GetHeight(), gfx.GetFPS(),
                            gfx.GetFPS() > 0.0f ? 1000.0f / gfx.GetFPS() : 0.0f),
        StringUtils::Format("video={}x{} {:.3f}fps decoder={} hw={} deint={} format={}",
                            data.GetVideoWidth(), data.GetVideoHeight(), data.GetVideoFps(),
                            data.GetVideoDecoderName(), data.IsVideoHwDecoder(),
                            data.GetVideoDeintMethod(), data.GetVideoPixelFormat()),
        "file=" + CURL(file).GetFileNameWithoutPath()};
    for (const std::string& line :
         {video.videoSource, video.metaPrim, video.metaLight, video.shader, video.render,
          render.renderFlags, render.videoOutput})
    {
      if (!line.empty())
        header.push_back(CDebugRenderer::StripAss(line));
    }
    header.push_back(settings);
    // The header of a recording that goes on has the settings from its start
    if (m_debugRecorder.Start(m_debugMediaPath, header) && settings != m_recordSettings)
      m_debugRecorder.AddNote(settings);
    m_debugRenderer.SetRecording(true);
    m_nextRecordSecond = {};
    m_recordSettings = settings;
  }
  else if (settings != m_recordSettings)
  {
    m_debugRecorder.AddNote(settings);
    m_recordSettings = settings;
  }
}

std::string CRenderManager::RecordedWindows()
{
  // What the GUI shows besides the video, which costs render time of its own
  auto* gui = CServiceBroker::GetGUI();
  if (!gui)
    return "gui=";
  const CGUIWindowManager& windows = gui->GetWindowManager();
  const int dialog = windows.GetTopmostDialog();
  const int modal = windows.GetTopmostModalDialog();
  // Windows without a name in the translator, e.g. from add-ons, are written as their number
  const auto name = [](int id)
  {
    const std::string translated = CWindowTranslator::TranslateWindow(id);
    return translated.empty() ? std::to_string(id) : translated;
  };
  std::string text = "gui=" + name(windows.GetActiveWindow());
  if (dialog != WINDOW_INVALID)
    text += " dialog=" + name(dialog);
  if (modal != WINDOW_INVALID && modal != dialog)
    text += " modal=" + name(modal);
  return text;
}

void CRenderManager::AddRecordedSecond(const DEBUG_INFO_PLAYER& info)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  auto& data = CServiceBroker::GetDataCacheCore();
  std::vector<std::string> values = {
      StringUtils::Format("refresh={:.3f}", gfx.GetFPS()),
      StringUtils::Format("video={}x{}@{:.3f}", data.GetVideoWidth(), data.GetVideoHeight(),
                          data.GetVideoFps()),
      StringUtils::Format("cache={:.1f}MB/{:.0f}%/{:.1f}s",
                          static_cast<double>(info.cacheBytes) / (1024 * 1024),
                          info.cacheLevel * 100, info.cacheTime),
      StringUtils::Format("read={:.1f}Mb/s", static_cast<double>(info.readRate) * 8 / 1e6),
      StringUtils::Format(
          "avsync={}ms/{} corrections",
          info.audioSync.errorMs ? StringUtils::Format("{:+.1f}", *info.audioSync.errorMs) : "-",
          info.audioSync.corrections),
      RecordedWindows(),
      "audio=" + info.audio,
      "vq=" + info.video,
      info.player,
      CDebugRenderer::StripAss(info.vsync)};
  const auto& overlay = m_debugRenderer.GetRecordValues();
  values.insert(values.end(), overlay.begin(), overlay.end());

  CDebugSession::Second second = m_debugRenderer.GetRecordSecond();
  second.dropped = info.decoderState.dropped;
  second.offPattern = info.cadenceState.offPattern;
  second.corrections = info.audioSync.corrections;
  second.seeks = info.seeks;
  second.seekMs = info.seekMs;
  second.seeking =
      info.seeking || info.trickSeeks != std::exchange(m_recordTrickSeeks, info.trickSeeks);
  second.sourceEnd = info.sourceEnd;
  second.cached = info.networkState.cached;
  second.cacheLevel = info.cacheLevel;
  second.cacheTime = info.cacheTime;
  second.networkRate = info.networkState.rate;
  second.fileRate = info.networkState.fileRate;
  second.videoRate = data.GetVideoLiveBitRate();
  second.syncErrorMs = info.audioSync.errorMs;
  second.correctedMs = info.audioSync.correctedMs;
  m_debugRecorder.AddSecond(values, second);
}

void CRenderManager::SetSubtitleVerticalPosition(int value, bool save)
{
  m_overlays.SetSubtitleVerticalPosition(value, save);
}

bool CRenderManager::AddVideoPicture(const VideoPicture& picture, volatile std::atomic_bool& bStop, EINTERLACEMETHOD deintMethod, bool wait)
{
  std::unique_lock lock(m_presentlock);

  if (m_free.empty())
    return false;

  int index = m_free.front();

  {
    std::unique_lock lock(m_datalock);
    if (!m_pRenderer)
      return false;

    m_pRenderer->AddVideoPicture(picture, index);
  }


  // set fieldsync if picture is interlaced
  EFIELDSYNC displayField = FS_NONE;
  if (picture.iFlags & DVP_FLAG_INTERLACED)
  {
    if (deintMethod != EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE)
    {
      if (picture.iFlags & DVP_FLAG_TOP_FIELD_FIRST)
        displayField = FS_TOP;
      else
        displayField = FS_BOT;
    }
  }

  EPRESENTMETHOD presentmethod = PRESENT_METHOD_SINGLE;
  if (deintMethod == VS_INTERLACEMETHOD_NONE)
  {
    presentmethod = PRESENT_METHOD_SINGLE;
    displayField = FS_NONE;
  }
  else
  {
    if (displayField == FS_NONE)
      presentmethod = PRESENT_METHOD_SINGLE;
    else
    {
      if (deintMethod == VS_INTERLACEMETHOD_RENDER_BLEND)
        presentmethod = PRESENT_METHOD_BLEND;
      else if (deintMethod == VS_INTERLACEMETHOD_RENDER_BOB)
        presentmethod = PRESENT_METHOD_BOB;
      else
      {
        if (!m_pRenderer->WantsDoublePass())
          presentmethod = PRESENT_METHOD_SINGLE;
        else
          presentmethod = PRESENT_METHOD_BOB;
      }
    }
  }


  SPresent& m = m_Queue[index];
  m.presentfield = displayField;
  m.presentmethod = presentmethod;
  m.pts = picture.pts;
  m.contentRect = picture.contentRect;
  m_queued.push_back(m_free.front());
  m_free.pop_front();
  m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());

  // signal to any waiters to check state
  if (m_presentstep == PRESENT_IDLE)
  {
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  if (wait)
  {
    m_forceNext = true;
    XbmcThreads::EndTime<> endtime(200ms);
    while (m_presentstep == PRESENT_READY)
    {
      m_presentevent.wait(lock, 20ms);
      if(endtime.IsTimePast() || bStop)
      {
        if (!bStop)
        {
          CLog::Log(LOGWARNING, "CRenderManager::AddVideoPicture - timeout waiting for render");
        }
        break;
      }
    }
    m_forceNext = false;
  }

  return true;
}

void CRenderManager::AddOverlay(std::shared_ptr<CDVDOverlay> o, double pts)
{
  int idx;
  {
    std::unique_lock lock(m_presentlock);
    if (m_free.empty())
      return;
    idx = m_free.front();
  }
  std::unique_lock lock(m_datalock);
  m_overlays.AddOverlay(std::move(o), pts, idx);
}

bool CRenderManager::Supports(ERENDERFEATURE feature) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(feature);
  else
    return false;
}

bool CRenderManager::Supports(ESCALINGMETHOD method) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(method);
  else
    return false;
}

int CRenderManager::WaitForBuffer(volatile std::atomic_bool& bStop,
                                  std::chrono::milliseconds timeout)
{
  std::unique_lock lock(m_presentlock);

  // check if gui is active and discard buffer if not
  // this keeps videoplayer going
  if (!m_bRenderGUI || !g_application.GetRenderGUI())
  {
    m_bRenderGUI = false;
    double presenttime = 0;
    double clock = m_dvdClock.GetClock();
    if (!m_queued.empty())
    {
      int idx = m_queued.front();
      presenttime = m_Queue[idx].pts;
    }
    else
      presenttime = clock + 0.02;

    auto sleeptime = std::chrono::milliseconds(static_cast<int>((presenttime - clock) * 1000));
    if (sleeptime < 0ms)
      sleeptime = 0ms;
    sleeptime = std::min(sleeptime, 20ms);
    m_presentevent.wait(lock, sleeptime);
    DiscardBuffer();
    return 0;
  }

  XbmcThreads::EndTime<> endtime{timeout};
  while(m_free.empty())
  {
    m_presentevent.wait(lock, std::min(50ms, timeout));
    if (endtime.IsTimePast() || bStop)
    {
      return -1;
    }
  }

  // make sure overlay buffer is released, this won't happen on AddOverlay
  m_overlays.Release(m_free.front());

  // return buffer level
  return m_queued.size() + m_discard.size();
}

void CRenderManager::PrepareNextRender()
{
  if (m_queued.empty())
  {
    CLog::Log(LOGERROR, "CRenderManager::PrepareNextRender - asked to prepare with nothing available");
    m_presentstep = PRESENT_IDLE;
    m_presentevent.notifyAll();
    return;
  }

  if (!m_showVideo && !m_forceNext)
    return;

  const double frameOnScreen = m_dvdClock.GetClock();
  const double frametime =
      1.0 / static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()) *
      DVD_TIME_BASE;

  m_displayLatency = DVD_MSEC_TO_TIME(
      m_latencyTweak +
      static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetDisplayLatency()) -
      m_videoDelay -
      static_cast<double>(CServiceBroker::GetWinSystem()->GetFrameLatencyAdjustment()));

  // While the clock is paused, frameOnScreen does not advance, so adding the display
  // latency would pick a frame ahead of the one actually shown. That only holds for
  // renderers that draw the video into our framebuffer and re-pick every refresh.
  // Renderers that hand frames to a hardware plane queue (VideoBypassesFramebuffer)
  // cannot take a released frame back: frames released without the latency during an
  // internal pause (caching, display reset) keep that lead and video stays ahead of audio.
  const bool clockPaused = m_dvdClock.IsPaused();
  const bool isPaused = clockPaused && !(m_pRenderer && m_pRenderer->VideoBypassesFramebuffer());
  double renderPts = frameOnScreen;
  if (!isPaused)
    renderPts += m_displayLatency;

  // GetClockSpeed() keeps the last speed while paused, so check the clock itself;
  // isPaused is always false for renderers that bypass the framebuffer.
  const double nextFramePts =
      (!clockPaused && m_dvdClock.GetClockSpeed() < 0) ? renderPts : m_Queue[m_queued.front()].pts;

  if (m_clockSync.m_enabled)
  {
    // The phase wraps at a refresh, so take each reading next to the last offset. The running
    // average only stands in for the first one, as it never settles if the readings are spread.
    const double phase{m_clockSync.m_hasOffset || m_clockSync.m_errCount == 0
                           ? m_clockSync.m_syncOffset
                           : m_clockSync.m_error / m_clockSync.m_errCount};
    m_clockSync.m_error += phase + std::remainder(renderPts - nextFramePts - phase, frametime);
    m_clockSync.m_errCount ++;
    if (m_clockSync.m_errCount > 30)
    {
      double average = m_clockSync.m_error / m_clockSync.m_errCount;
      // Leave a margin, so jitter around half a refresh doesn't switch the refresh back and forth
      if (std::abs(average) > 0.6 * frametime)
        average = std::remainder(average, frametime);
      m_clockSync.m_syncOffset = average;
      m_clockSync.m_hasOffset = true;
      m_clockSync.m_error = 0;
      m_clockSync.m_errCount = 0;

      m_dvdClock.SetVsyncAdjust(-average);
    }
    if (!isPaused)
      renderPts += frametime / 2 - m_clockSync.m_syncOffset;
  }
  else
  {
    m_dvdClock.SetVsyncAdjust(0);
  }

  CLog::LogFC(LOGDEBUG, LOGAVTIMING,
              "frameOnScreen: {:f} renderPts: {:f} nextFramePts: {:f} -> diff: {:f}  render: {} "
              "forceNext: {}",
              frameOnScreen, renderPts, nextFramePts, (renderPts - nextFramePts),
              renderPts >= nextFramePts, m_forceNext);

  // With clock sync, renderPts already selects the refresh nearest to the picture's pts. Taking
  // the picture one refresh earlier is only right if it is blended with the previous one.
  const bool allowEarly = !m_clockSync.m_enabled ||
                          (m_pRenderer && m_pRenderer->Supports(RENDERFEATURE_FRAME_BLENDING));

  bool combined = false;
  if (m_presentsourcePast >= 0)
  {
    m_discard.push_back(m_presentsourcePast);
    m_presentsourcePast = -1;
    combined = true;
  }

  if (renderPts >= nextFramePts || m_forceNext)
  {
    // see if any future queued frames are already due
    auto iter = m_queued.begin();
    int idx = *iter;
    ++iter;
    while (iter != m_queued.end())
    {
      // the slot for rendering in time is [pts .. (pts +  x * frametime)]
      // renderer/drivers have internal queues, being slightly late here does not mean that
      // we are really late. The likelihood that we recover decreases the greater m_lateframes
      // get. Skipping a frame is easier than having decoder dropping one (lateframes > 10)
      double x = (m_lateframes <= 6) ? 0.98 : 0;
      if (renderPts < m_Queue[*iter].pts + x * frametime)
        break;
      idx = *iter;
      ++iter;
    }

    // skip late frames
    while (m_queued.front() != idx)
    {
      if (m_presentsourcePast >= 0)
      {
        m_discard.push_back(m_presentsourcePast);
        m_QueueSkip++;
      }
      m_presentsourcePast = m_queued.front();
      m_queued.pop_front();
    }

    m_recordLateMs = (renderPts - m_Queue[idx].pts) / 1000.0;
    const int lateframes = static_cast<int>((renderPts - m_Queue[idx].pts) *
                                            static_cast<double>(m_fps / DVD_TIME_BASE));
    if (lateframes)
      m_lateframes += lateframes;
    else
      m_lateframes = 0;

    m_presentstep = PRESENT_FLIP;
    m_discard.push_back(m_presentsource);
    m_presentsource = idx;
    m_queued.pop_front();
    m_presentpts = m_Queue[idx].pts - m_displayLatency;
    m_presentevent.notifyAll();

    m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());
  }
  else if (!combined && allowEarly && renderPts > (nextFramePts - frametime))
  {
    m_lateframes = 0;
    m_presentstep = PRESENT_FLIP;
    m_presentsourcePast = m_presentsource;
    m_presentsource = m_queued.front();
    m_queued.pop_front();
    m_presentpts = m_Queue[m_presentsource].pts - m_displayLatency - frametime / 2;
    m_recordLateMs = (renderPts - m_Queue[m_presentsource].pts) / 1000.0;
    m_presentevent.notifyAll();
  }
}

void CRenderManager::DiscardBuffer()
{
  std::unique_lock lock2(m_presentlock);

  while(!m_queued.empty())
  {
    m_discard.push_back(m_queued.front());
    m_queued.pop_front();
  }

  if(m_presentstep == PRESENT_READY)
    m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();
}

bool CRenderManager::GetStats(int &lateframes, double &pts, int &queued, int &discard)
{
  std::unique_lock lock(m_presentlock);
  lateframes = m_lateframes / 10;
  pts = m_presentpts;
  queued = m_queued.size();
  discard  = m_discard.size();
  return true;
}

void CRenderManager::CheckEnableClockSync()
{
  // refresh rate can be a multiple of video fps
  double diff = 1.0;

  if (m_fps != 0)
  {
    double fps = static_cast<double>(m_fps);
    double refreshrate, clockspeed;
    int missedvblanks;
    if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
    {
      fps *= clockspeed;
    }

    diff = static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()) / fps;
    if (diff < 1.0)
      diff = 1.0 / diff;

    // Calculate distance from nearest integer proportion
    diff = std::abs(std::round(diff) - diff);
  }

  if (diff < 0.0005)
  {
    m_clockSync.m_enabled = true;
  }
  else
  {
    m_clockSync.m_enabled = false;
    m_dvdClock.SetVsyncAdjust(0);
  }

  m_playerPort->UpdateClockSync(m_clockSync.m_enabled);
}
