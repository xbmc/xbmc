/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RendererNVDECGLES.h"

#include "../RenderFactory.h"

#include <algorithm>

using namespace NVDEC;

CBaseRenderer* CRendererNVDECGLES::Create(CVideoBuffer* buffer)
{
  if (dynamic_cast<CVideoBufferNVDEC*>(buffer))
    return new CRendererNVDECGLES();
  return nullptr;
}

void CRendererNVDECGLES::Register()
{
  if (GetCudaFunctions())
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("nvdec", CRendererNVDECGLES::Create);
}

CRendererNVDECGLES::~CRendererNVDECGLES()
{
  // renderer destruction runs on the render thread with the GL context current
  for (int i = 0; i < NUM_BUFFERS; ++i)
    DeleteTexture(i);
}

bool CRendererNVDECGLES::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  if (!dynamic_cast<CVideoBufferNVDEC*>(picture.videoBuffer))
    return false;

  m_interopFailed = false;
  return CLinuxRendererGLES::Configure(picture, fps, orientation);
}

bool CRendererNVDECGLES::CreateTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;
  CYuvPlane(&planes)[YuvImage::MAX_PLANES] = buf.fields[0];

  DeleteTexture(index);

  im = {};
  std::ranges::fill(planes, CYuvPlane{});
  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;

  // The real textures are created on first upload, once the surface format is known.
  planes[0].id = 1;

  return true;
}

void CRendererNVDECGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);
  m_cudaTextures[index].Release();

  CPictureBuffer& buf = m_buffers[index];
  buf.loaded = false;
  buf.fields[FIELD_FULL][0].id = 0;
  buf.fields[FIELD_FULL][1].id = 0;
  buf.fields[FIELD_FULL][2].id = 0;
}

bool CRendererNVDECGLES::UploadTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  auto* buffer = dynamic_cast<CVideoBufferNVDEC*>(buf.videoBuffer);
  if (!buffer)
    return false;

  // Render() calls this on every pass, copy each frame only once.
  if (buf.loaded)
  {
    CalculateTextureSourceRects(index, 3);
    return true;
  }

  if (m_interopFailed)
    return false;

  // Same filter UpdateVideoFilter() would have set, it doesn't run again for new textures.
  const GLint filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
  CNVDECTextures& textures = m_cudaTextures[index];
  if (!textures.Upload(*buffer, filter))
  {
    SetInteropFailed();
    m_interopFailed = true;
    return false;
  }

  const AVFrame* frame = buffer->GetFrame();
  CYuvPlane(&planes)[3] = buf.fields[0];

  planes[0].texwidth = frame->width;
  planes[0].texheight = frame->height;
  // Same rounding as the textures.
  planes[1].texwidth = (frame->width + 1) / 2;
  planes[1].texheight = (frame->height + 1) / 2;
  planes[2].texwidth = planes[1].texwidth;
  planes[2].texheight = planes[1].texheight;

  for (int p = 0; p < 3; ++p)
  {
    planes[p].pixpertex_x = 1;
    planes[p].pixpertex_y = 1;
  }

  planes[0].id = textures.GetId(0);
  planes[1].id = textures.GetId(1);
  planes[2].id = textures.GetId(1);

  buf.loaded = true;
  CalculateTextureSourceRects(index, 3);
  return true;
}
