/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/AddonBuilder.h"
#include "addons/IAddon.h"
#include "addons/Repository.h"
#include "addons/WebApp.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/Directory.h"
#include "utils/XBMCTinyXML2.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace ADDON;

namespace
{
AddonPtr GenerateAddon(const std::string& id, const std::string& extensionPoint)
{
  const std::string xml = R"xml(
<addon id=")xml" + id + R"xml("
       name="Test"
       version="1.0.0"
       provider-name="Team Kodi">
  <extension point=")xml" +
                          extensionPoint + R"xml("/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>
)xml";

  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  const AddonInfoPtr info = CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
  return CAddonBuilder::Generate(info, AddonType::UNKNOWN);
}
} // namespace

class TestAddonUserData : public ::testing::Test
{
protected:
  void TearDown() override
  {
    if (m_addon && XFILE::CDirectory::Exists(m_addon->Profile(), false))
    {
      EXPECT_TRUE(XFILE::CDirectory::Remove(m_addon->Profile()));
    }
  }

  AddonPtr m_addon;
};

TEST_F(TestAddonUserData, AnAddonHasUserDataOnceItsProfileDirectoryExists)
{
  m_addon = GenerateAddon("plugin.userdata.test", "xbmc.python.pluginsource");
  ASSERT_NE(nullptr, m_addon);
  ASSERT_EQ(nullptr, std::dynamic_pointer_cast<CWebApp>(m_addon));
  ASSERT_FALSE(XFILE::CDirectory::Exists(m_addon->Profile(), false));

  EXPECT_FALSE(m_addon->HasUserData());

  ASSERT_TRUE(XFILE::CDirectory::Create(m_addon->Profile()));
  EXPECT_TRUE(m_addon->HasUserData());
}

TEST_F(TestAddonUserData, AWebAppHasUserDataWithoutAProfileDirectory)
{
  m_addon = GenerateAddon("webapp.userdata.test", "kodi.webapp");
  ASSERT_NE(nullptr, m_addon);
  ASSERT_NE(nullptr, std::dynamic_pointer_cast<CWebApp>(m_addon));
  ASSERT_FALSE(XFILE::CDirectory::Exists(m_addon->Profile(), false));

  EXPECT_TRUE(m_addon->HasUserData());
}
