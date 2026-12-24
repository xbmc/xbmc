/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

#include <optional>

namespace PERIPHERALS
{

/*!
 * \brief Whether Kodi plays, as CEC's standby on screensaver counts it: a web app while its page
 * plays, any other player while it plays video or audio and is not paused.
 * \param page what the web player's page holds, as CApplicationPlayer::GetWebPageMedia() gives it
 * \param playsMedia the player plays video or audio
 * \param paused the player's playback is paused
 */
bool PlaysForStandby(const std::optional<KODI::WEB::WebMediaState>& page,
                     bool playsMedia,
                     bool paused);

} // namespace PERIPHERALS
