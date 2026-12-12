/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "NVDECTextures.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.h"

/*!
 * \brief GLES renderer for NVDEC frames.
 */
class CRendererNVDECGLES : public CLinuxRendererGLES
{
public:
  CRendererNVDECGLES() = default;
  ~CRendererNVDECGLES() override;

  static CBaseRenderer* Create(CVideoBuffer* buffer);
  static void Register();

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;

protected:
  bool LoadShadersHook() override { return false; }
  bool RenderHook(int idx) override { return false; }

  // textures
  bool UploadTexture(int index) override;
  void DeleteTexture(int index) override;
  bool CreateTexture(int index) override;

  EShaderFormat GetShaderFormat() override { return SHADER_NV12_RRG; }

private:
  NVDEC::CNVDECTextures m_cudaTextures[NUM_BUFFERS];
  bool m_interopFailed = false;
};
