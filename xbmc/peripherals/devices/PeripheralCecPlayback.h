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

//! What CEC's pause on deactivation asks of the engine of a web app's page.
enum class CecPageRequest
{
  NONE,
  PAUSE,
  RESUME,
};

/*!
 * \brief What CEC's pause on deactivation holds of a web app's page. The engine's pause is
 * advisory, so the page counts as paused by CEC only once its media state says so.
 */
struct CecPageLatch
{
  bool requested{false}; //!< a pause was asked for and the page has not paused since
  bool paused{false}; //!< the page paused after the request; activation asks it to resume

  bool operator==(const CecPageLatch&) const = default;
};

/*!
 * \brief The request to make of the engine as the source is deactivated or activated: a pause for
 * a page that plays at the deactivation, a resume for one paused after that pause was asked for.
 */
CecPageRequest PageRequestOnSourceActivated(CecPageLatch& latch,
                                            bool activated,
                                            const KODI::WEB::WebMediaState& page);

//! The engine answered a pause request; one it has no such request for leaves nothing latched.
void PageRequestAnswered(CecPageLatch& latch, bool supported);

//! The page's media state changed.
void PageMediaChanged(CecPageLatch& latch, const KODI::WEB::WebMediaState& page);

} // namespace PERIPHERALS
