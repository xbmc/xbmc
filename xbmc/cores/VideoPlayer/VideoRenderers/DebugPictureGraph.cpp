/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugPictureGraph.h"

#include "DebugEvents.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <string>
#include <utility>

namespace
{
// For a 1080 pixel high screen
constexpr float SECONDS_HEIGHT = 30.0f;
constexpr float PICTURES_TOP = SECONDS_HEIGHT + 6.0f;
constexpr float PICTURES_HEIGHT = 30.0f;
constexpr float HEIGHT = PICTURES_TOP + PICTURES_HEIGHT + 6.0f + CDebugCanvas::TEXT_HEIGHT;

// More than fit into the widest graphic
constexpr size_t MAX_PICTURES = 1000;
// The plots are at least this many refreshes high
constexpr int MIN_RANGE = 5;
} // namespace

void CDebugPictureGraph::Update(const DEBUG_INFO_CADENCE& cadence,
                                const std::vector<DEBUG_INFO_PICTURE>& pictures)
{
  for (const DEBUG_INFO_PICTURE& picture : pictures)
  {
    m_second.longest = std::max(m_second.longest, picture.refreshes);
    m_second.wrong += picture.offPattern ? 1 : 0;
  }
  m_pictures.insert(m_pictures.end(), pictures.begin(), pictures.end());
  if (m_pictures.size() > MAX_PICTURES)
    m_pictures.erase(m_pictures.begin(), m_pictures.end() - MAX_PICTURES);

  using State = KODI::DEBUG_INTERVAL::CSecondTimer::State;
  const State state = m_timer.Update(std::chrono::steady_clock::now());
  if (state == State::WAIT)
    return;

  Sample second = std::exchange(m_second, {});
  second.events = KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::PICTURES) &
                  (KODI::DEBUG_EVENTS::SEEK | KODI::DEBUG_EVENTS::REFRESH);
  if (state == State::RESTART)
  {
    m_history.clear();
    m_pictures.clear();
    return;
  }
  m_history.push_back(second);
  if (m_history.size() > DebugTimeAxis::MAX_SECONDS)
    m_history.erase(m_history.begin());
  m_cadence = cadence;
  m_changed = true;
}

CSize CDebugPictureGraph::Prepare(float scale, const DebugTimeAxis& axis, float maxHeight)
{
  if (m_history.empty())
    return {};
  return m_plot.Prepare(scale, axis, maxHeight, HEIGHT, m_changed,
                        [this]() -> CDebugPlot::DrawFunction
                        {
                          return [history = m_history, pictures = m_pictures,
                                  cadence = m_cadence](CDebugPlot::Canvas& canvas)
                          { Draw(canvas, history, pictures, cadence); };
                        });
}

void CDebugPictureGraph::Reset()
{
  m_plot.Reset();
  m_timer = {};
  m_history = {};
  m_second = {};
  m_pictures = {};
  m_cadence = {};
  m_changed = false;
}

void CDebugPictureGraph::Draw(CDebugPlot::Canvas& canvas,
                              const std::vector<Sample>& history,
                              const std::vector<DEBUG_INFO_PICTURE>& pictures,
                              const DEBUG_INFO_CADENCE& cadence)
{
  const size_t first = canvas.First(history.size());
  const float range = static_cast<float>(std::max(MIN_RANGE, 2 * cadence.patternHigh + 1));
  const auto color = [](bool wrong)
  { return wrong ? CDebugCanvas::COLOR_HIGH : CDebugCanvas::COLOR_LOW; };

  int longest = 0;
  int wrong = 0;
  for (size_t i = first; i < history.size(); ++i)
  {
    longest = std::max(longest, history[i].longest);
    wrong += history[i].wrong;
  }
  const bool known = cadence.fps > 0.0f;
  canvas.Header(
      known ? StringUtils::Format("{:.3f} fps on {:.3f} Hz", cadence.fps, cadence.refreshRate)
            : "no pictures",
      StringUtils::Format("wrong {}", wrong));

  canvas.Plot(0.0f, SECONDS_HEIGHT);
  canvas.Labels("max", "per s", CDebugCanvas::COLOR_TEXT);
  for (size_t i = first; i < history.size(); ++i)
  {
    if (history[i].longest > 0)
      canvas.Column(i, history.size(), static_cast<float>(history[i].longest) / range,
                    color(history[i].wrong > 0));
    if (history[i].events)
      canvas.Mark(i, history.size(), KODI::DEBUG_EVENTS::Color(history[i].events));
  }
  canvas.Values(
      {{std::to_string(longest), CDebugCanvas::COLOR_TEXT}, {"max", CDebugCanvas::COLOR_UNIT}});

  canvas.Plot(PICTURES_TOP, PICTURES_HEIGHT);
  canvas.Labels("last", "pics", CDebugCanvas::COLOR_TEXT);
  std::vector<std::pair<float, uint32_t>> bars;
  const size_t count = std::min(pictures.size(), canvas.MaxBars());
  bars.reserve(count);
  for (auto picture = pictures.end() - static_cast<ptrdiff_t>(count); picture != pictures.end();
       ++picture)
    bars.emplace_back(static_cast<float>(picture->refreshes) / range, color(picture->offPattern));
  canvas.Bars(bars);

  if (!known)
    return;
  std::string pattern = "none";
  if (cadence.patternLow > 0)
    pattern = StringUtils::Format("{}:{}", cadence.patternHigh, cadence.patternLow);
  canvas.Values({{pattern, CDebugCanvas::COLOR_TEXT}});

  using Match = DEBUG_INFO_CADENCE::Match;
  const bool matched = cadence.match == Match::EXACT;
  canvas.Footer(matched                         ? "refresh matched"
                : cadence.match == Match::CLOSE ? "refresh nearly matched"
                                                : "refresh not matched",
                StringUtils::Format("{} in 10 s", cadence.recentOffPattern));
}
