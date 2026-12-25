/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPlayerMedia.h"

#include "cores/IPlayerCallback.h"

#include <mutex>
#include <utility>

using namespace KODI::WEB;

CWebPlayerMedia::CWebPlayerMedia(IPlayerCallback& callback) : m_callback(callback)
{
}

void CWebPlayerMedia::Reset()
{
  std::unique_lock lock(m_section);
  m_started = false;
  m_stored = {};
  {
    std::unique_lock reportedLock(m_reportedSection);
    m_reported = {};
  }
  m_callback.OnPageMediaReset();
}

void CWebPlayerMedia::Start()
{
  std::unique_lock lock(m_section);
  m_started = true;
  Report(m_stored);
}

void CWebPlayerMedia::Update(const WebMediaState& state)
{
  WebMediaState stored = state;
  stored.playing = (state.video || state.audio) && state.playing;

  std::unique_lock lock(m_section);
  m_stored = stored;
  if (m_started)
    Report(stored);
}

WebMediaState CWebPlayerMedia::GetReported() const
{
  std::unique_lock lock(m_reportedSection);
  return m_reported;
}

// under m_section, so that the reports keep the order of the states
void CWebPlayerMedia::Report(const WebMediaState& state)
{
  WebMediaState before;
  {
    std::unique_lock lock(m_reportedSection);
    if (m_reported == state)
      return;
    before = std::exchange(m_reported, state);
  }
  m_callback.OnPageMediaChanged(before, state);
}
