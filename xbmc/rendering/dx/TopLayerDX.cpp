/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TopLayerDX.h"

#include "rendering/dx/DeviceResources.h"
#include "utils/log.h"

#include <utility>

using Microsoft::WRL::ComPtr;

bool CTopLayerDX::Begin(IDXGISwapChain1* target)
{
  DXGI_SWAP_CHAIN_DESC1 desc{};
  if (!target || FAILED(target->GetDesc1(&desc)))
    return false;
  if ((!m_texture.Get() || m_width != desc.Width || m_height != desc.Height) &&
      !Create(desc.Width, desc.Height))
    return false;
  m_target = target;

  const auto& resources = DX::DeviceResources::Get();
  ID3D11DeviceContext1* context = resources->GetD3DContext();
  context->OMSetRenderTargets(1, m_texture.GetAddressOfRTV(), resources->GetDSV());
  // ClearRenderTargetView ignores the scissor box a partial update sets, ClearView takes it
  D3D11_RECT scissor{};
  UINT rects = 1;
  context->RSGetScissorRects(&rects, &scissor);
  const float transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  if (rects > 0)
    context->ClearView(m_texture.GetRenderTarget(), transparent, &scissor, 1);
  else
    context->ClearRenderTargetView(m_texture.GetRenderTarget(), transparent);
  resources->ClearDepthStencil(true);
  m_bound = true;
  return true;
}

void CTopLayerDX::End()
{
  const auto& resources = DX::DeviceResources::Get();
  resources->GetD3DContext()->OMSetRenderTargets(1, resources->GetBackBuffer().GetAddressOfRTV(),
                                                 resources->GetDSV());
  m_bound = false;
  m_dirty = true;
}

bool CTopLayerDX::Suspend()
{
  if (!m_bound)
    return false;

  const auto& resources = DX::DeviceResources::Get();
  resources->GetD3DContext()->OMSetRenderTargets(1, resources->GetBackBuffer().GetAddressOfRTV(),
                                                 resources->GetDSV());
  m_bound = false;
  return true;
}

void CTopLayerDX::Resume()
{
  const auto& resources = DX::DeviceResources::Get();
  resources->GetD3DContext()->OMSetRenderTargets(1, m_texture.GetAddressOfRTV(),
                                                 resources->GetDSV());
  m_bound = true;
}

void CTopLayerDX::Present()
{
  ComPtr<ID3D11Texture2D> buffer;
  if (!std::exchange(m_dirty, false) || !m_target ||
      FAILED(m_target->GetBuffer(0, IID_PPV_ARGS(&buffer))))
    return;

  // Kodi's deferred context ran with its own Present, the copy goes on the immediate one
  DX::DeviceResources::Get()->GetImmediateContext()->CopyResource(buffer.Get(), m_texture.Get());
  m_target->Present(1, 0);
}

bool CTopLayerDX::Create(unsigned int width, unsigned int height)
{
  Release();
  if (!m_texture.Create(width, height, 1, D3D11_USAGE_DEFAULT, DXGI_FORMAT_B8G8R8A8_UNORM))
  {
    CLog::Log(LOGERROR, "CTopLayerDX: cannot create a layer of {}x{}", width, height);
    return false;
  }
  m_width = width;
  m_height = height;

  // partial updates only clear what they draw anew, so the new layer starts out transparent
  const float transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  DX::DeviceResources::Get()->GetD3DContext()->ClearRenderTargetView(m_texture.GetRenderTarget(),
                                                                     transparent);
  return true;
}

void CTopLayerDX::Release()
{
  m_texture.Release();
  m_target.Reset();
  m_width = 0;
  m_height = 0;
  m_bound = false;
  m_dirty = false;
}
