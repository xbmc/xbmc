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
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include "platform/android/activity/XBMCApp.h"

#include <cstdint>
#include <limits>
#include <utility>

#include <androidjni/Build.h>

namespace
{
constexpr uint64_t MAX_CAPTURE_PIXELS = 128 * 1024 * 1024 / 12;

KODI::RENDERING::CAPTURE::CaptureResult MakeCaptureResult(std::unique_ptr<uint8_t[]> pixels,
                                                          unsigned int width,
                                                          unsigned int height)
{
  using namespace KODI::RENDERING::CAPTURE;
  CaptureResult result;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels));
  result.width = width;
  result.height = height;
  result.stride = static_cast<int>(width * 4);
  result.format = AV_PIX_FMT_BGRA;
  result.color.primaries = AVCOL_PRI_BT709;
  result.color.transfer = AVCOL_TRC_IEC61966_2_1;
  result.color.range = AVCOL_RANGE_JPEG;
  result.content = CaptureContent::VIDEO;
  return result;
}
} // namespace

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
  if (!callback || CJNIBuild::SDK_INT < 24 ||
      (spec.format != KODI::RENDERING::CAPTURE::CaptureFormat::BGRA8 &&
       spec.format != KODI::RENDERING::CAPTURE::CaptureFormat::NATIVE))
    return false;

  if (!m_videoView)
  {
    callback({});
    return true;
  }

  const CGraphicContext& gfxContext = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect visibleRect{m_surfDestRect};
  visibleRect.Intersect(CRect(0.0f, 0.0f, static_cast<float>(gfxContext.GetWidth()),
                              static_cast<float>(gfxContext.GetHeight())));

  const int sourceWidth = static_cast<int>(m_surfDestRect.Width());
  const int sourceHeight = static_cast<int>(m_surfDestRect.Height());
  const int left = static_cast<int>(visibleRect.x1 - m_surfDestRect.x1);
  const int top = static_cast<int>(visibleRect.y1 - m_surfDestRect.y1);
  const int cropWidth = static_cast<int>(visibleRect.Width());
  const int cropHeight = static_cast<int>(visibleRect.Height());
  const unsigned int width = spec.width ? spec.width : cropWidth;
  const unsigned int height = spec.height ? spec.height : cropHeight;
  const uint64_t pixelCount = static_cast<uint64_t>(width) * height;
  if (sourceWidth <= 0 || sourceHeight <= 0 || cropWidth <= 0 || cropHeight <= 0 || width == 0 ||
      height == 0)
  {
    callback({});
    return true;
  }

  if (width > static_cast<unsigned int>(std::numeric_limits<int>::max()) / height / 4 ||
      pixelCount > MAX_CAPTURE_PIXELS)
    return false;

  const auto status = m_videoView->requestCapture(
      sourceWidth, sourceHeight, left, top, cropWidth, cropHeight, width, height,
      [callback = std::move(callback), width, height](std::unique_ptr<uint8_t[]> pixels)
      {
        if (pixels)
          callback(MakeCaptureResult(std::move(pixels), width, height));
        else
          callback({});
      });
  return status != jni::CJNIXBMCVideoView::CaptureRequestStatus::FAILED;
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

bool CRendererMediaCodecSurface::ConfigChanged(const VideoPicture& picture)
{
  // Buffers with a surface texture have no video view, so they need the other renderer.
  const auto* buffer = dynamic_cast<CMediaCodecVideoBuffer*>(picture.videoBuffer);
  return buffer && buffer->HasSurfaceTexture();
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
  m_videoView.reset();
  for (int i = 0 ; i < 4 ; ++i)
    ReleaseVideoBuffer(i, false);
  m_lastIndex = -1;

  CServiceBroker::GetWinSystem()->GetGfxContext().SetTransferPQ(false);
}

void CRendererMediaCodecSurface::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  auto* videoBuffer = m_buffers[index].videoBuffer;
  auto* mediaCodecBuffer = dynamic_cast<CMediaCodecVideoBuffer*>(videoBuffer);
  if (mediaCodecBuffer)
    m_videoView = mediaCodecBuffer->GetVideoView();
  else if (videoBuffer)
    m_videoView.reset();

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
