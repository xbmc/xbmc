/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererDRMPRIME.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMECaptureGLES.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/VideoLayerBridgeDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/SystemInfo.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"

using namespace KODI::WINDOWING::GBM;

namespace
{

std::shared_ptr<CVideoLayerBridgeDRMPRIME> GetVideoLayerBridge(CWinSystemGbm& winSystem)
{
  auto bridge =
      std::dynamic_pointer_cast<CVideoLayerBridgeDRMPRIME>(winSystem.GetVideoLayerBridge());
  if (!bridge)
    bridge = std::make_shared<CVideoLayerBridgeDRMPRIME>(
        std::dynamic_pointer_cast<CDRMAtomic>(winSystem.GetDrm()));
  return bridge;
}

} // namespace

CRendererDRMPRIME::CRendererDRMPRIME()
{
  // Hold the bridge from construction: while only the window system owns it,
  // CWinSystemGbm::FlipPage treats that as the end of video and releases the
  // video plane.
  auto* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (winSystem)
    m_videoLayerBridge =
        std::dynamic_pointer_cast<CVideoLayerBridgeDRMPRIME>(winSystem->GetVideoLayerBridge());
}

CRendererDRMPRIME::~CRendererDRMPRIME()
{
  Flush(false);

  if (!m_bConfigured)
    return;

  auto* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());

  // Clear the scanout colorspace and HDR metadata set during Configure so
  // the GUI after playback falls back to Default / SDR.
  winSystem->SetGuiCompositing(false);
  winSystem->SetHDR(nullptr);
  winSystem->SetColorimetry(nullptr);
}

bool CRendererDRMPRIME::TestVideoPlane(CWinSystemGbm& winSystem, CVideoBufferDRMPRIME& buffer)
{
  m_sourceWidth = buffer.GetWidth();
  m_sourceHeight = buffer.GetHeight();
  if (!m_sourceWidth || !m_sourceHeight)
    return false;

  // CVideoBufferDMA from the add-on codecs only gets its picture parameters in AddVideoPicture, so
  // assume square pixels for it
  const VideoPicture& picture = buffer.GetPicture();
  if (picture.iDisplayWidth && picture.iDisplayHeight)
    CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  else
    CalculateFrameAspectRatio(m_sourceWidth, m_sourceHeight);

  // the normal view mode: the stream's view mode is only applied in Configure
  const RESOLUTION_INFO info = winSystem.GetGfxContext().GetResInfo();
  CRect destRect;
  CalcDestRect(0, 0, static_cast<float>(info.iScreenWidth), static_cast<float>(info.iScreenHeight),
               GetAspectRatio(), 1.0f, 0.0f, destRect);

  // a bridge created here is not registered: the winsystem tears down a registered bridge
  // nobody holds
  return GetVideoLayerBridge(winSystem)->TestVideoPlane(winSystem.GetGuiBuffer(), &buffer,
                                                        destRect);
}

CBaseRenderer* CRendererDRMPRIME::Create(CVideoBuffer* buffer)
{
  auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER))
    return nullptr;

  if (buffer && settings->GetInt(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER) == 0)
  {
    auto buf = dynamic_cast<CVideoBufferDRMPRIME*>(buffer);
    if (!buf)
      return nullptr;

    auto winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    if (!winSystem)
      return nullptr;

    auto drm = std::static_pointer_cast<CDRMAtomic>(winSystem->GetDrm());
    if (!drm)
      return nullptr;

    if (!buf->AcquireDescriptor())
      return nullptr;

    AVDRMFrameDescriptor* desc = buf->GetDescriptor();
    if (!desc)
    {
      buf->ReleaseDescriptor();
      return nullptr;
    }

    AVDRMLayerDescriptor* layer = &desc->layers[0];
    uint32_t format = layer->format;
    uint64_t modifier = desc->objects[0].format_modifier;
    uint64_t width = buf->GetWidth();
    uint64_t height = buf->GetHeight();

    buf->ReleaseDescriptor();

    auto gui = drm->GetGuiPlane();
    if (!gui)
      return nullptr;

    const auto selection = drm->GetPlaneSelection();
    if (!drm->FindVideoAndGuiPlane(format, modifier, width, height))
      return nullptr;

    // the plane may support the format and still not the size or scaling
    auto renderer = std::make_unique<CRendererDRMPRIME>();
    if (!renderer->TestVideoPlane(*winSystem, *buf))
    {
      // the renderer taking the stream instead expects the planes as they were
      drm->RestorePlaneSelection(selection);
      return nullptr;
    }

    return renderer.release();
  }

  return nullptr;
}

void CRendererDRMPRIME::Register()
{
  CWinSystemGbm* winSystem = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (winSystem && std::dynamic_pointer_cast<CDRMAtomic>(winSystem->GetDrm()))
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const bool visible = CSysInfo::GetBuildTargetCpuFamily() != "x86" ||
                         settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER);
    settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER)->SetVisible(visible);
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("drm_prime", CRendererDRMPRIME::Create);
    return;
  }
}

bool CRendererDRMPRIME::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  m_format = picture.videoBuffer->GetFormat();
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  m_iFlags = GetFlagsChromaPosition(picture.chroma_position) |
             GetFlagsColorMatrix(picture.color_space, picture.iWidth, picture.iHeight) |
             GetFlagsColorPrimaries(picture.color_primaries) |
             GetFlagsStereoMode(picture.stereoMode);

  // Signal source colorimetry and HDR metadata on the scanout via the DRM
  // Colorspace and HDR_OUTPUT_METADATA connector properties. The direct-to-
  // plane scanout path bypasses GL video rendering entirely.
  if (auto* winSystem = CServiceBroker::GetWinSystem())
  {
    winSystem->SetColorimetry(&picture);

    const bool passthroughHDR = winSystem->SetHDR(&picture);
    CLog::Log(LOGDEBUG, "CRendererDRMPRIME::Configure: HDR passthrough: {}",
              passthroughHDR ? "on" : "off");

    const bool hdrFboActive =
        passthroughHDR && winSystem->SetGuiCompositing(picture.color_transfer);
    if (passthroughHDR && !hdrFboActive)
      CLog::Log(LOGWARNING, "CRendererDRMPRIME::Configure: HDR passthrough active but "
                            "GUI compositing not supported by windowing system");
  }

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  Flush(false);

  m_bConfigured = true;
  return true;
}

void CRendererDRMPRIME::ManageRenderArea()
{
  CBaseRenderer::ManageRenderArea();

  RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  if (info.iScreenWidth != info.iWidth && info.iWidth > 0 && info.iHeight > 0)
  {
    // The plane is placed in the mode's pixels and the GUI runs at a lower resolution. Scale
    // where the picture was laid out rather than laying it out again from the frame's ratio,
    // which would undo a picture cut to its content or to the screen's shape.
    const float scaleX = static_cast<float>(info.iScreenWidth) / info.iWidth;
    const float scaleY = static_cast<float>(info.iScreenHeight) / info.iHeight;
    m_planeDestRect = CRect(m_destRect.x1 * scaleX, m_destRect.y1 * scaleY, m_destRect.x2 * scaleX,
                            m_destRect.y2 * scaleY);
  }
  else
  {
    m_planeDestRect = m_destRect;
  }
}

void CRendererDRMPRIME::AddVideoPicture(const VideoPicture& picture, int index)
{
  BUFFER& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();

  // CDVDVideoCodecDRMPRIME fills its buffers at decode; CVideoBufferDMA arrives unfilled
  auto* drmBuffer = dynamic_cast<CVideoBufferDRMPRIME*>(picture.videoBuffer);
  if (drmBuffer && !dynamic_cast<CVideoBufferDRMPRIMEFFmpeg*>(drmBuffer))
    drmBuffer->SetPictureParams(picture);
}

bool CRendererDRMPRIME::Flush(bool saveBuffers)
{
  if (!saveBuffers)
    for (int i = 0; i < NUM_BUFFERS; i++)
      ReleaseBuffer(i);

  m_iLastRenderBuffer = -1;
  return saveBuffers;
}

void CRendererDRMPRIME::ReleaseBuffer(int index)
{
  BUFFER& buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

bool CRendererDRMPRIME::NeedBuffer(int index)
{
  if (m_iLastRenderBuffer == index)
    return true;

  return false;
}

bool CRendererDRMPRIME::CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                                          KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  if (m_iLastRenderBuffer < 0)
    return false;

  auto* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(m_buffers[m_iLastRenderBuffer].videoBuffer);
  if (!buffer || !buffer->IsValid())
    return false;

  return CaptureDRMPRIMEVideo(buffer, spec, result);
}

CRenderInfo CRendererDRMPRIME::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;
  return info;
}

void CRendererDRMPRIME::Update()
{
  if (!m_bConfigured)
    return;

  ManageRenderArea();
}

void CRendererDRMPRIME::RenderUpdate(
    int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  // The GUI pass lays the picture out through Update(), and is skipped while the GUI is idle.
  ManageRenderArea();

  if (m_iLastRenderBuffer == index && m_videoLayerBridge && m_sourceRect == m_shownSourceRect &&
      m_planeDestRect == m_shownDestRect)
  {
    m_videoLayerBridge->UpdateVideoPlane();
    return;
  }

  CVideoBufferDRMPRIME* buffer = dynamic_cast<CVideoBufferDRMPRIME*>(m_buffers[index].videoBuffer);
  if (!buffer || !buffer->IsValid())
    return;

  if (!m_videoLayerBridge)
  {
    auto* winSystem = static_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    m_videoLayerBridge = GetVideoLayerBridge(*winSystem);
    winSystem->RegisterVideoLayerBridge(m_videoLayerBridge);
  }

  if (m_iLastRenderBuffer == -1)
    m_videoLayerBridge->Configure(buffer);

  // m_sourceRect is in the picture's pixels; the plane reads the buffer's.
  const float scaleX =
      m_sourceWidth > 0 ? static_cast<float>(buffer->GetWidth()) / m_sourceWidth : 1.0f;
  const float scaleY =
      m_sourceHeight > 0 ? static_cast<float>(buffer->GetHeight()) / m_sourceHeight : 1.0f;
  const CRect source(m_sourceRect.x1 * scaleX, m_sourceRect.y1 * scaleY, m_sourceRect.x2 * scaleX,
                     m_sourceRect.y2 * scaleY);

  m_videoLayerBridge->SetVideoPlane(buffer, source, m_planeDestRect);

  m_iLastRenderBuffer = index;
  m_shownSourceRect = m_sourceRect;
  m_shownDestRect = m_planeDestRect;
}

bool CRendererDRMPRIME::ConfigChanged(const VideoPicture& picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
    return true;

  return false;
}

bool CRendererDRMPRIME::SupportsLiveHDRMetadata() const
{
  return CServiceBroker::GetWinSystem()->SupportsLiveHDRMetadata();
}

bool CRendererDRMPRIME::UpdateLightMetadata(const VideoPicture& picture)
{
  // The metadata lives on the connector and there are no per buffer copies to update
  if (!SupportsLiveHDRMetadata())
    return true;

  return CServiceBroker::GetWinSystem()->RefreshHDRLightMetadata(&picture);
}

bool CRendererDRMPRIME::Supports(ERENDERFEATURE feature) const
{
  switch (feature)
  {
    case RENDERFEATURE_STRETCH:
    case RENDERFEATURE_ZOOM:
    case RENDERFEATURE_VERTICAL_SHIFT:
    case RENDERFEATURE_PIXEL_RATIO:
      return true;
    default:
      return false;
  }
}

bool CRendererDRMPRIME::Supports(ESCALINGMETHOD method) const
{
  return false;
}
