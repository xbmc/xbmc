/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebEngine.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/AddonSystemSettings.h"
#include "addons/binary-addons/AddonDll.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"

namespace ADDON
{

std::string CWebEngine::ExecutablePath() const
{
  return CAddonDll::GetDllPath(LibPath());
}

std::shared_ptr<CWebEngine> GetActiveWebEngine()
{
  AddonPtr addon;
  if (CAddonSystemSettings::GetInstance().GetActive(AddonType::WEB_ENGINE, addon))
    return std::dynamic_pointer_cast<CWebEngine>(addon);
  return nullptr;
}

void SetDefaultWebEngine()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto setting = std::dynamic_pointer_cast<CSettingString>(
      settings->GetSetting(CSettings::SETTING_WEB_ENGINE));
  if (!setting || !setting->GetDefault().empty())
    return;

  VECADDONS engines;
  CServiceBroker::GetAddonMgr().GetAddons(engines, AddonType::WEB_ENGINE);
  if (engines.size() == 1)
    setting->SetDefault(engines.front()->ID());
}

} // namespace ADDON
