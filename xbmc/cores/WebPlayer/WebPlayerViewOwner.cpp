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
  if (m_pages)
    m_pages->OnViewCreated(view);

  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewCreated(view);
}

void CWebPlayerViewOwner::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  if (m_pages)
    m_pages->OnViewUnavailable(view, reason);

  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewEnded(true);
}

void CWebPlayerViewOwner::OnViewClosed(WebViewId view)
{
  if (m_pages)
    m_pages->OnViewClosed(view);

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

void CWebPlayerViewOwner::OnViewNewDocument(WebViewId view, const std::string& url)
{
  if (m_pages)
    m_pages->OnViewNewDocument(view, url);
}

std::string CWebPlayerViewOwner::OnViewPageRequest(WebViewId view, const std::string& body)
{
  return m_pages ? m_pages->OnViewPageRequest(view, body) : std::string();
}

void CWebPlayerViewOwner::OnViewKeySystems(WebViewId view,
                                           const std::vector<WebKeySystem>& keySystems)
{
  if (m_pages)
    m_pages->OnViewKeySystems(view, keySystems);
}

void CWebPlayerViewOwner::OnViewMediaState(WebViewId view, const WebMediaState& state)
{
  if (m_pages)
    m_pages->OnViewMediaState(view, state);

  std::unique_lock lock(m_critSection);
  if (m_player)
    m_player->OnViewMediaState(state);
}

std::optional<WebDocument> CWebPlayerViewOwner::OnViewDocumentRequest(
    WebViewId view, const WebDocumentRequest& document)
{
  return m_pages ? m_pages->OnViewDocumentRequest(view, document) : std::nullopt;
}

std::optional<WebResource> CWebPlayerViewOwner::OnViewResourceRequest(WebViewId view,
                                                                      const std::string& url)
{
  return m_pages ? m_pages->OnViewResourceRequest(view, url) : std::nullopt;
}

bool CWebPlayerViewOwner::ResourceUrlWithinBounds(const std::string& url) const
{
  return m_pages ? m_pages->ResourceUrlWithinBounds(url)
                 : IWebViewOwner::ResourceUrlWithinBounds(url);
}

WebKeyTarget CWebPlayerViewOwner::OnViewKey(WebViewId view,
                                            const WebKey& key,
                                            bool down,
                                            bool repeat)
{
  if (m_pages)
    return m_pages->OnViewKey(view, key, down, repeat);

  std::unique_lock lock(m_keySection);
  return m_player ? m_player->OnViewKey(key, down, repeat) : WebKeyTarget::KODI;
}

void CWebPlayerViewOwner::OnViewKeyHeld(WebViewId view)
{
  if (m_pages)
  {
    m_pages->OnViewKeyHeld(view);
    return;
  }

  std::unique_lock lock(m_keySection);
  if (m_player)
    m_player->OnViewKeyHeld();
}

void CWebPlayerViewOwner::OnViewTextField(WebViewId view, const std::optional<WebTextField>& field)
{
  if (m_pages)
  {
    m_pages->OnViewTextField(view, field);
    return;
  }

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

void CWebPlayerViewOwner::OnViewVideoLayer(WebViewId view, bool held)
{
  if (m_pages)
    m_pages->OnViewVideoLayer(view, held);
}
