/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PeripheralCecPlayback.h"

bool PERIPHERALS::PlaysForStandby(const std::optional<KODI::WEB::WebMediaState>& page,
                                  bool playsMedia,
                                  bool paused)
{
  if (page)
    return page->playing;
  return playsMedia && !paused;
}

PERIPHERALS::CecPageRequest PERIPHERALS::PageRequestOnSourceActivated(
    CecPageLatch& latch, bool activated, const KODI::WEB::WebMediaState& page)
{
  if (!activated)
  {
    if (!page.playing)
      return CecPageRequest::NONE;
    latch = {true, false};
    return CecPageRequest::PAUSE;
  }

  const bool resume = latch.paused && !page.playing;
  latch = {};
  return resume ? CecPageRequest::RESUME : CecPageRequest::NONE;
}

void PERIPHERALS::PageRequestAnswered(CecPageLatch& latch, bool supported)
{
  if (!supported)
    latch = {};
}

void PERIPHERALS::PageMediaChanged(CecPageLatch& latch, const KODI::WEB::WebMediaState& page)
{
  if (page.playing)
    latch.paused = false;
  else if (latch.requested)
    latch = {false, true};
}
