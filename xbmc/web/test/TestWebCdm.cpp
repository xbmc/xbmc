/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/URIUtils.h"
#include "web/WebCdm.h"
#include "web/WebViewManager.h"
#include "web/test/FakeWebBackend.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
class TestWebCdm : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_directory = CSpecialProtocol::TranslatePath("special://temp/webcdm-test/");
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

  std::string m_directory;
};
} // namespace

TEST_F(TestWebCdm, NamesTheLibraryTheEngineLoads)
{
  EXPECT_TRUE(WidevineCdmIn(m_directory).empty());
  EXPECT_TRUE(WidevineCdmIn("").empty());

  ASSERT_TRUE(Write("libwidevinecdm.so", "cdm"));
  const std::string installed = WidevineCdmIn(m_directory);
  EXPECT_EQ(installed.rfind(URIUtils::AddFileToFolder(m_directory, "libwidevinecdm.so ")), 0U);

  ASSERT_TRUE(Write("libwidevinecdm.so", "updated cdm"));
  EXPECT_NE(WidevineCdmIn(m_directory), installed);

  ASSERT_TRUE(Write("libwidevinecdm-vendor.so", "vendor cdm"));
  EXPECT_EQ(WidevineCdmIn(m_directory)
                .rfind(URIUtils::AddFileToFolder(m_directory, "libwidevinecdm-vendor.so ")),
            0U);
}

TEST_F(TestWebCdm, KeepsTheEngineReportOfTheClientThatStartedIt)
{
  const std::string file = URIUtils::AddFileToFolder(m_directory, "webengine.json");
  EXPECT_FALSE(LoadEngineAbilities(file, "/usr/bin/kodi-webview"));

  WebEngineAbilities reported;
  reported.engine = "WPE WebKit 2.54.5";
  reported.encryptedMedia = true;
  reported.cdmFromKodi = true;
  reported.uplink = true;
  reported.videoToKodi = true;
  reported.audioToKodi = true;
  SaveEngineAbilities(file, "/usr/bin/kodi-webview", reported);
  EXPECT_EQ(LoadEngineAbilities(file, "/usr/bin/kodi-webview"), reported);
  EXPECT_FALSE(LoadEngineAbilities(file, "/opt/other/kodi-webview"));

  reported.engine = "WPE WebKit 2.56.0";
  reported.cdmFromKodi = false;
  reported.uplink = false;
  reported.videoToKodi = false;
  reported.audioToKodi = false;
  SaveEngineAbilities(file, "/usr/bin/kodi-webview", reported);
  EXPECT_EQ(LoadEngineAbilities(file, "/usr/bin/kodi-webview"), reported);

  ASSERT_TRUE(Write("webengine.json", "not json"));
  EXPECT_FALSE(LoadEngineAbilities(file, "/usr/bin/kodi-webview"));
}

TEST(TestWebViewManagerCdm, HandsTheCdmToABackendThatTakesIt)
{
  ForgetStorageProfiles();
  CWebViewManager manager;
  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  fake->m_capabilities.insert(WebCapability::CDM_FROM_KODI);
  ASSERT_TRUE(manager.Start(std::move(backend)));

  EXPECT_EQ(fake->m_cdmDirectories, std::vector<std::string>{WidevineCdmDirectory()});
  EXPECT_TRUE(manager.IsCdmCurrent());
  manager.UpdateCdm();
  EXPECT_EQ(fake->m_cdmDirectories.size(), 2U);
  manager.Stop();
}

TEST(TestWebViewManagerCdm, HandsTheCdmBeforeTheEngineTellsWhetherItTakesIt)
{
  ForgetStorageProfiles();
  CWebViewManager manager;
  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  ASSERT_TRUE(manager.Start(std::move(backend)));

  EXPECT_EQ(fake->m_cdmDirectories, std::vector<std::string>{WidevineCdmDirectory()});
  EXPECT_TRUE(manager.IsCdmCurrent());
  manager.Stop();
}

TEST(TestWebViewManagerCdm, StartsTheEngineToLearnWhatItTakes)
{
  ForgetStorageProfiles();
  CWebViewManager manager;
  CEvent cancel;
  manager.AwaitEngine(cancel);

  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  ASSERT_TRUE(manager.Start(std::move(backend)));
  manager.AwaitEngine(cancel);

  EXPECT_EQ(fake->m_engineAwaited, 1U);
  manager.Stop();
}
