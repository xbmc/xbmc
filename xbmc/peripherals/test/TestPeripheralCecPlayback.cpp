/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "peripherals/devices/PeripheralCecPlayback.h"

#include <gtest/gtest.h>

using namespace PERIPHERALS;
using KODI::WEB::WebMediaState;

TEST(TestPeripheralCecPlayback, AWebAppPlaysForStandbyWhileItsPagePlays)
{
  EXPECT_TRUE(PlaysForStandby(WebMediaState{false, true, true}, false, true));
  EXPECT_TRUE(PlaysForStandby(WebMediaState{true, false, true}, false, true));
  EXPECT_FALSE(PlaysForStandby(WebMediaState{true, true, false}, false, true));
  EXPECT_FALSE(PlaysForStandby(WebMediaState{}, false, true));
}

TEST(TestPeripheralCecPlayback, AnyOtherPlayerPlaysForStandbyWhileItPlaysUnpaused)
{
  EXPECT_TRUE(PlaysForStandby(std::nullopt, true, false));
  EXPECT_FALSE(PlaysForStandby(std::nullopt, true, true));
  EXPECT_FALSE(PlaysForStandby(std::nullopt, false, false));
}
