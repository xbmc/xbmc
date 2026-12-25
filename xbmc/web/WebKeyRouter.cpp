/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebKeyRouter.h"

#include "utils/log.h"
#include "web/IWebKeyPolicy.h"

using namespace KODI::WEB;

namespace
{
constexpr int SHORTCUT_MODIFIERS = XBMCKMOD_CTRL | XBMCKMOD_LALT | XBMCKMOD_META | XBMCKMOD_SUPER;

bool IsCharacter(uint32_t code)
{
  return code >= 0x20 && code != 0x7f;
}
} // unnamed namespace

bool CWebKeyRouter::TypesText(const XBMC_keysym& keysym)
{
  switch (keysym.sym)
  {
    case XBMCK_LSHIFT:
    case XBMCK_RSHIFT:
    case XBMCK_RALT:
    case XBMCK_MODE:
      return true;
    default:
      break;
  }

  if ((keysym.mod & SHORTCUT_MODIFIERS) != 0)
    return false;
  if (keysym.sym == XBMCK_BACKSPACE || keysym.sym == XBMCK_DELETE)
    return true;
  // Kodi's Android keys carry no character, only the key's symbol.
  return keysym.unicode != 0 ? IsCharacter(keysym.unicode)
                             : keysym.sym < XBMCK_DELETE && IsCharacter(keysym.sym);
}

WebKeyTarget CWebKeyRouter::OnKey(const WebKey& key, bool down, bool repeat)
{
  const bool pressed = down && !repeat;

  // The rest of a press that was handled as a long press is not meant for anyone.
  if (key.code == m_heldKey)
  {
    if (pressed || !down)
      m_heldKey = NO_KEY;
    if (!pressed)
      return WebKeyTarget::NONE;
  }

  // A press that went to Kodi stays there until its release.
  if (key.code == m_kodiKey && !pressed)
  {
    if (!down)
      m_kodiKey = NO_KEY;
    return WebKeyTarget::KODI;
  }

  // A press that went to the page stays there until its release, whatever modifiers it carries.
  const auto pageKey = m_pageKeys.find(key.code);
  if (!pressed && pageKey != m_pageKeys.end())
  {
    const bool delivered = pageKey->second;
    if (!down)
      m_pageKeys.erase(pageKey);
    return delivered && m_policy.DeliverKey(key, down, false) ? WebKeyTarget::NONE
                                                              : WebKeyTarget::PAGE;
  }

  // Kodi shows something taking input.
  if (m_policy.KodiTakesKeys())
    return ToKodi(key, down);

  // ETSI TS 102 796 V1.7.1 clause 10.2.2.1: the keys of text entry go to the field with the
  // focus, whichever keys the page asked for.
  if (pressed && key.text && m_policy.PageHasTextFocus())
  {
    CLog::Log(LOGDEBUG, "CWebKeyRouter: key {} for the page's text field", key.code);
    m_pageKeys.insert_or_assign(key.code, false);
    return WebKeyTarget::PAGE;
  }

  // The key is a shortcut of Kodi rather than a key of the remote.
  if (key.combination)
    return ToKodi(key, down);

  const bool accepted = m_policy.PageWantsKey(key);
  if (pressed)
    CLog::Log(LOGDEBUG, "CWebKeyRouter: key {} {}", key.code,
              accepted ? "for the page" : "left to Kodi");

  const bool pending = m_pendingKey && m_pendingKey->code == key.code;
  if (pending || (pressed && m_policy.KeepsPress(key, accepted)))
  {
    if (pressed)
    {
      m_pendingKey = key;
      return WebKeyTarget::HOLD;
    }
    if (down)
      return WebKeyTarget::NONE;

    m_pendingKey.reset();
  }

  if (!accepted)
    return ToKodi(key, down);

  return ToPage(key, down, pending);
}

void CWebKeyRouter::OnKeyHeld()
{
  if (!m_pendingKey)
    return;

  const WebKey key = *m_pendingKey;
  m_pendingKey.reset();

  if (m_policy.KodiTakesKeys())
    return;

  m_heldKey = key.code;
  m_policy.OnKeyHeld(key);
}

WebKeyTarget CWebKeyRouter::OnRemoteKey(const WebKey& key)
{
  if (m_policy.KodiTakesKeys() || !m_policy.PageWantsKey(key))
    return WebKeyTarget::KODI;

  CLog::Log(LOGDEBUG, "CWebKeyRouter: remote key {} for the page", key.code);
  return m_policy.DeliverKey(key, false, true) ? WebKeyTarget::NONE : WebKeyTarget::PAGE;
}

bool CWebKeyRouter::OnRemoteAction(const CAction& action,
                                   WebRemoteKeyOrder order,
                                   const std::function<void(WebRemoteKey key, bool down)>& sendKey)
{
  const std::optional<WebRemoteKey> key = WebRemoteKeyFor(action, order);
  if (!key)
    return false;

  switch (OnRemoteKey(WebKeyFor(*key)))
  {
    case WebKeyTarget::PAGE:
      sendKey(*key, true);
      sendKey(*key, false);
      return true;
    case WebKeyTarget::KODI:
      return false;
    default:
      return true;
  }
}

void CWebKeyRouter::Reset()
{
  m_pendingKey.reset();
  m_pageKeys.clear();
}

WebKeyTarget CWebKeyRouter::ToKodi(const WebKey& key, bool down)
{
  if (down)
    m_kodiKey = key.code;
  return WebKeyTarget::KODI;
}

WebKeyTarget CWebKeyRouter::ToPage(const WebKey& key, bool down, bool keptPress)
{
  const bool delivered = m_policy.DeliverKey(key, down, keptPress);
  if (down)
    m_pageKeys.insert_or_assign(key.code, delivered);
  return delivered ? WebKeyTarget::NONE : WebKeyTarget::PAGE;
}
