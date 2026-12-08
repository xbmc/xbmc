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

//! \brief Capture is not supported yet with Vulkan, both calls fail.
class CCaptureBlitVulkan : public CCaptureBlit
{
public:
  CCaptureBlitVulkan() = default;
  ~CCaptureBlitVulkan() override = default;

  bool Blit(const CRect& srcRect,
            unsigned int width,
            unsigned int height,
            CaptureFormat format = CaptureFormat::BGRA8) override;
  bool Read(CaptureResult& result) override;
};

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
