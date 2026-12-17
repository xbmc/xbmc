/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureBlitDX.h"

#include "guilib/D3DResource.h"
#include "rendering/capture/CaptureReadback.h"
#include "rendering/capture/CaptureTypes.h"
#include "rendering/dx/DeviceResources.h"
#include "utils/log.h"

#include <cstring>

#include <wrl/client.h>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

std::unique_ptr<CCaptureBlit> CCaptureBlit::Create()
{
  return std::make_unique<CCaptureBlitDX>();
}

CCaptureBlitDX::~CCaptureBlitDX() = default;

bool CCaptureBlitDX::Blit(const CRect& srcRect,
                          unsigned int width,
                          unsigned int height,
                          CaptureFormat format)
{
  // Direct3D cannot scale in a copy, so the tap always reads the source region
  // at its native size into m_staged; the consumer's swscale conversion scales
  // and requantizes. width/height are advisory here.
  int x0{0};
  int y0{0};
  int x1{0};
  int y1{0};
  int fbHeight{0};
  if (!ClampToOutput(srcRect, x0, y0, x1, y1, fbHeight))
    return false;

  const unsigned int rw = static_cast<unsigned int>(x1 - x0);
  const unsigned int rh = static_cast<unsigned int>(y1 - y0);

  auto deviceResources = DX::DeviceResources::Get();
  deviceResources->FinishCommandList();
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context = deviceResources->GetImmediateContext();
  Microsoft::WRL::ComPtr<ID3D11Device> device = deviceResources->GetD3DDevice();
  CD3DTexture& backbuffer = deviceResources->GetBackBuffer();
  if (!backbuffer.Get())
    return false;

  D3D11_TEXTURE2D_DESC desc = {};
  backbuffer.GetDesc(&desc);
  const DXGI_FORMAT sourceFormat = desc.Format;
  desc.Width = rw;
  desc.Height = rh;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.BindFlags = 0;
  desc.MiscFlags = 0;

  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
  {
    CLog::LogF(LOGWARNING, "capture staging texture creation failed");
    return false;
  }

  // D3D textures are top-left origin: the box maps directly, no Y flip
  const D3D11_BOX box{static_cast<UINT>(x0), static_cast<UINT>(y0), 0,
                      static_cast<UINT>(x1), static_cast<UINT>(y1), 1};
  context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, backbuffer.Get(), 0, &box);

  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
  {
    CLog::LogF(LOGWARNING, "capture staging map failed");
    return false;
  }

  // no CPU unpack: swscale on the consumer expands or decimates the packed
  // 10-bit as its target needs. width/height are advisory here.
  const bool packed10 = sourceFormat == DXGI_FORMAT_R10G10B10A2_UNORM;
  m_staged.stride = static_cast<int>(rw * 4);
  m_staged.format = packed10 ? AV_PIX_FMT_X2BGR10LE : AV_PIX_FMT_BGRA;
  m_staged.pixels.reset(new uint8_t[static_cast<size_t>(m_staged.stride) * rh]);
  for (unsigned int y = 0; y < rh; y++)
    std::memcpy(m_staged.pixels.get() + static_cast<size_t>(y) * m_staged.stride,
                static_cast<const uint8_t*>(mapped.pData) +
                    static_cast<size_t>(y) * mapped.RowPitch,
                m_staged.stride);
  m_staged.width = rw;
  m_staged.height = rh;
  context->Unmap(staging.Get(), 0);
  m_useStaged = true;
  return true;
}

bool CCaptureBlitDX::Read(CaptureResult& result)
{
  if (!m_useStaged || !m_staged.pixels)
    return false;

  FillResult(result, m_staged);
  return true;
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
