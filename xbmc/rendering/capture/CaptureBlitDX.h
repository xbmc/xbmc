/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/capture/CaptureBlit.h"

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

//! \brief Capture of a Direct3D 11 output through a staging texture.
class CCaptureBlitDX : public CCaptureBlit
{
public:
  CCaptureBlitDX() = default;
  ~CCaptureBlitDX() override;

  bool Blit(const CRect& srcRect,
            unsigned int width,
            unsigned int height,
            CaptureFormat format = CaptureFormat::BGRA8) override;
  bool Read(CaptureResult& result) override;

private:
  //! true when Blit() copied the region into m_staged
  bool m_useStaged{false};
  //! source region at its native size
  ReadbackBuffer m_staged;
};

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
