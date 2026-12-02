/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JSONRPCTestUtils.h"
#include "ServiceBroker.h"
#include "interfaces/json-rpc/JSONRPCUtils.h"
#include "interfaces/json-rpc/SettingsOperations.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/Variant.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace JSONRPC;

namespace
{

CVariant Request(const std::string& id)
{
  CVariant params{CVariant::VariantTypeObject};
  params["setting"] = id;
  return params;
}

/*!
 \brief A setting that exists in every build, with no dependencies of its own
 */
std::shared_ptr<CSetting> ToggleSetting()
{
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
      CSettings::SETTING_DEBUG_SHOWLOGINFO);
}

/*!
 \brief Restores a setting's visibility and enabled state when a test leaves scope
 */
class CSettingStateGuard
{
public:
  explicit CSettingStateGuard(std::shared_ptr<CSetting> setting)
    : m_setting{std::move(setting)},
      m_visible{m_setting->GetVisible()},
      m_enabled{m_setting->IsEnabled()}
  {
  }
  ~CSettingStateGuard()
  {
    m_setting->SetVisible(m_visible);
    m_setting->SetEnabled(m_enabled);
  }

private:
  std::shared_ptr<CSetting> m_setting;
  bool m_visible;
  bool m_enabled;
};

} // unnamed namespace

/*!
 A setting id that names nothing is not-found, which is a different answer from a
 request that did not validate.
 */
TEST(TestSettingsValueGate, AnUnknownSettingIsNotFound)
{
  CVariant result;
  EXPECT_EQ(CSettingsOperations::GetSettingValue(Request("no.such.setting"), result), NotFound);
  EXPECT_EQ(CSettingsOperations::SetSettingValue(Request("no.such.setting"), result), NotFound);
  EXPECT_EQ(CSettingsOperations::ResetSettingValue(Request("no.such.setting"), result), NotFound);
  EXPECT_EQ("no-such-setting", result["reason"].asString());
  EXPECT_EQ("no.such.setting", result["target"]["setting"].asString());
}

/*!
 Visibility is a GUI predicate that says nothing about whether the value is real, so a
 read answers for a hidden setting.
 */
TEST(TestSettingsValueGate, AHiddenSettingCanBeRead)
{
  const auto setting{ToggleSetting()};
  ASSERT_NE(setting, nullptr) << "debug.showloginfo is not defined in this environment";
  CSettingStateGuard guard{setting};

  setting->SetVisible(false);
  ASSERT_FALSE(setting->IsVisible());

  CVariant result;
  EXPECT_EQ(
      CSettingsOperations::GetSettingValue(Request(CSettings::SETTING_DEBUG_SHOWLOGINFO), result),
      OK);
  EXPECT_TRUE(result["value"].isBoolean());
}

TEST(TestSettingsValueGate, AHiddenSettingCanBeWritten)
{
  const auto setting{ToggleSetting()};
  ASSERT_NE(setting, nullptr) << "debug.showloginfo is not defined in this environment";
  CSettingStateGuard guard{setting};

  setting->SetVisible(false);

  // writing the value already in force changes nothing and proves the gate is open
  CVariant params{Request(CSettings::SETTING_DEBUG_SHOWLOGINFO)};
  params["value"] = std::static_pointer_cast<CSettingBool>(setting)->GetValue();

  CVariant result;
  EXPECT_EQ(CSettingsOperations::SetSettingValue(params, result), OK);
}

/*!
 A disabled setting is one the interface would not let a person change either, so a write
 is refused as Unavailable (exists, but not now); a read still answers.
 */
TEST(TestSettingsValueGate, ADisabledSettingRefusesWritesAsUnavailable)
{
  const auto setting{ToggleSetting()};
  ASSERT_NE(setting, nullptr) << "debug.showloginfo is not defined in this environment";
  CSettingStateGuard guard{setting};

  setting->SetEnabled(false);
  ASSERT_FALSE(setting->IsEnabled());

  CVariant params{Request(CSettings::SETTING_DEBUG_SHOWLOGINFO)};
  params["value"] = true;

  CVariant result;
  EXPECT_EQ(CSettingsOperations::SetSettingValue(params, result), Unavailable);
  EXPECT_EQ("setting-disabled", result["reason"].asString());
  EXPECT_EQ(CSettings::SETTING_DEBUG_SHOWLOGINFO, result["target"]["setting"].asString());
  result = CVariant();
  EXPECT_EQ(CSettingsOperations::ResetSettingValue(params, result), Unavailable);
  EXPECT_EQ("setting-disabled", result["reason"].asString());
  EXPECT_EQ(CSettingsOperations::GetSettingValue(params, result), OK);
}

TEST(TestSettingsDetails, AStringSettingSaysWhetherItTakesANewOptionByItsDeclaredName)
{
  CVariant params{CVariant::VariantTypeObject};
  params["level"] = "expert";
  // a section whose settings need no other service to describe
  params["filter"]["section"] = "games";
  params["filter"]["category"] = "gamesgeneral";
  CVariant result;
  ASSERT_EQ(CSettingsOperations::GetSettings(params, result), OK);

  size_t strings{0};
  for (auto setting = result["settings"].begin_array(); setting != result["settings"].end_array();
       ++setting)
  {
    if (!setting->isMember("allowEmpty"))
    {
      continue;
    }
    ++strings;
    EXPECT_TRUE(setting->isMember("allowNewOption")) << (*setting)["id"].asString();
    EXPECT_FALSE(setting->isMember("allownewoption")) << (*setting)["id"].asString();
  }
  EXPECT_GT(strings, 0u);
  EXPECT_TRUE(
      ShippedType("Setting.Details.SettingString")["properties"].isMember("allowNewOption"));
}
