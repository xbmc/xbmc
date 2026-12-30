/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <array>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \brief Checks once a second of a recording whether the player debug overlay shows what its
 * settings ask for, so a test needs no look at every graphic and line.
 */
class CDebugSelfCheck
{
public:
  //! In the order they are stacked
  enum Graph
  {
    CORES,
    FRAMES,
    SYNC,
    NETWORK,
    BUFFERS,
    PICTURES,
    THREADS,
    GRAPHS
  };
  struct GraphState
  {
    bool enabled{false};
    CRect rect; //!< on screen, empty if not shown
    bool drawn{false}; //!< whether it was drawn again since the last check
  };
  struct Line
  {
    std::string_view name;
    bool shown;
    bool problem; //!< whether the verdict names a problem that this line is about
  };
  struct Input
  {
    std::array<GraphState, GRAPHS> graphs;
    std::vector<Line> lines; //!< those switched on that have text
    std::vector<CRect> text; //!< what is on screen, in pieces
    CRect screen;
    bool alarm{false};
    bool hideLines{false};
    bool verdictProblems{false}; //!< the verdict is only shown with a problem
    bool memoryInCpuGraph{false};
    bool heatNotShown{false}; //!< the device is hot, which no graphic shows
    bool missedRefreshes{false}; //!< lately, so the VSync line stays
    int secondsChosen{0};
    int secondsShown{0};
    int pixels{0}; //!< per second
    std::vector<std::string> threads; //!< the names in the thread graphic
  };
  struct Result
  {
    std::vector<std::string> failed; //!< what is wrong now
    std::vector<std::string> notes; //!< to log, only when something is new
  };

  Result Check(const Input& input);
  void Reset() { *this = {}; }

private:
  std::array<int, GRAPHS> m_still{}; //!< checks since each graphic was last drawn again
  std::map<std::string, int> m_failing; //!< with the number of checks in a row
  std::set<std::string> m_reported;
  std::string m_layout;
};
