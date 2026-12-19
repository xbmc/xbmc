/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/kodi-dev-kit/include/kodi/c-api/addon-instance/peripheral.h"
#include "input/joysticks/interfaces/IDriverHandler.h"

#include <optional>
#include <vector>

namespace PERIPHERALS
{
//! Owns the event thread's buffers. The returned view remains valid until the next read.
class CAddonJoystickInputReport
{
public:
  std::optional<KODI::JOYSTICK::JoystickInputReport> Read(
      const AddonInstance_Peripheral& peripheral,
      unsigned int index,
      unsigned int buttons,
      unsigned int hats,
      unsigned int axes);

private:
  std::vector<uint8_t> m_buttons;
  std::vector<JOYSTICK_STATE_HAT> m_hats;
  std::vector<KODI::JOYSTICK::HAT_STATE> m_translatedHats;
  std::vector<float> m_axes;
};
} // namespace PERIPHERALS
