/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageDrawerGLES.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/PageBufferDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMEEGL.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererDRMPRIMEGLES.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "windowing/GraphicContext.h"
#include "windowing/PageLayer.h"
#include "windowing/WinSystem.h"

using namespace KODI::RENDERING;
using KODI::WINDOWING::PageBuffer;
using KODI::WINDOWING::PageBufferKind;

namespace
{

float GuiPerScreenPixel(int gui, int screen)
{
  return screen > 0 ? static_cast<float>(gui) / static_cast<float>(screen) : 1.0f;
}

class CPageDrawerGLES : public IPageDrawer
{
public:
  bool SetBuffer(const PageBuffer& buffer) override;
  void Clear() override;
  void Draw(const CRect& screenPixels) override;

private:
  CPageBufferDRMPRIME m_picture;
  CDRMPRIMETexture m_texture;
  bool m_textureReady{false};
  bool m_imported{false};
  bool m_premultipliedAlpha{true};
};

bool CPageDrawerGLES::SetBuffer(const PageBuffer& buffer)
{
  Clear();
  if (buffer.kind != PageBufferKind::DMA_BUF || buffer.planeCount == 0)
    return false;

  if (!m_textureReady)
  {
    m_texture.Init(eglGetCurrentDisplay());
    m_textureReady = true;
  }
  m_picture.Set(buffer);
  m_premultipliedAlpha = buffer.premultipliedAlpha;
  m_imported = m_texture.Import(&m_picture);
  return m_imported;
}

void CPageDrawerGLES::Clear()
{
  m_texture.Reset();
  m_imported = false;
}

void CPageDrawerGLES::Draw(const CRect& screenPixels)
{
  auto* renderSystem = dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  if (!m_imported || screenPixels.IsEmpty() || !renderSystem)
    return;

  CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  context.SetRenderingResolution(context.GetVideoResolution(), false);
  const CRect clip = context.ClipToVideo();

  const RESOLUTION_INFO info = context.GetResInfo(context.GetVideoResolution());
  const float scaleX = GuiPerScreenPixel(info.iWidth, info.iScreenWidth);
  const float scaleY = GuiPerScreenPixel(info.iHeight, info.iScreenHeight);
  const float x1 = screenPixels.x1 * scaleX;
  const float y1 = screenPixels.y1 * scaleY;
  const float x2 = screenPixels.x2 * scaleX;
  const float y2 = screenPixels.y2 * scaleY;
  const CPoint dest[4] = {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}};

  glEnable(GL_BLEND);
  glBlendFunc(m_premultipliedAlpha ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  CRendererDRMPRIMEGLES::DrawTexture(*renderSystem, m_texture.GetTexture(), dest);

  context.SetClip(clip);
}

} // unnamed namespace

std::unique_ptr<IPageDrawer> KODI::RENDERING::CreatePageDrawerGLES()
{
  return std::make_unique<CPageDrawerGLES>();
}
