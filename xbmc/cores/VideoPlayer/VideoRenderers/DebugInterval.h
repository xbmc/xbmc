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

/*!
 * \brief Tells when a graphic takes its next sample, once a second while it is shown
 */
class CSecondTimer
{
public:
  using Clock = std::chrono::steady_clock;

  enum class State
  {
    WAIT,
    RESTART, //!< the graphic was hidden, so its history has a hole. Only starts the first second.
    SAMPLE
  };
  State Update(Clock::time_point now)
  {
    if (now < m_next)
      return State::WAIT;
    const bool restart = now - m_last > MAX_GAP;
    m_last = now;
    m_next = restart ? now + INTERVAL : Next(m_next, now, INTERVAL);
    return restart ? State::RESTART : State::SAMPLE;
  }

private:
  static constexpr auto INTERVAL = std::chrono::seconds(1);
  static constexpr auto MAX_GAP = std::chrono::seconds(3);

  Clock::time_point m_last;
  Clock::time_point m_next;
};
} // namespace KODI::DEBUG_INTERVAL
