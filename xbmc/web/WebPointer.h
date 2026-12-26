/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

namespace KODI::WEB
{

/*!
 * A point of a view, and whether it is on the view's page.
 */
struct WebViewPoint
{
  CPoint point;
  bool inside{false};
};

/*!
 * \brief The point of a view of \p width by \p height at a point of Kodi's GUI, where the view's
 * page fills \p area of the GUI.
 */
inline WebViewPoint WebViewPointAt(const CRect& area,
                                   float width,
                                   float height,
                                   const CPoint& point)
{
  if (area.IsEmpty())
    return {};

  return {CPoint((point.x - area.x1) * width / area.Width(),
                 (point.y - area.y1) * height / area.Height()),
          point.x >= area.x1 && point.x < area.x2 && point.y >= area.y1 && point.y < area.y2};
}

} // namespace KODI::WEB
