/*
 *  Copyright (C) 2017-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererBase.h"

#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDCodecs/Video/DXVA.h"
#include "ServiceBroker.h"
#include "VideoRenderers/BaseRenderer.h"
#include "VideoRenderers/RenderFlags.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "rendering/dx/DirectXHelper.h"
#include "rendering/dx/RenderContext.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/MemUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <optional>

using namespace Microsoft::WRL;

namespace
{
bool CanRenderDolbyVision()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto allowedHdrFormats = std::dynamic_pointer_cast<CSettingList>(
      settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_ALLOWEDHDRFORMATS));

  return CSettingUtils::FindIntInList(allowedHdrFormats,
                                      CSettings::VIDEOPLAYER_ALLOWED_HDR_TYPE_DOLBY_VISION) &&
         DX::Windowing()->GetDisplayHDRCapabilities().SupportsDolbyVision();
}

bool IsHdrStream(const VideoPicture& picture, bool canRenderDolbyVision)
{
  // without Dolby Vision output, a Dolby Vision stream is as HDR as its base layer
  if (picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION && canRenderDolbyVision)
    return true;

  return picture.color_primaries == AVCOL_PRI_BT2020 &&
         (picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
          picture.color_transfer == AVCOL_TRC_ARIB_STD_B67);
}

// Windows HDR state before playback, kept while renderers are replaced during the playback
std::optional<bool> hdrStateBeforePlayback;
} // namespace

void CRenderBuffer::AppendPicture(const VideoPicture& picture)
{
  videoBuffer = picture.videoBuffer;
  videoBuffer->Acquire();
  SetParams(picture);
}

void CRenderBuffer::SetParams(const VideoPicture& picture)
{
  pictureFlags = picture.iFlags;
  m_originalPrimaries = picture.m_originalColorPrimaries;
  primaries = picture.color_primaries;
  color_space = picture.color_space;
  color_transfer = picture.color_transfer;
  hdrType = picture.hdrType;
  full_range = picture.color_range == 1;
  bits = picture.colorBits;
  stereoMode = picture.stereoMode;
  pixelFormat = picture.pixelFormat;
  doviRpu = picture.doviRpu;

  hasDisplayMetadata = picture.hasDisplayMetadata;
  displayMetadata = picture.displayMetadata;
  lightMetadata = picture.lightMetadata;
  hasLightMetadata = picture.hasLightMetadata && picture.lightMetadata.MaxCLL;
  if (hasDisplayMetadata && displayMetadata.has_luminance && !displayMetadata.max_luminance.num)
    displayMetadata.has_luminance = 0;
}

void CRenderBuffer::ReleasePicture()
{
  if (videoBuffer)
    videoBuffer->Release();
  videoBuffer = nullptr;
  doviRpu.reset();
  m_bLoaded = false;
}

CRenderBuffer::CRenderBuffer(AVPixelFormat av_pix_format, unsigned width, unsigned height)
  : av_format(av_pix_format) , m_width(width) , m_height(height), m_widthTex(width), m_heightTex(height)
{
}

HRESULT CRenderBuffer::GetResource(ID3D11Resource** ppResource, unsigned* index) const
{
  if (!ppResource)
    return E_POINTER;
  if (!index)
    return E_POINTER;

  auto dxva = dynamic_cast<DXVA::CVideoBuffer*>(videoBuffer);
  if (!dxva)
    return E_NOT_SET;

  ComPtr<ID3D11Resource> pResource;
  const HRESULT hr = dxva->GetResource(&pResource);
  if (SUCCEEDED(hr))
  {
    *ppResource = pResource.Detach();
    *index = dxva->GetIdx();
  }

  return hr;
}

void CRenderBuffer::QueueCopyFromGPU()
{
  if (!videoBuffer)
    return;

  unsigned index;
  ComPtr<ID3D11Resource> pResource;
  HRESULT hr = GetResource(&pResource, &index);

  if (FAILED(hr))
  {
    CLog::LogF(LOGERROR, "unable to open d3d11va resource.");
    return;
  }

  if (!m_staging)
  {
    // create staging texture
    ComPtr<ID3D11Texture2D> surface;
    if (SUCCEEDED(pResource.As(&surface)))
    {
      D3D11_TEXTURE2D_DESC tDesc;
      surface->GetDesc(&tDesc);

      CD3D11_TEXTURE2D_DESC sDesc(tDesc);
      sDesc.ArraySize = 1;
      sDesc.Usage = D3D11_USAGE_STAGING;
      sDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      sDesc.BindFlags = 0;
      sDesc.MiscFlags = 0;

      ComPtr<ID3D11Device> pDevice = DX::DeviceResources::Get()->GetD3DDevice();
      if (SUCCEEDED(hr = pDevice->CreateTexture2D(&sDesc, nullptr, &m_staging)))
        m_sDesc = sDesc;
      else
        CLog::LogF(LOGERROR, "unable to create texture {}", DX::DXGIFormatToString(sDesc.Format));
    }
  }

  if (m_staging)
  {
    ComPtr<ID3D11DeviceContext> pContext = DX::DeviceResources::Get()->GetImmediateContext();
    // queue copying content from decoder texture to temporary texture.
    // actual data copying will be performed before rendering
    pContext->CopySubresourceRegion(m_staging.Get(), D3D11CalcSubresource(0, 0, 1), 0, 0, 0,
                                    pResource.Get(), D3D11CalcSubresource(0, index, 1), nullptr);
    m_bPending = true;
  }
}

CRendererBase::CRendererBase(CVideoSettings& videoSettings)
  : m_colorManager(std::make_shared<CColorManager>()),
    m_lut([colorManager = m_colorManager](AVColorPrimaries primaries)
          { return LoadLut(*colorManager, primaries); },
          [this](const CLutLoader::Lut& lut)
          {
            if (lut.cmsToken)
              m_cmsToken = *lut.cmsToken;
            m_lutSize = lut.size;
            m_pLUTView = lut.view;
            // a picture already rendered with the old LUT cannot be reused
            m_intermediateState = {};
            if (m_outputShader)
              m_outputShader->SetLUT(m_lutSize, m_pLUTView.Get());
          }),
    m_videoSettings(videoSettings)
{
}

CRendererBase::~CRendererBase()
{
#if defined(TARGET_WINDOWS_STORE)
  if (m_DolbyVisionOutput)
    DX::Windowing()->SetDolbyVisionOutput(false);
#endif

  // At playback stop restores Windows HDR state to previous state
  // Is not need set swap chain color space because toggling HDR re-creates swap chain
  if (m_AutoSwitchHDR)
  {
    if (!m_keepHdrState)
      RestoreHdrStateBeforePlayback();
  }
  else // swap chain is not re-created, set proper color space
  {
    if (DX::Windowing()->IsHDROutput())
      DX::Windowing()->SetHdrColorSpace(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
    else
      DX::Windowing()->SetHdrColorSpace(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  }

  Flush(false);
}

CRenderInfo CRendererBase::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;

  return info;
}

void CRendererBase::RestoreHdrStateBeforePlayback()
{
  if (!hdrStateBeforePlayback)
    return;

  if (*hdrStateBeforePlayback != DX::Windowing()->IsHDROutput())
  {
    CLog::LogF(LOGDEBUG, "Restoring {} rendering", *hdrStateBeforePlayback ? "HDR" : "SDR");
    DX::Windowing()->ToggleHDR();
  }
  hdrStateBeforePlayback.reset();
}

bool CRendererBase::Configure(const VideoPicture& picture, float fps, unsigned orientation)
{
  m_iNumBuffers = 0;
  m_iBufferIndex = 0;

  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_fps = fps;
  m_renderOrientation = orientation;

  std::tie(m_useDithering, m_ditherDepth) = DX::Windowing()->GetDitherSettings();

  m_lastHdr10 = {};
  m_HdrType = HDR_TYPE::HDR_INVALID;
  m_useHLGtoPQ = false;
  m_AutoSwitchHDR = DX::Windowing()->IsHDRDisplaySettingEnabled();
  // enumerates the HDMI display modes, too slow for every frame
  m_canRenderDolbyVision = CanRenderDolbyVision();

  // Auto switch HDR only if supported and "Settings/Player/Use HDR display capabilities" = ON
  if (m_AutoSwitchHDR)
  {
    if (!hdrStateBeforePlayback)
    {
      hdrStateBeforePlayback = DX::Windowing()->IsHDROutput();
      CLog::LogF(LOGDEBUG, "Storing Windows HDR state: {}", *hdrStateBeforePlayback ? "ON" : "OFF");
    }

    const bool streamIsHDR = IsHdrStream(picture, m_canRenderDolbyVision);

    if (streamIsHDR != DX::Windowing()->IsHDROutput())
      DX::Windowing()->ToggleHDR();
  }
  else
  {
    // the setting was turned off during a playback in which a replaced renderer switched HDR
    RestoreHdrStateBeforePlayback();
  }

  return true;
}

void CRendererBase::AddVideoPicture(const VideoPicture& picture, int index)
{
  if (index < 0 || index >= NUM_BUFFERS)
    return;

  if (m_renderBuffers[index])
  {
    m_renderBuffers[index]->AppendPicture(picture);
    m_renderBuffers[index]->frameIdx = m_frameIdx;
    m_frameIdx += 2;
  }
}

void CRendererBase::Render(int index,
                           int index2,
                           CD3DTexture& target,
                           const CRect& sourceRect,
                           const CRect& destRect,
                           const CRect& viewRect,
                           unsigned flags)
{
  m_iBufferIndex = index;
  ManageTextures();
  Render(target, sourceRect, destRect, viewRect, flags);
}

void CRendererBase::Render(CD3DTexture& target, const CRect& sourceRect, const CRect& destRect, const CRect& viewRect, unsigned flags)
{
  if (m_iNumBuffers == 0)
    return;

  CRenderBuffer* buf = m_renderBuffers[m_iBufferIndex].get();
  bool uploaded = false;
  if (!buf->IsLoaded())
  {
    if (!buf->UploadBuffer())
      return;
    uploaded = true;
  }

  ProcessHDR(buf);

  if (m_viewWidth != static_cast<unsigned>(viewRect.Width()) ||
    m_viewHeight != static_cast<unsigned>(viewRect.Height()))
  {
    m_viewWidth = static_cast<unsigned>(viewRect.Width());
    m_viewHeight = static_cast<unsigned>(viewRect.Height());

    OnViewSizeChanged();
  }

  CheckVideoParameters();
  UpdateVideoFilters();

  CPoint dest[4];
  CRect source = sourceRect;     // can be changed
  CRect(destRect).GetQuad(dest); // can be changed

  const IntermediateState state{m_iBufferIndex,
                                sourceRect,
                                destRect,
                                flags,
                                m_videoSettings.m_Contrast,
                                m_videoSettings.m_Brightness,
                                m_videoSettings.m_Hue,
                                m_videoSettings.m_Saturation,
                                m_videoSettings.m_Gamma,
                                DX::Windowing()->UseLimitedColor(),
                                m_videoSettings.m_ToneMapParam};
  m_reuseIntermediate = !uploaded && state == m_intermediateState;
  // RenderImpl() clears it if the conversion fails
  m_intermediateState = state;

  RenderImpl(m_IntermediateTarget, source, dest, flags);

  if (m_toneMapping)
  {
    m_outputShader->SetDisplayMetadata(buf->hasDisplayMetadata, buf->displayMetadata, buf->hasLightMetadata, buf->lightMetadata);
    m_outputShader->SetToneMapParam(m_toneMapMethod, m_videoSettings.m_ToneMapParam);
  }

  if (m_hueSatTransfer != AVCOL_TRC_UNSPECIFIED && !HueSaturationInConversion() && m_outputShader)
  {
    m_outputShader->SetDisplayMetadata(buf->hasDisplayMetadata, buf->displayMetadata,
                                       buf->hasLightMetadata, buf->lightMetadata);
    m_outputShader->SetHueSaturation((m_videoSettings.m_Hue - 50.0f) * 3.6f,
                                     m_videoSettings.m_Saturation * 0.02f);
  }

  if (m_useGamma && m_outputShader)
    m_outputShader->SetGamma(CConvertMatrix::GetGammaExponent(m_videoSettings.m_Gamma));

  FinalOutput(m_IntermediateTarget, target, source, dest);

  // Restore our view port.
  DX::Windowing()->RestoreViewPort();
  DX::Windowing()->ApplyStateBlock();
}

void CRendererBase::FinalOutput(CD3DTexture& source, CD3DTexture& target, const CRect& src, const CPoint(&destPoints)[4])
{
  if (m_outputShader)
    m_outputShader->Render(source, src, destPoints, target);
}

void CRendererBase::ManageTextures()
{
  if (m_iNumBuffers < m_iBuffersRequired)
  {
    for (int i = m_iNumBuffers; i < m_iBuffersRequired; i++)
      CreateRenderBuffer(i);

    m_iNumBuffers = m_iBuffersRequired;
  }
  else if (m_iNumBuffers > m_iBuffersRequired)
  {
    for (int i = m_iNumBuffers - 1; i >= m_iBuffersRequired; i--)
      DeleteRenderBuffer(i);

    m_iNumBuffers = m_iBuffersRequired;
    m_iBufferIndex = m_iBufferIndex % m_iNumBuffers;
  }
}

int CRendererBase::NextBuffer() const
{
  if (m_iNumBuffers)
    return (m_iBufferIndex + 1) % m_iNumBuffers;
  return -1;
}

void CRendererBase::ReleaseBuffer(int idx)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
    return;

  if (m_renderBuffers[idx])
    m_renderBuffers[idx]->ReleasePicture();
}

bool CRendererBase::Flush(bool saveBuffers)
{
  if (!saveBuffers)
  {
    for (int i = 0; i < NUM_BUFFERS; i++)
      DeleteRenderBuffer(i);

    m_iBufferIndex = 0;
    m_iNumBuffers = 0;
  }

  return true;
}

bool CRendererBase::CreateRenderBuffer(int index)
{
  m_renderBuffers[index].reset(CreateBuffer());
  return true;
}

void CRendererBase::DeleteRenderBuffer(int index)
{
  m_renderBuffers[index].reset();
}

bool CRendererBase::CreateIntermediateTarget(unsigned width,
                                             unsigned height,
                                             bool dynamic,
                                             DXGI_FORMAT format)
{
  // No format specified by renderer
  if (format == DXGI_FORMAT_UNKNOWN)
    format = DX::Windowing()->GetBackBuffer().GetFormat();

  // don't create new one if it exists with requested size and format
  if (m_IntermediateTarget.Get() && m_IntermediateTarget.GetFormat() == format &&
      m_IntermediateTarget.GetWidth() == width && m_IntermediateTarget.GetHeight() == height)
    return true;

  if (m_IntermediateTarget.Get())
    m_IntermediateTarget.Release();
  m_intermediateState = {};

  CLog::LogF(LOGDEBUG, "creating intermediate target {}x{} format {}.", width, height,
             DX::DXGIFormatToString(format));

  if (!m_IntermediateTarget.Create(width, height, 1,
                                   dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT, format))
  {
    CLog::LogF(LOGERROR, "intermediate target creation failed.");
    return false;
  }
  return true;
}

CLutLoader::Lut CRendererBase::LoadLut(CColorManager& colorManager, AVColorPrimaries primaries)
{
  CLutLoader::Lut lut;

  // load 3DLUT data
  int lutSize, dataSize;
  if (!CColorManager::Get3dLutSize(CMS_DATA_FMT_RGBA, &lutSize, &dataSize))
    return lut;

  const auto lutData = static_cast<uint16_t*>(KODI::MEMORY::AlignedMalloc(dataSize, 16));
  int cmsToken;
  if (colorManager.GetVideo3dLut(primaries, &cmsToken, CMS_DATA_FMT_RGBA, lutSize, lutData))
  {
    lut.cmsToken = cmsToken;
    if (COutputShader::CreateLUTView(lutSize, lutData, false, lut.view.GetAddressOf()))
      lut.size = lutSize;
  }
  else
    CLog::LogF(LOGERROR, "unable to load the 3dlut data.");

  KODI::MEMORY::AlignedFree(lutData);
  return lut;
}

// this is copy from CBaseRenderer::ReorderDrawPoints()
void CRendererBase::ReorderDrawPoints(const CRect& destRect, CPoint(&rotatedPoints)[4]) const
{
  // 0 - top left, 1 - top right, 2 - bottom right, 3 - bottom left
  float origMat[4][2] = {{destRect.x1, destRect.y1},
                         {destRect.x2, destRect.y1},
                         {destRect.x2, destRect.y2},
                         {destRect.x1, destRect.y2}};

  const int pointOffset = m_renderOrientation / 90;

  for (int destIdx = 0, srcIdx = pointOffset; destIdx < 4; destIdx++)
  {
    rotatedPoints[destIdx].x = origMat[srcIdx][0];
    rotatedPoints[destIdx].y = origMat[srcIdx][1];

    srcIdx++;
    srcIdx = srcIdx % 4;
  }
}

void CRendererBase::UpdateVideoFilters()
{
  if (!m_outputShader)
  {
    m_intermediateState = {};
    m_outputShader = std::make_shared<COutputShader>();
    if (!m_outputShader->Create(
            m_cmsOn, m_useDithering, m_outputDitherDepth, m_toneMapping, m_toneMapMethod,
            m_useHLGtoPQ, HueSaturationInConversion() ? AVCOL_TRC_UNSPECIFIED : m_hueSatTransfer,
            m_useGamma))
    {
      CLog::LogF(LOGDEBUG, "unable to create output shader.");
      m_outputShader.reset();
    }
    else
    {
      m_outputShader->SetFinalShader(true);
      if (m_pLUTView && m_lutSize)
        m_outputShader->SetLUT(m_lutSize, m_pLUTView.Get());
    }
  }
}

void CRendererBase::CheckVideoParameters()
{
  CRenderBuffer* buf = m_renderBuffers[m_iBufferIndex].get();
  ETONEMAPMETHOD method = m_videoSettings.m_ToneMapMethod;

  bool isHDRPQ = (buf->color_transfer == AVCOL_TRC_SMPTE2084 && buf->primaries == AVCOL_PRI_BT2020);

  bool toneMap = (isHDRPQ && m_HdrType == HDR_TYPE::HDR_NONE_SDR &&
                  method != VS_TONEMAPMETHOD_OFF && !m_dolbyVisionEffect);

  bool hlg = (m_HdrType == HDR_TYPE::HDR_HLG);

  // the Dolby Vision effect output is already display-referred, the source-primaries LUT would
  // transform it a second time
  const bool cms = m_colorManager->IsEnabled() && !m_dolbyVisionEffect;

  m_hdrStream =
      buf->primaries == AVCOL_PRI_BT2020 &&
      (buf->color_transfer == AVCOL_TRC_SMPTE2084 || buf->color_transfer == AVCOL_TRC_ARIB_STD_B67);

  const bool hueSat = m_hdrStream && !m_dolbyVisionEffect && CanAdjustHDRHueSaturation() &&
                      (m_videoSettings.m_Hue != 50.0f || m_videoSettings.m_Saturation != 50.0f);
  const AVColorTransferCharacteristic hueSatTransfer =
      hueSat ? buf->color_transfer : AVCOL_TRC_UNSPECIFIED;

  // gamma is only offered for SDR, the output shader applies it
  const bool gamma = !m_hdrStream && !m_dolbyVisionEffect && m_videoSettings.m_Gamma != 50.0f;

  // auto dithers to the swap chain depth, which an HDR switch changes
  int outputDitherDepth = m_ditherDepth;
  if (outputDitherDepth == 0)
  {
    outputDitherDepth =
        DX::Windowing()->GetBackBuffer().GetFormat() == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 : 8;
  }

  if (toneMap != m_toneMapping || m_cmsOn != cms || hlg != m_useHLGtoPQ ||
      method != m_toneMapMethod || hueSatTransfer != m_hueSatTransfer || gamma != m_useGamma ||
      outputDitherDepth != m_outputDitherDepth)
  {
    m_toneMapping = toneMap;
    m_cmsOn = cms;
    m_useHLGtoPQ = hlg;
    m_toneMapMethod = method;
    m_hueSatTransfer = hueSatTransfer;
    m_useGamma = gamma;
    m_outputDitherDepth = outputDitherDepth;

    m_outputShader.reset();
    OnOutputReset();
  }

  m_lut.ApplyFinishedLoad();

  // a load in flight has the colour manager to itself
  if (m_cmsOn && !m_lut.IsLoading() &&
      !m_colorManager->CheckConfiguration(m_cmsToken, buf->primaries))
    m_lut.Load(buf->primaries);
}

DXGI_FORMAT CRendererBase::GetDXGIFormat(const VideoPicture& picture)
{
  if (picture.videoBuffer && picture.videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD)
    return GetDXGIFormat(picture.videoBuffer);

  return DXGI_FORMAT_UNKNOWN;
}

DXGI_FORMAT CRendererBase::GetDXGIFormat(CVideoBuffer* videoBuffer)
{
  const auto dxva_buf = dynamic_cast<DXVA::CVideoBuffer*>(videoBuffer);
  if (dxva_buf)
    return dxva_buf->format;

  return DXGI_FORMAT_UNKNOWN;
}

AVPixelFormat CRendererBase::GetAVFormat(DXGI_FORMAT dxgi_format)
{
  switch (dxgi_format)
  {
  case DXGI_FORMAT_NV12:
    return AV_PIX_FMT_NV12;
  case DXGI_FORMAT_P010:
    return AV_PIX_FMT_P010;
  case DXGI_FORMAT_P016:
    return AV_PIX_FMT_P016;
  default:
    return AV_PIX_FMT_NONE;
  }
}

DXGI_HDR_METADATA_HDR10 CRendererBase::GetDXGIHDR10MetaData(CRenderBuffer* rb)
{
  DXGI_HDR_METADATA_HDR10 hdr = {};

  constexpr int FACTOR_1 = 50000;
  constexpr int FACTOR_2 = 10000;

  if (rb->hasDisplayMetadata && rb->displayMetadata.has_primaries)
  {
    if (rb->displayMetadata.display_primaries[0][0].den == FACTOR_1 &&
        rb->displayMetadata.white_point[0].den == FACTOR_1)
    {
      hdr.RedPrimary[0] = static_cast<uint16_t>(rb->displayMetadata.display_primaries[0][0].num);
      hdr.RedPrimary[1] = static_cast<uint16_t>(rb->displayMetadata.display_primaries[0][1].num);
      hdr.GreenPrimary[0] = static_cast<uint16_t>(rb->displayMetadata.display_primaries[1][0].num);
      hdr.GreenPrimary[1] = static_cast<uint16_t>(rb->displayMetadata.display_primaries[1][1].num);
      hdr.BluePrimary[0] = static_cast<uint16_t>(rb->displayMetadata.display_primaries[2][0].num);
      hdr.BluePrimary[1] = static_cast<uint16_t>(rb->displayMetadata.display_primaries[2][1].num);
      hdr.WhitePoint[0] = static_cast<uint16_t>(rb->displayMetadata.white_point[0].num);
      hdr.WhitePoint[1] = static_cast<uint16_t>(rb->displayMetadata.white_point[1].num);
    }
    else
    {
      hdr.RedPrimary[0] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.display_primaries[0][0]));
      hdr.RedPrimary[1] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.display_primaries[0][1]));
      hdr.GreenPrimary[0] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.display_primaries[1][0]));
      hdr.GreenPrimary[1] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.display_primaries[1][1]));
      hdr.BluePrimary[0] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.display_primaries[2][0]));
      hdr.BluePrimary[1] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.display_primaries[2][1]));
      hdr.WhitePoint[0] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.white_point[0]));
      hdr.WhitePoint[1] =
          static_cast<uint16_t>(FACTOR_1 * av_q2d(rb->displayMetadata.white_point[1]));
    }
  }

  if (rb->hasDisplayMetadata && rb->displayMetadata.has_luminance)
  {
    if (rb->displayMetadata.max_luminance.den == FACTOR_2 &&
        rb->displayMetadata.min_luminance.den == FACTOR_2)
    {
      hdr.MaxMasteringLuminance = static_cast<uint32_t>(rb->displayMetadata.max_luminance.num);
      hdr.MinMasteringLuminance = static_cast<uint32_t>(rb->displayMetadata.min_luminance.num);
    }
    else
    {
      hdr.MaxMasteringLuminance =
          static_cast<uint32_t>(FACTOR_2 * av_q2d(rb->displayMetadata.max_luminance));
      hdr.MinMasteringLuminance =
          static_cast<uint32_t>(FACTOR_2 * av_q2d(rb->displayMetadata.min_luminance));
    }
  }

  if (rb->hasLightMetadata)
  {
    hdr.MaxContentLightLevel = static_cast<uint16_t>(rb->lightMetadata.MaxCLL);
    hdr.MaxFrameAverageLightLevel = static_cast<uint16_t>(rb->lightMetadata.MaxFALL);
  }

  return hdr;
}

#if defined(TARGET_WINDOWS_STORE)
void CRendererBase::StopDolbyVisionOutput(CRenderBuffer* rb)
{
  if (!m_DolbyVisionOutput)
    return;

  DX::Windowing()->SetDolbyVisionOutput(false);
  m_DolbyVisionOutput = false;
  // reapply the HDR10/SDR state for the frame being rendered
  m_HdrType = HDR_TYPE::HDR_INVALID;
  ProcessHDR(rb);
}
#endif

void CRendererBase::ProcessHDR(CRenderBuffer* rb)
{
#if defined(TARGET_WINDOWS_STORE)
  // only frames reshaped by the Dolby Vision effect may be output as Dolby Vision, which also
  // needs HDR output
  const bool useDolbyVision = rb->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION &&
                              m_dolbyVisionEffect && rb->doviRpu && m_canRenderDolbyVision &&
                              (m_AutoSwitchHDR || DX::Windowing()->IsHDROutput());

  if (useDolbyVision != m_DolbyVisionOutput &&
      DX::Windowing()->SetDolbyVisionOutput(useDolbyVision))
    m_DolbyVisionOutput = useDolbyVision;
#endif

  if (m_AutoSwitchHDR &&
      (rb->color_transfer == AVCOL_TRC_SMPTE2084 || rb->color_transfer == AVCOL_TRC_ARIB_STD_B67 ||
       (m_DolbyVisionOutput && rb->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)) &&
      !DX::Windowing()->IsHDROutput())
  {
    DX::Windowing()->ToggleHDR(); // Toggle display HDR ON
  }

  if (!DX::Windowing()->IsHDROutput())
  {
    if (m_HdrType != HDR_TYPE::HDR_NONE_SDR)
    {
      m_HdrType = HDR_TYPE::HDR_NONE_SDR;
      m_lastHdr10 = {};
    }
    return;
  }

  // Dolby Vision
  if (m_DolbyVisionOutput && rb->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    DXGI_HDR_METADATA_HDR10 hdr10 = GetDXGIHDR10MetaData(rb);
    if (m_HdrType == HDR_TYPE::HDR_DOLBYVISION)
    {
      // Set HDR10 metadata only if it differs from previous
      if (0 != std::memcmp(&hdr10, &m_lastHdr10, sizeof(hdr10)))
      {
        DX::Windowing()->SetHdrMetaData(hdr10);
        m_lastHdr10 = hdr10;
      }
    }
    else
    {
      if (rb->hasDisplayMetadata || rb->hasLightMetadata)
      {
        CLog::LogF(LOGDEBUG,
                   "Dolby Vision: submitting available HDR10 static metadata (mastering: {}, "
                   "content light: {})",
                   rb->hasDisplayMetadata, rb->hasLightMetadata);
        DX::Windowing()->SetHdrMetaData(hdr10);
        m_lastHdr10 = hdr10;
      }
      else
      {
        CLog::LogF(LOGDEBUG, "Dolby Vision: no HDR10 static metadata is present");
      }
      DX::Windowing()->SetHdrColorSpace(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
      m_HdrType = HDR_TYPE::HDR_DOLBYVISION;
    }
  }
  // HDR10
  else if (rb->color_transfer == AVCOL_TRC_SMPTE2084 && rb->primaries == AVCOL_PRI_BT2020)
  {
    DXGI_HDR_METADATA_HDR10 hdr10 = GetDXGIHDR10MetaData(rb);
    if (m_HdrType == HDR_TYPE::HDR_HDR10)
    {
      // Sets HDR10 metadata only if it differs from previous
      if (0 != std::memcmp(&hdr10, &m_lastHdr10, sizeof(hdr10)))
      {
        DX::Windowing()->SetHdrMetaData(hdr10);
        m_lastHdr10 = hdr10;
      }
    }
    else
    {
      // Sets HDR10 metadata and enables HDR10 color space (switch to HDR rendering)
      DX::Windowing()->SetHdrMetaData(hdr10);
      CLog::LogF(LOGINFO, "Switching to HDR rendering");
      DX::Windowing()->SetHdrColorSpace(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
      m_HdrType = HDR_TYPE::HDR_HDR10;
      m_lastHdr10 = hdr10;
    }
  }
  // HLG
  else if (rb->color_transfer == AVCOL_TRC_ARIB_STD_B67 && rb->primaries == AVCOL_PRI_BT2020)
  {
    if (m_HdrType != HDR_TYPE::HDR_HLG)
    {
      // Windows 10 doesn't support HLG HDR passthrough
      // It's used HDR10 with reference metadata and shaders to convert HLG transfer to PQ transfer
      // Values according BT.2100 recommendations
      DXGI_HDR_METADATA_HDR10 hdr10 = {};
      hdr10.RedPrimary[0] = 34000; // Display P3 primaries
      hdr10.RedPrimary[1] = 16000;
      hdr10.GreenPrimary[0] = 13250;
      hdr10.GreenPrimary[1] = 34500;
      hdr10.BluePrimary[0] = 7500;
      hdr10.BluePrimary[1] = 3000;
      hdr10.WhitePoint[0] = 15635;
      hdr10.WhitePoint[1] = 16450;
      hdr10.MaxMasteringLuminance = 1000 * 10000; // 1000 nits
      hdr10.MinMasteringLuminance = 50; // 0.005 nits
      DX::Windowing()->SetHdrMetaData(hdr10);
      CLog::LogF(LOGINFO, "Switching to HDR rendering");
      DX::Windowing()->SetHdrColorSpace(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
      m_HdrType = HDR_TYPE::HDR_HLG;
      m_lastHdr10 = hdr10;
    }
  }
  // SDR
  else
  {
    if (m_HdrType != HDR_TYPE::HDR_NONE_SDR)
    {
      // Switch to SDR rendering
      CLog::LogF(LOGINFO, "Switching to SDR rendering");
      if (m_AutoSwitchHDR)
      {
        // color space already sdr or set by the swap chain re-creation
        if (DX::Windowing()->IsHDROutput())
          DX::Windowing()->ToggleHDR(); // Toggle display HDR OFF
      }
      else
      {
        DX::Windowing()->SetHdrColorSpace(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
      }
      m_HdrType = HDR_TYPE::HDR_NONE_SDR;
      m_lastHdr10 = {};
    }
  }
}

DEBUG_INFO_VIDEO CRendererBase::GetDebugInfo(int idx)
{
  if (idx < 0 || idx >= NUM_BUFFERS)
    return {};

  CRenderBuffer* rb = m_renderBuffers[idx].get();

  const char* px = av_get_pix_fmt_name(rb->pixelFormat);
  const char* pr = av_color_primaries_name(rb->primaries);
  const char* opr = av_color_primaries_name(rb->m_originalPrimaries);
  const char* tr = av_color_transfer_name(rb->color_transfer);

  const std::string pixel = px ? px : "unknown";
  const std::string oprim = opr ? opr : "unknown";
  const std::string trans = tr ? tr : "unknown";
  const std::string prim =
      (rb->primaries != rb->m_originalPrimaries) ? (oprim + ">" + (pr ? pr : "unknown")) : oprim;

  const int max = static_cast<int>(std::exp2(rb->bits));
  const int range_min = rb->full_range ? 0 : (max * 16) / 256;
  const int range_max = rb->full_range ? max - 1 : (max * 235) / 256;

  DEBUG_INFO_VIDEO info;

  info.videoSource = StringUtils::Format(
      "Source: {}x{}{}, fr: {:.3f}, pixel: {} {}-bit, range: {}-{}, matx: {}, trc: {}",
      m_sourceWidth, m_sourceHeight, (rb->pictureFlags & DVP_FLAG_INTERLACED) ? "i" : "p", m_fps,
      pixel, rb->bits, range_min, range_max, prim, trans);

  info.metaPrim = "Primaries (meta): ";
  info.metaLight = "HDR light (meta): ";

  if (rb->hasDisplayMetadata && rb->displayMetadata.has_primaries &&
      rb->displayMetadata.display_primaries[0][0].num)
  {
    double prim[3][2];
    double wp[2];

    for (int i = 0; i < 3; i++)
    {
      for (int j = 0; j < 2; j++)
        prim[i][j] = static_cast<double>(rb->displayMetadata.display_primaries[i][j].num) /
                     static_cast<double>(rb->displayMetadata.display_primaries[i][j].den);
    }

    for (int j = 0; j < 2; j++)
      wp[j] = static_cast<double>(rb->displayMetadata.white_point[j].num) /
              static_cast<double>(rb->displayMetadata.white_point[j].den);

    info.metaPrim += StringUtils::Format(
        "R({:.3f} {:.3f}), G({:.3f} {:.3f}), B({:.3f} {:.3f}), WP({:.3f} {:.3f})", prim[0][0],
        prim[0][1], prim[1][0], prim[1][1], prim[2][0], prim[2][1], wp[0], wp[1]);
  }
  else
  {
    info.metaPrim += "none";
  }

  if (rb->hasDisplayMetadata && rb->displayMetadata.has_luminance &&
      rb->displayMetadata.max_luminance.num)
  {
    double maxML = static_cast<double>(rb->displayMetadata.max_luminance.num) /
                   static_cast<double>(rb->displayMetadata.max_luminance.den);
    double minML = static_cast<double>(rb->displayMetadata.min_luminance.num) /
                   static_cast<double>(rb->displayMetadata.min_luminance.den);

    info.metaLight += StringUtils::Format("max ML: {:.0f}, min ML: {:.4f}", maxML, minML);

    if (rb->hasLightMetadata && rb->lightMetadata.MaxCLL)
    {
      info.metaLight += StringUtils::Format(", max CLL: {}, max FALL: {}", rb->lightMetadata.MaxCLL,
                                            rb->lightMetadata.MaxFALL);
    }
  }
  else
  {
    info.metaLight += "none";
  }

  if (m_outputShader)
    info.shader = m_outputShader->GetDebugInfo();

  info.render =
      StringUtils::Format("Render method: {}, IT: {}x{} {}", m_renderMethodName,
                          m_IntermediateTarget.GetWidth(), m_IntermediateTarget.GetHeight(),
                          DX::DXGIFormatToShortString(m_IntermediateTarget.GetFormat()));

  std::string rmInfo = GetRenderMethodDebugInfo();
  if (!rmInfo.empty())
  {
    info.render.append(", ");
    info.render.append(rmInfo);
  }

  return info;
}

bool CRendererBase::IntendToRenderAsHDR(const VideoPicture& picture)
{
  const bool streamIsHDR = IsHdrStream(picture, CanRenderDolbyVision());

  const bool canDisplayHDR =
      DX::Windowing()->IsHDROutput() || DX::Windowing()->IsHDRDisplaySettingEnabled();

  return streamIsHDR && canDisplayHDR;
}

bool CRendererBase::Supports(ERENDERFEATURE feature) const
{
  if (feature == RENDERFEATURE_BRIGHTNESS || feature == RENDERFEATURE_CONTRAST ||
      feature == RENDERFEATURE_STRETCH || feature == RENDERFEATURE_NONLINSTRETCH ||
      feature == RENDERFEATURE_ZOOM || feature == RENDERFEATURE_VERTICAL_SHIFT ||
      feature == RENDERFEATURE_PIXEL_RATIO || feature == RENDERFEATURE_ROTATION ||
      feature == RENDERFEATURE_POSTPROCESS || feature == RENDERFEATURE_TONEMAP)
    return true;

  if (feature == RENDERFEATURE_HUE || feature == RENDERFEATURE_SATURATION)
    return m_hdrStream && !m_dolbyVisionEffect && CanAdjustHDRHueSaturation();

  if (feature == RENDERFEATURE_GAMMA)
    return !m_hdrStream && !m_dolbyVisionEffect;

  return false;
}
