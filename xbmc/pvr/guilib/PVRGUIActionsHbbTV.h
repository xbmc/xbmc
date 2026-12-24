/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "pvr/IPVRComponent.h"

class CAction;

namespace PVR
{
class CPVRGUIActionsHbbTV : public IPVRComponent
{
public:
  CPVRGUIActionsHbbTV() = default;
  ~CPVRGUIActionsHbbTV() override = default;

  /*!
   * Offer an action of the fullscreen video or visualisation window to the running application
   * first, as the key of a remote it stands for. Without one, the red key starts the autostart
   * application of the playing channel while HbbTV is enabled and Kodi shows nothing taking input.
   * \return true if the application took it or started.
   */
  bool OnAction(const CAction& action) const;

  //! The key that starts the autostart application: red, by the button pressed where the action
  //! carries one.
  static bool IsAutostartKey(const CAction& action);

private:
  CPVRGUIActionsHbbTV(const CPVRGUIActionsHbbTV&) = delete;
  CPVRGUIActionsHbbTV const& operator=(CPVRGUIActionsHbbTV const&) = delete;
};

namespace GUI
{
// pretty scope and name
using HbbTV = CPVRGUIActionsHbbTV;
} // namespace GUI

} // namespace PVR
