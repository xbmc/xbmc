/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/capture/CaptureTypes.h"
#include "utils/Geometry.h"

#include <vector>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

//! \brief A picture the display shows below the framebuffer, such as video on
//! a hardware plane, placed in the pixels of a framebuffer capture. The layer
//! may reach past the capture's edges; it is clipped when blended.
struct CaptureLayer
{
  CaptureResult capture;
  int x{0};
  int y{0};
};

//! \brief The pixels a rect in GUI coordinates covers in a capture of the
//! whole GUI, which may have been taken at another size.
CRectGen<int> CaptureScaleRect(const CaptureResult& capture,
                               const CRect& rect,
                               int guiWidth,
                               int guiHeight);

//! \brief Turn a framebuffer capture into the picture on screen: blend the
//! layers, bottom first, over black and the premultiplied GUI over them. The
//! blend runs on the consumer thread at the first read of the pixels, and the
//! result becomes 8-bit BGRA. An SDR capture comes out tagged SDR BT.709 with
//! HDR layers tonemapped; an HDR capture keeps its coding, the layers are
//! blended as coded, and the HDR metadata of its layers is carried over.
//! \return false when the framebuffer capture cannot take the composite
bool CaptureComposite(CaptureResult& result, std::vector<CaptureLayer> layers);

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
