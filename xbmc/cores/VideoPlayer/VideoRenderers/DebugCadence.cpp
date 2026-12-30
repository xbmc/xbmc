/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugCadence.h"

#include "utils/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace
{
constexpr auto WINDOW = std::chrono::seconds(10);
constexpr size_t MAX_PICTURES = 1000;
// The colours of the Frames line
constexpr std::string_view ASS_LOW = "{\\c&H84DC3D&}";
constexpr std::string_view ASS_HIGH = "{\\c&H4D48E5&}";
constexpr std::string_view ASS_RESET = "{\\c}";
// Longer between two pictures is a pause or a seek, not a picture shown too long
constexpr auto MAX_GAP = std::chrono::seconds(1);
// How close the ratio must be to a whole or half number to have a pattern at all
constexpr float PATTERN_TOLERANCE = 0.02f;
// How close to a whole number for the refresh rate to match, as a share: 23.976 fps at 24 Hz is
// 0.1% off and shows one picture twice every 42 seconds
constexpr float MATCH_TOLERANCE = 0.0005f;
} // namespace

CDebugCadence::Pattern CDebugCadence::GetPattern(float ratio)
{
  const float whole = std::round(ratio);
  if (whole >= 1.0f && std::abs(ratio - whole) < PATTERN_TOLERANCE)
    return {static_cast<int>(whole), static_cast<int>(whole)};
  const float low = std::floor(ratio);
  if (low >= 1.0f && std::abs(ratio - low - 0.5f) < PATTERN_TOLERANCE)
    return {static_cast<int>(low), static_cast<int>(low) + 1};
  return {};
}

void CDebugCadence::NewPicture(float fps, float refreshRate)
{
  const auto now = std::chrono::steady_clock::now();
  if (fps != m_fps || refreshRate != m_refreshRate)
  {
    Reset();
    m_fps = fps;
    m_refreshRate = refreshRate;
  }
  const auto last = std::exchange(m_last, now);
  if (fps <= 0.0f || refreshRate <= 0.0f || last == std::chrono::steady_clock::time_point{} ||
      now - last > MAX_GAP)
  {
    m_lastRefreshes = 0;
    return;
  }

  // Pictures are picked in step with the refreshes, so the time since the last one is a whole
  // number of refreshes apart from jitter
  const int refreshes =
      static_cast<int>(std::lround(std::chrono::duration<float>(now - last).count() * refreshRate));
  m_measured = true;

  const Pattern pattern = GetPattern(refreshRate / fps);
  bool off = false;
  if (pattern.low > 0)
  {
    off = refreshes < pattern.low || refreshes > pattern.high;
    // In a pattern like 3:2, two pictures in a row with the same count are off too
    if (pattern.low != pattern.high && refreshes == m_lastRefreshes)
      off = true;
  }
  m_lastRefreshes = refreshes;
  // They are only taken for the player's lines
  if (m_pictures.size() < MAX_PICTURES)
    m_pictures.push_back({refreshes, off});
  if (off)
  {
    m_offPattern.push_back(now);
    ++m_offPatternTotal;
  }
  while (!m_offPattern.empty() && now - m_offPattern.front() > WINDOW)
    m_offPattern.pop_front();
}

int CDebugCadence::RecentOffPattern() const
{
  // Those older than the window are only dropped with the next picture
  const auto now = std::chrono::steady_clock::now();
  return static_cast<int>(std::ranges::count_if(m_offPattern, [now](const auto& time)
                                                { return now - time <= WINDOW; }));
}

std::string CDebugCadence::GetSummary() const
{
  if (!m_measured)
    return {};

  const float ratio = m_refreshRate / m_fps;
  const Pattern pattern = GetPattern(ratio);
  std::string cadence;
  if (pattern.low == 0)
    cadence = StringUtils::Format("uneven, {:.2f} refreshes per picture", ratio);
  else if (pattern.low == pattern.high)
    cadence = StringUtils::Format("{0}:{0}", pattern.low);
  else
    cadence = StringUtils::Format("{}:{}", pattern.high, pattern.low);

  const float whole = std::round(ratio);
  const bool matched = whole >= 1.0f && std::abs(ratio - whole) / ratio < MATCH_TOLERANCE;

  const int off = RecentOffPattern();
  return StringUtils::Format(
      "{:.3f} fps on {:.3f} Hz · {}, refresh {} · off-pattern {}{}{} in {} s", m_fps, m_refreshRate,
      cadence, matched ? "matched" : "not matched", off > 0 ? ASS_HIGH : ASS_LOW, off, ASS_RESET,
      std::chrono::duration_cast<std::chrono::seconds>(WINDOW).count());
}

DEBUG_INFO_CADENCE CDebugCadence::GetState() const
{
  DEBUG_INFO_CADENCE state;
  if (!m_measured)
    return state;

  using Match = DEBUG_INFO_CADENCE::Match;
  const float ratio = m_refreshRate / m_fps;
  const Pattern pattern = GetPattern(ratio);
  if (pattern.low == 0 || pattern.low != pattern.high)
    state.match = Match::NONE;
  else
    state.match = std::abs(ratio - static_cast<float>(pattern.low)) / ratio < MATCH_TOLERANCE
                      ? Match::EXACT
                      : Match::CLOSE;
  state.fps = m_fps;
  state.refreshRate = m_refreshRate;
  state.offPattern = m_offPatternTotal;
  state.recentOffPattern = RecentOffPattern();
  state.patternLow = pattern.low;
  state.patternHigh = pattern.high;
  return state;
}

void CDebugCadence::Reset()
{
  m_last = {};
  m_fps = 0.0f;
  m_refreshRate = 0.0f;
  m_lastRefreshes = 0;
  m_measured = false;
  m_offPatternTotal = 0;
  m_offPattern.clear();
  m_pictures.clear();
}
