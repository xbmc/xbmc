/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugVerdict.h"

#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

/*!
 * \brief Sums up a recording of the player debug overlay, to compare builds or files without going
 * through its rows.
 */
class CDebugSession
{
public:
  struct Second
  {
    // Counters, which may start over
    int lateFrames{0};
    int dropped{0};
    int offPattern{0};
    int corrections{0};
    int seeks{0};

    float slowestFrameMs{0.0f};
    int seekMs{-1}; //!< how long the last seek took, negative before the first
    bool cached{false}; //!< whether the cache's and network's values are known
    bool sourceEnd{false}; //!< the file was read to its end, from when on the cache only drains
    bool seeking{false}; //!< also in fast forward and rewind
    double cacheLevel{0.0}; //!< 0 to 1
    double cacheTime{0.0}; //!< seconds of playback
    double networkRate{0.0}; //!< bytes per second, 0 if not known
    double fileRate{0.0}; //!< bytes per second, 0 if not known
    double videoRate{0.0}; //!< bits per second
    std::optional<float> syncErrorMs;
    float correctedMs{0.0f}; //!< the error of the last correction
    std::vector<CDebugVerdict::Problem> problems;
    bool checked{false}; //!< by CDebugSelfCheck
    std::vector<std::string> failedChecks;
    std::vector<std::string> checkNotes; //!< for the log and the recording
  };

  void Add(const Second& second);
  //! What happens until the next Add() isn't part of the recording
  void Pause();
  //! The lines for the end of the recording, empty without any seconds
  std::vector<std::string> GetSummary() const;
  void Reset() { *this = {}; }

private:
  //! Sums up a counter that may start over
  struct Counter
  {
    void Add(int value);
    std::optional<int> last;
    int total{0};
  };
  Counter m_lateFrames;
  Counter m_dropped;
  Counter m_offPattern;
  Counter m_corrections;
  Counter m_seeks;

  int m_seconds{0};
  int m_filling{0}; //!< seconds left in which the cache is still filled after a start or seek
  float m_slowestFrameMs{0.0f};
  int m_longestSeekMs{0};
  std::optional<double> m_lowestLevel;
  double m_lowestTime{0.0};
  double m_lowestRate{0.0};
  double m_fileRate{0.0};
  double m_videoRateSum{0.0};
  double m_highestVideoRate{0.0};
  float m_largestSyncErrorMs{0.0f};
  int m_fineSeconds{0};
  std::array<int, static_cast<size_t>(CDebugVerdict::Kind::COUNT)> m_problemSeconds{};
  int m_checkedSeconds{0};
  std::map<std::string, int> m_failedSeconds; //!< by failed check
};
