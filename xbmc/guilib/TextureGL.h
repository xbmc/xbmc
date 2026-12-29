/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Texture.h"

#include <optional>

#include "system_gl.h"

struct TextureFormat
{
  GLenum internalFormat{GL_FALSE};
  GLenum internalFormatSRGB{GL_FALSE};
  GLint format{GL_FALSE};
  GLenum type{GL_UNSIGNED_BYTE};
};

struct Textureswizzle
{
  GLint r{GL_RED};
  GLint g{GL_GREEN};
  GLint b{GL_BLUE};
  GLint a{GL_ALPHA};
};

/************************************************************************/
/*    CGLTexture                                                       */
/************************************************************************/
class CGLTexture : public CTexture
{
public:
  CGLTexture(unsigned int width = 0, unsigned int height = 0, XB_FMT format = XB_FMT_A8R8G8B8);
  ~CGLTexture() override;

  // Implementation of CTexture
  void CreateTextureObject() override;
  void DestroyTextureObject() override;
  void LoadToGPU() override;
  bool UploadRect(unsigned int x,
                  unsigned int y,
                  unsigned int width,
                  unsigned int height,
                  unsigned int pitch,
                  const unsigned char* pixels) override;
  void SyncGPU() override;
  void BindToUnit(unsigned int unit) override;

  bool SupportsFormat(KD_TEX_FMT textureFormat, KD_TEX_SWIZ textureSwizzle) override;

  // GL interface
  GLuint GetTextureID() const;

protected:
  void SetSwizzle();
  TextureFormat GetFormatGL(KD_TEX_FMT textureFormat);

  // Probed lazily, not in the constructor: instances can exist before InitRenderSystem() runs
  // (e.g. CWinSystemX11::CreateIconPixmap()), and IsExtensionSupported() caches forever.
  GLenum GetSwizzleTarget();

  GLuint m_texture{0};
  bool m_isOglVersion3orNewer{false};
  bool m_isOglVersion33orNewer{false};

private:
  std::optional<GLenum> m_swizzleTarget;
  //! Size and format of the storage currently allocated on the GPU, 0 if none
  GLuint m_gpuWidth{0};
  GLuint m_gpuHeight{0};
  KD_TEX_FMT m_gpuFormat{KD_TEX_FMT_UNKNOWN};
};

