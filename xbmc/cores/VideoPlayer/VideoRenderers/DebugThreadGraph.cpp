/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugThreadGraph.h"

#include "utils/StringUtils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace
{
constexpr std::array<uint32_t, 3> COLORS = {0xFF3F8CFF, 0xFFFFB547, 0xFFFF6AD5};
constexpr int CURVES = static_cast<int>(COLORS.size());
constexpr int TEXTS_PER_ROW = 2;
// For a 1080 pixel high screen
constexpr float ROW_HEIGHT = CDebugCanvas::TEXT_HEIGHT + 5.0f;

int Rows(int count)
{
  return (std::max(count - CURVES, 0) + TEXTS_PER_ROW - 1) / TEXTS_PER_ROW;
}

const CDebugThreadUsage::Entry* Find(
    const std::shared_ptr<const CDebugThreadUsage::Entries>& entries, std::string_view name)
{
  if (!entries)
    return nullptr;
  const auto entry = std::ranges::find(*entries, name, &CDebugThreadUsage::Entry::name);
  return entry != entries->end() ? &*entry : nullptr;
}

float Percent(const std::shared_ptr<const CDebugThreadUsage::Entries>& entries,
              std::string_view name)
{
  const auto* entry = Find(entries, name);
  return entry ? entry->percent : 0.0f;
}
} // namespace

void CDebugThreadGraph::Update(std::shared_ptr<const CDebugThreadUsage::Entries> entries, int count)
{
  using State = KODI::DEBUG_INTERVAL::CSecondTimer::State;
  const State state = m_timer.Update(std::chrono::steady_clock::now());
  if (state == State::WAIT)
    return;
  if (state == State::RESTART)
  {
    m_history.clear();
    return;
  }
  // Not before the first reading, or where the threads can't be read
  if (!entries && m_history.empty())
    return;
  m_history.push_back(std::move(entries));
  if (m_history.size() > DebugTimeAxis::MAX_SECONDS)
    m_history.erase(m_history.begin());
  m_count = count;
  m_changed = true;
}

CSize CDebugThreadGraph::Prepare(float scale, const DebugTimeAxis& axis, float maxHeight)
{
  if (m_history.empty())
    return {};
  const float height = CDebugCanvas::PLOT_HEIGHT + static_cast<float>(Rows(m_count)) * ROW_HEIGHT;
  return m_plot.Prepare(scale, axis, maxHeight, height, m_changed,
                        [this]() -> CDebugPlot::DrawFunction
                        {
                          return [history = m_history, count = m_count](CDebugPlot::Canvas& canvas)
                          { Draw(canvas, history, count); };
                        });
}

void CDebugThreadGraph::Reset()
{
  m_plot.Reset();
  m_timer = {};
  m_history = {};
  m_count = 0;
  m_changed = false;
}

void CDebugThreadGraph::Draw(CDebugPlot::Canvas& canvas, const History& history, int count)
{
  // The busiest ones over the time shown get the curves, so they don't change all the time
  const size_t first = canvas.First(history.size());
  std::map<std::string_view, float> sums;
  for (size_t i = first; i < history.size(); ++i)
  {
    if (!history[i])
      continue;
    for (const CDebugThreadUsage::Entry& entry : *history[i])
      sums[entry.name] += entry.percent;
  }
  std::vector<std::pair<std::string_view, float>> busiest(sums.begin(), sums.end());
  std::ranges::stable_sort(busiest, std::ranges::greater{},
                           &std::pair<std::string_view, float>::second);
  const size_t curves = std::min(busiest.size(), static_cast<size_t>(std::clamp(count, 1, CURVES)));

  // 100% is one core, which several threads of one name can exceed
  float top = 100.0f;
  for (size_t i = first; i < history.size(); ++i)
  {
    for (size_t curve = 0; curve < curves; ++curve)
      top = std::max(top, Percent(history[i], busiest[curve].first));
  }
  top = std::ceil(top / 100.0f) * 100.0f;

  canvas.Plot(0.0f, CDebugCanvas::PLOT_HEIGHT);
  canvas.Label(1.0f, StringUtils::Format("{:.0f}%", top));
  std::vector<std::pair<std::string, uint32_t>> names;
  std::vector<std::pair<std::string, uint32_t>> values;
  for (size_t curve = 0; curve < curves; ++curve)
  {
    const auto* now = Find(history.back(), busiest[curve].first);
    names.emplace_back(now ? now->Label() : std::string(busiest[curve].first), COLORS[curve]);
    values.emplace_back(StringUtils::Format("{:.0f}%", now ? now->percent : 0.0f), COLORS[curve]);
  }
  // The busiest one last, over the others
  for (size_t curve = curves; curve-- > 0;)
  {
    for (size_t i = first; i < history.size(); ++i)
    {
      const float share = Percent(history[i], busiest[curve].first) / top;
      canvas.Curve(i, history.size(), i > first,
                   i > first ? Percent(history[i - 1], busiest[curve].first) / top : 0.0f, share,
                   [color = COLORS[curve]](float) { return color; });
    }
  }
  canvas.Header(names);
  canvas.Values(values);

  // The other ones as they are now
  if (!history.back())
    return;
  std::vector<std::string> others;
  for (const CDebugThreadUsage::Entry& entry : *history.back())
  {
    if (static_cast<int>(others.size()) >= count - CURVES)
      break;
    const auto end = busiest.begin() + static_cast<std::ptrdiff_t>(curves);
    if (std::find_if(busiest.begin(), end,
                     [&entry](const auto& thread) { return thread.first == entry.name; }) == end)
      others.push_back(StringUtils::Format("{} {:.0f}%", entry.Label(), entry.percent));
  }
  for (size_t i = 0; i < others.size(); i += TEXTS_PER_ROW)
    canvas.Row(CDebugCanvas::PLOT_HEIGHT + 5.0f +
                   static_cast<float>(i / TEXTS_PER_ROW) * ROW_HEIGHT,
               i == 0 ? "next" : "", CDebugCanvas::COLOR_UNIT,
               i + 1 < others.size() ? others[i] + ",  " + others[i + 1] : others[i]);
}
