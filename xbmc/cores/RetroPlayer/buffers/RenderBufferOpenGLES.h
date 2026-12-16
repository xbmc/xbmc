/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/RetroPlayer/buffers/video/RenderBufferSysMem.h"

#include "system_gl.h"

namespace KODI
{
namespace RETRO
{
class CRenderBufferOpenGLES : public CRenderBufferSysMem
{
public:
  CRenderBufferOpenGLES(GLuint pixelType,
                        GLuint internalFormat,
                        GLuint pixelFormat,
                        GLuint bpp,
                        bool supportsTextureSwizzle);
  ~CRenderBufferOpenGLES() override;

  // Implementation of IRenderBuffer via CRenderBufferSysMem
  bool UploadTexture() override;

  GLuint TextureID() const { return m_textureId; }

private:
  // Construction parameters
  const GLuint m_pixelType;
  const GLuint m_internalFormat;
  const GLuint m_pixelFormat;
  const GLuint m_bpp;
  const bool m_swizzle;

  const GLenum m_textureTarget = GL_TEXTURE_2D; //! @todo
  GLuint m_textureId = 0;

  // The frame as uploaded, where the texture cannot swizzle
  std::vector<uint8_t> m_converted;

  void CreateTexture();
  void DeleteTexture();
};
} // namespace RETRO
} // namespace KODI
