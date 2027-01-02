/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugBufferGraph.h"

#include "DebugEvents.h"
#include "utils/StringUtils.h"

#include <algorithm>
#include <string>
#include <utility>

namespace
{
// For a 1080 pixel high screen
constexpr float READY_HEIGHT = 30.0f;
constexpr float QUEUE_TOP = READY_HEIGHT + 6.0f;
constexpr float QUEUE_HEIGHT = 50.0f;
constexpr float TEXT_TOP = QUEUE_TOP + QUEUE_HEIGHT + 6.0f;
constexpr float ROW_HEIGHT = CDebugCanvas::TEXT_HEIGHT + 5.0f;
constexpr float HEIGHT = TEXT_TOP + 2 * ROW_HEIGHT + CDebugCanvas::TEXT_HEIGHT;

constexpr uint32_t COLOR_VIDEO = 0xFF3F8CFF;
constexpr uint32_t COLOR_AUDIO = 0xFFFF6AD5;
constexpr uint32_t COLOR_CACHE = 0xFFFFB547;

float Level(const DEBUG_INFO_QUEUE& queue)
{
  return queue.level < 0 ? -1.0f : static_cast<float>(queue.level) / 100.0f;
}

std::string Seconds(const DEBUG_INFO_QUEUE& queue)
{
  return queue.level < 0 ? "-" : StringUtils::Format("{:.1f} s", queue.seconds);
}
} // namespace

void CDebugBufferGraph::Update(const DEBUG_INFO_PLAYER& info, bool frameRateShown)
{
  m_ready = std::min(m_ready, info.readyPictures);

  using State = KODI::DEBUG_INTERVAL::CSecondTimer::State;
  const State state = m_timer.Update(std::chrono::steady_clock::now());
  if (state == State::WAIT)
    return;

  const int ready = std::exchange(m_ready, INT_MAX);
  const uint8_t events = KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::BUFFERS) &
                         (KODI::DEBUG_EVENTS::SEEK | KODI::DEBUG_EVENTS::BUFFERING);
  if (state == State::RESTART)
  {
    m_history.clear();
    return;
  }

  const DEBUG_INFO_QUEUE& video = info.decoderState.queue;
  const DEBUG_INFO_QUEUE& audio = info.audioSync.queue;
  m_history.push_back(
      {static_cast<float>(ready) / static_cast<float>(std::max(info.maxReadyPictures, 1)), ready,
       Level(video), Level(audio),
       info.cacheBytes < 0 ? -1.0f : static_cast<float>(std::clamp(info.cacheLevel, 0.0, 1.0)),
       events});
  if (m_history.size() > DebugTimeAxis::MAX_SECONDS)
    m_history.erase(m_history.begin());

  // The units are those of the player's own lines
  constexpr double KBIT = 1024.0;
  m_text = {};
  m_text.left = info.avDifference ? StringUtils::Format("a/v {:+.3f} s", *info.avDifference)
                                  : std::string("a/v -");
  m_text.right = StringUtils::Format("dropped {}  skipped {}", info.decoderState.dropped,
                                     info.decoderState.skipped);
  m_text.maxPictures = StringUtils::Format("of {}", info.maxReadyPictures);
  m_text.videoSeconds = Seconds(video);
  m_text.audioSeconds = Seconds(audio);
  if (video.level < 0)
    m_text.video = "-";
  else
  {
    m_text.video =
        StringUtils::Format("{}%  {:.2f} Mb/s  ", video.level, video.bitRate / (KBIT * KBIT));
    if (!frameRateShown)
      m_text.video += StringUtils::Format("{:.3f} fps  ", info.decoderState.fps);
    m_text.video +=
        "pc " + (info.decoderState.timePattern > 0 ? std::to_string(info.decoderState.timePattern)
                                                   : std::string("-"));
  }
  if (audio.level < 0)
    m_text.audio = "-";
  else
  {
    m_text.audio = StringUtils::Format("{}%  {:.0f} kb/s", audio.level, audio.bitRate / KBIT);
    // Inverted like in the Audio line, so above 1 the audio plays faster
    if (info.audioSync.resampleRatio > 0.0)
      m_text.audio += StringUtils::Format("  rate {:.5f}", 1.0 / info.audioSync.resampleRatio);
  }
  if (info.cacheBytes < 0)
    m_text.cache = m_text.cacheSeconds = "-";
  else
  {
    m_text.cache =
        StringUtils::Format("{:.0f}%  {}  at {:.2f}%", info.cacheLevel * 100,
                            StringUtils::SizeToString(info.cacheBytes), info.cacheOffset * 100);
    // A big cache can hold several minutes, which leave no room for the decimal
    m_text.cacheSeconds =
        StringUtils::Format("{:.{}f} s", info.cacheTime, info.cacheTime < 99.95 ? 1 : 0);
  }
  m_changed = true;
}

CSize CDebugBufferGraph::Prepare(float scale, const DebugTimeAxis& axis, float maxHeight)
{
  if (m_history.empty())
    return {};
  return m_plot.Prepare(scale, axis, maxHeight, HEIGHT, m_changed,
                        [this]() -> CDebugPlot::DrawFunction
                        {
                          return [history = m_history, text = m_text](CDebugPlot::Canvas& canvas)
                          { Draw(canvas, history, text); };
                        });
}

void CDebugBufferGraph::Reset()
{
  m_plot.Reset();
  m_timer = {};
  m_history = {};
  m_text = {};
  m_ready = INT_MAX;
  m_changed = false;
}

void CDebugBufferGraph::Draw(CDebugPlot::Canvas& canvas,
                             const std::vector<Sample>& history,
                             const Text& text)
{
  const size_t first = canvas.First(history.size());
  const auto marks = [&]
  {
    for (size_t i = first; i < history.size(); ++i)
    {
      if (history[i].events)
        canvas.Mark(i, history.size(), KODI::DEBUG_EVENTS::Color(history[i].events));
    }
  };
  canvas.Header(text.left, text.right);

  // Without a picture ready, the next one comes too late. One is only just enough.
  const auto color = [](int pictures)
  {
    if (pictures == 0)
      return CDebugCanvas::COLOR_HIGH;
    return pictures == 1 ? CDebugCanvas::COLOR_MEDIUM : CDebugCanvas::COLOR_LOW;
  };
  canvas.Plot(0.0f, READY_HEIGHT);
  canvas.Labels("ready", "pics", CDebugCanvas::COLOR_TEXT);
  for (size_t i = first; i < history.size(); ++i)
  {
    const uint32_t line = color(history[i].pictures);
    canvas.Column(i, history.size(), history[i].ready, (line & 0x00FFFFFF) | 0x5A000000);
    canvas.Curve(i, history.size(), i > first, i > first ? history[i - 1].ready : 0.0f,
                 history[i].ready, [line](float) { return line; });
  }
  marks();
  canvas.Values({{std::to_string(history.back().pictures), color(history.back().pictures)},
                 {text.maxPictures, CDebugCanvas::COLOR_UNIT}});

  canvas.Plot(QUEUE_TOP, QUEUE_HEIGHT);
  for (size_t i = first; i < history.size(); ++i)
  {
    if (history[i].video >= 0.0f)
      canvas.Column(i, history.size(), history[i].video, (COLOR_VIDEO & 0x00FFFFFF) | 0x5A000000);
  }
  for (const auto& [level, line] :
       {std::pair{&Sample::cache, COLOR_CACHE}, std::pair{&Sample::video, COLOR_VIDEO},
        std::pair{&Sample::audio, COLOR_AUDIO}})
  {
    for (size_t i = first; i < history.size(); ++i)
    {
      const float share = history[i].*level;
      if (share < 0.0f)
        continue;
      const bool joined = i > first && history[i - 1].*level >= 0.0f;
      canvas.Curve(i, history.size(), joined, joined ? history[i - 1].*level : 0.0f, share,
                   [line = line](float) { return line; });
    }
  }
  marks();
  canvas.Labels("fill", "level", CDebugCanvas::COLOR_TEXT);
  canvas.Values({{text.videoSeconds, COLOR_VIDEO},
                 {text.audioSeconds, COLOR_AUDIO},
                 {text.cacheSeconds, COLOR_CACHE}});

  canvas.Row(TEXT_TOP, "video", COLOR_VIDEO, text.video);
  canvas.Row(TEXT_TOP + ROW_HEIGHT, "audio", COLOR_AUDIO, text.audio);
  canvas.Row(TEXT_TOP + 2 * ROW_HEIGHT, "cache", COLOR_CACHE, text.cache);
}
