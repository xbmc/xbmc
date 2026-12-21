/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebApp.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "web/WebViewManager.h"

using namespace ADDON;

void CWebApp::OnPostUnInstall(bool removeData)
{
  if (!removeData)
    return;

  const auto views = CServiceBroker::GetAppComponents().GetComponent<KODI::WEB::CWebViewManager>();
  if (views)
    views->ClearStorage(ID());
}
