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
   * first, as the key of a remote it stands for.
   * \return true if the application took it.
   */
  bool OnAction(const CAction& action) const;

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
