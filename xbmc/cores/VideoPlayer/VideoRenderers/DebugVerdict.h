/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugInfo.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \brief Tells in a few words what is wrong with playback, from the values of the player debug
 * overlay's other lines, so those are only needed to look closer.
 */
class CDebugVerdict
{
public:
  using Clock = std::chrono::steady_clock;

  //! In the order they are shown, the causes before what follows from them
  enum class Kind
  {
    STALLED,
    BUFFERING,
    NETWORK,
    DECODER,
    LATE_FRAMES,
    REFRESH_RATE,
    UNEVEN,
    AV_SYNC,
    HEAT,
    MEMORY,
    COUNT
  };
  struct Problem
  {
    Kind kind;
    bool severe; //!< playback suffers now, otherwise it may
    std::string text;
    int count{0}; //!< in the text, to tell which was the worst, 0 without one
  };
  struct Input
  {
    DEBUG_INFO_NETWORK network;
    DEBUG_INFO_CADENCE cadence;
    DEBUG_INFO_DECODER decoder;
    DEBUG_INFO_AUDIO_SYNC audioSync;
    int lateFrames{0}; //!< since the overlay was opened
    int thermalStatus{-1}; //!< Android's, negative if not known
    uint64_t freeMemory{0}; //!< in bytes, 0 if not known, as is the total
    uint64_t totalMemory{0};
    unsigned int playback{0}; //!< see DEBUG_INFO_PLAYER
  };

  //! Judge again once a second
  void Update(const Input& input, Clock::time_point now = Clock::now());
  //! e.g. "Network too slow: 21 Mb/s, file needs 26 · Kodi drew 3 frames too late in 10 s", "OK", or
  //! "checking" after a start, a seek or a refresh rate change, followed by the last problem, e.g.
  //! "OK · 2 min ago: Device is hot and slows down". Empty before the first Update().
  std::string GetSummary() const;
  const std::vector<Problem>& GetProblems() const { return m_problems; }
  //! How much free memory is low for a total in GB
  static float LowMemory(float total) { return std::min(total * 0.05f, 0.5f); }
  static std::string_view GetName(Kind kind);
  //! The overlay's line that shows more about a problem, by its name there
  static std::string_view GetLine(Kind kind);
  //! The text of that line with its name in the problem's colour
  static std::string Highlight(const std::string& line, bool severe);
  void Reset() { *this = {}; }

private:
  //! How much a counter rose in the last seconds
  class CRise
  {
  public:
    void Add(int value);
    int Get() const;
    void Clear() { m_values.clear(); }

  private:
    std::deque<int> m_values;
  };

  void JudgeNetwork(const DEBUG_INFO_NETWORK& network);
  void JudgeDecoder(const DEBUG_INFO_DECODER& decoder);
  void JudgeCadence(const DEBUG_INFO_CADENCE& cadence, int late);
  void JudgeAudioSync(const DEBUG_INFO_AUDIO_SYNC& sync);
  void Report(Kind kind, bool severe, std::string text, int count = 0);

  Clock::time_point m_lastUpdate;
  Clock::time_point m_nextUpdate;
  Clock::time_point m_settled; //!< from when on dropped, late and uneven pictures count
  std::optional<Clock::time_point> m_buffered;
  bool m_checking{true};
  CRise m_dropped;
  CRise m_late;
  CRise m_offPattern;
  struct SyncSample
  {
    std::optional<float> errorMs;
    int corrections; //!< since the sample before
  };
  std::deque<SyncSample> m_sync;
  int m_corrections{0};
  std::vector<Problem> m_problems; //!< severe ones first
  //! The worst of the last ones in this playback, with the highest count while it went on
  std::optional<Problem> m_lastProblem;
  Clock::time_point m_lastProblemTime;
  unsigned int m_playback{0};
};
