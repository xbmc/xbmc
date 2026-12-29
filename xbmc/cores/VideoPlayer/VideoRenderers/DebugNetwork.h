/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <string>

struct DEBUG_INFO_NETWORK;

//! How fast the file cache's source, e.g. an SMB share, delivers the file, against the rate the
//! file is played at
class CDebugNetwork
{
public:
  using Clock = std::chrono::steady_clock;

  //! Call regularly while the overlay is shown
  //! bytes: read from the source so far
  //! timedBytes and readTime: the part of them that tells the speed, and the time it took. Without
  //! what the source had already sent while nothing was read.
  //! idle: whether nothing is read on purpose, e.g. as the cache has no room
  //! fileRate: the file's average in bytes per second, 0 if not known
  void Update(uint64_t bytes,
              uint64_t timedBytes,
              std::chrono::nanoseconds readTime,
              bool idle,
              double fileRate,
              Clock::time_point now = Clock::now());
  //! e.g. "212 Mb/s, lowest 148 in 60 s · file needs 26.3 Mb/s · reading 12% of the time", empty
  //! before the first measurement
  std::string GetSummary() const;
  //! The same as values, with the lowest speed of the last 10 s
  DEBUG_INFO_NETWORK GetState() const;
  void Reset();

private:
  struct Measurement
  {
    Clock::time_point time;
    double rate; //!< bytes per second while reading
  };
  std::deque<Measurement> m_measurements;
  bool m_started{false};
  double m_average{0.0}; //!< bytes per second since the file was opened, 0 if not known
  uint64_t m_timedBytes{0}; //!< at the start of the current measurement
  std::chrono::nanoseconds m_readTime{0};
  Clock::time_point m_start;
  uint64_t m_lastBytes{0};
  Clock::time_point m_lastData; //!< when data last came in, or the cache was last full
  Clock::time_point m_now;
  double m_fileRate{0.0};
  double m_busy{0.0}; //!< share of the last measurement spent reading
};
