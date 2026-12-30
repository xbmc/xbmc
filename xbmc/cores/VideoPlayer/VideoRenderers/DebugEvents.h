/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

//! Events the debug overlay marks in its graphs, so their spikes can be told apart
namespace KODI::DEBUG_EVENTS
{
enum Event : uint8_t
{
  SEEK = 1,
  DIALOG = 2, //!< a dialog was opened, e.g. the OSD or the seek bar
  REFRESH = 4, //!< the refresh rate changed
  BUFFERING = 8, //!< the player ran dry during playback and started buffering again
};

//! Each graph takes the events on its own
enum class Graph
{
  FRAME_SIZES,
  FRAME_TIMES,
  AUDIO_SYNC,
  NETWORK,
  VERDICT,
  BUFFERS,
  PICTURES,
  COUNT
};

inline std::array<std::atomic<uint8_t>, static_cast<size_t>(Graph::COUNT)> g_pending{};

//! From any thread
inline void Raise(Event event)
{
  for (auto& pending : g_pending)
    pending.fetch_or(event, std::memory_order_relaxed);
}

//! The events raised since the graph's last call
inline uint8_t Take(Graph graph)
{
  return g_pending[static_cast<size_t>(graph)].exchange(0, std::memory_order_relaxed);
}

//! The graphs' colour of the most important of the events, as 0xAARRGGBB
inline uint32_t Color(uint8_t events)
{
  if (events & BUFFERING)
    return 0xFFE5484D; // red
  if (events & REFRESH)
    return 0xFF4DE1FF; // cyan
  if (events & SEEK)
    return 0xC8FFFFFF; // white
  return 0xFFFFE14D; // yellow, a dialog
}

//! A key in libass markup to the events in \p events, in their colours, e.g. for a legend
inline std::string Key(uint8_t events)
{
  std::string key;
  const auto add = [&key](const char* color, const char* name)
  { key += std::string(key.empty() ? "" : " ") + "{\\c&H" + color + "&}|" + name + "{\\c}"; };
  if (events & SEEK)
    add("FFFFFF", "seek");
  if (events & DIALOG)
    add("4DE1FF", "dialog");
  if (events & REFRESH)
    add("FFE14D", "refresh");
  if (events & BUFFERING)
    add("4D48E5", "buffering");
  return key;
}
} // namespace KODI::DEBUG_EVENTS
