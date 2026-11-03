/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "utils/Geometry.h"

#include <string>

namespace KODI
{
namespace WEB
{

//! \brief Name under which the web player is registered with the player factory
constexpr const char* PLAYER_NAME = "WebPlayer";

//! \brief The web video frames Kodi keeps while it waits for the next one: the frame on the
//! video plane, the frame it replaced until the plane has moved on, and a late frame the render
//! manager skipped
constexpr unsigned int VIDEO_FRAMES_HELD = 3;

//! \brief Item property naming the web profile a page opens in; a web add-on's id or "default"
constexpr const char* PROPERTY_PROFILE = "web.profile";

//! \brief The profile of plain browsing
constexpr const char* DEFAULT_PROFILE = "default";

//! \brief \p url as the log shows it: without credentials, query, fragment and inline data
inline std::string UrlForLog(const std::string& url)
{
  return CURL::GetRedacted(CURL(url.substr(0, url.find_first_of("?#"))).GetWithoutOptions());
}

//! \brief A point of the page, in the page's pixels, and whether the page holds it
struct PagePoint
{
  CPoint point;
  bool inside{false};
};

//! \brief The point of a page of \p pageSize shown at \p pageDest that is at \p point, both in
//! the same pixels
inline PagePoint MapToPage(const CPoint& point, const CRect& pageDest, const CSize& pageSize)
{
  if (pageDest.IsEmpty())
    return {};

  return {CPoint((point.x - pageDest.x1) * pageSize.Width() / pageDest.Width(),
                 (point.y - pageDest.y1) * pageSize.Height() / pageDest.Height()),
          point.x >= pageDest.x1 && point.x < pageDest.x2 && point.y >= pageDest.y1 &&
              point.y < pageDest.y2};
}

} // namespace WEB
} // namespace KODI
