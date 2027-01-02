/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SettingsMigrationSteps.h"

#include "SettingDefinitions.h"
#include "SettingsManager.h"
#include "SettingsMigrationPrimitive.h"
#include "utils/StringUtils.h"

#include <array>
#include <string_view>

namespace KODI::SETTINGS
{

using enum SettingConversionResult;

class CSettingsMigrationToV3 : public ISettingsMigrationStep
{
public:
  int TargetVersion() const override { return 3; }
  bool Apply(TiXmlElement* root) override
  {
    constexpr std::string_view oldSettingId = "dvds.autorun";
    constexpr std::string_view newSettingId = "dvds.autoaction";

    bool ret = FAILURE != ConvertSettingBoolToInt(root, oldSettingId, newSettingId,
                                                  {.m_default = 0, .m_false = 0, .m_true = 1});
    const TiXmlElement* versions =
        CSettingsManager::LocateSetting(root, "videolibrary.ignorevideoversions");
    const char* isDefault = versions ? versions->Attribute(SETTING_XML_ELM_DEFAULT) : nullptr;
    if (versions && !(isDefault && StringUtils::EqualsNoCase(isDefault, "true")) &&
        CSettingsManager::LocateSetting(root, "videolibrary.similarvideoaction") == nullptr)
      ret &= FAILURE != ConvertSettingBoolToInt(root, "videolibrary.ignorevideoversions",
                                                "videolibrary.similarvideoaction",
                                                {.m_default = 2, .m_false = 1, .m_true = 0});
    return ret;
  }
};

class CSettingsMigrationToV4 : public ISettingsMigrationStep
{
public:
  int TargetVersion() const override { return 4; }
  bool Apply(TiXmlElement* root) override
  {
    constexpr std::array<std::pair<std::string_view, std::string_view>, 2> settingIds{
        {// old, new
         {"musicplayer.replaygainpreamp", "musicplayer.replaygainpreampdb"},
         {"musicplayer.replaygainnogainpreamp", "musicplayer.replaygainnogainpreampdb"}}};
    bool ret = true;
    double defaultValue = 0.0;
    for (const auto& [oldSettingId, newSettingId] : settingIds)
      ret &=
          impl::ConvertSingleSetting<CSettingInt, CSettingNumber>(
              root, oldSettingId, newSettingId, [&defaultValue](int oldValue)
              { return std::pair{static_cast<double>(oldValue - 89), defaultValue}; }) != FAILURE;
    return ret;
  }
};

class CSettingsMigrationToV5 : public ISettingsMigrationStep
{
public:
  int TargetVersion() const override { return 5; }
  bool Apply(TiXmlElement* root) override
  {
    constexpr std::string_view oldSettingId = "input.tvosusekodikeyboard";
    constexpr std::string_view newSettingId = "input.useapplicationkeyboard";

    return FAILURE != impl::ConvertSingleSetting<CSettingBool, CSettingBool>(
                          root, oldSettingId, newSettingId,
                          [](bool oldValue) { return std::pair{oldValue, false}; });
  }
};

class CSettingsMigrationToV6 : public ISettingsMigrationStep
{
public:
  int TargetVersion() const override { return 6; }
  bool Apply(TiXmlElement* root) override
  {
    TiXmlElement* setting = CSettingsManager::LocateSetting(root, "myvideos.playaction");
    if (setting == nullptr)
      return true;

    TiXmlNode* value = setting->FirstChild();
    if (value != nullptr && value->ValueStr() == "4")
      value->SetValue("5");

    return true;
  }
};

MigrationStepList BuildMigrationSteps()
{
  return {
      std::make_shared<CSettingsMigrationToV3>(),
      std::make_shared<CSettingsMigrationToV4>(),
      std::make_shared<CSettingsMigrationToV5>(),
      std::make_shared<CSettingsMigrationToV6>(),
  };
}

} // namespace KODI::SETTINGS
