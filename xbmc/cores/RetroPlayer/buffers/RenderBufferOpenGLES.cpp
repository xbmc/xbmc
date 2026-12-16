/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderBufferOpenGLES.h"

#include "rendering/GLExtensions.h"

using namespace KODI;
using namespace RETRO;

CRenderBufferOpenGLES::CRenderBufferOpenGLES(GLuint pixelType,
                                             GLuint internalFormat,
                                             GLuint pixelFormat,
                                             GLuint bpp,
                                             bool supportsTextureSwizzle)
  : m_pixelType(pixelType),
    m_internalFormat(internalFormat),
    m_pixelFormat(pixelFormat),
    m_bpp(bpp),
    m_swizzle(supportsTextureSwizzle && bpp == 4)
{
}

CRenderBufferOpenGLES::~CRenderBufferOpenGLES()
{
  DeleteTexture();
}

void CRenderBufferOpenGLES::CreateTexture()
{
  glGenTextures(1, &m_textureId);

  glBindTexture(m_textureTarget, m_textureId);
  glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

  // Force alpha to 1, because game client can leave it undefined
#if defined(GL_ES_VERSION_3_0)
  if (m_swizzle)
  {
    // XRGB bytes are uploaded unchanged; X is not alpha.
    glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_B, GL_RED);
    glTexParameteri(m_textureTarget, GL_TEXTURE_SWIZZLE_A, GL_ONE);
  }
#endif

  glTexImage2D(m_textureTarget, 0, m_internalFormat, m_width, m_height, 0, m_pixelFormat,
               m_pixelType, nullptr);

  glBindTexture(m_textureTarget, 0);
}

bool CRenderBufferOpenGLES::UploadTexture()
{
  if (!glIsTexture(m_textureId))
    CreateTexture();

  glBindTexture(m_textureTarget, m_textureId);

  const int stride = GetFrameSize() / m_height;

  glPixelStorei(GL_UNPACK_ALIGNMENT, m_bpp);

  const uint8_t* pixels = m_data.data();

  if (m_bpp == 4 && m_pixelFormat == GL_RGBA && !m_swizzle)
  {
    // Swap RGBA -> BGRA in a copy: a savestate thumbnail still reads the frame
    m_converted.resize(m_data.size());
    for (size_t i = 0; i < m_data.size(); i += 4)
    {
      m_converted[i] = m_data[i + 2];
      m_converted[i + 1] = m_data[i + 1];
      m_converted[i + 2] = m_data[i];
      // X is not alpha, and shows through on a surface that has alpha
      m_converted[i + 3] = 0xFF;
    }
    pixels = m_converted.data();
  }

  if (stride == static_cast<int>(m_width * m_bpp))
  {
    // Rows without padding upload in one call on any GLES version
    glTexSubImage2D(m_textureTarget, 0, 0, 0, m_width, m_height, m_pixelFormat, m_pixelType,
                    pixels);
  }
  else if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_unpack_subimage))
  {
#ifdef GL_UNPACK_ROW_LENGTH_EXT
    glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, stride / m_bpp);
    glTexSubImage2D(m_textureTarget, 0, 0, 0, m_width, m_height, m_pixelFormat, m_pixelType,
                    pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 0);
#endif
  }
  else
  {
    for (unsigned int y = 0; y < m_height; ++y, pixels += stride)
      glTexSubImage2D(m_textureTarget, 0, 0, y, m_width, 1, m_pixelFormat, m_pixelType, pixels);
  }

  glBindTexture(m_textureTarget, 0);

  return true;
}

void CRenderBufferOpenGLES::DeleteTexture()
{
  if (glIsTexture(m_textureId))
    glDeleteTextures(1, &m_textureId);

  m_textureId = 0;
}
