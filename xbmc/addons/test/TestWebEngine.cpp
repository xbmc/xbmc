/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/AddonBuilder.h"
#include "addons/AddonManager.h"
#include "addons/AddonSystemSettings.h"
#include "addons/Repository.h"
#include "addons/WebEngine.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML2.h"

#include <string_view>

#include <gtest/gtest.h>

using namespace ADDON;

namespace
{
class TestWebEngine : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_directory = CSpecialProtocol::TranslatePath("special://temp/webengine-test/");
    XFILE::CDirectory::RemoveRecursive(m_directory);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_directory));
  }

  void TearDown() override { XFILE::CDirectory::RemoveRecursive(m_directory); }

  bool Write(const std::string& name, std::string_view content) const
  {
    XFILE::CFile file;
    return file.OpenForWrite(URIUtils::AddFileToFolder(m_directory, name), true) &&
           file.Write(content.data(), content.size()) == static_cast<ssize_t>(content.size());
  }

  AddonInfoPtr Generate(const std::string& xml) const
  {
    CXBMCTinyXML2 doc;
    EXPECT_TRUE(doc.Parse(xml));
    return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
  }

  std::string m_directory;
};
} // namespace

TEST_F(TestWebEngine, ParsesTheTypeAndItsProgram)
{
  const AddonInfoPtr addon = Generate(R"xml(
<addon id="webengine.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="kodi.webengine" library="kodi-test-engine"/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>
)xml");
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ(AddonType::WEB_ENGINE, addon->MainType());
  EXPECT_EQ("kodi-test-engine", addon->LibName());
  EXPECT_FALSE(addon->IsBinary());

  const AddonInfoPtr noProgram = Generate(R"xml(
<addon id="webengine.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="kodi.webengine"/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>
)xml");
  ASSERT_NE(nullptr, noProgram);
  EXPECT_TRUE(noProgram->LibName().empty());

  EXPECT_EQ("kodi.webengine", CAddonInfo::TranslateType(AddonType::WEB_ENGINE));
}

TEST_F(TestWebEngine, IsBuiltAsAWebEngine)
{
  CAddonInfoBuilderFromDB builder;
  builder.SetId("webengine.test");
  builder.SetExtensions(CAddonType(AddonType::WEB_ENGINE));
  auto engine = std::dynamic_pointer_cast<CWebEngine>(
      CAddonBuilder::Generate(builder.get(), AddonType::UNKNOWN));
  EXPECT_NE(nullptr, engine);
}

TEST_F(TestWebEngine, FindsItsProgram)
{
  const std::string program = URIUtils::AddFileToFolder(m_directory, "kodi-test-engine");

  auto info = [&]
  {
    CAddonInfoBuilderFromDB builder;
    builder.SetId("webengine.test");
    builder.SetPath(m_directory);
    builder.SetLibName("kodi-test-engine");
    builder.SetExtensions(CAddonType(AddonType::WEB_ENGINE));
    return builder.get();
  };

  ASSERT_TRUE(Write("kodi-test-engine", "program"));
  EXPECT_EQ(program, CWebEngine{info()}.ExecutablePath());

  ASSERT_TRUE(XFILE::CFile::Delete(program));
  EXPECT_TRUE(CWebEngine{info()}.ExecutablePath().empty());

  CAddonInfoBuilderFromDB noProgram;
  noProgram.SetId("webengine.test");
  noProgram.SetPath(m_directory);
  noProgram.SetExtensions(CAddonType(AddonType::WEB_ENGINE));
  EXPECT_TRUE(CWebEngine{noProgram.get()}.ExecutablePath().empty());
}

TEST_F(TestWebEngine, NeedsAKodiThatOffersTheBridgeVersionItImports)
{
  const auto engine = [this](const std::string& version)
  {
    return Generate(R"xml(
<addon id="webengine.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <requires>
    <import addon="kodi.webengine.bridge" version=")xml" +
                    version + R"xml("/>
  </requires>
  <extension point="kodi.webengine"/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>
)xml");
  };

  const AddonInfoPtr matching = engine("1.0.0");
  const AddonInfoPtr newer = engine("2.0.0");
  const AddonInfoPtr older = engine("0.9.0");
  ASSERT_NE(nullptr, matching);
  ASSERT_NE(nullptr, newer);
  ASSERT_NE(nullptr, older);

  EXPECT_TRUE(CServiceBroker::GetAddonMgr().IsCompatible(matching));
  EXPECT_FALSE(CServiceBroker::GetAddonMgr().IsCompatible(newer));
  EXPECT_FALSE(CServiceBroker::GetAddonMgr().IsCompatible(older));
}

TEST_F(TestWebEngine, TheSettingChoosesTheEngine)
{
  const auto id{CSettings::SETTING_WEB_ENGINE};
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const auto setting{std::dynamic_pointer_cast<const CSettingString>(settings->GetSetting(id))};
  ASSERT_NE(nullptr, setting);
  EXPECT_TRUE(setting->GetDefault().empty());
  const std::string was{settings->GetString(id)};

  EXPECT_TRUE(
      CAddonSystemSettings::GetInstance().SetActive(AddonType::WEB_ENGINE, "webengine.test"));
  EXPECT_EQ(settings->GetString(id), "webengine.test");
  EXPECT_EQ(nullptr, GetActiveWebEngine());

  settings->SetString(id, was);
}

TEST_F(TestWebEngine, TakesNoDefaultWithoutAnEngine)
{
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const auto setting{std::dynamic_pointer_cast<const CSettingString>(
      settings->GetSetting(CSettings::SETTING_WEB_ENGINE))};
  ASSERT_NE(nullptr, setting);

  SetDefaultWebEngine();
  EXPECT_TRUE(setting->GetDefault().empty());
}
