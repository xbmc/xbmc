/*
 *  Copyright (C) 2017-2019 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererShaders.h"

#include "DVDCodecs/Video/DXVA.h"
#if defined(TARGET_WINDOWS_STORE)
#include "DolbyVisionEffect.h"
#endif
#include "VideoRenderers/VideoShaders/ToneMappers.h"
#include "WIN32Util.h"
#include "rendering/dx/RenderContext.h"
#include "utils/CPUInfo.h"
#if !defined(_M_ARM) && !defined(_M_ARM64)
#include "utils/gpu_memcpy_sse4.h"
#endif
#include "utils/log.h"
#include "utils/memcpy_sse2.h"
#include "windowing/GraphicContext.h"

#include <algorithm>
#include <cmath>
#include <tuple>

#include <ppl.h>

using namespace Microsoft::WRL;

#if defined(TARGET_WINDOWS_STORE)
namespace
{
// formats the Dolby Vision effect can be fed: decoder textures, or software frames uploaded as P010
bool IsDolbyVisionEffectFormat(AVPixelFormat format)
{
  return format == AV_PIX_FMT_D3D11VA_VLD || format == AV_PIX_FMT_YUV420P10;
}

CDolbyVisionEffect::StreamInfo GetStreamInfo(const DoviRpu& rpu,
                                             AVColorSpace colorSpace,
                                             AVColorTransferCharacteristic colorTransfer,
                                             bool fullRange,
                                             bool hasDisplayMetadata,
                                             const AVMasteringDisplayMetadata& displayMetadata)
{
  CDolbyVisionEffect::StreamInfo stream;
  stream.profile = rpu.profile;
  stream.compatibilityId = rpu.compatibilityId;
  stream.colorSpace = colorSpace;
  stream.colorTransfer = colorTransfer;
  stream.fullRange = fullRange;
  if (hasDisplayMetadata && displayMetadata.has_luminance)
    stream.maxMasteringLuminance =
        static_cast<unsigned>(std::lround(av_q2d(displayMetadata.max_luminance)));
  return stream;
}

std::unique_ptr<CDolbyVisionEffect> OpenEffect(bool hdr,
                                               float fps,
                                               const CDolbyVisionEffect::StreamInfo& stream)
{
  auto effect = std::make_unique<CDolbyVisionEffect>();
  if (!effect->Open(hdr, fps, stream))
    return nullptr;
  return effect;
}
} // namespace
#endif

namespace
{
// The textures the planes of a picture are drawn from, one row for each format the renderer takes
struct PlaneTextures
{
  AVPixelFormat format;
  DXGI_FORMAT first;
  DXGI_FORMAT others;
};

constexpr PlaneTextures FORMATS[] = {
    {AV_PIX_FMT_NV12, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM},
    {AV_PIX_FMT_YUV420P, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM},
    {AV_PIX_FMT_P010, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16G16_UNORM},
    {AV_PIX_FMT_YUV420P10, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_P016, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16G16_UNORM},
    {AV_PIX_FMT_YUV420P16, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_YUV422P, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM},
    {AV_PIX_FMT_YUV422P10, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_YUV422P12, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_YUV444P, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM},
    {AV_PIX_FMT_YUV444P10, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_YUV444P12, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_GBRP, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM},
    {AV_PIX_FMT_GBRP10, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
    {AV_PIX_FMT_GBRP12, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM},
};

const PlaneTextures* FindTextures(AVPixelFormat format)
{
  const auto it = std::ranges::find(FORMATS, format, &PlaneTextures::format);
  return it != std::end(FORMATS) ? it : nullptr;
}
} // namespace

struct CRendererShaders::PlaneCache
{
  using Key = std::tuple<ID3D11Resource*, unsigned, DXGI_FORMAT>;
  ID3D11Resource* array{nullptr};
  std::map<Key, ComPtr<ID3D11ShaderResourceView>> views;
};

CRendererBase* CRendererShaders::Create(CVideoSettings& videoSettings)
{
  return new CRendererShaders(videoSettings);
}

void CRendererShaders::GetWeight(std::map<RenderMethod, int>& weights, const VideoPicture& picture)
{
  unsigned weight = 0;
  const AVPixelFormat av_pixel_format = picture.videoBuffer->GetFormat();

  if (av_pixel_format == AV_PIX_FMT_D3D11VA_VLD)
  {
    if (IsHWPicSupported(picture))
      weight += 1000; // support natively
    else
      weight += 200; // double copying (GPU->CPU->GPU)
  }
  else if (const PlaneTextures* textures = FindTextures(av_pixel_format))
  {
    // every feature level has the 8 bit textures
    if (textures->first == DXGI_FORMAT_R8_UNORM ||
        (DX::Windowing()->IsFormatSupport(textures->first, D3D11_FORMAT_SUPPORT_TEXTURE2D) &&
         DX::Windowing()->IsFormatSupport(textures->others, D3D11_FORMAT_SUPPORT_TEXTURE2D)))
      weight += 500; // single copying
    else
      CLog::LogF(LOGWARNING, "Texture format {} / {} is not supported.",
                 DX::DXGIFormatToString(textures->first), DX::DXGIFormatToString(textures->others));
  }

#if defined(TARGET_WINDOWS_STORE)
  // Dolby Vision is only reshaped by the renderer effect on this path
  if (picture.doviRpu && IsDolbyVisionEffectFormat(av_pixel_format))
  {
    static const bool effectAvailable = CDolbyVisionEffect::IsAvailable();
    if (effectAvailable)
      weight += 2000;
  }
#endif

  if (weight > 0)
    weights[RENDER_PS] = weight;
}

std::vector<AVPixelFormat> CRendererShaders::GetRenderFormats()
{
  std::vector<AVPixelFormat> formats{AV_PIX_FMT_D3D11VA_VLD};
  for (const PlaneTextures& textures : FORMATS)
    formats.push_back(textures.format);

  return formats;
}

CRendererShaders::CRendererShaders(CVideoSettings& videoSettings) : CRendererHQ(videoSettings)
{
  m_renderMethodName = "Pixel Shaders";
  Register();
}

CRendererShaders::~CRendererShaders()
{
  Unregister();
}

void CRendererShaders::ResetShaderResources()
{
  m_intermediateState = {};
  if (auto cache = m_planeCache.lock())
    *cache = {};
  for (const auto& buffer : m_renderBuffers)
  {
    if (buffer)
      static_cast<CRenderBufferImpl*>(buffer.get())->ResetViews();
  }
#if defined(TARGET_WINDOWS_STORE)
  ResetDolbyVisionEffect();
#endif
}

bool CRendererShaders::Supports(ERENDERFEATURE feature) const
{
  // the Dolby Vision effect bypasses the YUV shader and the HDR output stage
  if (feature == RENDERFEATURE_HUE || feature == RENDERFEATURE_SATURATION)
    return !m_dolbyVisionEffect;

  return CRendererBase::Supports(feature);
}

bool CRendererShaders::Supports(ESCALINGMETHOD method) const
{
  if (method == VS_SCALINGMETHOD_LINEAR)
    return true;

  return __super::Supports(method);
}

bool CRendererShaders::Configure(const VideoPicture& picture, float fps, unsigned orientation)
{
  ResetShaderResources();
  if (__super::Configure(picture, fps, orientation))
  {
    m_format = picture.videoBuffer->GetFormat();
    if (m_format == AV_PIX_FMT_D3D11VA_VLD)
    {
      const DXGI_FORMAT dxgi_format = GetDXGIFormat(picture);

      // if decoded texture isn't supported in shaders
      // then change format to supported via copying
      if (!IsHWPicSupported(picture))
        m_format = GetAVFormat(dxgi_format);
    }
    m_srcPrimaries = picture.color_primaries;
    DXGI_FORMAT intermediateFormat = CalcIntermediateTargetFormat();
#if defined(TARGET_WINDOWS_STORE)
    m_dvUpload.Release();
    m_dolbyVisionEffect =
        picture.doviRpu && IsDolbyVisionEffectFormat(picture.videoBuffer->GetFormat());
    if (m_dolbyVisionEffect)
    {
      // opened before the first ProcessHDR(), which only switches to Dolby Vision output for a
      // working effect
      m_dvEffect = OpenEffect(IntendToRenderAsHDR(picture), m_fps,
                              GetStreamInfo(*picture.doviRpu, picture.color_space,
                                            picture.color_transfer, picture.color_range == 1,
                                            picture.hasDisplayMetadata, picture.displayMetadata));
      m_dvEffectDolbyVisionOutput = m_DolbyVisionOutput;
      if (m_dvEffect)
      {
        m_dvEffectProfile = picture.doviRpu->profile;
        m_dvEffectCompatibilityId = picture.doviRpu->compatibilityId;
        intermediateFormat = m_dvEffect->GetOutputFormat();
      }
      else
        DisableDolbyVisionEffect("Unable to open the Dolby Vision effect");
    }
#endif

    CreateIntermediateTarget(m_sourceWidth, m_sourceHeight, false, intermediateFormat);
    return true;
  }
  return false;
}

bool CRendererShaders::ChangePictureSize(const VideoPicture& picture)
{
  // Configure() decides from a decoder's texture whether it is drawn as it is or copied first
  if (picture.videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD)
    return false;

#if defined(TARGET_WINDOWS_STORE)
  // Configure() opens the Dolby Vision effect and sizes its textures
  if (m_dolbyVisionEffect || picture.doviRpu)
    return false;
#endif

  Flush(false);
  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  ResetScaler();

  return CreateIntermediateTarget(m_sourceWidth, m_sourceHeight, false,
                                  CalcIntermediateTargetFormat());
}

void CRendererShaders::RenderImpl(CD3DTexture& target, CRect& sourceRect, CPoint(&destPoints)[4], uint32_t flags)
{
  if (!m_colorShader)
    return;

  // reset scissors and viewport
  CD3D11_VIEWPORT viewPort(0.0f, 0.0f,
    static_cast<float>(target.GetWidth()),
    static_cast<float>(target.GetHeight()));
  DX::DeviceResources::Get()->GetD3DContext()->RSSetViewports(1, &viewPort);
  DX::Windowing()->ResetScissors();

  CRenderBuffer* buf = m_renderBuffers[m_iBufferIndex].get();

  // view sized target: convert and scale in one pass, the output pass then copies 1:1
  const bool viewSized = target.GetWidth() != m_sourceWidth || target.GetHeight() != m_sourceHeight;
  CRect src = sourceRect;
  CRect dst = sourceRect;
  if (viewSized)
  {
    dst = CRect(destPoints[0], destPoints[2]);
    CWIN32Util::CropSource(src, dst,
                           CRect(0.0f, 0.0f, static_cast<float>(target.GetWidth()),
                                 static_cast<float>(target.GetHeight())));
  }

#if defined(TARGET_WINDOWS_STORE)
  if (RenderDolbyVision(target, buf))
  {
    if (!HasHQScaler())
      ReorderDrawPoints(CRect(destPoints[0], destPoints[2]), destPoints);
    return;
  }
  m_dvCopiedTarget = nullptr;
#endif

  CPoint dstPoints[4];
  dst.GetQuad(dstPoints);

  if (!m_reuseIntermediate)
  {
    m_colorShader->SetParams(m_videoSettings.m_Contrast, m_videoSettings.m_Brightness,
                             m_hdrStream ? 50.0f : m_videoSettings.m_Hue,
                             m_hdrStream ? 50.0f : m_videoSettings.m_Saturation,
                             DX::Windowing()->UseLimitedColor());
    if (m_colorShaderHueSat != AVCOL_TRC_UNSPECIFIED)
      m_colorShader->SetHueSaturation(
          (m_videoSettings.m_Hue - 50.0f) * 3.6f, m_videoSettings.m_Saturation * 0.02f,
          CToneMappers::GetPeakLuminanceValue(buf->hasDisplayMetadata, buf->displayMetadata,
                                              buf->hasLightMetadata, buf->lightMetadata));
    m_colorShader->SetColParams(buf->color_space, buf->bits, !buf->full_range, buf->texBits);
    m_colorShader->Render(src, dstPoints, buf, target);
  }

  // the output pass draws with a full back buffer viewport, move the picture to the eye's half
  // in the split stereo modes (the HQ scaler does it itself)
  const auto& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (viewSized)
  {
    context.StereoCorrection(dst).GetQuad(destPoints);
    sourceRect = dst;
  }
  else if (!HasHQScaler())
    ReorderDrawPoints(context.StereoCorrection(CRect(destPoints[0], destPoints[2])), destPoints);
}

#if defined(TARGET_WINDOWS_STORE)
void CRendererShaders::ResetDolbyVisionEffect()
{
  m_dvEffect.reset();
  m_dvOutput = nullptr;
  m_dvCopiedTarget = nullptr;
  m_dvFrameIdx = UINT64_MAX;
  m_dvEffectProfile = -1;
  m_dvEffectCompatibilityId = -1;
}

void CRendererShaders::DisableDolbyVisionEffect(const char* reason)
{
  // Not retried until the next Configure(): ProcessHDR() would otherwise switch the HDMI output
  // in and out of Dolby Vision mode.
  CLog::LogF(LOGERROR, "{}, Dolby Vision effect disabled for this stream", reason);
  ResetDolbyVisionEffect();
  m_dolbyVisionEffect = false;
  CreateIntermediateTarget(m_sourceWidth, m_sourceHeight, false, CalcIntermediateTargetFormat());
  m_reuseIntermediate = false;
  if (m_iNumBuffers)
    StopDolbyVisionOutput(m_renderBuffers[m_iBufferIndex].get());
}

bool CRendererShaders::RenderDolbyVision(CD3DTexture& target, CRenderBuffer* buf)
{
  // ProcessHDR() keeps Dolby Vision output off for a frame without an RPU, which the P010
  // shader draws instead
  if (!m_dolbyVisionEffect || !buf->doviRpu)
    return false;

  // The display reports its own colour volume only once it is in Dolby Vision mode, and the
  // stream's profile sets the input type and the RPU prefix, so the effect is reopened when
  // the output mode or the profile changes.
  const bool hdr = ActualRenderAsHDR();
  if (!m_dvEffect || m_dvEffect->IsHdrOutput() != hdr ||
      m_dvEffectDolbyVisionOutput != m_DolbyVisionOutput ||
      m_dvEffectProfile != buf->doviRpu->profile ||
      m_dvEffectCompatibilityId != buf->doviRpu->compatibilityId)
  {
    m_dvEffectDolbyVisionOutput = m_DolbyVisionOutput;
    ResetDolbyVisionEffect();
    m_reuseIntermediate = false;
    m_dvEffect =
        OpenEffect(hdr, m_fps,
                   GetStreamInfo(*buf->doviRpu, buf->color_space, buf->color_transfer,
                                 buf->full_range, buf->hasDisplayMetadata, buf->displayMetadata));
    if (!m_dvEffect)
    {
      DisableDolbyVisionEffect("Unable to reopen the Dolby Vision effect");
      return false;
    }
    m_dvEffectProfile = buf->doviRpu->profile;
    m_dvEffectCompatibilityId = buf->doviRpu->compatibilityId;
    CreateIntermediateTarget(m_sourceWidth, m_sourceHeight, false, m_dvEffect->GetOutputFormat());
  }

  // a frame shown more than once must not be fed to the effect again
  if (buf->frameIdx != m_dvFrameIdx)
  {
    ComPtr<ID3D11Resource> resource;
    unsigned index = 0;
    if (buf->videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD)
    {
      if (FAILED(buf->GetResource(&resource, &index)))
      {
        DisableDolbyVisionEffect("Unable to open the decoder texture");
        return false;
      }
    }
    else
    {
      if (!UploadDolbyVisionFrame(buf))
      {
        DisableDolbyVisionEffect("Unable to upload the frame");
        return false;
      }
      resource = m_dvUpload.Get();
    }

    const LONGLONG time =
        m_fps > 0.0f ? static_cast<LONGLONG>(buf->frameIdx / 2 * 10000000.0 / m_fps) : 0;
    ID3D11Texture2D* output = nullptr;
    const HRESULT hr =
        m_dvEffect->Process(resource.Get(), index, buf->doviRpu->data, time, &output);
    m_dvFrameIdx = buf->frameIdx;
    if (FAILED(hr))
    {
      DisableDolbyVisionEffect("Dolby Vision effect processing failed");
      return false;
    }
    // without new output the target keeps showing the previous one
    if (output)
    {
      m_dvOutput = output;
      // The effect can reuse a texture for a different picture.
      m_dvCopiedTarget = nullptr;
    }
  }

  if (!m_dvOutput)
    return false;

  if (m_dvCopiedTarget && m_dvCopiedTarget == target.Get())
    return true;

  D3D11_TEXTURE2D_DESC desc;
  m_dvOutput->GetDesc(&desc);
  const D3D11_BOX box{
      0, 0, 0, std::min(desc.Width, target.GetWidth()), std::min(desc.Height, target.GetHeight()),
      1};
  DX::DeviceResources::Get()->GetD3DContext()->CopySubresourceRegion(target.Get(), 0, 0, 0, 0,
                                                                     m_dvOutput, 0, &box);
  m_dvCopiedTarget = target.Get();
  return true;
}

bool CRendererShaders::UploadDolbyVisionFrame(CRenderBuffer* buf)
{
  if (!m_dvUpload.Get() && !m_dvUpload.Create(FFALIGN(m_sourceWidth, 2), FFALIGN(m_sourceHeight, 2),
                                              1, D3D11_USAGE_DYNAMIC, DXGI_FORMAT_P010))
  {
    CLog::LogF(LOGERROR, "Unable to create the Dolby Vision upload texture");
    return false;
  }

  D3D11_MAPPED_SUBRESOURCE map;
  if (!m_dvUpload.LockRect(0, &map, D3D11_MAP_WRITE_DISCARD))
    return false;

  uint8_t* src[3];
  int srcStrides[3];
  buf->videoBuffer->GetPlanes(src);
  buf->videoBuffer->GetStrides(srcStrides);

  auto* data = static_cast<uint8_t*>(map.pData);
  uint8_t* dst[] = {data, data + m_dvUpload.GetHeight() * map.RowPitch};
  const int dstStrides[] = {static_cast<int>(map.RowPitch), static_cast<int>(map.RowPitch)};
  convert_yuv420_p01x(src, srcStrides, m_sourceHeight, m_sourceWidth, dst, dstStrides, 10);

  return m_dvUpload.UnlockRect(0);
}
#endif

void CRendererShaders::CheckVideoParameters()
{
  __super::CheckVideoParameters();

  CRenderBuffer* buf = m_renderBuffers[m_iBufferIndex].get();
  if (buf->primaries != m_srcPrimaries)
  {
    // source params is changed, reset shader
    m_srcPrimaries = buf->primaries;
    m_colorShader.reset();
  }
  if (m_hueSatTransfer != m_colorShaderHueSat)
  {
    m_colorShaderHueSat = m_hueSatTransfer;
    m_colorShader.reset();
  }
}

void CRendererShaders::UpdateVideoFilters()
{
  __super::UpdateVideoFilters();

  if (!m_colorShader)
  {
    m_intermediateState = {};
    m_colorShader = std::make_unique<CYUV2RGBShader>();

    AVColorPrimaries dstPrimaries = AVCOL_PRI_BT709;

    if (DX::Windowing()->IsHDROutput() &&
        (m_srcPrimaries == AVCOL_PRI_BT709 || m_srcPrimaries == AVCOL_PRI_BT2020))
      dstPrimaries = m_srcPrimaries;

    if (!m_colorShader->Create(m_format, dstPrimaries, m_srcPrimaries, nullptr,
                               m_colorShaderHueSat))
    {
      // we are in a big trouble
      CLog::LogF(LOGERROR, "unable to create YUV->RGB shader, rendering is not possible");
      m_colorShader.reset();
    }
  }

  // when downscaling without HQ scaler, a view sized target saves converting at source size.
  // The Dolby Vision effect output is copied as is, so it needs a source sized target.
  const bool viewSized = !m_dolbyVisionEffect && !HasHQScaler() && !m_renderOrientation &&
                         m_viewWidth <= m_sourceWidth && m_viewHeight <= m_sourceHeight &&
                         (m_viewWidth < m_sourceWidth || m_viewHeight < m_sourceHeight);
  CreateIntermediateTarget(viewSized ? m_viewWidth : m_sourceWidth,
                           viewSized ? m_viewHeight : m_sourceHeight, false,
                           m_IntermediateTarget.GetFormat());
#if defined(TARGET_WINDOWS_STORE)
  // Rebuilding the output shader or the intermediate target invalidates the base state.
  if (m_intermediateState.bufferIndex < 0)
    m_dvCopiedTarget = nullptr;
#endif
}

bool CRendererShaders::IsHWPicSupported(const VideoPicture& picture)
{
  // checking support of decoder texture in shaders
  const DXGI_FORMAT dxgi_format = GetDXGIFormat(picture);
  if (dxgi_format != DXGI_FORMAT_UNKNOWN)
  {
    CD3D11_TEXTURE2D_DESC texDesc(
      dxgi_format,
      FFALIGN(picture.iWidth, 32),
      FFALIGN(picture.iHeight, 32),
      1, 1,
      D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE,
      D3D11_USAGE_DEFAULT
    );

    ComPtr<ID3D11Device> pDevice = DX::DeviceResources::Get()->GetD3DDevice();
    return SUCCEEDED(pDevice->CreateTexture2D(&texDesc, nullptr, nullptr));
  }
  return false;
}

DXGI_FORMAT CRendererShaders::CalcIntermediateTargetFormat() const
{
  // Default value: same as the back buffer
  DXGI_FORMAT format{DX::Windowing()->GetBackBuffer().GetFormat()};

  // High precision setting not enabled: use back buffer format, 8 or 10 bits
  // enabled: look for higher quality format
  if (!DX::Windowing()->IsHighPrecisionProcessingSettingEnabled())
    return format;

  UINT reqSupport{D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_RENDER_TARGET};

  // Preferred: float16 as the yuv-rgb conversion takes place in float
  // => avoids a conversion / quantization round-trip, but uses more memory / bandwidth
  const std::array hdrformats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM,
                              DXGI_FORMAT_R32G32B32A32_FLOAT};

  const auto it =
      std::find_if(hdrformats.cbegin(), hdrformats.cend(), [&](DXGI_FORMAT outputFormat) {
        return DX::Windowing()->IsFormatSupport(outputFormat, reqSupport);
      });

  if (it != hdrformats.cend())
    format = *it;
  else
    CLog::LogF(LOGDEBUG, "no compatible high precision format found.");

  return format;
}

CRenderBuffer* CRendererShaders::CreateBuffer()
{
#if defined(TARGET_WINDOWS_STORE)
  if (!m_iNumBuffers)
    m_dvCopiedTarget = nullptr;
#endif
  return new CRenderBufferImpl(*this);
}

CRendererShaders::CRenderBufferImpl::CRenderBufferImpl(CRendererShaders& renderer)
  : CRenderBuffer(renderer.m_format, renderer.m_sourceWidth, renderer.m_sourceHeight)
{
  if (av_format == AV_PIX_FMT_D3D11VA_VLD)
  {
    m_planeCache = renderer.m_planeCache.lock();
    if (!m_planeCache)
    {
      m_planeCache = std::make_shared<PlaneCache>();
      renderer.m_planeCache = m_planeCache;
    }
    m_viewCount = 2;
    return;
  }

  const PlaneTextures* textures = FindTextures(av_format);
  if (!textures)
    return;

  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(av_format);
  m_viewCount = av_pix_fmt_count_planes(av_format);
  // the bits of a texel that the samples reach
  texBits = desc->comp[0].depth + desc->comp[0].shift;

  for (size_t i = 0; i < m_viewCount; i++)
  {
    // a subsampled plane is rounded up, as FFmpeg sizes it
    const unsigned shiftW = i ? desc->log2_chroma_w : 0;
    const unsigned shiftH = i ? desc->log2_chroma_h : 0;
    const unsigned w = (m_width + (1u << shiftW) - 1) >> shiftW;
    const unsigned h = (m_height + (1u << shiftH) - 1) >> shiftH;
    const bool uv = i && !(desc->flags & AV_PIX_FMT_FLAG_RGB);

    DXGI_FORMAT format = i ? textures->others : textures->first;
    // FL 9.x doesn't support DXGI_FORMAT_R8G8_UNORM, so we have to use SNORM and correct values in shader
    if (format == DXGI_FORMAT_R8G8_UNORM &&
        !DX::Windowing()->IsFormatSupport(format, D3D11_FORMAT_SUPPORT_TEXTURE2D))
      format = DXGI_FORMAT_R8G8_SNORM;

    if (!m_textures[i].Create(w, h, 1, D3D11_USAGE_DYNAMIC, format))
      break;

    // clear plane
    D3D11_MAPPED_SUBRESOURCE mapping = {};
    if (m_textures[i].LockRect(0, &mapping, D3D11_MAP_WRITE_DISCARD))
    {
      if (textures->first == DXGI_FORMAT_R8_UNORM)
        memset(mapping.pData, uv ? 0x80 : 0, mapping.RowPitch * h);
      else
        wmemset(static_cast<wchar_t*>(mapping.pData), uv ? 0x8000 : 0, mapping.RowPitch * h >> 1);

      if (m_textures[i].UnlockRect(0))
      {
      }
    }
  }
}

CRendererShaders::CRenderBufferImpl::~CRenderBufferImpl()
{
  CRenderBufferImpl::ReleasePicture();
}

void CRendererShaders::CRenderBufferImpl::AppendPicture(const VideoPicture& picture)
{
  __super::AppendPicture(picture);

  if (videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD)
  {
    if (AV_PIX_FMT_D3D11VA_VLD != av_format)
      QueueCopyFromGPU();

    const auto hw = dynamic_cast<DXVA::CVideoBuffer*>(videoBuffer);
    m_widthTex = hw->width;
    m_heightTex = hw->height;
  }
}

bool CRendererShaders::CRenderBufferImpl::UploadBuffer()
{
  if (!videoBuffer)
    return false;

  if (videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD)
  {
    if (AV_PIX_FMT_D3D11VA_VLD == av_format)
      m_bLoaded = true;
    else
      m_bLoaded = UploadFromGPU();
  }
  else
    m_bLoaded = UploadFromBuffer();

  return m_bLoaded;
}

unsigned CRendererShaders::CRenderBufferImpl::GetViewCount() const
{
  return m_viewCount;
}

HRESULT CRendererShaders::CRenderBufferImpl::GetResource(ID3D11Resource** ppResource,
                                                         unsigned* index) const
{
  const HRESULT hr = __super::GetResource(ppResource, index);
  // Even a Dolby Vision frame that needs no views can replace the entire decoder array.
  if (SUCCEEDED(hr) && m_planeCache && m_planeCache->array && m_planeCache->array != *ppResource)
    *m_planeCache = {};
  return hr;
}

ID3D11View* CRendererShaders::CRenderBufferImpl::GetView(unsigned viewIdx)
{
  if (videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD &&
    AV_PIX_FMT_D3D11VA_VLD == av_format)
  {
    if (m_planes[viewIdx])
      return m_planes[viewIdx].Get();

    unsigned arrayIdx;
    ComPtr<ID3D11Resource> pResource;
    if (FAILED(GetResource(&pResource, &arrayIdx)))
    {
      CLog::LogF(LOGERROR, "unable to open d3d11va resource.");
      return nullptr;
    }

    const auto dxva_format = CRendererBase::GetDXGIFormat(videoBuffer);
    // impossible but we check
    const PlaneTextures* textures = FindTextures(CRendererBase::GetAVFormat(dxva_format));
    if (!textures)
      return nullptr;

    const DXGI_FORMAT format = viewIdx ? textures->others : textures->first;
    const PlaneCache::Key key{pResource.Get(), arrayIdx, format};
    auto& cache = *m_planeCache;
    if (const auto it = cache.views.find(key); it != cache.views.end())
    {
      m_planes[viewIdx] = it->second;
      return m_planes[viewIdx].Get();
    }

    CD3D11_SHADER_RESOURCE_VIEW_DESC srvDesc(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, format, 0, 1,
                                             arrayIdx, 1);
    ComPtr<ID3D11Device> pD3DDevice = DX::DeviceResources::Get()->GetD3DDevice();
    if (FAILED(pD3DDevice->CreateShaderResourceView(pResource.Get(), &srvDesc, &m_planes[viewIdx])))
    {
      CLog::LogF(LOGERROR, "unable to create shader target for decoder texture.");
      return nullptr;
    }

    if (!cache.array)
    {
      ComPtr<ID3D11Texture2D> texture;
      if (FAILED(pResource.As(&texture)))
        return m_planes[viewIdx].Get();

      D3D11_TEXTURE2D_DESC desc;
      texture->GetDesc(&desc);
      if (desc.ArraySize > 1)
        cache.array = pResource.Get();

      constexpr size_t MAX_STANDALONE_VIEWS = 32;
      if (cache.array || cache.views.size() >= MAX_STANDALONE_VIEWS)
        cache.views.clear();
    }
    cache.views.emplace(key, m_planes[viewIdx]);
    return m_planes[viewIdx].Get();
  }

  return m_textures[viewIdx].GetShaderResource();
}

void CRendererShaders::CRenderBufferImpl::ReleasePicture()
{
  __super::ReleasePicture();
  ResetViews();
}

void CRendererShaders::CRenderBufferImpl::ResetViews()
{
  m_planes[0] = nullptr;
  m_planes[1] = nullptr;
}

bool CRendererShaders::CRenderBufferImpl::UploadFromGPU()
{
  ComPtr<ID3D11DeviceContext> pContext = DX::DeviceResources::Get()->GetImmediateContext();
  D3D11_MAPPED_SUBRESOURCE mapGPU;
  D3D11_MAPPED_SUBRESOURCE mappings[2];

  if (FAILED(pContext->Map(m_staging.Get(), 0, D3D11_MAP_READ, 0, &mapGPU)))
    return false;

  if (!m_textures[PLANE_Y].LockRect(0, &mappings[PLANE_Y], D3D11_MAP_WRITE_DISCARD) ||
    !m_textures[PLANE_UV].LockRect(0, &mappings[PLANE_UV], D3D11_MAP_WRITE_DISCARD))
  {
    pContext->Unmap(m_staging.Get(), 0);
    return false;
  }

  void* (*copy_func)(void* d, const void* s, size_t size) =
#if defined(HAVE_SSE2)
      ((CServiceBroker::GetCPUInfo()->GetCPUFeatures() & CPU_FEATURE_SSE4) != 0) ? gpu_memcpy :
#endif
                                                                                 memcpy;

  auto* s_y = static_cast<uint8_t*>(mapGPU.pData);
  auto* s_uv = static_cast<uint8_t*>(mapGPU.pData) + m_sDesc.Height * mapGPU.RowPitch;
  auto* d_y = static_cast<uint8_t*>(mappings[PLANE_Y].pData);
  auto* d_uv = static_cast<uint8_t*>(mappings[PLANE_UV].pData);
  const unsigned uvHeight = m_textures[PLANE_UV].GetHeight();

  if (mappings[PLANE_Y].RowPitch == mapGPU.RowPitch
    && mappings[PLANE_UV].RowPitch == mapGPU.RowPitch)
  {
    Concurrency::parallel_invoke([&]() {
      // copy Y
      copy_func(d_y, s_y, mapGPU.RowPitch * m_height);
    }, [&]() {
      // copy UV
      copy_func(d_uv, s_uv, mapGPU.RowPitch * uvHeight);
    });
  }
  else
  {
    Concurrency::parallel_invoke([&]() {
      // copy Y
      for (unsigned y = 0; y < m_height; ++y)
      {
        copy_func(d_y, s_y, mappings[PLANE_Y].RowPitch);
        s_y += mapGPU.RowPitch;
        d_y += mappings[PLANE_Y].RowPitch;
      }
    }, [&]() {
      // copy UV
      for (unsigned y = 0; y < uvHeight; ++y)
      {
        copy_func(d_uv, s_uv, mappings[PLANE_UV].RowPitch);
        s_uv += mapGPU.RowPitch;
        d_uv += mappings[PLANE_UV].RowPitch;
      }
    });
  }
  pContext->Unmap(m_staging.Get(), 0);

  return m_textures[PLANE_Y].UnlockRect(0) &&
    m_textures[PLANE_UV].UnlockRect(0);
}

bool CRendererShaders::CRenderBufferImpl::UploadFromBuffer() const
{
  uint8_t* bufData[3];
  int srcLines[3];
  videoBuffer->GetPlanes(bufData);
  videoBuffer->GetStrides(srcLines);

  bool loaded = true;
  for (unsigned plane = 0; plane < m_viewCount; ++plane)
  {
    D3D11_MAPPED_SUBRESOURCE mapping = {};
    if (!m_textures[plane].LockRect(0, &mapping, D3D11_MAP_WRITE_DISCARD))
    {
      loaded = false;
      break;
    }

    auto* dst = static_cast<uint8_t*>(mapping.pData);
    auto* src = bufData[plane];
    int srcLine = srcLines[plane];
    int dstLine = mapping.RowPitch;
    int height = m_textures[plane].GetHeight();

    if (srcLine == dstLine)
    {
      memcpy(dst, src, srcLine * height);
    }
    else
    {
      uint8_t* s = src;
      uint8_t* d = dst;
      for (int i = 0; i < height; ++i)
      {
        memcpy(d, s, std::min(srcLine, dstLine));
        d += dstLine;
        s += srcLine;
      }
    }
  }

  for (unsigned plane = 0; plane < m_viewCount; ++plane)
    if (!m_textures[plane].UnlockRect(0)) {}

  return loaded;
}
