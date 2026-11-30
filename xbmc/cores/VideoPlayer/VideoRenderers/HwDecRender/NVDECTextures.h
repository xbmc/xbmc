/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/NVDEC.h"

#include <array>

#include "system_gl.h"

namespace NVDEC
{

/*!
 * \brief GL or GLES textures of one NVDEC frame.
 *
 * The planes are copied device-to-device into textures registered with CUDA
 * (CUDA-GL interop), so no frame data goes through system RAM. All methods need
 * the GL context current.
 */
class CNVDECTextures
{
public:
  CNVDECTextures() = default;
  ~CNVDECTextures() { Release(); }
  CNVDECTextures(const CNVDECTextures&) = delete;
  CNVDECTextures& operator=(const CNVDECTextures&) = delete;

  //! Copies the frame, the textures are (re)created when the format changes.
  bool Upload(const CVideoBufferNVDEC& buffer, GLint filter);
  void Release();

  //! Plane 0: luma, plane 1: interleaved chroma at half resolution.
  GLuint GetId(int plane) const { return m_id[plane]; }

private:
  bool Setup(const CVideoBufferNVDEC& buffer, GLint filter);
  bool Copy(const CVideoBufferNVDEC& buffer);

  std::array<GLuint, 2> m_id{};
  std::array<CUgraphicsResource, 2> m_resource{};
  CUcontext m_context = nullptr;
  AVBufferRef* m_device = nullptr; // keeps the CUDA context alive
  int m_width = 0;
  int m_height = 0;
  AVPixelFormat m_format = AV_PIX_FMT_NONE;
};

} // namespace NVDEC
