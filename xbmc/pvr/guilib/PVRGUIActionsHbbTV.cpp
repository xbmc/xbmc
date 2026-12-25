/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRGUIActionsHbbTV.h"

#include "ServiceBroker.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/hbbtv/PVRHbbTV.h"

using namespace PVR;

namespace
{
CPVRHbbTV& HbbTVComponent()
{
  return CServiceBroker::GetPVRManager().Get<CPVRHbbTV>();
}
} // namespace

bool CPVRGUIActionsHbbTV::OnAction(const CAction& action) const
{
  const auto application = HbbTVComponent().GetApplication();
  return application && application->OnAction(action);
}
