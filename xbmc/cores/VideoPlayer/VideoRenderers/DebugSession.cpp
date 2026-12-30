/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugSession.h"

#include "utils/StringUtils.h"

#include <algorithm>
#include <cmath>

namespace
{
// The cache is empty after a start or seek, which says nothing about the network
constexpr int FILL_SECONDS = 10;
} // namespace

void CDebugSession::Counter::Add(int value)
{
  // What was counted before the recording doesn't belong to it
  if (last)
    total += value >= *last ? value - *last : value;
  last = value;
}

void CDebugSession::Add(const Second& second)
{
  const int seeks = m_seeks.total;
  const int corrections = m_corrections.total;
  m_lateFrames.Add(second.lateFrames);
  m_dropped.Add(second.dropped);
  m_offPattern.Add(second.offPattern);
  m_corrections.Add(second.corrections);
  m_seeks.Add(second.seeks);

  if (m_seconds == 0 || m_seeks.total != seeks || second.seeking)
    m_filling = FILL_SECONDS;
  if (m_seeks.total != seeks)
    m_longestSeekMs = std::max(m_longestSeekMs, second.seekMs);
  ++m_seconds;

  m_slowestFrameMs = std::max(m_slowestFrameMs, second.slowestFrameMs);
  if (second.cached)
  {
    if (m_filling == 0 && !second.sourceEnd &&
        (!m_lowestLevel || second.cacheLevel < *m_lowestLevel))
    {
      m_lowestLevel = second.cacheLevel;
      m_lowestTime = second.cacheTime;
    }
    if (second.networkRate > 0.0 && (m_lowestRate <= 0.0 || second.networkRate < m_lowestRate))
      m_lowestRate = second.networkRate;
    m_fileRate = second.fileRate;
  }
  m_filling = std::max(0, m_filling - 1);

  m_videoRateSum += second.videoRate;
  m_highestVideoRate = std::max(m_highestVideoRate, second.videoRate);
  const auto addSyncError = [this](float errorMs)
  {
    if (std::abs(errorMs) > std::abs(m_largestSyncErrorMs))
      m_largestSyncErrorMs = errorMs;
  };
  addSyncError(second.syncErrorMs.value_or(0.0f));
  // The current error is measured after a correction, so it doesn't include the corrected one
  if (m_corrections.total != corrections)
    addSyncError(second.correctedMs);

  if (second.problems.empty())
    ++m_fineSeconds;
  // A kind counts once a second
  for (const CDebugVerdict::Problem& problem : second.problems)
    ++m_problemSeconds[static_cast<size_t>(problem.kind)];

  if (second.checked)
    ++m_checkedSeconds;
  for (const std::string& failed : second.failedChecks)
    ++m_failedSeconds[failed];
}

void CDebugSession::Pause()
{
  for (Counter* counter : {&m_lateFrames, &m_dropped, &m_offPattern, &m_corrections, &m_seeks})
    counter->last.reset();
  // A seek during the pause isn't counted, but empties the cache too
  m_filling = FILL_SECONDS;
}

std::vector<std::string> CDebugSession::GetSummary() const
{
  if (m_seconds == 0)
    return {};

  std::vector<std::string> lines = {
      StringUtils::Format("summary of {}:{:02} min", m_seconds / 60, m_seconds % 60),
      StringUtils::Format("summary: late frames={} ({:.1f}/min) slowest frame={:.1f}ms dropped={} "
                          "off-pattern={}",
                          m_lateFrames.total, 60.0 * m_lateFrames.total / m_seconds,
                          m_slowestFrameMs, m_dropped.total, m_offPattern.total),
      StringUtils::Format("summary: video average={:.1f}Mb/s peak={:.1f}Mb/s",
                          m_videoRateSum / m_seconds / 1e6, m_highestVideoRate / 1e6),
      StringUtils::Format("summary: audio corrections={} largest error={:+.0f}ms",
                          m_corrections.total, m_largestSyncErrorMs)};
  if (m_lowestRate > 0.0)
    lines.push_back(StringUtils::Format("summary: network lowest={:.0f}Mb/s file needs={:.1f}Mb/s",
                                        m_lowestRate * 8 / 1e6, m_fileRate * 8 / 1e6));
  if (m_lowestLevel)
    lines.push_back(StringUtils::Format(
        "summary: cache lowest={:.0f}% ({:.1f}s of playback), without {}s after start and seeks",
        *m_lowestLevel * 100, m_lowestTime, FILL_SECONDS));
  if (m_seeks.total > 0)
    lines.push_back(StringUtils::Format("summary: seeks={} longest={:.1f}s", m_seeks.total,
                                        m_longestSeekMs / 1000.0));

  std::string verdict = StringUtils::Format("summary: OK for {}s", m_fineSeconds);
  for (size_t i = 0; i < m_problemSeconds.size(); ++i)
  {
    if (m_problemSeconds[i] > 0)
      verdict += StringUtils::Format(", {} for {}s",
                                     CDebugVerdict::GetName(static_cast<CDebugVerdict::Kind>(i)),
                                     m_problemSeconds[i]);
  }
  lines.push_back(verdict);

  std::string check = StringUtils::Format("summary: self-check of {}s, {} failed", m_checkedSeconds,
                                          m_failedSeconds.size());
  for (const auto& [failed, seconds] : m_failedSeconds)
    check += StringUtils::Format(", {} for {}s", failed, seconds);
  lines.push_back(check);
  return lines;
}
