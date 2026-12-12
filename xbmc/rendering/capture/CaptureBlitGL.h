/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/capture/CaptureBlit.h"

#include <cstdint>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

/*!
 \brief Capture of a GL or GLES output through a private FBO.

 Blit() copies the region of the currently bound draw framebuffer. GLES2 cannot
 blit and reads the region at its native size instead.
 */
class CCaptureBlitGL : public CCaptureBlit
{
public:
  CCaptureBlitGL() = default;
  ~CCaptureBlitGL() override;

  bool Blit(const CRect& srcRect,
            unsigned int width,
            unsigned int height,
            CaptureFormat format = CaptureFormat::BGRA8) override;
  bool Read(CaptureResult& result) override;

private:
  bool EnsureFramebuffer(unsigned int width, unsigned int height, bool highDepth);
  void Release();

  //! GL object names as plain integers so this header stays GL-free
  uint32_t m_fbo{0};
  uint32_t m_texture{0};
  unsigned int m_width{0};
  unsigned int m_height{0};
  //! target holds the output's native depth instead of 8-bit BGRA
  bool m_isHighDepth{false};
  //! output surface depth captured at Blit() time, valid when m_isHighDepth
  int m_outputBitDepth{8};
  //! true when Blit() read the region directly (no scaling) into m_staged
  bool m_useStaged{false};
  //! pixels read straight from the framebuffer when no scaling is needed
  //! (always on GLES2, and on GL/GLES3 for a native-size request)
  ReadbackBuffer m_staged;
};

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
