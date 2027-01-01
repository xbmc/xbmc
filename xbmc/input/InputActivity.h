/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <optional>

namespace KODI::INPUT
{
/*!
 * \brief Track the current active interval for an input source.
 *
 * Pollers can discard older samples even when input was suspended and
 * resumed between two polls.
 */
class CInputActivity
{
public:
  using Clock = std::chrono::steady_clock;

  /*!
   * \brief Begin or end an active interval.
   *
   * \param active True to activate input, false to suspend it. An already
   * active interval keeps its original start time.
   */
  void SetActive(bool active);

  /*!
   * \brief Get the start of the current active interval.
   *
   * \return The time input became active, Clock::time_point::min() for the
   * initial active interval, or std::nullopt while inactive.
   */
  std::optional<Clock::time_point> ActiveSince() const;

private:
  std::atomic<Clock::time_point> m_since{Clock::time_point::min()};
};
} // namespace KODI::INPUT
