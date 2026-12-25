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

class CAction;

namespace KODI::WEB
{

enum class WebRemoteKeyOrder
{
  ACTION_FIRST,
  BUTTON_FIRST,
};

/*!
 * \brief The key of a remote an action of Kodi stands for: the key of the action itself, such as
 * a move or a colour, or else the button of a remote or keyboard that produced it.
 *
 * Keymaps turn a key into what it does in a window, e.g. the left key of a remote into a step
 * back in live TV. For a page shown in that window, it is still the left key. An action Kodi
 * raises itself, such as the stop of a live channel when Android sends Kodi to the background,
 * stands for no key.
 *
 * Where both stand for a key, \p order picks the one taken; BUTTON_FIRST keeps the key of a button
 * that a user's keymap binds to the action of another key.
 */
std::optional<WebRemoteKey> WebRemoteKeyFor(
    const CAction& action, WebRemoteKeyOrder order = WebRemoteKeyOrder::ACTION_FIRST);

//! The key of a remote the action of \p id itself stands for, whoever raised it.
std::optional<WebRemoteKey> WebRemoteKeyOfActionId(int id);

//! The key of a remote a key of Kodi's keyboard stands for, as key policies know keys.
std::optional<WebRemoteKey> WebRemoteKeyFor(XBMCKey key);

//! The key of a remote a backend sends in place of a key of Kodi's keyboard that pages do not know,
//! nothing for a key whose own code a backend forwards.
std::optional<WebRemoteKey> WebRemoteKeyInPlaceOf(XBMCKey key);

//! The key of Kodi's keyboard that stands for a key of a remote, as key policies know keys.
WebKey WebKeyFor(WebRemoteKey key);

#if defined(TARGET_LINUX)
//! The Linux input event code of a key of a remote, as engines on Linux and Android know keys.
uint32_t WebRemoteKeyInputCode(WebRemoteKey key);
#endif

} // namespace KODI::WEB
