/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugSelfCheck.h"

#include "utils/StringUtils.h"

#include <algorithm>
#include <initializer_list>
#include <utility>

namespace
{
constexpr std::array<std::string_view, CDebugSelfCheck::GRAPHS> NAMES = {
    "cores", "frames", "sync", "network", "buffers", "pictures", "threads"};
// The text and graphics follow a changed setting or problem within a second
constexpr int CHECKS_TO_FAIL = 2;
// Graphics are drawn again every second
constexpr int CHECKS_WITHOUT_DRAWING = 5;

//! Whether the graphics on screen show all that the line does
bool IsCovered(const CDebugSelfCheck::Input& input, std::string_view line)
{
  using enum CDebugSelfCheck::Graph;
  const auto visible = [&input](std::initializer_list<CDebugSelfCheck::Graph> graphs)
  {
    return std::ranges::all_of(graphs, [&input](CDebugSelfCheck::Graph graph)
                               { return !input.graphs[graph].rect.IsEmpty(); });
  };
  if (line == "cores")
    return visible({CORES});
  if (line == "system")
    return visible({CORES}) && input.memoryInCpuGraph && !input.heatNotShown;
  if (line == "frames")
    return visible({FRAMES});
  if (line == "network")
    return visible({NETWORK});
  if (line == "vsync")
    return visible({SYNC}) && !input.missedRefreshes;
  if (line == "audio")
    return visible({BUFFERS, SYNC});
  if (line == "video" || line == "player")
    return visible({BUFFERS});
  if (line == "cadence")
    return visible({PICTURES});
  if (line == "threads")
    return visible({THREADS});
  return false;
}
} // namespace

CDebugSelfCheck::Result CDebugSelfCheck::Check(const Input& input)
{
  std::set<std::string> wrong;

  const bool problem = std::ranges::any_of(input.lines, &Line::problem);
  bool anyShown = false;
  for (const Line& line : input.lines)
  {
    anyShown |= line.shown;
    bool expected = true;
    if (line.name == "verdict")
      expected = line.problem || !(input.alarm || input.verdictProblems);
    else if (input.alarm)
      expected = line.problem;
    else if (input.hideLines)
      expected = line.problem || !IsCovered(input, line.name);
    if (line.shown != expected)
      wrong.insert(StringUtils::Format("line {} is {}", line.name,
                                       expected ? "missing" : "shown, but should be hidden"));
  }
  if (anyShown == input.text.empty())
    wrong.insert(anyShown ? "no text on screen" : "text on screen without any line");
  if (input.alarm && !problem && !input.text.empty())
    wrong.insert("text in alarm mode without a problem");

  std::string shown;
  std::string missing;
  float used = 0.0f;
  for (size_t i = 0; i < GRAPHS; ++i)
  {
    const GraphState& graph = input.graphs[i];
    const bool visible = !graph.rect.IsEmpty();
    m_still[i] = graph.drawn || !visible ? 0 : m_still[i] + 1;
    if (!visible)
    {
      if (graph.enabled && !input.alarm)
        missing += StringUtils::Format(" {}", NAMES[i]);
      continue;
    }

    shown +=
        StringUtils::Format(" {} {:.0f}x{:.0f}", NAMES[i], graph.rect.Width(), graph.rect.Height());
    used += graph.rect.Height();
    if (!graph.enabled || input.alarm)
      wrong.insert(StringUtils::Format("graphic {} is shown, but should be hidden", NAMES[i]));
    if (m_still[i] >= CHECKS_WITHOUT_DRAWING)
      wrong.insert(StringUtils::Format("graphic {} stands still", NAMES[i]));
    if (graph.rect.x1 < input.screen.x1 || graph.rect.y1 < input.screen.y1 ||
        graph.rect.x2 > input.screen.x2 || graph.rect.y2 > input.screen.y2)
      wrong.insert(StringUtils::Format("graphic {} goes off the screen", NAMES[i]));
    if (std::ranges::any_of(input.text, [&graph](const CRect& text)
                            { return !CRect(text).Intersect(graph.rect).IsEmpty(); }))
      wrong.insert(StringUtils::Format("graphic {} and the text overlap", NAMES[i]));
  }

  std::vector<std::string> threads = input.threads;
  std::ranges::sort(threads);
  if (const auto twice = std::ranges::adjacent_find(threads); twice != threads.end())
    wrong.insert(StringUtils::Format("thread {} is listed twice", *twice));

  Result result;
  std::string layout = "graphics:" + (shown.empty() ? " none" : shown);
  // Not a failure, e.g. the network graphic needs the file cache
  if (!missing.empty())
    layout += StringUtils::Format(", no data or room for:{} ({:.0f} px free)", missing,
                                  input.screen.Height() - used);
  if (!shown.empty())
    layout += StringUtils::Format(", {} s shown of {} s chosen, {} px/s", input.secondsShown,
                                  input.secondsChosen, input.pixels);
  if (layout != m_layout)
    result.notes.push_back(layout);
  m_layout = std::move(layout);

  std::erase_if(m_failing, [&wrong](const auto& entry) { return !wrong.contains(entry.first); });
  for (const std::string& text : wrong)
  {
    if (++m_failing[text] < CHECKS_TO_FAIL)
      continue;
    result.failed.push_back(text);
    if (m_reported.insert(text).second)
      result.notes.push_back("FAILED: " + text);
  }
  return result;
}
