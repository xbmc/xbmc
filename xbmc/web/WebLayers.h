/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"
#include "video/geometry/GeometryTransforms.h"

#include <cmath>
#include <cstdint>

namespace KODI::WEB
{

//! The width video of \p width pixels is shown at, each pixel \p parN wide for \p parD high.
inline unsigned int DisplayWidth(unsigned int width, unsigned int parN, unsigned int parD)
{
  return static_cast<unsigned int>(static_cast<uint64_t>(width) * parN / parD);
}

/*!
 * Where a page and its video are shown, in screen pixels.
 */
struct WebLayers
{
  CRect page;
  CRect video;
};

/*!
 * \brief Place a page of \p pageSize shown at \p pageDest, and its video so that it fills the
 * page's rectangle \p videoRect; with an empty \p videoRect the video is fitted to the whole page by
 * \p videoAspect.
 */
inline WebLayers PlaceWebLayers(const CRect& pageDest,
                                const CSize& pageSize,
                                const CRect& videoRect,
                                float videoAspect)
{
  if (pageSize.Width() <= 0.0f || pageSize.Height() <= 0.0f)
    return {pageDest, pageDest};

  const CRect whole(0.0f, 0.0f, pageSize.Width(), pageSize.Height());
  const CRect placed =
      videoRect.IsEmpty() ? VIDEO::GEOMETRY::FitAspect(videoAspect, whole) : videoRect;
  const float scaleX = pageDest.Width() / pageSize.Width();
  const float scaleY = pageDest.Height() / pageSize.Height();
  const CRect video(pageDest.x1 + placed.x1 * scaleX, pageDest.y1 + placed.y1 * scaleY,
                    pageDest.x1 + placed.x2 * scaleX, pageDest.y1 + placed.y2 * scaleY);
  return {pageDest, video};
}

//! The even screen pixels that cover \p rect, those a display plane is placed on; an empty \p rect
//! stays empty.
inline CRect CoverPlanePixels(const CRect& rect)
{
  if (rect.IsEmpty())
    return rect;

  return CRect(std::floor(rect.x1 / 2.0f) * 2.0f, std::floor(rect.y1 / 2.0f) * 2.0f,
               std::ceil(rect.x2 / 2.0f) * 2.0f, std::ceil(rect.y2 / 2.0f) * 2.0f);
}

} // namespace KODI::WEB
