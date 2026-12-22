/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CompileInfo.h"
#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "addons/addoninfo/AddonType.h"
#include "language/Language.h"
#include "language/LanguageTag.h"
#include "utils/XBMCTinyXML2.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

#include <gtest/gtest.h>

using namespace ADDON;

const std::string addonXML = R"xml(
<addon id="metadata.blablabla.org"
       name="The Bla Bla Bla Addon"
       version="1.2.3"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
    <import addon="metadata.common.imdb.com" minversion="2.9.2" version="2.9.2"/>
    <import addon="metadata.common.themoviedb.org" minversion="3.1.0" version="3.1.0"/>
    <import addon="plugin.video.youtube" minversion="4.4.0" version="4.4.10" optional="true"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies"
             language="en"
             library="blablabla.xml"/>
  <extension point="xbmc.python.module"
             library="lib.so"/>
  <extension point="kodi.addon.metadata">
    <summary lang="en">Summary bla bla bla</summary>
    <description lang="en">Description bla bla bla</description>
    <disclaimer lang="en">Disclaimer bla bla bla</disclaimer>
    <platform>all</platform>
    <language>marsian</language>
    <license>GPL v2.0</license>
    <forum>https://forum.kodi.tv</forum>
    <website>https://kodi.tv</website>
    <email>a@a.dummy</email>
    <source>https://github.com/xbmc/xbmc</source>
  </extension>
</addon>
)xml";

namespace
{
AddonInfoPtr GenerateWithLibrary(const std::string& libraryName)
{
  const std::string xml = R"xml(
<addon id="binary.blablabla.org"
       name="The Binary Bla Bla Bla Addon"
       version="1.2.3"
       provider-name="Team Kodi">
  <extension point="xbmc.python.module" library=")xml" +
                          libraryName + R"xml("/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>
)xml";

  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}

AddonInfoPtr GenerateLanguagePack(const std::string& locale)
{
  const std::string xml = R"xml(
<addon id="resource.language.test"
       name="Test"
       version="1.0.0"
       provider-name="Team Kodi">
  <extension point="kodi.resource.language" locale=")xml" +
                          locale + R"xml("/>
  <extension point="kodi.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>
)xml";

  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}

AddonInfoPtr GenerateWithAssets(const std::string& extension, const std::string& asset)
{
  const std::string xml = R"xml(
<addon id="assets.test"
       name="Test"
       version="1.0.0"
       provider-name="Team Kodi">
  )xml" + extension + R"xml(
  <extension point="kodi.addon.metadata">
    <assets>
      <icon>)xml" + asset +
                          R"xml(</icon>
      <fanart>)xml" + asset +
                          R"xml(</fanart>
      <screenshot>)xml" + asset +
                          R"xml(</screenshot>
    </assets>
    <platform>all</platform>
  </extension>
</addon>
)xml";

  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(xml));
  return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
}
} // namespace

class TestAddonInfoBuilder : public ::testing::Test
{
protected:
  TestAddonInfoBuilder() = default;
};

TEST_F(TestAddonInfoBuilder, ShouldFailWhenIdIsNotSet)
{
  AddonInfoPtr addon = CAddonInfoBuilder::Generate("", AddonType::UNKNOWN);
  EXPECT_EQ(nullptr, addon);
}

TEST_F(TestAddonInfoBuilder, TestGenerate_Id_Type)
{
  AddonInfoPtr addon = CAddonInfoBuilder::Generate("foo.baz", AddonType::VISUALIZATION);
  EXPECT_NE(nullptr, addon);
  EXPECT_EQ(addon->ID(), "foo.baz");
  EXPECT_EQ(addon->MainType(), AddonType::VISUALIZATION);
  EXPECT_TRUE(addon->HasType(AddonType::VISUALIZATION));
  EXPECT_FALSE(addon->HasType(AddonType::SCREENSAVER));
}

TEST_F(TestAddonInfoBuilder, TestGenerate_Repo)
{
  CXBMCTinyXML2 doc;
  EXPECT_TRUE(doc.Parse(addonXML));
  ASSERT_NE(nullptr, doc.RootElement());

  RepositoryDirInfo repo;
  AddonInfoPtr addon = CAddonInfoBuilder::Generate(doc.RootElement(), repo);
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ(addon->ID(), "metadata.blablabla.org");

  EXPECT_EQ(addon->MainType(), AddonType::SCRAPER_MOVIES);
  EXPECT_TRUE(addon->HasType(AddonType::SCRAPER_MOVIES));
  EXPECT_EQ(addon->Type(AddonType::SCRAPER_MOVIES)->LibName(), "blablabla.xml");
  EXPECT_EQ(addon->Type(AddonType::SCRAPER_MOVIES)->GetValue("@language").asString(), "en");

  EXPECT_TRUE(addon->HasType(AddonType::SCRIPT_MODULE));
  EXPECT_EQ(addon->Type(AddonType::SCRIPT_MODULE)->LibName(), "lib.so");
  EXPECT_FALSE(addon->HasType(AddonType::SCRAPER_ARTISTS));

  EXPECT_EQ(addon->Name(), "The Bla Bla Bla Addon");
  EXPECT_EQ(addon->Author(), "Team Kodi");
  EXPECT_EQ(addon->Version().asString(), "1.2.3");

  EXPECT_EQ(addon->Summary(), "Summary bla bla bla");
  EXPECT_EQ(addon->Description(), "Description bla bla bla");
  EXPECT_EQ(addon->Disclaimer(), "Disclaimer bla bla bla");
  EXPECT_EQ(addon->License(), "GPL v2.0");
  EXPECT_EQ(addon->Forum(), "https://forum.kodi.tv");
  EXPECT_EQ(addon->Website(), "https://kodi.tv");
  EXPECT_EQ(addon->EMail(), "a@a.dummy");
  EXPECT_EQ(addon->Source(), "https://github.com/xbmc/xbmc");

  const std::vector<DependencyInfo>& dependencies = addon->GetDependencies();
  ASSERT_EQ(dependencies.size(), (long unsigned int)4);
  EXPECT_EQ(dependencies[0].id, "xbmc.metadata");
  EXPECT_EQ(dependencies[0].optional, false);
  EXPECT_EQ(dependencies[0].versionMin.asString(), "2.1.0");
  EXPECT_EQ(dependencies[0].version.asString(), "2.1.0");
  EXPECT_EQ(dependencies[1].id, "metadata.common.imdb.com");
  EXPECT_EQ(dependencies[1].optional, false);
  EXPECT_EQ(dependencies[1].versionMin.asString(), "2.9.2");
  EXPECT_EQ(dependencies[1].version.asString(), "2.9.2");
  EXPECT_EQ(dependencies[2].id, "metadata.common.themoviedb.org");
  EXPECT_EQ(dependencies[2].optional, false);
  EXPECT_EQ(dependencies[2].versionMin.asString(), "3.1.0");
  EXPECT_EQ(dependencies[2].version.asString(), "3.1.0");
  EXPECT_EQ(dependencies[3].id, "plugin.video.youtube");
  EXPECT_EQ(dependencies[3].optional, true);
  EXPECT_EQ(dependencies[3].versionMin.asString(), "4.4.0");
  EXPECT_EQ(dependencies[3].version.asString(), "4.4.10");

  auto info = addon->ExtraInfo().find("language");
  ASSERT_NE(info, addon->ExtraInfo().end());
  EXPECT_EQ(info->second, "marsian");
}

TEST_F(TestAddonInfoBuilder, BinaryDetection_AcceptsPlatformSharedLibrary)
{
  const std::string suffix = CCompileInfo::GetSharedLibrarySuffix();

  EXPECT_TRUE(GenerateWithLibrary("libfoo" + suffix)->IsBinary());
  // linux is different and has the version number after the suffix
  EXPECT_TRUE(GenerateWithLibrary("libfoo" + suffix + ".1")->IsBinary());
  EXPECT_TRUE(GenerateWithLibrary("libfoo" + suffix + ".1.2.3")->IsBinary());
}

TEST_F(TestAddonInfoBuilder, BinaryDetection_RejectsNonSharedLibrary)
{
  const std::string suffix = CCompileInfo::GetSharedLibrarySuffix();
  ASSERT_TRUE(suffix.starts_with('.')); // the escaping in the regex depends on this

  // the dot of the suffix must be matched literally, not as "any character"
  EXPECT_FALSE(GenerateWithLibrary("libfooX" + suffix.substr(1))->IsBinary());
  EXPECT_FALSE(GenerateWithLibrary("libfoo_" + suffix.substr(1))->IsBinary());

  EXPECT_FALSE(GenerateWithLibrary("blablabla.xml")->IsBinary());
  EXPECT_FALSE(GenerateWithLibrary("default.py")->IsBinary());
}

TEST_F(TestAddonInfoBuilder, TestGenerate_DBEntry_Languages)
{
  // Repository content is built from the database, where the languages an addon.xml stated
  // survive only as extrainfo, so they have to come back as languages from there too
  CAddonInfoBuilderFromDB builder;
  builder.SetId("video.blablabla.org");
  InfoMap extrainfo;
  extrainfo["language"] = "en_GB de nolanguage";
  builder.SetExtrainfo(extrainfo);

  const AddonInfoPtr addon = builder.get();
  ASSERT_EQ(addon->Languages().size(), 2u);
  EXPECT_EQ(addon->Languages()[0].ToString(), "en-GB");
  EXPECT_EQ(addon->Languages()[1].ToString(), "de");
}

TEST_F(TestAddonInfoBuilder, TestGenerate_DBEntry)
{
  CAddonInfoBuilderFromDB builder;
  builder.SetId("video.blablabla.org");
  builder.SetVersion(CAddonVersion("1.2.3"));
  CAddonType addonType(AddonType::PLUGIN);
  addonType.Insert("provides", "video audio");
  builder.SetExtensions(addonType);
  builder.SetName("The Bla Bla Bla Addon");
  builder.SetAuthor("Team Kodi");
  builder.SetSummary("Summary bla bla bla");
  builder.SetDescription("Description bla bla bla");
  builder.SetDisclaimer("Disclaimer bla bla bla");
  InfoMap extrainfo;
  extrainfo["language"] = "marsian";
  builder.SetExtrainfo(extrainfo);

  AddonInfoPtr addon = builder.get();
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ(addon->ID(), "video.blablabla.org");

  EXPECT_EQ(addon->MainType(), AddonType::PLUGIN);
  EXPECT_TRUE(addon->HasType(AddonType::PLUGIN));
  EXPECT_TRUE(addon->HasType(AddonType::VIDEO));
  EXPECT_TRUE(addon->HasType(AddonType::AUDIO));
  EXPECT_FALSE(addon->HasType(AddonType::GAME));

  EXPECT_EQ(addon->Name(), "The Bla Bla Bla Addon");
  EXPECT_EQ(addon->Author(), "Team Kodi");
  EXPECT_EQ(addon->Version().asString(), "1.2.3");

  EXPECT_EQ(addon->Summary(), "Summary bla bla bla");
  EXPECT_EQ(addon->Description(), "Description bla bla bla");
  EXPECT_EQ(addon->Disclaimer(), "Disclaimer bla bla bla");

  auto info = addon->ExtraInfo().find("language");
  ASSERT_NE(info, addon->ExtraInfo().end());
  EXPECT_EQ(info->second, "marsian");
}

TEST_F(TestAddonInfoBuilder, ALanguagePackMustNameItsLanguage)
{
  EXPECT_NE(nullptr, GenerateLanguagePack("en_GB"));
  EXPECT_NE(nullptr, GenerateLanguagePack("pt-BR"));

  EXPECT_EQ(nullptr, GenerateLanguagePack("en_UK"));
  EXPECT_EQ(nullptr, GenerateLanguagePack("not a language"));
  EXPECT_EQ(nullptr, GenerateLanguagePack(""));
}

TEST_F(TestAddonInfoBuilder, AWebAppMayNameAnHttpsUrlAsAnAsset)
{
  const std::string webApp = R"xml(<extension point="kodi.webapp"/>)xml";
  const std::string url = "https://example.com/art.png";

  AddonInfoPtr addon = GenerateWithAssets(webApp, url);
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ(url, addon->Icon());
  EXPECT_EQ(url, addon->Art().at("fanart"));
  ASSERT_EQ(1u, addon->Screenshots().size());
  EXPECT_EQ(url, addon->Screenshots()[0]);

  addon = GenerateWithAssets(webApp, "http://example.com/art.png");
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ("assets.test/http://example.com/art.png", addon->Icon());

  addon = GenerateWithAssets(webApp, "resources/art.png");
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ("assets.test/resources/art.png", addon->Icon());
}

TEST_F(TestAddonInfoBuilder, AnAssetOfAnyOtherAddonIsAFileOfTheAddon)
{
  const std::string plugin = R"xml(<extension point="xbmc.python.pluginsource"/>)xml";

  const AddonInfoPtr addon = GenerateWithAssets(plugin, "https://example.com/art.png");
  ASSERT_NE(nullptr, addon);
  EXPECT_EQ("assets.test/https://example.com/art.png", addon->Icon());
  EXPECT_EQ("assets.test/https://example.com/art.png", addon->Art().at("fanart"));
  ASSERT_EQ(1u, addon->Screenshots().size());
  EXPECT_EQ("assets.test/https://example.com/art.png", addon->Screenshots()[0]);
}

TEST_F(TestAddonInfoBuilder, AnExtensionKeepsAnElementWithoutValue)
{
  const std::string xml = R"xml(
<addon id="webapp.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="kodi.webapp">
    <hbbtv/>
    <viewport width="1280" height="720"/>
  </extension>
</addon>
)xml";

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(doc.Parse(xml));
  const AddonInfoPtr addon = CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
  ASSERT_NE(nullptr, addon);
  const CAddonType* type = addon->Type(AddonType::WEBAPP);
  ASSERT_NE(nullptr, type);

  std::map<std::string, size_t> elements;
  for (const auto& [element, values] : type->GetValues())
    elements[element] = values.size();
  EXPECT_EQ((std::map<std::string, size_t>{{"hbbtv", 0}, {"viewport", 2}}), elements);
}

TEST_F(TestAddonInfoBuilder, ATranslationInNoLanguageIsIgnored)
{
  const std::string xml = R"xml(
<addon id="plugin.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="xbmc.python.pluginsource" library="default.py"/>
  <extension point="kodi.addon.metadata">
    <summary lang="not a language">Lost</summary>
    <description lang="de_DE">Deutsch</description>
    <platform>all</platform>
  </extension>
</addon>
)xml";

  CXBMCTinyXML2 doc;
  ASSERT_TRUE(doc.Parse(xml));
  const AddonInfoPtr addon{CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{})};
  ASSERT_NE(nullptr, addon);

  EXPECT_EQ("", addon->Summary());
  EXPECT_EQ("Deutsch", addon->Description());
}

TEST_F(TestAddonInfoBuilder, EnglishIsTheFallbackHoweverItsKeyIsSpelled)
{
  using KODI::LANGUAGE::CLanguage;
  using KODI::LANGUAGE::CLanguageTag;

  const CLanguageTag previous{CLanguage::GetInstance().UI()};
  CLanguage::GetInstance().SetUI(CLanguageTag::Parse("fr"));

  for (const std::string english : {"en_GB", "en-GB", "en_gb"})
  {
    const std::string xml = R"xml(
<addon id="plugin.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <extension point="xbmc.python.pluginsource" library="default.py"/>
  <extension point="kodi.addon.metadata">
    <summary lang="de_DE">Deutsch</summary>
    <summary lang=")xml" + english +
                            R"xml(">English</summary>
    <platform>all</platform>
  </extension>
</addon>
)xml";

    CXBMCTinyXML2 doc;
    EXPECT_TRUE(doc.Parse(xml));
    const AddonInfoPtr addon{CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{})};
    EXPECT_NE(nullptr, addon);
    if (addon)
    {
      EXPECT_EQ("English", addon->Summary()) << english;
    }
  }

  CLanguage::GetInstance().SetUI(previous);
}

TEST_F(TestAddonInfoBuilder, AScraperLibraryHasARemovedType)
{
  namespace fs = std::filesystem;

  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root =
      fs::temp_directory_path() / ("kodi-test-addoninfo-" + std::to_string(stamp));
  ASSERT_TRUE(fs::create_directories(root));

  const auto writeAddon = [&root](const std::string& id, const std::string& point)
  {
    fs::create_directories(root / id);
    std::ofstream(root / id / "addon.xml")
        << "<addon id=\"" << id << "\" name=\"Test\" version=\"1.0.0\" provider-name=\"Team Kodi\">"
        << "<extension point=\"" << point << "\" library=\"lib.xml\"/>"
        << "<extension point=\"xbmc.addon.metadata\"><platform>all</platform></extension>"
        << "</addon>";
    return (root / id).string();
  };

  const std::string library = writeAddon("metadata.common.test", "xbmc.metadata.scraper.library");
  const std::string plugin = writeAddon("plugin.test", "xbmc.python.pluginsource");

  EXPECT_EQ(nullptr, CAddonInfoBuilder::Generate(library));
  EXPECT_TRUE(CAddonInfoBuilder::HasRemovedType(library));
  EXPECT_FALSE(CAddonInfoBuilder::HasRemovedType(plugin));
  EXPECT_FALSE(CAddonInfoBuilder::HasRemovedType((root / "missing").string()));

  fs::remove_all(root);
}

TEST_F(TestAddonInfoBuilder, AWebAppNeedsAKodiThatOffersTheWebAppVersionItImports)
{
  const auto generate = [](const std::string& xml)
  {
    CXBMCTinyXML2 doc;
    EXPECT_TRUE(doc.Parse(xml));
    return CAddonInfoBuilder::Generate(doc.RootElement(), RepositoryDirInfo{});
  };
  const auto webApp = [&generate](const std::string& version)
  {
    return generate(R"xml(
<addon id="webapp.test" name="Test" version="1.0.0" provider-name="Team Kodi">
  <requires>
    <import addon="kodi.webapp" version=")xml" +
                    version + R"xml("/>
  </requires>
  <extension point="kodi.webapp"/>
</addon>
)xml");
  };
  const AddonInfoPtr first = webApp("1.0.0");
  const AddonInfoPtr current = webApp("2.0.0");
  ASSERT_NE(nullptr, first);
  ASSERT_NE(nullptr, current);

  EXPECT_TRUE(CServiceBroker::GetAddonMgr().IsCompatible(first));
  EXPECT_TRUE(CServiceBroker::GetAddonMgr().IsCompatible(current));

  for (const std::string version : {"1.0.0", "1.4.0"})
  {
    const AddonInfoPtr olderType = generate(R"xml(
<addon id="kodi.webapp" version=")xml" + version +
                                            R"xml(" provider-name="Team Kodi">
  <backwards-compatibility abi="1.0.0"/>
</addon>
)xml");
    ASSERT_NE(nullptr, olderType);
    const auto offered = [&olderType](const AddonInfoPtr& app)
    {
      const DependencyInfo& type = app->GetDependencies().front();
      return olderType->MeetsVersion(type.versionMin, type.version);
    };
    EXPECT_TRUE(offered(first)) << version;
    EXPECT_FALSE(offered(current)) << version;
  }
}
