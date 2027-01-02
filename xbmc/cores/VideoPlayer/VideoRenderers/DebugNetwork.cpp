/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugNetwork.h"

#include "DebugInfo.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <string_view>

using namespace std::chrono_literals;

namespace
{
constexpr auto WINDOW = 60s;
constexpr auto STATE_WINDOW = 10s;
constexpr auto MEASURE_TIME = 1s;
// Less than this says little about the speed
constexpr uint64_t MEASURE_BYTES = 256 * 1024;
// Without data for longer than this, the source has stalled
constexpr auto STALL_TIME = 2s;
// The colours of the Frames line
constexpr std::string_view ASS_LOW = "{\\c&H84DC3D&}";
constexpr std::string_view ASS_MEDIUM = "{\\c&H47B5FF&}";
constexpr std::string_view ASS_HIGH = "{\\c&H4D48E5&}";
constexpr std::string_view ASS_RESET = "{\\c}";
// Below this times the file's average, its peaks may need more than the source delivers
constexpr double TIGHT = 2.0;

double Mbits(double bytesPerSecond)
{
  return bytesPerSecond * 8 / 1e6;
}
} // namespace

void CDebugNetwork::Update(uint64_t bytes,
                           uint64_t timedBytes,
                           std::chrono::nanoseconds readTime,
                           bool idle,
                           double fileRate,
                           Clock::time_point now)
{
  // Another file starts counting again
  if (bytes < m_lastBytes)
    Reset();
  m_now = now;
  m_fileRate = fileRate;
  if (timedBytes >= MEASURE_BYTES && readTime > 0ns)
    m_average = static_cast<double>(timedBytes) / std::chrono::duration<double>(readTime).count();
  if (!m_started)
  {
    m_started = true;
    m_timedBytes = timedBytes;
    m_readTime = readTime;
    m_start = now;
    m_lastBytes = bytes;
    m_lastData = now;
    return;
  }

  if (bytes != m_lastBytes || idle)
    m_lastData = now;
  m_lastBytes = bytes;

  while (!m_measurements.empty() && now - m_measurements.front().time > WINDOW)
    m_measurements.pop_front();

  const auto elapsed = now - m_start;
  const auto reading = readTime - m_readTime;
  if (elapsed < MEASURE_TIME || timedBytes - m_timedBytes < MEASURE_BYTES || reading <= 0ns)
    return;

  m_measurements.push_back({now, static_cast<double>(timedBytes - m_timedBytes) /
                                     std::chrono::duration<double>(reading).count()});
  m_busy = std::min(1.0, std::chrono::duration<double>(reading) /
                             std::chrono::duration<double>(elapsed));
  m_timedBytes = timedBytes;
  m_readTime = readTime;
  m_start = now;
}

std::string CDebugNetwork::GetSummary() const
{
  std::string text;
  if (!m_measurements.empty())
  {
    const double lowest = std::ranges::min_element(m_measurements, {}, &Measurement::rate)->rate;
    std::string_view color;
    if (m_fileRate > 0.0)
      color = lowest < m_fileRate ? ASS_HIGH : lowest < TIGHT * m_fileRate ? ASS_MEDIUM : ASS_LOW;
    text = StringUtils::Format("{:.0f} Mb/s, lowest {}{:.0f}{} in {} s",
                               Mbits(m_measurements.back().rate), color, Mbits(lowest),
                               color.empty() ? "" : ASS_RESET,
                               std::chrono::duration_cast<std::chrono::seconds>(WINDOW).count());
    if (m_fileRate > 0.0)
      text += StringUtils::Format(" · file needs {:.1f} Mb/s", Mbits(m_fileRate));
    text += StringUtils::Format(" · reading {:.0f}% of the time", m_busy * 100);
  }
  else if (m_average > 0.0)
  {
    // Nothing was measured lately, e.g. as the cache is full
    text = StringUtils::Format("{:.0f} Mb/s on average", Mbits(m_average));
    if (m_fileRate > 0.0)
      text += StringUtils::Format(" · file needs {:.1f} Mb/s", Mbits(m_fileRate));
  }
  if (m_started && m_now - m_lastData > STALL_TIME)
    text +=
        StringUtils::Format("{}{}no data for {:.0f} s{}", text.empty() ? "" : " · ", ASS_HIGH,
                            std::chrono::duration<double>(m_now - m_lastData).count(), ASS_RESET);
  return text;
}

DEBUG_INFO_NETWORK CDebugNetwork::GetState() const
{
  DEBUG_INFO_NETWORK state;
  state.cached = m_started;
  state.fileRate = m_fileRate;
  state.rate = m_measurements.empty() ? m_average : m_measurements.back().rate;
  for (const Measurement& measurement : m_measurements)
  {
    if (m_now - measurement.time <= STATE_WINDOW &&
        (state.lowestRate <= 0.0 || measurement.rate < state.lowestRate))
      state.lowestRate = measurement.rate;
  }
  if (m_started && m_now - m_lastData > STALL_TIME)
    state.stalledSeconds = std::chrono::duration<double>(m_now - m_lastData).count();
  return state;
}

void CDebugNetwork::Reset()
{
  *this = {};
}
