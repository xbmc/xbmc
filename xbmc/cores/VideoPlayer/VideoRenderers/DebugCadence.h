/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugInfo.h"

#include <chrono>
#include <deque>
#include <string>
#include <utility>
#include <vector>

//! How many refreshes each video picture stays on screen, against the pattern the frame rate and
//! the refresh rate give, e.g. 3 and 2 in turn for 23.976 fps at 59.94 Hz
class CDebugCadence
{
public:
  //! Call on the render thread when a new picture is picked to be shown
  void NewPicture(float fps, float refreshRate);
  //! e.g. "23.976 fps on 59.940 Hz · 3:2, refresh not matched · off-pattern 4 in 10 s", empty
  //! before the first pictures
  std::string GetSummary() const;
  //! The same as values
  DEBUG_INFO_CADENCE GetState() const;
  //! The pictures shown since the last call
  std::vector<DEBUG_INFO_PICTURE> TakePictures() { return std::exchange(m_pictures, {}); }
  void Reset();

private:
  //! The refreshes a picture should stay, or two values a picture alternates between
  struct Pattern
  {
    int low{0};
    int high{0};
  };
  static Pattern GetPattern(float ratio);
  int RecentOffPattern() const;

  std::chrono::steady_clock::time_point m_last;
  float m_fps{0.0f};
  float m_refreshRate{0.0f};
  int m_lastRefreshes{0};
  bool m_measured{false};
  std::vector<DEBUG_INFO_PICTURE> m_pictures;
  int m_offPatternTotal{0};
  //! When pictures stayed for other counts than the pattern's, kept for the summary's window
  std::deque<std::chrono::steady_clock::time_point> m_offPattern;
};
