/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureBlit.h"

#include "ServiceBroker.h"
#include "rendering/capture/CapturePixels.h"
#include "utils/MathUtils.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

// Integer source region clamped to the output surface; zoom pushes destRect beyond it.
bool CCaptureBlit::ClampToOutput(
    const CRect& srcRect, int& x0, int& y0, int& x1, int& y1, int& fbHeight)
{
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  fbHeight = gfx.GetHeight();
  x0 = std::max(0, MathUtils::round_int(srcRect.x1));
  y0 = std::max(0, MathUtils::round_int(srcRect.y1));
  x1 = std::min(gfx.GetWidth(), MathUtils::round_int(srcRect.x2));
  y1 = std::min(fbHeight, MathUtils::round_int(srcRect.y2));
  return x1 > x0 && y1 > y0;
}

// Move a readback buffer's pixels and shape into a delivered CaptureResult.
void CCaptureBlit::FillResult(CaptureResult& result, ReadbackBuffer& buffer)
{
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(buffer.pixels));
  result.width = buffer.width;
  result.height = buffer.height;
  result.stride = buffer.stride;
  result.format = buffer.format;
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
