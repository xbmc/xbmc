/*
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/SubtitleUpdate.h"

#include <string_view>

#include <ass/ass.h>

namespace KODI::SUBTITLES
{
// Caller holds the same lock as ass_render_frame. Only opt in for a fresh,
// header-only ASS with the standard V4+ Events format. Never mix a file's
// existing Dialogue rows with streamed Matroska packets.
inline bool UpdateAssTrack(ASS_Track* track, int& lastSequence, const SubtitleUpdate& update)
{
#if LIBASS_VERSION >= 0x01704000
  constexpr std::string_view suffix{".live.ass"};
  constexpr std::string_view format{
      "Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text"};
  if (!track || track->track_type != ASS_Track::TRACK_TYPE_ASS || !track->event_format ||
      track->event_format != format || update.path.size() <= suffix.size() ||
      update.path.compare(update.path.size() - suffix.size(), suffix.size(), suffix) != 0 ||
      update.sequence <= lastSequence || (lastSequence == 0 && track->n_events != 0))
    return false;

  const bool clear = update.text.empty() && update.startMs == 0 && update.durationMs == 0;
  if (!clear &&
      (update.startMs < 0 || update.durationMs < 1 || update.durationMs > 60000 ||
       update.text.empty() || update.text.size() > 4096 ||
       update.text.find_first_of("\r\n\0", 0, 3) != std::string::npos || track->n_events >= 512))
    return false;

  if (lastSequence == 0)
  {
    // The per-parser sequence guard replaces the unbounded ReadOrder bitmap.
    ass_set_check_readorder(track, 0);
    ass_configure_prune(track, 2000);
  }

  if (clear)
    ass_flush_events(track);
  else
  {
    // ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text.
    // Timecodes are separate; commas and ASS overrides in Text are preserved.
    const std::string packet =
        std::to_string(update.sequence) + ",0,Default,,0,0,0,," + update.text;
    const int count = track->n_events;
    ass_process_chunk(track, packet.data(), static_cast<int>(packet.size()), update.startMs,
                      update.durationMs);
    if (track->n_events != count + 1)
      return false;
  }
  lastSequence = update.sequence;
  return true;
#else
  // Older libass lacks automatic pruning. Do not accumulate an unbounded live track.
  return false;
#endif
}
} // namespace KODI::SUBTITLES
