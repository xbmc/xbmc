/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/keyboard/XBMC_keysym.h"
#include "web/WebRemoteKeys.h"
#include "web/WebTypes.h"

#include <functional>
#include <map>
#include <optional>

class CAction;

namespace KODI::WEB
{
class IWebKeyPolicy;

/*!
 * Decides who gets a key pressed while a view is shown: the page or Kodi, by the policy of the
 * feature the view belongs to.
 *
 * Kodi gets all keys while the policy says so. While a field of the page that takes text has the
 * focus, the page gets the keys of text entry. Otherwise Kodi gets key combinations and every key
 * the page did not ask for. The repeats and the release of a key go where its press went,
 * whatever modifiers they carry. A press the policy keeps goes on release, or becomes a long press
 * after the hold time. Not thread-safe: to be used on the thread the backend gets its keys on.
 */
class CWebKeyRouter
{
public:
  explicit CWebKeyRouter(IWebKeyPolicy& policy) : m_policy(policy) {}

  /*!
   * \brief The key is one of text entry: it types a character, with no modifier held but Shift
   * and AltGr, or it is Backspace, Delete, Shift or AltGr of a keyboard. A backend whose
   * platform gives another key the keysym of Backspace tells it apart itself.
   */
  static bool TypesText(const XBMC_keysym& keysym);

  /*!
   * \brief Get the target of a key event.
   * The release of a kept key that names the page or Kodi as target is preceded by the kept
   * event, which has the same target.
   */
  WebKeyTarget OnKey(const WebKey& key, bool down, bool repeat);

  //! The key kept for WebKeyTarget::HOLD is still down after KODI::KEYBOARD::KEY_HOLD_TRESHOLD.
  void OnKeyHeld();

  /*!
   * \brief Get the target of a key of a remote that reached Kodi as an action, pressed and
   * released at once. WebKeyTarget::PAGE leaves the press and the release to the caller. Keeps no
   * state, so any thread may call it.
   */
  WebKeyTarget OnRemoteKey(const WebKey& key);

  /*!
   * \brief Route the key of a remote an action stands for, see WebRemoteKeyFor(), as
   * OnRemoteKey() does, and press and release it with \p sendKey where the page gets it.
   * \return Whether the action was handled: false for an action that stands for no key and for a
   * key left to Kodi.
   */
  bool OnRemoteAction(const CAction& action,
                      WebRemoteKeyOrder order,
                      const std::function<void(WebRemoteKey key, bool down)>& sendKey);

  //! Forget the kept key and the keys pressed to the page, as the view ended.
  void Reset();

private:
  WebKeyTarget ToKodi(const WebKey& key, bool down);
  WebKeyTarget ToPage(const WebKey& key, bool down, bool keptPress);

  static constexpr int NO_KEY = -1;

  IWebKeyPolicy& m_policy;
  std::optional<WebKey> m_pendingKey; //!< key down kept until its release or the hold time
  int m_heldKey{NO_KEY}; //!< key still down from a press that was handled as a long press
  int m_kodiKey{NO_KEY}; //!< key whose press went to Kodi
  //! keys still down whose press went to the page, true where the policy delivered it
  std::map<int, bool> m_pageKeys;
};

} // namespace KODI::WEB
