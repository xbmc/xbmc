/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugNetworkGraph.h"

#include "DebugEvents.h"
#include "DebugInfo.h"
#include "DebugInterval.h"
#include "utils/StringUtils.h"

#include <algorithm>

namespace
{
constexpr auto SAMPLE_INTERVAL = std::chrono::seconds(1);
// Longer gaps mean the overlay was hidden, so the history would have a hole
constexpr auto MAX_SAMPLE_GAP = std::chrono::seconds(3);
// A quarter of a second after the A/V sync graphic's samples when both start together. The others
// are taken at fixed points of the clock's second, so they can still coincide with these.
constexpr auto SAMPLE_PHASE = std::chrono::milliseconds(450);

constexpr uint32_t COLOR_CACHE = 0x593F8CFF;

// The plot ends at this many times the file's average. A faster source stays at its top, as only
// a speed near the average matters.
constexpr float RANGE = 4.0f;
// Below this times the average, its peaks may need more than the source delivers
constexpr float TIGHT = 2.0f;
} // namespace

void CDebugNetworkGraph::Update(const DEBUG_INFO_NETWORK& network,
                                double cacheLevel,
                                int64_t cacheBytes,
                                bool cacheShown,
                                Clock::time_point now)
{
  if (!network.cached)
  {
    m_history.clear();
    return;
  }
  if (now < m_nextSample)
    return;

  using KODI::DEBUG_EVENTS::Graph;
  const uint8_t events = KODI::DEBUG_EVENTS::Take(Graph::NETWORK) &
                         (KODI::DEBUG_EVENTS::SEEK | KODI::DEBUG_EVENTS::BUFFERING);
  if (now - m_lastSample > MAX_SAMPLE_GAP)
  {
    // The first call only starts the first second
    m_history.clear();
    m_lastSample = now;
    m_nextSample = now + SAMPLE_PHASE;
    return;
  }
  m_lastSample = now;
  m_nextSample = KODI::DEBUG_INTERVAL::Next(m_nextSample, now, SAMPLE_INTERVAL);

  m_fileRate = static_cast<float>(network.fileRate * 8 / 1e6);
  m_cacheBytes = cacheBytes;
  m_cacheShown = cacheShown;
  // A stalled source has no measurement until it delivers again
  const double rate = network.stalledSeconds > 0.0 ? 0.0 : network.rate;
  m_history.push_back({static_cast<float>(std::clamp(cacheLevel, 0.0, 1.0)),
                       static_cast<float>(rate * 8 / 1e6), events});
  if (m_history.size() > DebugTimeAxis::MAX_SECONDS)
    m_history.erase(m_history.begin());
  m_changed = true;
}

CSize CDebugNetworkGraph::Prepare(float scale, const DebugTimeAxis& axis, float maxHeight)
{
  if (m_history.empty())
    return {};
  return m_plot.Prepare(scale, axis, maxHeight, CDebugCanvas::PLOT_HEIGHT, m_changed,
                        [this]() -> CDebugPlot::DrawFunction
                        {
                          return [history = m_history, fileRate = m_fileRate,
                                  cacheBytes = m_cacheBytes,
                                  cacheShown = m_cacheShown](CDebugPlot::Canvas& canvas)
                          { Draw(canvas, history, fileRate, cacheBytes, cacheShown); };
                        });
}

void CDebugNetworkGraph::Reset()
{
  m_plot.Reset();
  m_lastSample = {};
  m_nextSample = {};
  m_history = {};
  m_changed = false;
}

void CDebugNetworkGraph::Draw(CDebugPlot::Canvas& canvas,
                              const std::vector<Sample>& history,
                              float fileRate,
                              int64_t cacheBytes,
                              bool cacheShown)
{
  // What the file needs of what the source can deliver, as the speed alone looks like traffic
  const float rate = history.back().rate;
  std::string title = "Network";
  if (!cacheShown)
  {
    title = StringUtils::Format("Cache {:.0f}%", history.back().level * 100);
    if (cacheBytes >= 0)
      title += "  " + StringUtils::SizeToString(cacheBytes);
  }
  canvas.Header(title, fileRate > 0.0f
                           ? StringUtils::Format("{:.0f} of {:.0f} Mb/s", fileRate, rate)
                           : StringUtils::Format("{:.0f} Mb/s", rate));
  canvas.Plot(0.0f, CDebugCanvas::PLOT_HEIGHT);
  const size_t first = canvas.First(history.size());

  if (!cacheShown)
  {
    for (size_t i = first + 1; i < history.size(); ++i)
      canvas.Area(i, history.size(), history[i - 1].level, history[i].level, COLOR_CACHE);
  }

  float top = RANGE * fileRate;
  if (fileRate > 0.0f)
  {
    canvas.DashedLine(fileRate / top);
    canvas.Label(fileRate / top, StringUtils::Format("{:.0f}", fileRate));
  }
  else
  {
    // Without the file's average, e.g. for live streams, the fastest second is the top
    top = std::max(
        1.0f,
        std::ranges::max_element(history.begin() + first, history.end(), {}, &Sample::rate)->rate);
  }
  canvas.Label(1.0f, StringUtils::Format("{:.0f}", top));

  for (size_t i = first; i < history.size(); ++i)
  {
    if (history[i].events)
      canvas.Mark(i, history.size(), KODI::DEBUG_EVENTS::Color(history[i].events));
  }

  const auto color = [fileRate, top](float share)
  {
    const float rate = share * top;
    if (rate < fileRate)
      return CDebugCanvas::COLOR_HIGH;
    return rate < TIGHT * fileRate ? CDebugCanvas::COLOR_MEDIUM : CDebugCanvas::COLOR_LOW;
  };
  for (size_t i = first; i < history.size(); ++i)
    canvas.Curve(i, history.size(), i > first,
                 i > first ? std::min(history[i - 1].rate / top, 1.0f) : 0.0f,
                 std::min(history[i].rate / top, 1.0f), color);

  // How many times faster the source is than the file needs, up to the top of the plot
  if (fileRate > 0.0f &&
      std::ranges::any_of(history, [](const Sample& s) { return s.rate > 0.0f; }))
  {
    const float factor = rate / fileRate;
    canvas.Bar(factor / RANGE,
               StringUtils::Format("x{:.{}f}", std::min(factor, 999.0f), factor < 9.95f ? 1 : 0),
               color(rate / top));
  }

  // The slowest second. It is 0 before the first measurement and while the source is stalled.
  size_t slowest = history.size();
  for (size_t i = first; i < history.size(); ++i)
  {
    if (history[i].rate > 0.0f &&
        (slowest == history.size() || history[i].rate < history[slowest].rate))
      slowest = i;
  }
  if (slowest < history.size())
    canvas.Value(slowest, history.size(), std::min(history[slowest].rate / top, 1.0f),
                 StringUtils::Format("{:.0f}", history[slowest].rate));
}
