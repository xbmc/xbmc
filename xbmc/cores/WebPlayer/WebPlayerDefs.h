/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "input/keyboard/XBMC_keyboard.h"

#include <string>

namespace KODI::WEB
{

//! \brief Name under which the web player is registered with the player factory
constexpr const char* PLAYER_NAME = "WebPlayer";

//! \brief Item property naming the storage profile a page opens in: a web app's id or "default"
constexpr const char* PROPERTY_PROFILE = "web.profile";

//! \brief The storage profile of a page that belongs to no web app
constexpr const char* DEFAULT_PROFILE = "default";

//! \brief \p url as the log shows it: without credentials, query, fragment and inline data
inline std::string UrlForLog(const std::string& url)
{
  return CURL::GetRedacted(CURL(url.substr(0, url.find_first_of("?#"))).GetWithoutOptions());
}

//! \brief Whether the web window keeps \p keysym for Kodi, by the key's actions without and with
//! the global keymap, \p localAction and \p globalAction: its own commands, Kodi's built-in
//! functions and the volume stay, the page gets every other key, the colour keys included.
bool KodiKeepsKey(const XBMC_keysym& keysym, int localAction, int globalAction);

} // namespace KODI::WEB
