/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageDrawerGLES.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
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

//! The DMA-BUF planes of a page buffer as a DRM PRIME picture, which the texture import takes
class CPageBufferDRMPRIME : public CVideoBufferDRMPRIME
{
public:
  CPageBufferDRMPRIME() : CVideoBufferDRMPRIME(0) {}

  void Set(const PageBuffer& buffer)
  {
    m_descriptor = {};
    m_width = buffer.width;
    m_height = buffer.height;

    AVDRMLayerDescriptor& layer = m_descriptor.layers[0];
    m_descriptor.nb_layers = 1;
    layer.format = buffer.fourcc;
    layer.nb_planes = static_cast<int>(buffer.planeCount);
    for (unsigned int i = 0; i < buffer.planeCount; ++i)
    {
      const KODI::WINDOWING::PageBufferPlane& plane = buffer.planes[i];
      int object = 0;
      while (object < m_descriptor.nb_objects && m_descriptor.objects[object].fd != plane.fd)
        ++object;
      if (object == m_descriptor.nb_objects)
      {
        m_descriptor.objects[object].fd = plane.fd;
        m_descriptor.objects[object].format_modifier = buffer.modifier;
        ++m_descriptor.nb_objects;
      }
      layer.planes[i].object_index = object;
      layer.planes[i].offset = plane.offset;
      layer.planes[i].pitch = plane.pitch;
    }
  }

  uint32_t GetWidth() const override { return m_width; }
  uint32_t GetHeight() const override { return m_height; }
  AVDRMFrameDescriptor* GetDescriptor() const override
  {
    return const_cast<AVDRMFrameDescriptor*>(&m_descriptor);
  }

private:
  AVDRMFrameDescriptor m_descriptor{};
  uint32_t m_width{0};
  uint32_t m_height{0};
};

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
