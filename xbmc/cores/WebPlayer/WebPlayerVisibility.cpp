/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPlayerVisibility.h"

#include <mutex>
#include <utility>

using namespace KODI::WEB;

CWebPlayerVisibility::CWebPlayerVisibility(std::function<void(bool shown)> show)
  : m_show(std::move(show))
{
}

void CWebPlayerVisibility::Reset()
{
  std::unique_lock lock(m_section);
  m_started = false;
  m_behindWindows = false;
  m_awaitingWindow = false;
  m_shown = false;
}

void CWebPlayerVisibility::ViewCreated()
{
  {
    std::unique_lock lock(m_section);
    m_shown = true;
  }
  m_show(true);
}

bool CWebPlayerVisibility::Start(bool behindWindows, bool awaitWindow)
{
  std::unique_lock lock(m_section);
  if (m_started)
    return false;

  m_started = true;
  m_behindWindows = behindWindows;
  m_awaitingWindow = awaitWindow;
  return true;
}

void CWebPlayerVisibility::End()
{
  bool hide = false;
  {
    std::unique_lock lock(m_section);
    m_awaitingWindow = false;
    if (m_behindWindows && m_shown)
    {
      m_shown = false;
      hide = true;
    }
  }
  if (hide)
    m_show(false);
}

void CWebPlayerVisibility::Update(bool webWindowActive)
{
  bool shown = false;
  {
    std::unique_lock lock(m_section);
    if (!m_started || m_behindWindows)
      return;

    if (webWindowActive)
      m_awaitingWindow = false;
    shown = webWindowActive || m_awaitingWindow;
    if (shown == m_shown)
      return;

    m_shown = shown;
  }
  m_show(shown);
}
