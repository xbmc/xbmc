/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "profiles/ProfileManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"

#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using MetadataSources = std::unordered_set<std::string>;

const MetadataSources DEFAULT_METADATA_SOURCES{"tmdb", "imdb", "tvdb", "anidb"};

class TestAdvancedSettingsMetadataSources : public ::testing::Test
{
protected:
  void TearDown() override
  {
    for (XFILE::CFile* file : m_files)
      EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
  }

  /*!
   * \brief Load a fresh CAdvancedSettings with an extra advancedsettings.xml for each of the
   * given contents, loaded in order.
   */
  void Load(std::initializer_list<std::string_view> xmls = {})
  {
    for (const std::string_view xml : xmls)
    {
      XFILE::CFile* file = XBMC_CREATETEMPFILE(".xml");
      ASSERT_NE(file, nullptr);
      m_files.push_back(file);
      ASSERT_EQ(file->Write(xml.data(), xml.size()), static_cast<ssize_t>(xml.size()));
      file->Close();
      m_settings.AddSettingsFile(XBMC_TEMPFILEPATH(file));
    }

    const std::shared_ptr<CProfileManager> profileManager =
        CServiceBroker::GetSettingsComponent()->GetProfileManager();
    ASSERT_NE(profileManager, nullptr);
    ASSERT_TRUE(m_settings.Load(*profileManager));
  }

  CAdvancedSettings m_settings;
  std::vector<XFILE::CFile*> m_files;
};
} // namespace

TEST_F(TestAdvancedSettingsMetadataSources, DefaultsWithoutSettingsFile)
{
  Load();
  EXPECT_EQ(m_settings.m_videoScannerMetadataSources, DEFAULT_METADATA_SOURCES);
}

TEST_F(TestAdvancedSettingsMetadataSources, DefaultsWithoutVideoScannerSection)
{
  Load({"<advancedsettings></advancedsettings>"});
  EXPECT_EQ(m_settings.m_videoScannerMetadataSources, DEFAULT_METADATA_SOURCES);
}

TEST_F(TestAdvancedSettingsMetadataSources, DefaultsWithoutMetadataSourcesElement)
{
  Load({"<advancedsettings><videoscanner><ignoreerrors>false</ignoreerrors></videoscanner>"
        "</advancedsettings>"});
  EXPECT_EQ(m_settings.m_videoScannerMetadataSources, DEFAULT_METADATA_SOURCES);
}

TEST_F(TestAdvancedSettingsMetadataSources, AddAndRemove)
{
  Load({"<advancedsettings><videoscanner><metadatasources>"
        "<add>TVmaze|mal</add><remove>anidb</remove>"
        "</metadatasources></videoscanner></advancedsettings>"});
  EXPECT_EQ(m_settings.m_videoScannerMetadataSources,
            MetadataSources({"tmdb", "imdb", "tvdb", "tvmaze", "mal"}));
}

TEST_F(TestAdvancedSettingsMetadataSources, RemoveSourceAddedByEarlierFile)
{
  Load({"<advancedsettings><videoscanner><metadatasources>"
        "<add>TVmaze</add>"
        "</metadatasources></videoscanner></advancedsettings>",
        "<advancedsettings><videoscanner><metadatasources>"
        "<remove>tvmaze</remove>"
        "</metadatasources></videoscanner></advancedsettings>"});
  EXPECT_EQ(m_settings.m_videoScannerMetadataSources, DEFAULT_METADATA_SOURCES);
}

namespace
{
class TestAdvancedSettingsNetwork : public TestAdvancedSettingsMetadataSources
{
};
} // namespace

TEST_F(TestAdvancedSettingsNetwork, SmbMaxConnectionsIsFourWithoutASetting)
{
  Load({"<advancedsettings><network></network></advancedsettings>"});
  EXPECT_EQ(4u, m_settings.m_smbMaxConnections);
}

TEST_F(TestAdvancedSettingsNetwork, SmbMaxConnectionsIsRead)
{
  Load({"<advancedsettings><network><smbmaxconnections>2</smbmaxconnections></network>"
        "</advancedsettings>"});
  EXPECT_EQ(2u, m_settings.m_smbMaxConnections);
}

TEST_F(TestAdvancedSettingsNetwork, SmbMaxConnectionsIsKeptFromOneToSixteen)
{
  Load({"<advancedsettings><network><smbmaxconnections>40</smbmaxconnections></network>"
        "</advancedsettings>"});
  EXPECT_EQ(16u, m_settings.m_smbMaxConnections);

  CAdvancedSettings settings;
  XFILE::CFile* file = XBMC_CREATETEMPFILE(".xml");
  ASSERT_NE(file, nullptr);
  m_files.push_back(file);
  const std::string xml{"<advancedsettings><network><smbmaxconnections>0</smbmaxconnections>"
                        "</network></advancedsettings>"};
  ASSERT_EQ(file->Write(xml.data(), xml.size()), static_cast<ssize_t>(xml.size()));
  file->Close();
  settings.AddSettingsFile(XBMC_TEMPFILEPATH(file));
  ASSERT_TRUE(settings.Load(*CServiceBroker::GetSettingsComponent()->GetProfileManager()));
  EXPECT_EQ(1u, settings.m_smbMaxConnections);
}

TEST_F(TestAdvancedSettingsNetwork, AnSmbMaxConnectionsThatIsntANumberLeavesTheOneBefore)
{
  Load({"<advancedsettings><network><smbmaxconnections>9</smbmaxconnections></network>"
        "</advancedsettings>",
        "<advancedsettings><network><smbmaxconnections>typo</smbmaxconnections></network>"
        "</advancedsettings>"});
  EXPECT_EQ(9u, m_settings.m_smbMaxConnections);
}

TEST_F(TestAdvancedSettingsNetwork, ANegativeSmbMaxConnectionsIsOne)
{
  Load({"<advancedsettings><network><smbmaxconnections>-1</smbmaxconnections></network>"
        "</advancedsettings>"});
  EXPECT_EQ(1u, m_settings.m_smbMaxConnections);
}

// A profile's advancedsettings.xml that doesn't set it leaves it at four, whatever the last set
TEST_F(TestAdvancedSettingsNetwork, LoadingAgainWithoutItResetsSmbMaxConnections)
{
  Load({"<advancedsettings><network><smbmaxconnections>9</smbmaxconnections></network>"
        "</advancedsettings>"});
  ASSERT_EQ(9u, m_settings.m_smbMaxConnections);

  // as the profile is unloaded, and the next one's file doesn't set it
  XFILE::CFile file;
  const std::string xml{"<advancedsettings></advancedsettings>"};
  ASSERT_TRUE(file.OpenForWrite(XBMC_TEMPFILEPATH(m_files.back()), true));
  ASSERT_EQ(static_cast<ssize_t>(xml.size()), file.Write(xml.data(), xml.size()));
  file.Close();
  m_settings.OnSettingsUnloaded();
  ASSERT_TRUE(m_settings.Load(*CServiceBroker::GetSettingsComponent()->GetProfileManager()));

  EXPECT_EQ(4u, m_settings.m_smbMaxConnections);
}

namespace
{
class TestAdvancedSettingsDatabase : public TestAdvancedSettingsMetadataSources
{
};
} // namespace

TEST_F(TestAdvancedSettingsDatabase, VerifyCertIsLeftToTheClientLibraryWithoutASetting)
{
  Load({"<advancedsettings><videodatabase><type>mysql</type></videodatabase></advancedsettings>"});
  EXPECT_EQ("mysql", m_settings.m_databaseVideo.type);
  EXPECT_EQ(std::nullopt, m_settings.m_databaseVideo.verifycert);
}

TEST_F(TestAdvancedSettingsDatabase, VerifyCertIsReadPerDatabase)
{
  Load({"<advancedsettings><videodatabase><verifycert>false</verifycert></videodatabase>"
        "<musicdatabase><verifycert>true</verifycert></musicdatabase></advancedsettings>"});
  EXPECT_EQ(false, m_settings.m_databaseVideo.verifycert);
  EXPECT_EQ(true, m_settings.m_databaseMusic.verifycert);
  EXPECT_EQ(std::nullopt, m_settings.m_databaseTV.verifycert);
}

TEST_F(TestAdvancedSettingsDatabase, VerifyCertTakesOneAndZero)
{
  Load({"<advancedsettings><videodatabase><verifycert>1</verifycert></videodatabase>"
        "<musicdatabase><verifycert>0</verifycert></musicdatabase></advancedsettings>"});
  EXPECT_EQ(true, m_settings.m_databaseVideo.verifycert);
  EXPECT_EQ(false, m_settings.m_databaseMusic.verifycert);
}

// As on a switch to a profile whose file doesn't set it
TEST_F(TestAdvancedSettingsDatabase, LoadingAgainWithoutItResetsVerifyCert)
{
  Load({"<advancedsettings><videodatabase><verifycert>false</verifycert></videodatabase>"
        "<musicdatabase><verifycert>false</verifycert></musicdatabase>"
        "<tvdatabase><verifycert>false</verifycert></tvdatabase>"
        "<epgdatabase><verifycert>false</verifycert></epgdatabase></advancedsettings>"});
  ASSERT_EQ(false, m_settings.m_databaseTV.verifycert);
  ASSERT_EQ(false, m_settings.m_databaseEpg.verifycert);

  XFILE::CFile file;
  const std::string xml{"<advancedsettings></advancedsettings>"};
  ASSERT_TRUE(file.OpenForWrite(XBMC_TEMPFILEPATH(m_files.back()), true));
  ASSERT_EQ(static_cast<ssize_t>(xml.size()), file.Write(xml.data(), xml.size()));
  file.Close();
  m_settings.OnSettingsUnloaded();
  ASSERT_TRUE(m_settings.Load(*CServiceBroker::GetSettingsComponent()->GetProfileManager()));

  EXPECT_EQ(std::nullopt, m_settings.m_databaseVideo.verifycert);
  EXPECT_EQ(std::nullopt, m_settings.m_databaseMusic.verifycert);
  EXPECT_EQ(std::nullopt, m_settings.m_databaseTV.verifycert);
  EXPECT_EQ(std::nullopt, m_settings.m_databaseEpg.verifycert);
}

// Certificates stay checked where they were, whatever a typo was meant to say
TEST_F(TestAdvancedSettingsDatabase, AVerifyCertThatIsntABooleanDoesntTurnItOff)
{
  Load({"<advancedsettings><videodatabase><verifycert>typo</verifycert></videodatabase>"
        "</advancedsettings>"});
  EXPECT_EQ(std::nullopt, m_settings.m_databaseVideo.verifycert);
}
