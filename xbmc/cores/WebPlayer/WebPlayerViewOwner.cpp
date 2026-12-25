/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPlayerViewOwner.h"

#include "utils/log.h"

#include <mutex>

using namespace KODI::WEB;

void CWebPlayerViewOwner::Detach()
{
  std::unique_lock keyLock(m_keySection);
  std::unique_lock lock(m_critSection);
  m_player = nullptr;
}

void CWebPlayerViewOwner::SetPointerArea(const std::optional<CRect>& area)
{
  std::unique_lock lock(m_areaSection);
  m_pointerArea = area;
}

void CWebPlayerViewOwner::SetPageRect(const CRect& rect)
{
  std::unique_lock lock(m_areaSection);
  m_pageRect = rect;
}

void CWebPlayerViewOwner::SetTakesKeys(bool takesKeys)
{
  std::unique_lock lock(m_areaSection);
  m_takesKeys = takesKeys;
}

void CWebPlayerViewOwner::OnViewCreated(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewCreated(view);
}

void CWebPlayerViewOwner::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewEnded(true);
}

void CWebPlayerViewOwner::OnViewClosed(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewEnded(false);
}

void CWebPlayerViewOwner::OnViewExit(WebViewId view)
{
  CLog::Log(LOGINFO, "CWebPlayer: the page of view {} asks to leave", view);
  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewEnded(false);
}

void CWebPlayerViewOwner::OnViewMediaState(WebViewId view, const WebMediaState& state)
{
  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewMediaState(state);
}

WebKeyTarget CWebPlayerViewOwner::OnViewKey(WebViewId view,
                                            const WebKey& key,
                                            bool down,
                                            bool repeat)
{
  std::unique_lock lock(m_keySection);
  return m_player ? m_player->OnViewKey(key, down, repeat) : WebKeyTarget::KODI;
}

void CWebPlayerViewOwner::OnViewKeyHeld(WebViewId view)
{
  std::unique_lock lock(m_keySection);
  if (m_player)
    m_player->OnViewKeyHeld();
}

void CWebPlayerViewOwner::OnViewTextField(WebViewId view, const std::optional<WebTextField>& field)
{
  std::unique_lock lock(m_keySection);
  if (m_player)
    m_player->OnViewTextField(field);
}

std::optional<CRect> CWebPlayerViewOwner::OnViewPointerArea(WebViewId view)
{
  std::unique_lock lock(m_areaSection);
  return m_pointerArea;
}

bool CWebPlayerViewOwner::OnViewTakesKeys(WebViewId view)
{
  std::unique_lock lock(m_areaSection);
  return m_takesKeys;
}

CRect CWebPlayerViewOwner::OnViewPageRect(WebViewId view)
{
  std::unique_lock lock(m_areaSection);
  return m_pageRect;
}
