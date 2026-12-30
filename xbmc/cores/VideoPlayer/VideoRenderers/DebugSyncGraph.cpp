/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugSyncGraph.h"

#include "DebugEvents.h"
#include "DebugInterval.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace
{
constexpr auto SAMPLE_INTERVAL = std::chrono::seconds(1);
// Longer gaps mean the overlay was hidden, so the history would have a hole
constexpr auto MAX_SAMPLE_GAP = std::chrono::seconds(3);
// Apart from the network graphic's samples when both start together. The others are taken at fixed
// points of the clock's second, so they can still coincide with these.
constexpr auto SAMPLE_PHASE = std::chrono::milliseconds(200);

constexpr uint32_t COLOR_ZERO = 0x73FFFFFF;
constexpr uint32_t COLOR_VSYNC = 0xFF3F8CFF;

// The scale and colours when audio is resampled, which has no limit for corrections
constexpr float DEFAULT_LIMIT_MS = 50.0f;
// The plot goes this far beyond the limit
constexpr float RANGE = 1.5f;

// The two plots and the line of text for the clock below them, for a 1080 pixel high screen
constexpr float AUDIO_HEIGHT = 44.0f;
constexpr float VSYNC_TOP = AUDIO_HEIGHT + 6.0f;
constexpr float VSYNC_HEIGHT = 34.0f;
constexpr float CLOCK_HEIGHT = CDebugCanvas::TEXT_HEIGHT + 6.0f;
// A jump by this share of the time between two refreshes within a second may be seen
constexpr float VSYNC_JUMP = 0.25f;
} // namespace

void CDebugSyncGraph::Update(const DEBUG_INFO_AUDIO_SYNC& sync,
                             const DEBUG_INFO_VSYNC& vsync,
                             Clock::time_point now)
{
  if (now < m_nextSample)
    return;

  using KODI::DEBUG_EVENTS::Graph;
  // Not buffering, which has the colour of a correction and is marked in the network graphic
  const uint8_t events = KODI::DEBUG_EVENTS::Take(Graph::AUDIO_SYNC) &
                         (KODI::DEBUG_EVENTS::SEEK | KODI::DEBUG_EVENTS::REFRESH);
  if (now - m_lastSample > MAX_SAMPLE_GAP)
  {
    // The first call only starts the first second
    m_history.clear();
    m_lastSample = now;
    m_nextSample = now + SAMPLE_PHASE;
    m_corrections = sync.corrections;
    return;
  }
  m_lastSample = now;
  m_nextSample = KODI::DEBUG_INTERVAL::Next(m_nextSample, now, SAMPLE_INTERVAL);

  // A new stream counts from zero again
  const bool corrected = sync.corrections > m_corrections;
  m_corrections = sync.corrections;
  m_limitMs = sync.limitMs;
  // After a correction the error is near zero, so that second shows the one that was corrected
  m_history.push_back(
      {corrected ? sync.correctedMs : sync.errorMs, corrected, events, vsync.offsetMs});
  m_vsync = vsync;
  if (m_history.size() > DebugTimeAxis::MAX_SECONDS)
    m_history.erase(m_history.begin());
  m_changed = true;
}

CSize CDebugSyncGraph::Prepare(float scale, const DebugTimeAxis& axis, float maxHeight)
{
  if (m_history.empty())
    return {};
  const float height = VSYNC_TOP + VSYNC_HEIGHT + (m_vsync.refreshRate > 0.0 ? CLOCK_HEIGHT : 0.0f);
  return m_plot.Prepare(scale, axis, maxHeight, height, m_changed,
                        [this]() -> CDebugPlot::DrawFunction
                        {
                          return [history = m_history, limitMs = m_limitMs,
                                  corrections = m_corrections,
                                  vsync = m_vsync](CDebugPlot::Canvas& canvas)
                          { Draw(canvas, history, limitMs, corrections, vsync); };
                        });
}

void CDebugSyncGraph::Reset()
{
  m_plot.Reset();
  m_lastSample = {};
  m_nextSample = {};
  m_history = {};
  m_corrections = 0;
  m_vsync = {};
  m_changed = false;
}

void CDebugSyncGraph::Draw(CDebugPlot::Canvas& canvas,
                           const std::vector<Sample>& history,
                           float limitMs,
                           int corrections,
                           const DEBUG_INFO_VSYNC& vsync)
{
  const bool hasLimit = limitMs > 0.0f;
  if (!hasLimit)
    limitMs = DEFAULT_LIMIT_MS;
  const auto share = [limitMs](float ms) { return 0.5f + ms / (2 * RANGE * limitMs); };

  // What the newest measurement was and how often the player corrected its clock
  const auto latest = std::find_if(history.rbegin(), history.rend(),
                                   [](const Sample& sample) { return sample.errorMs.has_value(); });
  canvas.Header(latest == history.rend() ? "A/V -"
                                         : StringUtils::Format("A/V {:+.0f} ms", *latest->errorMs),
                StringUtils::Format("{} fixed", corrections));
  canvas.Plot(0.0f, AUDIO_HEIGHT);
  const size_t first = canvas.First(history.size());

  canvas.Line(share(0.0f), COLOR_ZERO);
  canvas.Label(share(0.0f), "0");
  if (hasLimit)
  {
    for (const float limit : {limitMs, -limitMs})
    {
      canvas.DashedLine(share(limit));
      canvas.Label(share(limit), StringUtils::Format("{:+.0f}", limit));
    }
  }

  // Corrections and events through the second they happened in, below the curve
  for (size_t i = first; i < history.size(); ++i)
  {
    if (history[i].corrected || history[i].events)
      canvas.Mark(i, history.size(),
                  history[i].corrected ? CDebugCanvas::COLOR_HIGH
                                       : KODI::DEBUG_EVENTS::Color(history[i].events));
  }

  // Up to half the limit is fine, from the limit on the player corrects its clock
  const auto color = [](float value)
  {
    const float error = std::abs(value - 0.5f) * 2 * RANGE;
    if (error > 1.0f)
      return CDebugCanvas::COLOR_HIGH;
    return error > 0.5f ? CDebugCanvas::COLOR_MEDIUM : CDebugCanvas::COLOR_LOW;
  };
  if (hasLimit && latest != history.rend())
  {
    const float used = std::abs(*latest->errorMs) / limitMs;
    canvas.Bar(used, StringUtils::Format("{:.0f}%", std::min(used * 100, 999.0f)),
               color(share(*latest->errorMs)));
  }

  for (size_t i = first; i < history.size(); ++i)
  {
    if (!history[i].errorMs)
      continue;
    // The curve starts over where nothing was measured
    const bool joined = i > first && history[i - 1].errorMs;
    canvas.Curve(i, history.size(), joined, joined ? share(*history[i - 1].errorMs) : 0.0f,
                 share(*history[i].errorMs), color);
  }

  // The height is the time from one refresh to the next in both directions
  canvas.Plot(VSYNC_TOP, VSYNC_HEIGHT);
  canvas.Labels("VS", "ms", COLOR_VSYNC);
  canvas.Values(StringUtils::Format("{:.0f}", vsync.latencyMs), "lat.");
  if (vsync.offsetMs && vsync.refreshMs > 0.0f)
  {
    canvas.Line(0.5f, COLOR_ZERO);
    const auto vsyncShare = [&vsync](float ms) { return 0.5f + ms / (2 * vsync.refreshMs); };
    for (size_t i = first; i < history.size(); ++i)
    {
      if (!history[i].vsyncMs)
        continue;
      const bool joined = i > first && history[i - 1].vsyncMs;
      const float from = joined ? *history[i - 1].vsyncMs : *history[i].vsyncMs;
      const bool jumped = std::abs(*history[i].vsyncMs - from) > VSYNC_JUMP * vsync.refreshMs;
      canvas.Curve(i, history.size(), joined, vsyncShare(from), vsyncShare(*history[i].vsyncMs),
                   [jumped](float)
                   { return jumped ? CDebugCanvas::COLOR_MEDIUM : CDebugCanvas::COLOR_LOW; });
    }
    canvas.Current(StringUtils::Format("{:+.1f}", *vsync.offsetMs));
  }
  else
    canvas.Note("refresh rate not matched");

  if (vsync.refreshRate > 0.0)
    canvas.Footer(StringUtils::Format("{:.3f} Hz, missed {}", vsync.refreshRate, vsync.missed),
                  StringUtils::Format("speed {:.3f}%", vsync.clockSpeed * 100));
}
