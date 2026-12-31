/*
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Edl.h"
#include "Interface/TimingConstants.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

// Keep live events on the getTime() timeline. Convert the picture PTS at render
// time so already queued events also follow changes in the offset after a seek.
class CSubtitleClock
{
public:
  void Update(double offset,
              uint64_t partStartMs,
              const std::vector<EDL::Edit>* newEdits,
              double subtitleDelay = 0,
              std::optional<int64_t> menuTimeMs = std::nullopt)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_offset = offset;
    m_partStartMs = partStartMs;
    m_subtitleDelay = subtitleDelay;
    m_menuTimeMs = menuTimeMs;
    if (newEdits)
      m_edits = *newEdits;
  }

  int64_t GetTimeMs(double pts) const
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    // Menu and still frames can use a display clock independent of picture PTS.
    if (m_menuTimeMs)
      return m_partStartMs + *m_menuTimeMs - DVD_TIME_TO_MSEC(m_subtitleDelay);

    // ProcessOverlays has already subtracted the delay. Apply it on the
    // continuous player timeline so a delay can span a cut boundary.
    const auto pictureMs = DVD_TIME_TO_MSEC(pts + m_subtitleDelay + m_offset);
    return m_partStartMs + CEdl::GetTimeWithoutCuts(pictureMs, m_edits) -
           DVD_TIME_TO_MSEC(m_subtitleDelay);
  }

private:
  mutable std::mutex m_mutex;
  double m_offset{0};
  double m_subtitleDelay{0};
  std::optional<int64_t> m_menuTimeMs;
  int64_t m_partStartMs{0};
  std::vector<EDL::Edit> m_edits;
};
