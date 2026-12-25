/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/Addon.h"
#include "addons/Repository.h"
#include "addons/WebApp.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML2.h"
#include "web/WebApp.h"
#include "web/WebViewManager.h"
#include "web/test/FakePageLayer.h"
#include "web/test/FakeWebBackend.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
ADDON::AddonInfoPtr WebAppInfo(const std::string& extension, const std::string& path)
{
  const std::string xml =
      R"xml(<addon id="webapp.test" name="Test" version="1.0.0" provider-name="Team Kodi">)xml" +
      extension + R"xml(</addon>)xml";
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  const ADDON::AddonInfoPtr info =
      ADDON::CAddonInfoBuilder::Generate(doc.RootElement(), ADDON::RepositoryDirInfo{});
  if (!path.empty())
    info->SetPath(path);
  return info;
}

std::shared_ptr<ADDON::CAddon> WebApp(const std::string& extension, const std::string& path = {})
{
  return std::make_shared<ADDON::CWebApp>(WebAppInfo(extension, path));
}

class TestWebApp : public testing::Test
{
protected:
  void SetUp() override
  {
    m_script = XBMC_CREATETEMPFILE(".js");
    ASSERT_NE(nullptr, m_script);
    ASSERT_EQ(static_cast<ssize_t>(SOURCE.size()), m_script->Write(SOURCE.data(), SOURCE.size()));
    m_path = XBMC_TEMPFILEPATH(m_script);
    m_script->Close();
  }

  void TearDown() override { XBMC_DELETETEMPFILE(m_script); }

  static constexpr std::string_view SOURCE{"window.kodi = true;"};
  XFILE::CFile* m_script{nullptr};
  std::string m_path;
};
} // namespace

TEST_F(TestWebApp, TheManifestDescribesTheView)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp" starturl="https://example.com/">
    <useragent>Mozilla/5.0 (SMART-TV)</useragent>
    <useragent id="other">Other/1.0</useragent>
    <viewport width="1280" height="720"/>
    <userscript>)xml" + URIUtils::GetFileName(m_path) +
                                 R"xml(</userscript>
  </extension>)xml",
                             URIUtils::GetDirectory(m_path));

  WebViewSetup setup;
  std::string failed;
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_EQ("webapp.test", setup.storageProfile);
  EXPECT_EQ("Mozilla/5.0 (SMART-TV)", setup.userAgent);
  EXPECT_EQ(1280u, setup.viewportWidth);
  EXPECT_EQ(720u, setup.viewportHeight);
  ASSERT_EQ(1u, setup.documentStartScripts.size());
  EXPECT_EQ(SOURCE, setup.documentStartScripts[0].source);
  EXPECT_TRUE(setup.documentStartScripts[0].allFrames);
  EXPECT_EQ("https://example.com/", WebAppStartUrl(*webapp));
}

TEST_F(TestWebApp, AnAppGetsEncryptedMediaUnlessItCanDoWithout)
{
  const auto webapp = std::make_shared<ADDON::CWebApp>(
      WebAppInfo(R"xml(<extension point="kodi.webapp"/>)xml", URIUtils::GetDirectory(m_path)));
  EXPECT_FALSE(WebAppEncryptedMediaOptional(*webapp->Type(ADDON::AddonType::WEBAPP)));
  bool allowed = false;
  EXPECT_FALSE(webapp->GetSettingBool(SETTING_ENCRYPTED_MEDIA, allowed));

  WebViewSetup setup;
  setup.encryptedMedia = false;
  std::string failed;
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_TRUE(setup.encryptedMedia);
}

TEST_F(TestWebApp, AnAppThatCanDoWithoutEncryptedMediaGetsItOnceAllowed)
{
  const auto webapp = std::make_shared<ADDON::CWebApp>(WebAppInfo(
      R"xml(<extension point="kodi.webapp"><encryptedmedia optional="true"/></extension>)xml",
      URIUtils::GetDirectory(m_path)));
  EXPECT_TRUE(WebAppEncryptedMediaOptional(*webapp->Type(ADDON::AddonType::WEBAPP)));
  ASSERT_TRUE(webapp->HasSettings());

  WebViewSetup setup;
  std::string failed;
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_FALSE(setup.encryptedMedia);

  ASSERT_TRUE(webapp->UpdateSettingBool(SETTING_ENCRYPTED_MEDIA, true));
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_TRUE(setup.encryptedMedia);
}

TEST_F(TestWebApp, AnAppSaysWhetherItsPagesAreHbbTVApplications)
{
  EXPECT_TRUE(WebAppIsHbbTVApplication(
      *WebApp(R"xml(<extension point="kodi.webapp"><hbbtv/></extension>)xml")
           ->Type(ADDON::AddonType::WEBAPP)));
  EXPECT_FALSE(WebAppIsHbbTVApplication(
      *WebApp(R"xml(<extension point="kodi.webapp"/>)xml")->Type(ADDON::AddonType::WEBAPP)));
}

TEST_F(TestWebApp, AnHbbTVAppNamesItsOrganisationAndApplication)
{
  const auto named = WebApp(R"xml(<extension point="kodi.webapp">
    <hbbtv orgid="0x13" appid="10"/>
  </extension>)xml");
  const ADDON::CAddonType& type = *named->Type(ADDON::AddonType::WEBAPP);
  EXPECT_TRUE(WebAppIsHbbTVApplication(type));
  EXPECT_EQ(std::optional<uint32_t>(0x13), WebAppHbbTVApplicationIds(type).organisation);
  EXPECT_EQ(std::optional<uint16_t>(10), WebAppHbbTVApplicationIds(type).application);
  EXPECT_TRUE(WebAppNamesHbbTVApplication(type, 0x13, 10));
  EXPECT_FALSE(WebAppNamesHbbTVApplication(type, 0x13, 11));
  EXPECT_FALSE(WebAppNamesHbbTVApplication(type, 0x14, 10));

  const auto organisation = WebApp(R"xml(<extension point="kodi.webapp">
    <hbbtv orgid="19"/>
  </extension>)xml");
  const ADDON::CAddonType& organisationType = *organisation->Type(ADDON::AddonType::WEBAPP);
  EXPECT_EQ(std::optional<uint32_t>(19), WebAppHbbTVApplicationIds(organisationType).organisation);
  EXPECT_FALSE(WebAppHbbTVApplicationIds(organisationType).application.has_value());
  EXPECT_TRUE(WebAppNamesHbbTVApplication(organisationType, 19, 0));
  EXPECT_TRUE(WebAppNamesHbbTVApplication(organisationType, 19, 0xffff));
  EXPECT_FALSE(WebAppNamesHbbTVApplication(organisationType, 20, 0));

  const auto application = WebApp(R"xml(<extension point="kodi.webapp">
    <hbbtv appid="10"/>
  </extension>)xml");
  const ADDON::CAddonType& applicationType = *application->Type(ADDON::AddonType::WEBAPP);
  EXPECT_FALSE(WebAppHbbTVApplicationIds(applicationType).organisation.has_value());
  EXPECT_FALSE(WebAppNamesHbbTVApplication(applicationType, 0, 10));
  EXPECT_FALSE(WebAppNamesHbbTVApplication(applicationType, 0x13, 10));

  const auto invalid = WebApp(R"xml(<extension point="kodi.webapp">
    <hbbtv orgid="0x" appid="70000"/>
  </extension>)xml");
  const WebAppHbbTVIds none = WebAppHbbTVApplicationIds(*invalid->Type(ADDON::AddonType::WEBAPP));
  EXPECT_FALSE(none.organisation.has_value());
  EXPECT_FALSE(none.application.has_value());
}

TEST_F(TestWebApp, TheRedButtonSettingPicksAQueryParameterOfTheStartUrl)
{
  const auto webapp = std::make_shared<ADDON::CWebApp>(WebAppInfo(
      R"xml(<extension point="kodi.webapp" starturl="https://example.com/tv?a=1#top">
    <redbutton on="close=1" off="noclose=1"/>
  </extension>)xml",
      URIUtils::GetDirectory(m_path)));
  EXPECT_TRUE(WebAppHasRedButton(*webapp->Type(ADDON::AddonType::WEBAPP)));
  ASSERT_TRUE(webapp->HasSettings());
  EXPECT_EQ("https://example.com/tv?a=1&noclose=1#top", WebAppStartUrl(*webapp));

  ASSERT_TRUE(webapp->UpdateSettingBool(SETTING_RED_BUTTON_HIDES, true));
  EXPECT_EQ("https://example.com/tv?a=1&close=1#top", WebAppStartUrl(*webapp));
}

TEST_F(TestWebApp, AnAppWithoutARedButtonStartsWhereItsManifestSays)
{
  const auto webapp = std::make_shared<ADDON::CWebApp>(
      WebAppInfo(R"xml(<extension point="kodi.webapp" starturl="https://example.com/tv"/>)xml",
                 URIUtils::GetDirectory(m_path)));
  EXPECT_FALSE(WebAppHasRedButton(*webapp->Type(ADDON::AddonType::WEBAPP)));
  bool hides = false;
  EXPECT_FALSE(webapp->GetSettingBool(SETTING_RED_BUTTON_HIDES, hides));
  EXPECT_EQ("https://example.com/tv", WebAppStartUrl(*webapp));
}

TEST_F(TestWebApp, AnAppPlaysVideoDecodedInSoftwareOnceAllowed)
{
  const auto webapp = std::make_shared<ADDON::CWebApp>(
      WebAppInfo(R"xml(<extension point="kodi.webapp"/>)xml", URIUtils::GetDirectory(m_path)));
  ASSERT_TRUE(webapp->HasSettings());

  WebViewSetup setup;
  setup.softwareVideoDecoding = true;
  std::string failed;
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_FALSE(setup.softwareVideoDecoding);

  ASSERT_TRUE(webapp->UpdateSettingBool(SETTING_SOFTWARE_VIDEO_DECODING, true));
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_TRUE(setup.softwareVideoDecoding);

  int choice = 0;
  EXPECT_FALSE(webapp->GetSettingInt(SETTING_HBBTV_SOFTWARE_VIDEO_DECODING, choice));
}

TEST_F(TestWebApp, AnAppOfHbbTVPagesDecodesInSoftwareAsHbbTVUnlessTheUserDecides)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto webapp = std::make_shared<ADDON::CWebApp>(
      WebAppInfo(R"xml(<extension point="kodi.webapp"><hbbtv/></extension>)xml",
                 URIUtils::GetDirectory(m_path)));
  ASSERT_TRUE(webapp->HasSettings());
  bool allowed = false;
  EXPECT_FALSE(webapp->GetSettingBool(SETTING_SOFTWARE_VIDEO_DECODING, allowed));

  WebViewSetup setup;
  std::string failed;
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_FALSE(setup.softwareVideoDecoding);

  ASSERT_TRUE(settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING, true));
  const bool asForHbbTV = WebAppViewSetup(*webapp, setup, failed) && setup.softwareVideoDecoding;
  ASSERT_TRUE(webapp->UpdateSettingInt(SETTING_HBBTV_SOFTWARE_VIDEO_DECODING,
                                       static_cast<int>(WebAppSoftwareDecoding::NOT_ALLOWED)));
  const bool notAllowed = WebAppViewSetup(*webapp, setup, failed) && !setup.softwareVideoDecoding;
  settings->SetBool(CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING, false);
  EXPECT_TRUE(asForHbbTV);
  EXPECT_TRUE(notAllowed);

  ASSERT_TRUE(webapp->UpdateSettingInt(SETTING_HBBTV_SOFTWARE_VIDEO_DECODING,
                                       static_cast<int>(WebAppSoftwareDecoding::ALLOWED)));
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_TRUE(setup.softwareVideoDecoding);
}

TEST_F(TestWebApp, AnAppLeavesThroughTheUplinkTheUserChose)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp"/>)xml");

  WebViewSetup setup;
  std::string failed;
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_EQ("", setup.uplink);

  webapp->UpdateSetting(SETTING_UPLINK, "192.168.5.0/24");
  ASSERT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_EQ("192.168.5.0/24", setup.uplink);
}

TEST_F(TestWebApp, AnAppWhoseSettingsCannotBeLoadedHasNoView)
{
  constexpr std::string_view settings{R"xml(<settings version="1"><section id="webapp.test">
    <category id="own" label="128"><group id="1">
      <setting id="uplinkaddress" type="string" label="128">
        <level>0</level><default></default><constraints><allowempty>true</allowempty></constraints>
        <control type="edit" format="string"/>
      </setting>
    </group></category>
  </section></settings>)xml"};
  const std::string path =
      URIUtils::AddFileToFolder(URIUtils::GetDirectory(m_path), "webapp.test.ownuplink");
  const std::string resources = URIUtils::AddFileToFolder(path, "resources");
  ASSERT_TRUE(XFILE::CDirectory::Create(resources));
  XFILE::CFile file;
  ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(resources, "settings.xml"), true));
  ASSERT_EQ(static_cast<ssize_t>(settings.size()), file.Write(settings.data(), settings.size()));
  file.Close();
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp"/>)xml", path);

  WebViewSetup setup;
  std::string failed;
  const bool usable = WebAppViewSetup(*webapp, setup, failed);
  XFILE::CDirectory::RemoveRecursive(path);
  EXPECT_FALSE(usable);
  EXPECT_EQ("resources/settings.xml", failed);
}

TEST_F(TestWebApp, AStartUrlElementComesBeforeTheAttribute)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp" starturl="https://example.com/">
    <starturl id="other">https://example.com/other/</starturl>
    <starturl>https://example.com/tv/</starturl>
  </extension>)xml");

  EXPECT_EQ("https://example.com/tv/", WebAppStartUrl(*webapp));
}

TEST_F(TestWebApp, AMissingUserScriptIsNamed)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp">
    <userscript>missing.js</userscript>
  </extension>)xml",
                             URIUtils::GetDirectory(m_path));

  WebViewSetup setup;
  std::string failed;
  EXPECT_FALSE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_EQ("missing.js", failed);
}

TEST_F(TestWebApp, AUserScriptOfAModuleTheAppDoesNotImportIsRefused)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp">
    <userscript addon="webapp.module.test">)xml" +
                                 URIUtils::GetFileName(m_path) + R"xml(</userscript>
  </extension>)xml",
                             URIUtils::GetDirectory(m_path));

  WebViewSetup setup;
  std::string failed;
  EXPECT_FALSE(WebAppViewSetup(*webapp, setup, failed));
  EXPECT_EQ("webapp.module.test/" + URIUtils::GetFileName(m_path), failed);
}

TEST_F(TestWebApp, TheManifestNamesContentFilters)
{
  constexpr std::string_view filters{"! ads\n||ads.example^\n"};
  XFILE::CFile* file = XBMC_CREATETEMPFILE(".txt");
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<ssize_t>(filters.size()), file->Write(filters.data(), filters.size()));
  const std::string path = XBMC_TEMPFILEPATH(file);
  file->Close();
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp">
    <contentfilter list="easyprivacy"/>
    <contentfilter>)xml" + URIUtils::GetFileName(path) +
                                 R"xml(</contentfilter>
  </extension>)xml",
                             URIUtils::GetDirectory(path));

  WebViewSetup setup;
  std::string failed;
  EXPECT_TRUE(WebAppViewSetup(*webapp, setup, failed));
  XBMC_DELETETEMPFILE(file);

  EXPECT_EQ(std::vector<std::string>{"easyprivacy"}, setup.contentFilterLists);
  ASSERT_EQ(1u, setup.contentFilters.size());
  EXPECT_EQ(URIUtils::GetFileName(path), setup.contentFilters[0].name);
  EXPECT_NE(std::string::npos, setup.contentFilters[0].rules.find(R"(ads\\.example)"))
      << setup.contentFilters[0].rules;
  EXPECT_EQ(std::vector<std::string>{"easyprivacy"}, WebAppContentFilterLists(*webapp));
}

TEST_F(TestWebApp, AContentFilterFileWithoutRulesIsRefused)
{
  constexpr std::string_view filters{"! no filters\n"};
  XFILE::CFile* file = XBMC_CREATETEMPFILE(".txt");
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<ssize_t>(filters.size()), file->Write(filters.data(), filters.size()));
  const std::string path = XBMC_TEMPFILEPATH(file);
  file->Close();
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp">
    <contentfilter>)xml" + URIUtils::GetFileName(path) +
                                 R"xml(</contentfilter>
  </extension>)xml",
                             URIUtils::GetDirectory(path));

  WebViewSetup setup;
  std::string failed;
  EXPECT_FALSE(WebAppViewSetup(*webapp, setup, failed));
  XBMC_DELETETEMPFILE(file);
  EXPECT_EQ(URIUtils::GetFileName(path), failed);
}

TEST_F(TestWebApp, EveryStartUrlNamesAPageOfTheApp)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp" starturl="https://example.com/">
    <starturl id="other">https://example.com/other/</starturl>
  </extension>)xml");

  EXPECT_EQ((std::vector<std::string>{"https://example.com/other/", "https://example.com/"}),
            WebAppStartUrls(*webapp));
}

TEST_F(TestWebApp, TheManifestNamesTheUrlsTheAppHandles)
{
  const auto webapp = WebApp(R"xml(<extension point="kodi.webapp">
    <handles>https://www.youtube.com/watch</handles>
    <handles>https://youtu.be/</handles>
  </extension>)xml");

  EXPECT_EQ((std::vector<std::string>{"https://www.youtube.com/watch", "https://youtu.be/"}),
            WebAppHandledUrls(*webapp));
}

TEST_F(TestWebApp, AWebAppOpensItsStartPagesAndThePagesItHandles)
{
  const auto webapp =
      WebApp(R"xml(<extension point="kodi.webapp" starturl="https://www.youtube.com/">
    <handles>https://www.youtube.com/watch</handles>
    <handles>https://youtu.be/</handles>
  </extension>)xml");

  EXPECT_TRUE(WebAppOpensUrl(*webapp, "https://www.youtube.com/"));
  EXPECT_TRUE(WebAppOpensUrl(*webapp, "https://www.youtube.com/?app=1"));
  EXPECT_TRUE(WebAppOpensUrl(*webapp, "https://www.youtube.com/watch?v=x"));
  EXPECT_TRUE(WebAppOpensUrl(*webapp, "https://www.youtube.com/watch/x"));
  EXPECT_TRUE(WebAppOpensUrl(*webapp, "https://youtu.be/dQw4w9WgXcQ"));
  EXPECT_FALSE(WebAppOpensUrl(*webapp, "https://www.youtube.com/watchlater?v=x"));
  EXPECT_FALSE(WebAppOpensUrl(*webapp, "https://example.com/watch?v=x"));
  EXPECT_FALSE(WebAppOpensUrl(*webapp, "https://www.youtube.com:8080/watch?v=x"));
  EXPECT_FALSE(WebAppOpensUrl(*webapp, "file:///srv/watch?v=x"));
  EXPECT_FALSE(WebAppOpensUrl(*webapp, "http://www.youtube.com/watch?v=x"));
  EXPECT_FALSE(WebAppOpensUrl(*webapp, "https://xwww.youtube.com/watch?v=x"));
}

TEST(TestWebAppPage, IsTheSameForAnySchemeQueryOrFragment)
{
  EXPECT_TRUE(IsSamePage("https://ht.la7.it/index.php?app=1", "http://ht.la7.it/index.php"));
  EXPECT_TRUE(IsSamePage("http://TV.example.de/index.html#start",
                         "http://tv.example.de/index.html?platform=hbbtv"));
  EXPECT_FALSE(IsSamePage("https://ht.la7.it/other.php", "https://ht.la7.it/index.php"));
  EXPECT_FALSE(IsSamePage("https://ht.la7.it:8080/index.php", "https://ht.la7.it/index.php"));
  EXPECT_FALSE(IsSamePage("https://la7.it/index.php", "https://ht.la7.it/index.php"));
  EXPECT_FALSE(IsSamePage("", ""));
}

TEST(TestWebAppsSupported, NeedABackendWhosePagesTheWindowSystemShows)
{
  using namespace KODI::WINDOWING;
  ForgetStorageProfiles();
  CWebViewManager manager;
  EXPECT_FALSE(WebAppsSupported(manager));

  auto pageLayers = std::make_shared<CFakePageLayers>();
  pageLayers->m_caps = {};
  EXPECT_FALSE(manager.Start(std::make_unique<CFakeWebBackend>(), pageLayers));
  EXPECT_FALSE(WebAppsSupported(manager));

  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  pageLayers->m_caps.buffers = {PageBufferKind::DMA_BUF};
  ASSERT_TRUE(manager.Start(std::move(backend), pageLayers));
  EXPECT_TRUE(WebAppsSupported(manager));
  fake->m_pageSource = {NativeViewKind::NSVIEW, {}};
  EXPECT_FALSE(WebAppsSupported(manager));
  pageLayers->m_caps.nativeViews = {NativeViewKind::NSVIEW};
  EXPECT_TRUE(WebAppsSupported(manager));
  manager.Stop();
  EXPECT_FALSE(WebAppsSupported(manager));
}

TEST(TestWebSoftwareDecodingChoice, NeedsABackendThatKeepsPagesToHardwareDecoding)
{
  ForgetStorageProfiles();
  CWebViewManager manager;
  EXPECT_FALSE(WebSoftwareDecodingChoiceSupported(manager));

  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  fake->m_capabilities = {WebCapability::STORAGE_PROFILES};
  ASSERT_TRUE(manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));
  EXPECT_FALSE(WebSoftwareDecodingChoiceSupported(manager));
  fake->m_capabilities = {WebCapability::SOFTWARE_DECODING_CHOICE};
  EXPECT_TRUE(WebSoftwareDecodingChoiceSupported(manager));
  manager.Stop();
  EXPECT_FALSE(WebSoftwareDecodingChoiceSupported(manager));
}

TEST(TestWebUplink, NeedsAnEngineThatBindsConnections)
{
  ForgetStorageProfiles();
  CWebViewManager manager;
  EXPECT_FALSE(WebUplinkSupported(manager));

  auto backend = std::make_unique<CFakeWebBackend>();
  CFakeWebBackend* fake = backend.get();
  fake->m_capabilities = {WebCapability::STORAGE_PROFILES};
  ASSERT_TRUE(manager.Start(std::move(backend), std::make_shared<CFakePageLayers>()));
  EXPECT_FALSE(WebUplinkSupported(manager));
  fake->m_capabilities = {WebCapability::UPLINK};
  EXPECT_TRUE(WebUplinkSupported(manager));
  manager.Stop();
  EXPECT_FALSE(WebUplinkSupported(manager));
}
