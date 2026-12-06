/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererMediaCodecSurface.h"

#include "../RenderFactory.h"
#include "../RenderFlags.h"
#include "DVDCodecs/Video/DVDVideoCodecAndroidMediaCodec.h"
#include "ServiceBroker.h"
#include "rendering/RenderSystem.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureTypes.h"
#include "settings/MediaSettings.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "platform/android/activity/XBMCApp.h"

#include <chrono>
#include <limits>
#include <thread>

CRendererMediaCodecSurface::CRendererMediaCodecSurface()
{
  CLog::Log(LOGINFO, "Instancing CRendererMediaCodecSurface");
}

CRendererMediaCodecSurface::~CRendererMediaCodecSurface()
{
  Reset();
}

bool CRendererMediaCodecSurface::CaptureVideoFrameAsync(
    const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
    std::function<void(KODI::RENDERING::CAPTURE::CaptureResult)> callback)
{
  if (!callback)
    return false;
  if (spec.format != KODI::RENDERING::CAPTURE::CaptureFormat::BGRA8)
    return false;

  const CGraphicContext& gfxContext = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect visibleRect{m_destRect};
  visibleRect.Intersect(CRect(0.0f, 0.0f, static_cast<float>(gfxContext.GetWidth()),
                              static_cast<float>(gfxContext.GetHeight())));
  const unsigned int width =
      spec.width ? spec.width : static_cast<unsigned int>(visibleRect.Width());
  const unsigned int height =
      spec.height ? spec.height : static_cast<unsigned int>(visibleRect.Height());
  if (width == 0 || height == 0 ||
      width > static_cast<unsigned int>(std::numeric_limits<int>::max()) / height / 4)
    return false;

  m_pendingCaptures.push_back({width, height, std::move(callback)});
  return true;
}

CBaseRenderer* CRendererMediaCodecSurface::Create(CVideoBuffer *buffer)
{
  if (buffer && dynamic_cast<CMediaCodecVideoBuffer*>(buffer) && !dynamic_cast<CMediaCodecVideoBuffer*>(buffer)->HasSurfaceTexture())
    return new CRendererMediaCodecSurface();
  return nullptr;
}

bool CRendererMediaCodecSurface::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("mediacodec_surface", CRendererMediaCodecSurface::Create);
  return true;
}

bool CRendererMediaCodecSurface::Configure(const VideoPicture &picture, float fps, unsigned int orientation)
{
  CLog::Log(LOGINFO, "CRendererMediaCodecSurface::Configure");

  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);

  // Configure GUI/OSD for HDR PQ when display is in HDR PQ mode
  if (picture.color_transfer == AVCOL_TRC_SMPTE2084)
  {
    if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
      CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(true);
  }
  else if (picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    if (CServiceBroker::GetWinSystem()->GetDisplayHDRCapabilities().SupportsDolbyVision())
      CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(true);
  }

  return true;
}

CRenderInfo CRendererMediaCodecSurface::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = 4;
  return info;
}

void CRendererMediaCodecSurface::AddVideoPicture(const VideoPicture &picture, int index)
{
  ReleaseBuffer(index);

  BUFFER &buf(m_buffers[index]);
  if (picture.videoBuffer)
  {
    buf.videoBuffer = picture.videoBuffer;
    buf.videoBuffer->Acquire();
  }
}

void CRendererMediaCodecSurface::ReleaseVideoBuffer(int idx, bool render)
{
  BUFFER &buf(m_buffers[idx]);
  if (buf.videoBuffer)
  {
    CMediaCodecVideoBuffer *mcvb(dynamic_cast<CMediaCodecVideoBuffer*>(buf.videoBuffer));
    if (mcvb)
    {
      if (render && m_bConfigured)
        mcvb->RenderUpdate(m_surfDestRect, CXBMCApp::Get().GetNextFrameTime());
      else
        mcvb->ReleaseOutputBuffer(render, 0);
    }
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

void CRendererMediaCodecSurface::ReleaseBuffer(int idx)
{
  ReleaseVideoBuffer(idx, false);
}

bool CRendererMediaCodecSurface::Supports(ERENDERFEATURE feature) const
{
  if (feature == RENDERFEATURE_ZOOM || feature == RENDERFEATURE_STRETCH ||
      feature == RENDERFEATURE_PIXEL_RATIO || feature == RENDERFEATURE_VERTICAL_SHIFT ||
      feature == RENDERFEATURE_ROTATION)
    return true;

  return false;
}

void CRendererMediaCodecSurface::Reset()
{
  auto pendingCaptures = std::move(m_pendingCaptures);
  m_pendingCaptures.clear();
  m_captureInFlight = false;
  m_captureView.reset();
  m_videoView.reset();
  m_videoViewSourceState = VideoViewSourceState::Unknown;
  for (auto& capture : pendingCaptures)
    capture.callback({});

  for (int i = 0 ; i < 4 ; ++i)
    ReleaseVideoBuffer(i, false);
  m_lastIndex = -1;

  CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(false);
}

void CRendererMediaCodecSurface::ServiceCapture()
{
  using namespace KODI::RENDERING::CAPTURE;

  if (m_pendingCaptures.empty())
    return;

  const auto now = std::chrono::steady_clock::now();
  if (m_captureInFlight)
  {
    std::unique_ptr<uint8_t[]> pixels;
    size_t pixelSize{0};
    if (!m_captureView || !m_captureView->takeCapturePixels(pixels, pixelSize))
    {
      if (now < m_captureDeadline)
        return;

      CLog::LogF(LOGWARNING, "MediaCodec Surface PixelCopy timed out");
      auto callback = std::move(m_pendingCaptures.front().callback);
      m_pendingCaptures.pop_front();
      m_captureInFlight = false;
      m_captureView.reset();
      callback({});
      if (m_pendingCaptures.empty())
        return;
    }
    else
    {
      auto capture = std::move(m_pendingCaptures.front());
      m_pendingCaptures.pop_front();
      m_captureInFlight = false;
      m_captureView.reset();
      if (pixelSize != static_cast<size_t>(capture.width) * capture.height * 4)
      {
        CLog::LogF(LOGWARNING, "MediaCodec Surface PixelCopy returned an invalid image");
        capture.callback({});
        if (m_pendingCaptures.empty())
          return;
      }
      else
      {
        CaptureResult result;
        result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels));
        result.width = capture.width;
        result.height = capture.height;
        result.stride = static_cast<int>(capture.width * 4);
        result.format = AV_PIX_FMT_BGRA;
        result.color.primaries = AVCOL_PRI_BT709;
        result.color.transfer = AVCOL_TRC_IEC61966_2_1;
        result.color.range = AVCOL_RANGE_JPEG;
        result.content = CaptureContent::VIDEO;
        capture.callback(std::move(result));
        if (m_pendingCaptures.empty())
          return;
      }
    }
  }

  if (m_pendingCaptures.empty())
    return;

  const auto& capture = m_pendingCaptures.front();
  if (now < m_nextCaptureTime)
    return;

  if (!m_videoView)
  {
    CLog::LogF(LOGWARNING, "MediaCodec Surface PixelCopy unavailable: no video view");
    auto callback = std::move(m_pendingCaptures.front().callback);
    m_pendingCaptures.pop_front();
    callback({});
    return;
  }

  const auto status = m_videoView->requestCapture(static_cast<int>(capture.width),
                                                  static_cast<int>(capture.height));
  if (status != jni::CJNIXBMCVideoView::CaptureRequestStatus::Accepted)
  {
    const char* reason = "unknown";
    switch (status)
    {
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::UnsupportedApi:
        reason = "Android API level below 24";
        break;
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::InvalidDimensions:
        reason = "invalid dimensions";
        break;
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::ViewNotCreated:
        reason = "video view not created";
        break;
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::InvalidSurface:
        reason = "surface invalid";
        break;
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::AlreadyPending:
        reason = "capture already pending";
        break;
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::TooLarge:
        reason = "capture exceeds working-set limit";
        break;
      case jni::CJNIXBMCVideoView::CaptureRequestStatus::Accepted:
        break;
    }
    CLog::LogF(LOGWARNING, "MediaCodec Surface PixelCopy request rejected: {} ({}x{})", reason,
               capture.width, capture.height);
    auto callback = std::move(m_pendingCaptures.front().callback);
    m_pendingCaptures.pop_front();
    callback({});
    return;
  }

  m_captureView = m_videoView;
  m_captureInFlight = true;
  m_nextCaptureTime = now + std::chrono::milliseconds(200);
  m_captureDeadline = now + std::chrono::seconds(1);
}

void CRendererMediaCodecSurface::RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  auto* videoBuffer = m_buffers[index].videoBuffer;
  auto* mediaCodecBuffer = dynamic_cast<CMediaCodecVideoBuffer*>(videoBuffer);
  std::shared_ptr<jni::CJNIXBMCVideoView> videoView;
  VideoViewSourceState sourceState;
  if (!videoBuffer)
    sourceState =
        m_videoView ? VideoViewSourceState::Available : VideoViewSourceState::NoVideoBuffer;
  else if (!mediaCodecBuffer)
  {
    m_videoView.reset();
    sourceState = VideoViewSourceState::NonMediaCodecBuffer;
  }
  else
  {
    videoView = mediaCodecBuffer->GetVideoView();
    if (videoView)
    {
      if (m_videoView && m_videoView != videoView)
        CLog::LogF(LOGDEBUG, "MediaCodec Surface RenderUpdate: video view changed (buffer {})",
                   index);
      m_videoView = std::move(videoView);
      sourceState = VideoViewSourceState::Available;
    }
    else
    {
      m_videoView.reset();
      sourceState = VideoViewSourceState::MediaCodecBufferWithoutView;
    }
  }

  if (sourceState != m_videoViewSourceState)
  {
    const char* state = "unknown";
    switch (sourceState)
    {
      case VideoViewSourceState::NoVideoBuffer:
        state = "no video buffer";
        break;
      case VideoViewSourceState::NonMediaCodecBuffer:
        state = "non-MediaCodec video buffer";
        break;
      case VideoViewSourceState::MediaCodecBufferWithoutView:
        state = "MediaCodec video buffer has no video view";
        break;
      case VideoViewSourceState::Available:
        state = "video view available";
        break;
      case VideoViewSourceState::Unknown:
        break;
    }
    CLog::LogF(LOGDEBUG, "MediaCodec Surface RenderUpdate: {} (buffer {})", state, index);
    m_videoViewSourceState = sourceState;
  }

  ServiceCapture();
  m_bConfigured = true;

  // this hack is needed to get the 2D mode of a 3D movie going
  RenderStereoMode stereo_mode = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoMode();
  if (stereo_mode != RenderStereoMode::OFF)
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::LEFT);

  ManageRenderArea();

  if (stereo_mode != RenderStereoMode::OFF)
    CServiceBroker::GetWinSystem()->GetGfxContext().SetStereoView(RenderStereoView::OFF);

  m_surfDestRect = m_destRect;
  switch (stereo_mode)
  {
    case RenderStereoMode::SPLIT_HORIZONTAL:
      m_surfDestRect.y2 *= 2.0;
      break;
    case RenderStereoMode::SPLIT_VERTICAL:
      m_surfDestRect.x2 *= 2.0;
      break;
    case RenderStereoMode::MONO:
      if (CONF_FLAGS_STEREO_MODE_MASK(m_iFlags) == CONF_FLAGS_STEREO_MODE_TAB)
        m_surfDestRect.y2 = m_surfDestRect.y2 * 2.0f;
      else
        m_surfDestRect.x2 = m_surfDestRect.x2 * 2.0f;
      break;
    default:
      break;
  }

  if (index != m_lastIndex)
  {
    ReleaseVideoBuffer(index, true);
    m_lastIndex = index;
  }
}

void CRendererMediaCodecSurface::ReorderDrawPoints()
{
  CBaseRenderer::ReorderDrawPoints();

  // Handle orientation
  switch (m_renderOrientation)
  {
    case 90:
    case 270:
    {
      double scale = static_cast<double>(m_surfDestRect.Height() / m_surfDestRect.Width());
      int diff = static_cast<int>(static_cast<double>(m_surfDestRect.Height()) * scale -
                                  static_cast<double>(m_surfDestRect.Width())) /
                 2;
      m_surfDestRect = CRect(m_surfDestRect.x1 - diff, m_surfDestRect.y1, m_surfDestRect.x2 + diff, m_surfDestRect.y2);
    }
    default:
      break;
  }
}
