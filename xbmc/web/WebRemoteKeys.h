/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

#include <cstdint>
#include <optional>
#include <string_view>

class CAction;

namespace KODI::WEB
{

/*!
 * \brief The key of a remote an action of Kodi stands for: the key of the button of a remote or
 * keyboard that produced it, else the key of the action itself, such as a move or a colour.
 *
 * Keymaps turn a key into what it does in a window, e.g. the left key of a remote into a step
 * back in live TV. For a page shown in that window, it is still the left key. A button that a
 * user's keymap binds to the action of another key keeps its own key. An action Kodi raises
 * itself, such as the stop of a live channel when Android sends Kodi to the background, stands
 * for no key.
 */
std::optional<WebRemoteKey> WebRemoteKeyFor(const CAction& action);

//! The key of a remote the action of \p id itself stands for, whoever raised it.
std::optional<WebRemoteKey> WebRemoteKeyOfActionId(int id);

//! The key of a remote a key of Kodi's keyboard stands for, as key policies know keys.
std::optional<WebRemoteKey> WebRemoteKeyFor(XBMCKey key);

//! The key of a remote standing for a key of Kodi's keyboard that pages do not know, such as the
//! remote's OK; nothing for the others.
std::optional<WebRemoteKey> WebRemoteKeyInPlaceOf(XBMCKey key);

//! The key of Kodi's keyboard that stands for a key of a remote, as key policies know keys.
WebKey WebKeyFor(WebRemoteKey key);

//! The DOM key value a page gets for a key of a remote, as the W3C's KeyboardEvent key values
//! name it, on every backend.
std::string_view WebRemoteKeyDomKey(WebRemoteKey key);

//! The DOM code value a page gets for a key of a remote, empty where none exists.
std::string_view WebRemoteKeyDomCode(WebRemoteKey key);

#if defined(TARGET_LINUX)
//! The Linux input event code of a key of a remote, as engines on Linux and Android know keys.
uint32_t WebRemoteKeyInputCode(WebRemoteKey key);
#endif

} // namespace KODI::WEB
