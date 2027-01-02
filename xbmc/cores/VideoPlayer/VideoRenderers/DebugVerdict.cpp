/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugVerdict.h"

#include "DebugEvents.h"
#include "DebugInterval.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

using namespace std::chrono_literals;

namespace
{
constexpr auto INTERVAL = 1s;
// Longer gaps mean the overlay was hidden
constexpr auto MAX_GAP = 3s;
// Starting, seeking and switching the refresh rate always cost some pictures
constexpr auto SETTLE_TIME = 5s;
// How long a pause for buffering stays reported
constexpr auto BUFFERING_TIME = 10s;
// Samples, one per second
constexpr size_t WINDOW = 10;
constexpr size_t SYNC_WINDOW = 60;

// Fewer in the window can be stray ones
constexpr int MANY = 3;
// Below this times the file's average, its peaks may need more than the source delivers
constexpr double NETWORK_TIGHT = 1.5;
// Shares of the frame duration the player waits for a software decoder
constexpr float DECODER_SLOW = 0.9f;
constexpr float DECODER_TIGHT = 0.7f;
// Less is jitter of the measured error
constexpr float DRIFT_MS_PER_S = 0.3f;
constexpr size_t DRIFT_SAMPLES = 15;
// Android's thermal status: moderate and severe
constexpr int THERMAL_WARM = 2;
constexpr int THERMAL_HOT = 3;

// The colours of the Frames line
constexpr std::string_view ASS_LOW = "{\\c&H84DC3D&}";
constexpr std::string_view ASS_MEDIUM = "{\\c&H47B5FF&}";
constexpr std::string_view ASS_HIGH = "{\\c&H4D48E5&}";
constexpr std::string_view ASS_RESET = "{\\c}";
constexpr size_t SHOWN = 2;

constexpr std::array<std::string_view, static_cast<size_t>(CDebugVerdict::Kind::COUNT)> NAMES = {
    "source stalled",
    "buffering",
    "network too slow or tight",
    "decoder too slow",
    "late frames",
    "refresh rate not matched",
    "pictures shown unevenly",
    "A/V sync corrected",
    "device hot",
    "memory low"};
} // namespace

void CDebugVerdict::CRise::Add(int value)
{
  // Counters start over with a new stream
  if (!m_values.empty() && value < m_values.back())
    m_values.clear();
  m_values.push_back(value);
  if (m_values.size() > WINDOW + 1)
    m_values.pop_front();
}

int CDebugVerdict::CRise::Get() const
{
  return m_values.empty() ? 0 : m_values.back() - m_values.front();
}

std::string_view CDebugVerdict::GetName(Kind kind)
{
  return NAMES[static_cast<size_t>(kind)];
}

std::string_view CDebugVerdict::GetLine(Kind kind)
{
  switch (kind)
  {
    case Kind::STALLED:
    case Kind::NETWORK:
      return "network";
    case Kind::BUFFERING:
      return "player";
    case Kind::DECODER:
      return "decoder";
    case Kind::LATE_FRAMES:
      return "frames";
    case Kind::REFRESH_RATE:
    case Kind::UNEVEN:
      return "cadence";
    case Kind::AV_SYNC:
      return "audio";
    case Kind::HEAT:
    case Kind::MEMORY:
      return "system";
    default:
      return {};
  }
}

std::string CDebugVerdict::Highlight(const std::string& line, bool severe)
{
  // The audio line has no name, but the corrections that the verdict is about
  constexpr std::string_view CORRECTIONS = "a/v corrections";
  size_t start = line.find(CORRECTIONS);
  size_t end = std::string::npos;
  if (start != std::string::npos)
  {
    end = std::min(line.find(',', start), line.size());
  }
  else
  {
    start = 0;
    const size_t colon = line.find(':');
    if (colon == std::string::npos)
      return line;
    end = colon + 1;
  }
  return StringUtils::Format("{}{}{}{}{}", line.substr(0, start), severe ? ASS_HIGH : ASS_MEDIUM,
                             line.substr(start, end - start), ASS_RESET, line.substr(end));
}

void CDebugVerdict::Report(Kind kind, bool severe, std::string text, int count)
{
  m_problems.push_back({kind, severe, std::move(text), count});
}

void CDebugVerdict::Update(const Input& input, Clock::time_point now)
{
  if (now < m_nextUpdate)
    return;

  const uint8_t events = KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::VERDICT);
  if (now - m_lastUpdate > MAX_GAP || input.playback != m_playback)
  {
    Reset();
    m_settled = now + SETTLE_TIME;
  }
  else
  {
    if (events & (KODI::DEBUG_EVENTS::SEEK | KODI::DEBUG_EVENTS::REFRESH))
      m_settled = now + SETTLE_TIME;
    if (events & KODI::DEBUG_EVENTS::BUFFERING)
      m_buffered = now;
  }
  m_lastUpdate = now;
  m_nextUpdate = KODI::DEBUG_INTERVAL::Next(m_nextUpdate, now, INTERVAL);
  m_checking = now < m_settled;
  m_problems.clear();
  m_playback = input.playback;

  // What the source does counts right away
  if (m_buffered && now - *m_buffered < BUFFERING_TIME)
    Report(Kind::BUFFERING, true, "Playback stopped to buffer");
  JudgeNetwork(input.network);

  if (m_checking)
  {
    m_dropped.Clear();
    m_late.Clear();
    m_offPattern.Clear();
    m_sync.clear();
    m_corrections = input.audioSync.corrections;
  }
  else
  {
    m_late.Add(input.lateFrames);
    JudgeDecoder(input.decoder);
    JudgeCadence(input.cadence, m_late.Get());
    JudgeAudioSync(input.audioSync);
  }

  if (input.thermalStatus >= THERMAL_WARM)
    Report(Kind::HEAT, input.thermalStatus >= THERMAL_HOT, "Device is hot and slows down");

  constexpr float GB = 1024.0f * 1024.0f * 1024.0f;
  if (input.freeMemory > 0 && static_cast<float>(input.freeMemory) / GB <
                                  LowMemory(static_cast<float>(input.totalMemory) / GB))
    Report(Kind::MEMORY, false,
           StringUtils::Format("Memory low: {} MB free", input.freeMemory / (1024 * 1024)));

  std::ranges::stable_sort(m_problems, [](const Problem& a, const Problem& b)
                           { return a.severe != b.severe ? a.severe : a.kind < b.kind; });
  if (!m_problems.empty())
  {
    const Problem& problem = m_problems.front();
    const bool goesOn = m_lastProblem && m_lastProblem->kind == problem.kind &&
                        now - m_lastProblemTime < 2 * INTERVAL;
    if (!goesOn || std::pair(problem.severe, problem.count) >=
                       std::pair(m_lastProblem->severe, m_lastProblem->count))
      m_lastProblem = problem;
    m_lastProblemTime = now;
  }
}

void CDebugVerdict::JudgeNetwork(const DEBUG_INFO_NETWORK& network)
{
  const auto mbits = [](double rate) { return rate * 8 / 1e6; };
  if (network.stalledSeconds > 0.0)
    Report(Kind::STALLED, true,
           StringUtils::Format("No data from the source for {:.0f} s", network.stalledSeconds));
  else if (network.fileRate > 0.0 && network.lowestRate > 0.0 &&
           network.lowestRate < NETWORK_TIGHT * network.fileRate)
  {
    const bool slow = network.lowestRate < network.fileRate;
    Report(Kind::NETWORK, slow,
           StringUtils::Format("Network {}: {:.0f} Mb/s, file needs {:.0f}",
                               slow ? "too slow" : "barely fast enough", mbits(network.lowestRate),
                               mbits(network.fileRate)));
  }
}

void CDebugVerdict::JudgeDecoder(const DEBUG_INFO_DECODER& decoder)
{
  m_dropped.Add(decoder.dropped);
  const int dropped = m_dropped.Get();
  if (decoder.frameMs > 0.0f && decoder.waitMs >= DECODER_TIGHT * decoder.frameMs)
  {
    const bool slow = decoder.waitMs >= DECODER_SLOW * decoder.frameMs;
    Report(Kind::DECODER, slow,
           StringUtils::Format("Decoder {}: {:.0f} of {:.0f} ms per picture",
                               slow ? "too slow" : "near its limit", decoder.waitMs,
                               decoder.frameMs));
  }
  else if (dropped > 0)
  {
    Report(Kind::DECODER, dropped >= MANY,
           StringUtils::Format("Decoder fell behind: {} dropped in {} s", dropped, WINDOW),
           dropped);
  }
}

void CDebugVerdict::JudgeCadence(const DEBUG_INFO_CADENCE& cadence, int late)
{
  using Match = DEBUG_INFO_CADENCE::Match;
  if (late > 0)
    Report(Kind::LATE_FRAMES, late >= MANY,
           StringUtils::Format("Kodi drew {} {} too late in {} s", late,
                               late == 1 ? "frame" : "frames", WINDOW),
           late);

  if (cadence.match == Match::NONE || cadence.match == Match::CLOSE)
    Report(Kind::REFRESH_RATE, false,
           StringUtils::Format("Refresh rate {}: {:.3f} fps on {:.3f} Hz",
                               cadence.match == Match::NONE ? "doesn't match" : "slightly off",
                               cadence.fps, cadence.refreshRate));

  // Late frames shift pictures too, so those are only named without them
  m_offPattern.Add(cadence.offPattern);
  if (const int off = m_offPattern.Get(); off > 0 && late == 0)
    Report(Kind::UNEVEN, off >= MANY,
           StringUtils::Format("{} {} shown too long or short in {} s", off,
                               off == 1 ? "picture" : "pictures", WINDOW),
           off);
}

void CDebugVerdict::JudgeAudioSync(const DEBUG_INFO_AUDIO_SYNC& sync)
{
  // The counter starts over with a new stream
  const int corrected = std::max(0, sync.corrections - m_corrections);
  m_corrections = sync.corrections;
  m_sync.push_back({corrected > 0 ? sync.correctedMs : sync.errorMs, corrected});
  if (m_sync.size() > SYNC_WINDOW)
    m_sync.pop_front();

  int corrections = 0;
  for (const SyncSample& sample : m_sync)
    corrections += sample.corrections;
  // A single one can follow a seek or a slow start
  if (corrections < 2)
    return;

  // How fast the error grows between the corrections. The median leaves out single jumps.
  std::vector<float> changes;
  for (size_t i = 1; i < m_sync.size(); ++i)
  {
    if (m_sync[i - 1].corrections == 0 && m_sync[i - 1].errorMs && m_sync[i].errorMs)
      changes.push_back(*m_sync[i].errorMs - *m_sync[i - 1].errorMs);
  }
  float drift = 0.0f;
  if (changes.size() >= DRIFT_SAMPLES)
  {
    const auto middle = changes.begin() + static_cast<std::ptrdiff_t>(changes.size() / 2);
    std::ranges::nth_element(changes, middle);
    drift = std::abs(*middle);
  }
  Report(Kind::AV_SYNC, false,
         (drift >= DRIFT_MS_PER_S
              ? StringUtils::Format("Audio and video drift apart by {:.1f} ms/s", drift)
              : std::string("Audio got out of sync")) +
             StringUtils::Format(", corrected {} times in a minute", corrections),
         corrections);
}

std::string CDebugVerdict::GetSummary() const
{
  if (m_lastUpdate == Clock::time_point{})
    return {};
  if (m_problems.empty())
  {
    std::string text = m_checking ? "checking" : StringUtils::Format("{}OK{}", ASS_LOW, ASS_RESET);
    if (m_lastProblem)
    {
      // In steps of 10 s at first, as every change lays out the text again
      const auto seconds =
          std::chrono::duration_cast<std::chrono::seconds>(m_lastUpdate - m_lastProblemTime)
              .count();
      text += StringUtils::Format(
          " · {} ago: {}{}{}",
          seconds < 60 ? StringUtils::Format("{} s", std::max<int64_t>(seconds / 10 * 10, 1))
                       : StringUtils::Format("{} min", seconds / 60),
          m_lastProblem->severe ? ASS_HIGH : ASS_MEDIUM, m_lastProblem->text, ASS_RESET);
    }
    return text;
  }

  std::string text;
  for (size_t i = 0; i < std::min(m_problems.size(), SHOWN); ++i)
    text += StringUtils::Format("{}{}{}{}", i > 0 ? " · " : "",
                                m_problems[i].severe ? ASS_HIGH : ASS_MEDIUM, m_problems[i].text,
                                ASS_RESET);
  if (m_problems.size() > SHOWN)
    text += StringUtils::Format(" · {} more", m_problems.size() - SHOWN);
  return text;
}
