/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>

namespace KODI::DEBUG_INTERVAL
{
/*!
 * \brief When a value that is sampled in a fixed interval is due next, counted from when it was due
 * and not from now. The overlay only looks four times a second, so counting from now adds up to a
 * quarter of a second each time and ten samples would span over eleven seconds.
 */
inline std::chrono::steady_clock::time_point Next(std::chrono::steady_clock::time_point due,
                                                  std::chrono::steady_clock::time_point now,
                                                  std::chrono::steady_clock::duration interval)
{
  const auto next = due + interval;
  return next > now ? next : now + interval;
}
} // namespace KODI::DEBUG_INTERVAL
