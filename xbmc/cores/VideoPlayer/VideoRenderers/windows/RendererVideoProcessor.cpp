/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererVideoProcessor.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDCodecs/Video/AddonVideoProcessor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecProcessor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DXVA.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "rendering/dx/DeviceResources.h"
#include "rendering/dx/RenderContext.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"

#include <algorithm>
#include <cstring>
#include <utility>

extern "C"
{
#include <libavutil/macros.h>
}

using namespace Microsoft::WRL;

void CWinRendererVideoProcessor::Register()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_VIDEOPROCESSOR)->SetVisible(true);
  CDVDVideoCodecProcessor::Register(CRendererVideoProcessor::Describe);
  VIDEOPLAYER::CRendererFactory::RegisterRenderer(
      "addon_processor",
      [](CVideoBuffer* buffer) -> CBaseRenderer*
      {
        return dynamic_cast<CVideoBufferProcessed*>(buffer) ? new CWinRendererVideoProcessor()
                                                            : nullptr;
      });
}

bool CWinRendererVideoProcessor::ConfigChanged(const VideoPicture& picture)
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(picture.videoBuffer);
  return !buffer || buffer->processor != m_processor;
}

CRendererBase* CWinRendererVideoProcessor::SelectRenderer(const VideoPicture& picture)
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(picture.videoBuffer);
  if (!buffer)
    return nullptr;

  m_processor = buffer->processor;
  return new CRendererVideoProcessor(m_videoSettings, m_processor);
}

class CRendererVideoProcessor::CBuffer : public CRenderBuffer
{
public:
  explicit CBuffer(CRendererVideoProcessor& renderer)
    : CRenderBuffer(renderer.m_format, renderer.m_sourceWidth, renderer.m_sourceHeight),
      m_renderer(renderer)
  {
  }

  ~CBuffer() override { CBuffer::ReleasePicture(); }

  void ReleasePicture() override
  {
    Unload();
    CRenderBuffer::ReleasePicture();
  }

  bool UploadBuffer() override;
  unsigned GetViewCount() const override { return m_renderer.m_planar ? 3 : 2; }
  ID3D11View* GetView(unsigned viewIdx) override { return m_views[viewIdx].Get(); }

  void Unload()
  {
    m_bLoaded = false;
    for (auto& view : m_views)
      view = nullptr;
    if (m_renderer.m_rendered == this)
      m_renderer.m_rendered = nullptr;
  }

private:
  CRendererVideoProcessor& m_renderer;
  ComPtr<ID3D11ShaderResourceView> m_views[YuvImage::MAX_PLANES];
};

bool CRendererVideoProcessor::CBuffer::UploadBuffer()
{
  const auto* buffer = dynamic_cast<CVideoBufferProcessed*>(videoBuffer);
  VIDEO_PROCESSOR_TEXTURES current = {};
  VIDEO_PROCESSOR_TEXTURES next = {};
  if (!buffer || !m_renderer.GetTextures(*buffer->current, current))
    return false;
  const bool complete = !buffer->next || m_renderer.GetTextures(*buffer->next, next);

  if (m_renderer.m_rendered)
    m_renderer.m_rendered->Unload();
  m_renderer.m_rendered = this;

  VIDEO_PROCESSOR_TEXTURES output = current;
  const bool rendered =
      complete && m_renderer.m_processor->Render(current, buffer->next ? &next : nullptr,
                                                 buffer->position, output);
  if (!rendered && !buffer->HasSourceLayout())
    return false;

  for (unsigned i = 0; i < GetViewCount(); ++i)
    m_views[i] = reinterpret_cast<ID3D11ShaderResourceView*>(output.planes[i]);

  SetParams(rendered ? buffer->output : buffer->current->picture);
  texBits = static_cast<uint8_t>(rendered ? 8 : m_renderer.m_textureBits);

  m_bLoaded = true;
  return true;
}

bool CRendererVideoProcessor::Describe(const VideoPicture& picture,
                                       VIDEO_PROCESSOR_STREAM& stream,
                                       std::shared_ptr<void>& device)
{
  const ComPtr<ID3D11Device1> d3dDevice = DX::DeviceResources::Get()->AcquireD3DDevice();
  if (!d3dDevice)
    return false;
  const auto isSampled = [&d3dDevice](DXGI_FORMAT format)
  {
    UINT support = 0;
    return SUCCEEDED(d3dDevice->CheckFormatSupport(format, &support)) &&
           (support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE);
  };

  device = std::make_shared<ComPtr<ID3D11Device1>>(d3dDevice);
  stream.graphics = VIDEO_PROCESSOR_GRAPHICS_D3D11;
  stream.device = static_cast<ID3D11Device*>(d3dDevice.Get());
  stream.display.hdr =
      DX::Windowing()->IsHDROutput() || DX::Windowing()->IsHDRDisplaySettingEnabled();

  if (picture.videoBuffer->GetFormat() != AV_PIX_FMT_D3D11VA_VLD)
    return CDVDVideoCodecProcessor::DescribePlanar(picture, stream) &&
           isSampled(stream.bit_depth > 8 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM);

  const DXGI_FORMAT format = GetDXGIFormat(picture);
  stream.layout = VIDEO_PROCESSOR_LAYOUT_SEMI_PLANAR;
  stream.bit_depth = format == DXGI_FORMAT_P010 ? 10 : 8;
  return (format == DXGI_FORMAT_NV12 || format == DXGI_FORMAT_P010) && isSampled(format);
}

CRendererVideoProcessor::CRendererVideoProcessor(CVideoSettings& videoSettings,
                                                 std::shared_ptr<CAddonVideoProcessor> processor)
  : CRendererShaders(videoSettings),
    m_processor(std::move(processor))
{
  m_renderMethodName = "Video processor";
  const VIDEO_PROCESSOR_STREAM& stream = m_processor->GetStream();
  m_planar = stream.layout == VIDEO_PROCESSOR_LAYOUT_PLANAR;
  m_textureBits = m_planar ? static_cast<int>(stream.bit_depth) : 8;

  // The device can have been replaced before there was a renderer to be told
  if (stream.device != static_cast<ID3D11Device*>(DX::DeviceResources::Get()->GetD3DDevice()))
    m_processor->SetDeviceLost();
}

CRendererVideoProcessor::~CRendererVideoProcessor()
{
  Flush(false); // the buffers refer to this class
  m_processor->ReleaseGraphics();
}

bool CRendererVideoProcessor::Configure(const VideoPicture& picture,
                                        float fps,
                                        unsigned orientation)
{
  if (!CRendererShaders::Configure(picture, fps, orientation))
    return false;

  // Selects the shader, the depth comes with each picture
  m_format = m_planar ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_NV12;
  return true;
}

CRenderBuffer* CRendererVideoProcessor::CreateBuffer()
{
  return new CBuffer(*this);
}

void CRendererVideoProcessor::OnDestroyDevice(bool fatal)
{
  m_intermediateState = {};
  if (m_rendered)
    m_rendered->Unload();
  for (Source& source : m_sources)
  {
    source.id = 0;
    source.copy = nullptr;
    for (auto& view : source.views)
      view = nullptr;
  }
  m_processor->ReleaseGraphics();
}

void CRendererVideoProcessor::OnCreateDevice()
{
  // Only now, as the decoder thread opens the add-ons with the current device
  m_processor->SetDeviceLost();
}

bool CRendererVideoProcessor::GetTextures(const VideoProcessorSource& source,
                                          VIDEO_PROCESSOR_TEXTURES& textures)
{
  // Replace the older one of the two
  auto target = std::ranges::find(m_sources, source.id, &Source::id);
  if (target == m_sources.end())
  {
    target = std::ranges::min_element(m_sources, {}, &Source::id);
    target->id = 0;
    if (source.picture.videoBuffer->GetFormat() == AV_PIX_FMT_D3D11VA_VLD
            ? !Copy(source, *target)
            : !Upload(source, *target))
      return false;
    target->id = source.id;
  }

  textures.id = source.id;
  textures.pts = source.picture.pts;
  textures.max_cll = source.GetMaxCll();
  textures.max_fall = source.GetMaxFall();
  textures.scale = m_textureBits > 8 ? 65535.0f / static_cast<float>((1 << m_textureBits) - 1) : 1;
  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
    textures.planes[i] = reinterpret_cast<uintptr_t>(target->views[i].Get());
  return true;
}

bool CRendererVideoProcessor::Upload(const VideoProcessorSource& source, Source& target) const
{
  uint8_t* data[YuvImage::MAX_PLANES] = {};
  int strides[YuvImage::MAX_PLANES] = {};
  source.picture.videoBuffer->GetPlanes(data);
  source.picture.videoBuffer->GetStrides(strides);

  for (int i = 0; i < YuvImage::MAX_PLANES; ++i)
  {
    const unsigned width = i ? (source.picture.iWidth + 1) / 2 : source.picture.iWidth;
    const unsigned height = i ? (source.picture.iHeight + 1) / 2 : source.picture.iHeight;
    CD3DTexture& texture = target.planes[i];
    if (!data[i] || (!texture.Get() && !texture.Create(width, height, 1, D3D11_USAGE_DYNAMIC,
                                                       m_textureBits > 8 ? DXGI_FORMAT_R16_UNORM
                                                                         : DXGI_FORMAT_R8_UNORM)))
      return false;

    D3D11_MAPPED_SUBRESOURCE mapping = {};
    if (!texture.LockRect(0, &mapping, D3D11_MAP_WRITE_DISCARD))
      return false;
    const size_t size = static_cast<size_t>(width) * (m_textureBits > 8 ? 2 : 1);
    for (unsigned y = 0; y < height; ++y)
      std::memcpy(static_cast<uint8_t*>(mapping.pData) + static_cast<size_t>(mapping.RowPitch) * y,
                  data[i] + static_cast<ptrdiff_t>(strides[i]) * y, size);
    texture.UnlockRect(0);

    target.views[i] = texture.GetShaderResource();
    if (!target.views[i])
      return false;
  }
  return true;
}

bool CRendererVideoProcessor::Copy(const VideoProcessorSource& source, Source& target)
{
  // Gives the add-on a texture of the size of the picture instead of a slice of an array
  auto* buffer = dynamic_cast<DXVA::CVideoBuffer*>(source.picture.videoBuffer);
  ComPtr<ID3D11Resource> resource;
  if (!buffer || FAILED(buffer->GetResource(&resource)))
    return false;

  // Some drivers crash when a picture of a device that was replaced is used on the new one
  ID3D11Device* device = DX::DeviceResources::Get()->GetD3DDevice();
  ComPtr<ID3D11Device> owner;
  resource->GetDevice(owner.GetAddressOf());
  if (owner.Get() != device)
    return false;

  const CD3D11_TEXTURE2D_DESC desc(buffer->format, FFALIGN(source.picture.iWidth, 2),
                                   FFALIGN(source.picture.iHeight, 2), 1, 1,
                                   D3D11_BIND_SHADER_RESOURCE);
  if (!target.copy &&
      FAILED(device->CreateTexture2D(&desc, nullptr, target.copy.ReleaseAndGetAddressOf())))
    return false;

  const D3D11_BOX box = {0, 0, 0, desc.Width, desc.Height, 1};
  DX::DeviceResources::Get()->GetImmediateContext()->CopySubresourceRegion(
      target.copy.Get(), 0, 0, 0, 0, resource.Get(), buffer->GetIdx(), &box);

  const bool deep = buffer->format == DXGI_FORMAT_P010;
  const DXGI_FORMAT formats[] = {deep ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM,
                                 deep ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM};
  for (int i = 0; i < 2; ++i)
  {
    const CD3D11_SHADER_RESOURCE_VIEW_DESC view(D3D11_SRV_DIMENSION_TEXTURE2D, formats[i], 0, 1);
    if (!target.views[i] && FAILED(device->CreateShaderResourceView(
                                target.copy.Get(), &view, target.views[i].GetAddressOf())))
      return false;
  }
  return true;
}
