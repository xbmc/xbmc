/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <cstdint>

namespace DRMPRIME
{

//! \brief The screen pixels a plane asked to show at \p destRect is given: its origin moved to
//! the even pixel at or before it, its size raised to an even number of pixels
inline CRect AlignPlaneDestination(const CRect& destRect)
{
  const int32_t x = static_cast<int32_t>(destRect.x1) & ~1;
  const int32_t y = static_cast<int32_t>(destRect.y1) & ~1;
  const uint32_t width = (static_cast<uint32_t>(destRect.Width()) + 1) & ~1;
  const uint32_t height = (static_cast<uint32_t>(destRect.Height()) + 1) & ~1;

  return CRect(static_cast<float>(x), static_cast<float>(y), static_cast<float>(x) + width,
               static_cast<float>(y) + height);
}

} // namespace DRMPRIME
