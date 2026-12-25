/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPageVideo.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/VideoLayerBridgeDRMPRIME.h"
#include "utils/log.h"
#include "web/WebLayers.h"
#include "web/wayland/WebVideoServer.h"
#include "windowing/WinSystem.h"
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"

#include <mutex>

using namespace KODI::WEB;
using namespace KODI::WINDOWING::GBM;

namespace
{

float DisplayAspect(const VideoPicture& picture)
{
  if (picture.iDisplayHeight == 0)
    return 0.0f;
  return static_cast<float>(picture.iDisplayWidth) / static_cast<float>(picture.iDisplayHeight);
}

bool PlayerRendersVideo()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsRenderingVideo();
}

} // unnamed namespace

//! Places the video plane through the page; the renderer's calls come on the render thread.
class CWebPageVideo::CBridge : public CVideoLayerBridgeDRMPRIME
{
public:
  using CVideoLayerBridgeDRMPRIME::CVideoLayerBridgeDRMPRIME;

  void Place(const CRect& pageRect, const CSize& pageSize, const CRect& videoRect)
  {
    m_pageRect = pageRect;
    m_pageSize = pageSize;
    m_videoRect = videoRect;
  }

  void SetVideoPlane(CVideoBufferDRMPRIME* buffer, const CRect& destRect) override
  {
    m_videoAspect = DisplayAspect(buffer->GetPicture());
    CVideoLayerBridgeDRMPRIME::SetVideoPlane(buffer, Destination(destRect));
  }

  void UpdateVideoPlane(const CRect& destRect) override
  {
    CVideoLayerBridgeDRMPRIME::UpdateVideoPlane(Destination(destRect));
  }

private:
  bool FallsBackToGL() const override { return false; }

  // the page lays out its video, so the renderer's own placement holds only for a page not placed
  CRect Destination(const CRect& destRect) const
  {
    if (m_pageRect.IsEmpty())
      return destRect;
    return CoverPlanePixels(
        PlaceWebLayers(m_pageRect, m_pageSize, m_videoRect, m_videoAspect).video);
  }

  CRect m_pageRect;
  CSize m_pageSize;
  CRect m_videoRect;
  float m_videoAspect{0.0f};
};

CWebPageVideo::CWebPageVideo() = default;

CWebPageVideo::~CWebPageVideo() = default;

// Kodi's own player let go of the layer once its renderer is gone and a page flip dropped its bridge
bool CWebPageVideo::TakeVideoLayer()
{
  if (!m_frameDue)
    return false;

  auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  const auto drm = gbm ? std::dynamic_pointer_cast<CDRMAtomic>(gbm->GetDrm()) : nullptr;
  if (!drm || gbm->GetVideoLayerBridge() || PlayerRendersVideo())
    return false;

  m_bridge = std::make_shared<CBridge>(drm);
  gbm->RegisterVideoLayerBridge(m_bridge);
  m_clock.SetSpeed(DVD_PLAYSPEED_NORMAL);
  m_clock.Discontinuity(0.0);
  m_renderManager.PreInit();
  m_renderManager.ShowVideo(true);
  m_taken = true;
  CLog::Log(LOGINFO, "CWebPageVideo: the video of the page takes Kodi's video layer");
  return true;
}

void CWebPageVideo::AddFrame(CVideoBuffer* frame, const WebVideoFormat& format)
{
  if (m_stop || !m_taken)
  {
    m_frameDue = !m_stop;
    frame->Release();
    return;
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
  {
    std::unique_lock lock(m_section);
    m_picture = WebVideoPicture{picture.iWidth, picture.iHeight, DisplayAspect(picture)};
  }

  // without a frame rate, the render manager leaves the display mode Kodi's own player chose
  if (!m_renderManager.Configure(picture, 0.0f, 0, VIDEO_FRAMES_HELD))
  {
    CLog::Log(LOGERROR, "CWebPageVideo: no renderer for frames of {}x{}", picture.iWidth,
              picture.iHeight);
    return;
  }

  if (!m_renderManager.AddVideoPicture(picture, m_stop, VS_INTERLACEMETHOD_NONE, false))
    CLog::Log(LOGDEBUG, "CWebPageVideo: frame dropped, no free render buffer");
}

void CWebPageVideo::SetVideoRect(const CRect& rect)
{
  std::unique_lock lock(m_section);
  m_videoRect = rect;
}

void CWebPageVideo::Clear()
{
  m_clear = true;
}

void CWebPageVideo::FrameMove(const CRect& pageRect, const CSize& pageSize)
{
  if (m_stop || (!m_taken && !TakeVideoLayer()))
    return;

  CRect videoRect;
  {
    std::unique_lock lock(m_section);
    videoRect = m_videoRect;
  }
  m_bridge->Place(pageRect, pageSize, videoRect);
  m_renderManager.FrameMove();
  // Kodi's own player may report the release of a layer it never showed video on after this took it
  CDataCacheCore& dataCache = CServiceBroker::GetDataCacheCore();
  if (dataCache.GetVideoRender() != m_videoRender)
    dataCache.SetVideoRender(m_videoRender);
  if (m_clear.exchange(false))
  {
    m_renderManager.Flush(false, false);
    m_bridge->Disable();
    std::unique_lock lock(m_section);
    m_picture.reset();
  }

  // the renderer of the video plane draws nothing, so the GUI drawn after it covers nothing of it
  // the render pass that presents the frame does not run while Kodi skips the GUI render
  if (CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>()->GetRenderGUI())
    m_renderManager.Render(false, 0, 255, false);
}

void CWebPageVideo::Stop()
{
  if (m_stop.exchange(true) || !m_taken)
    return;

  m_renderManager.UnInit();
  m_leavingBridge = m_bridge;
  m_bridge.reset();
  {
    std::unique_lock lock(m_section);
    m_picture.reset();
  }

  // the render manager reports the start of a renderer only; Kodi's own player may show its video
  // again already
  if (PlayerRendersVideo())
    return;
  UpdateGuiRender(false);
  UpdateVideoRender(false);
}

bool CWebPageVideo::HasLeft() const
{
  if (!m_stop)
    return false;
  return !m_taken || m_leavingBridge.expired() || PlayerRendersVideo();
}

std::optional<WebVideoPicture> CWebPageVideo::GetPicture() const
{
  std::unique_lock lock(m_section);
  return m_picture;
}

void CWebPageVideo::GetDebugInfo(DEBUG_INFO_PLAYER& info)
{
  info.video = "video of a web page";
}

void CWebPageVideo::UpdateGuiRender(bool gui)
{
  CDataCacheCore& dataCache = CServiceBroker::GetDataCacheCore();
  if (dataCache.GetGuiRender() != gui)
    dataCache.SetGuiRender(gui);
}

void CWebPageVideo::UpdateVideoRender(bool video)
{
  m_videoRender = video;
  CDataCacheCore& dataCache = CServiceBroker::GetDataCacheCore();
  if (dataCache.GetVideoRender() != video)
    dataCache.SetVideoRender(video);
}
