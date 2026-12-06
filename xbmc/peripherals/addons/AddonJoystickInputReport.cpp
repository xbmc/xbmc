/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonJoystickInputReport.h"

#include "PeripheralAddonTranslator.h"

#include <algorithm>

using namespace KODI::JOYSTICK;
using namespace PERIPHERALS;

std::optional<JoystickInputReport> CAddonJoystickInputReport::Read(
    const AddonInstance_Peripheral& peripheral,
    unsigned int index,
    unsigned int buttons,
    unsigned int hats,
    unsigned int axes)
{
  if (!peripheral.toAddon->get_joystick_input_report)
    return std::nullopt;

  m_buttons.resize(buttons);
  m_hats.resize(hats);
  m_axes.resize(axes);
  JOYSTICK_INPUT_REPORT report{0,    buttons,      m_buttons.data(), hats, m_hats.data(),
                               axes, m_axes.data()};
  if (peripheral.toAddon->get_joystick_input_report(&peripheral, index, &report) !=
          PERIPHERAL_NO_ERROR ||
      report.timestamp_us <= 0)
    return std::nullopt;

  m_translatedHats.resize(hats);
  std::ranges::transform(m_hats, m_translatedHats.begin(),
                         CPeripheralAddonTranslator::TranslateHatState);
  return JoystickInputReport{report.timestamp_us, m_buttons, m_translatedHats, m_axes};
}
