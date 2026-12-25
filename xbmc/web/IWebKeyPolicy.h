/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebTypes.h"

namespace KODI::WEB
{

/*!
 * The rules of one feature for the keys pressed while its view is shown, see CWebKeyRouter.
 */
class IWebKeyPolicy
{
public:
  virtual ~IWebKeyPolicy() = default;

  //! Kodi gets every key now, e.g. while it shows something taking input above the view.
  virtual bool KodiTakesKeys() const = 0;

  //! The page asked for the key.
  virtual bool PageWantsKey(const WebKey& key) const = 0;

  //! A field of the page that takes text has the focus, see CWebViewManager::HasViewTextFocus().
  virtual bool PageHasTextFocus() const = 0;

  //! A press of the key is kept until its release or until it lasted the hold time.
  virtual bool KeepsPress(const WebKey& key, bool pageWantsKey) const = 0;

  //! The kept press of the key lasted the hold time.
  virtual void OnKeyHeld(const WebKey& key) = 0;

  /*!
   * \brief Deliver an event of a key the page wants by other means than the event itself.
   * \param keptPress the event releases a kept press, which is delivered with it
   * \return false to let the backend deliver the event
   */
  virtual bool DeliverKey(const WebKey& key, bool down, bool keptPress) = 0;
};

} // namespace KODI::WEB
