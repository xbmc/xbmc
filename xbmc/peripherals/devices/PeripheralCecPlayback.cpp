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
