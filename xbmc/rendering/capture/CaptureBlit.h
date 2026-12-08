/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/capture/CaptureReadback.h"
#include "rendering/capture/CaptureTypes.h"
#include "utils/Geometry.h"

#include <memory>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

/*!
 \brief Scaled copy of already-presented pixels, plus readback.

 Render thread only, with the frame's rendering context current. Blit() copies
 the given region of the presented output; Read() hands the copied pixels back
 as top-down 8-bit BGRA. The GPU-to-CPU seam stays inside the implementation so
 an async readback can replace Read() without touching callers. Create() returns
 the implementation of the render system the build uses.
 */
class CCaptureBlit
{
public:
  static std::unique_ptr<CCaptureBlit> Create();

  virtual ~CCaptureBlit() = default;
  CCaptureBlit(const CCaptureBlit&) = delete;
  CCaptureBlit& operator=(const CCaptureBlit&) = delete;

  //! \brief Copy srcRect (display coordinates, top-left origin) scaled to width x height.
  //! NATIVE keeps the output depth in the copy; BGRA8 requantizes to 8-bit during it.
  //! A backend that cannot scale (GLES2, Direct3D) copies the clamped region at its source size
  //! instead; the result's width and height are the actual size.
  virtual bool Blit(const CRect& srcRect,
                    unsigned int width,
                    unsigned int height,
                    CaptureFormat format = CaptureFormat::BGRA8) = 0;

  //! \brief Read the copied pixels back; valid after a successful Blit().
  virtual bool Read(CaptureResult& result) = 0;

protected:
  CCaptureBlit() = default;

  static bool ClampToOutput(
      const CRect& srcRect, int& x0, int& y0, int& x1, int& y1, int& fbHeight);
  static void FillResult(CaptureResult& result, ReadbackBuffer& buffer);
};

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
