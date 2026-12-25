/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/keyboard/XBMC_keyboard.h"
#include "web/IWebKeyPolicy.h"

namespace PVR
{
class CPVRGUIHbbTVApplication;

/*!
 * Who gets a key pressed while an HbbTV application is running.
 *
 * Like on a TV set, the application only gets the keys it asked for, and while a field of its
 * page that takes text has the focus, the keys of text entry. Kodi gets all keys while it shows
 * something taking input, key combinations, and the long press of a key it maps one for. Holding
 * select shows the remote keys dialog.
 */
class CPVRGUIHbbTVKeyPolicy : public KODI::WEB::IWebKeyPolicy
{
public:
  explicit CPVRGUIHbbTVKeyPolicy(const CPVRGUIHbbTVApplication& application)
    : m_application(application)
  {
  }

  bool KodiTakesKeys() const override;
  bool PageWantsKey(const KODI::WEB::WebKey& key) const override;
  bool PageHasTextFocus() const override;
  bool KeepsPress(const KODI::WEB::WebKey& key, bool pageWantsKey) const override;
  void OnKeyHeld(const KODI::WEB::WebKey& key) override;
  bool DeliverKey(const KODI::WEB::WebKey& key, bool down, bool keptPress) override;

  //! HbbTV VK_* code of a key of a remote, 0 if it has none.
  static int VirtualKeyOf(KODI::WEB::WebRemoteKey key);

  //! HbbTV VK_* code of a key, 0 if it has none.
  static int VirtualKeyFor(XBMCKey key);

  //! HbbTV VK_* code of the key the action of \p actionId stands for, 0 for other actions.
  static int VirtualKeyForAction(int actionId);

  //! The fullscreen video or visualisation window if Kodi shows nothing taking input above the
  //! application, WINDOW_INVALID otherwise. A channel preview and channel number input take input
  //! without a dialog.
  static int MediaWindowWithInput();

private:
  const CPVRGUIHbbTVApplication& m_application;
};

} // namespace PVR
