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
#include "video/geometry/GeometryTransforms.h"

#include <cmath>
#include <cstdint>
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

//! \brief The add-on that installs the Widevine CDM for a web app importing it
constexpr const char* INPUTSTREAMHELPER = "script.module.inputstreamhelper";

//! \brief The category of the settings Kodi gives only a web app that names a red button
constexpr const char* RED_BUTTON_CATEGORY = "hbbtv";

//! \brief The setting whether the red button hides the app, as on a television
constexpr const char* SETTING_RED_BUTTON_HIDES = "redbuttonhides";

//! \brief The setting whether an app that can do without encrypted media gets it
constexpr const char* SETTING_ENCRYPTED_MEDIA = "encryptedmedia";

//! \brief The user script that takes the encrypted media API from a page
constexpr const char* NO_ENCRYPTED_MEDIA_SCRIPT =
    "special://xbmc/system/webapp/no-encrypted-media.js";

//! \brief \p url as the log shows it: without credentials, query, fragment and inline data
inline std::string UrlForLog(const std::string& url)
{
  return CURL::GetRedacted(CURL(url.substr(0, url.find_first_of("?#"))).GetWithoutOptions());
}

//! \brief The width video of \p width pixels is shown at, each \p parN wide for \p parD high
inline unsigned int DisplayWidth(unsigned int width, unsigned int parN, unsigned int parD)
{
  return static_cast<unsigned int>(static_cast<uint64_t>(width) * parN / parD);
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

//! \brief Where the page and its video are shown, in screen pixels
struct WebLayers
{
  CRect page;
  CRect video;
};

//! \brief Place a page of \p pageSize shown at \p pageDest, and its video so that it fills the
//! page's rectangle \p videoRect; with an empty \p videoRect the video is fitted to the whole
//! page by \p videoAspect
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

//! \brief The even screen pixels that cover \p rect, the pixels a display plane is placed on; an
//! empty \p rect stays empty
inline CRect CoverPlanePixels(const CRect& rect)
{
  if (rect.IsEmpty())
    return rect;

  return CRect(std::floor(rect.x1 / 2.0f) * 2.0f, std::floor(rect.y1 / 2.0f) * 2.0f,
               std::ceil(rect.x2 / 2.0f) * 2.0f, std::ceil(rect.y2 / 2.0f) * 2.0f);
}

} // namespace WEB
} // namespace KODI
