/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "peripherals/addons/AddonJoystickInputReport.h"

#include <gtest/gtest.h>

using namespace KODI::JOYSTICK;
using namespace PERIPHERALS;

TEST(TestJoystickInputReport, ReturnsOnlyNewHardwareSamples)
{
  KodiToAddonFuncTable_Peripheral driver{};
  AddonInstance_Peripheral peripheral{};
  peripheral.toAddon = &driver;
  CAddonJoystickInputReport reader;
  EXPECT_FALSE(reader.Read(peripheral, 4, 1, 1, 1));

  unsigned int polls = 0;
  driver.addonInstance = &polls;
  driver.get_joystick_input_report = [](const AddonInstance_Peripheral* instance,
                                        unsigned int index, JOYSTICK_INPUT_REPORT* report)
  {
    EXPECT_EQ(4u, index);
    EXPECT_EQ(0, report->timestamp_us);
    if (report->button_count != 1 || report->hat_count != 1 || report->axis_count != 1)
      return PERIPHERAL_ERROR_INVALID_PARAMETERS;
    const auto poll = ++*static_cast<unsigned int*>(instance->toAddon->addonInstance);
    if (poll == 3)
      return PERIPHERAL_NO_ERROR;
    report->timestamp_us = 1000 * poll;
    report->buttons[0] = 1;
    report->hats[0] = JOYSTICK_STATE_HAT_LEFT_UP;
    report->axes[0] = 0.5f;
    return poll > 3 ? PERIPHERAL_ERROR_NOT_CONNECTED : PERIPHERAL_NO_ERROR;
  };

  for (const int64_t timestamp : {1000, 2000})
  {
    const auto report = reader.Read(peripheral, 4, 1, 1, 1);
    ASSERT_TRUE(report);
    EXPECT_EQ(timestamp, report->timestampUs);
    EXPECT_EQ(1, report->buttons.front());
    EXPECT_EQ(HAT_STATE::LEFTUP, report->hats.front());
    EXPECT_FLOAT_EQ(0.5f, report->axes.front());
  }
  EXPECT_FALSE(reader.Read(peripheral, 4, 1, 1, 1)); // Idle poll
  EXPECT_FALSE(reader.Read(peripheral, 4, 1, 1, 1)); // Disconnected
}
