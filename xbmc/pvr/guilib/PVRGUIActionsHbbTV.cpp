/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRGUIActionsHbbTV.h"

#include "ServiceBroker.h"
#include "guilib/WindowIDs.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVBridge.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVKeyPolicy.h"
#include "pvr/hbbtv/PVRHbbTV.h"
#include "web/WebRemoteKeys.h"

using namespace PVR;
using namespace KODI::WEB;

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
  if (application)
    return application->OnAction(action);

  if (IsAutostartKey(action) && CPVRGUIHbbTVKeyPolicy::MediaWindowWithInput() != WINDOW_INVALID &&
      HbbTVComponent().CanLaunchAutostartApplication())
  {
    CPVRHbbTV::QueueAutostartApplication();
    return true;
  }
  return false;
}

bool CPVRGUIActionsHbbTV::IsAutostartKey(const CAction& action)
{
  return WebRemoteKeyFor(action) == WebRemoteKey::RED;
}
