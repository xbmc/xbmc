/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"

#include <string>

namespace KODI
{
namespace WEB
{

//! \brief Name under which the web player is registered with the player factory
constexpr const char* PLAYER_NAME = "WebPlayer";

//! \brief Item property naming the web profile a page opens in; a web add-on's id or "default"
constexpr const char* PROPERTY_PROFILE = "web.profile";

//! \brief The profile of plain browsing
constexpr const char* DEFAULT_PROFILE = "default";

//! \brief \p url as the log shows it: without credentials, query, fragment and inline data
inline std::string UrlForLog(const std::string& url)
{
  return CURL::GetRedacted(CURL(url.substr(0, url.find_first_of("?#"))).GetWithoutOptions());
}

} // namespace WEB
} // namespace KODI
