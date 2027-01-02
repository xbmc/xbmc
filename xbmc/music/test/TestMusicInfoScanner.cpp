/*
 *  Copyright (C) 2027 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CueDocument.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/SpecialProtocol.h"
#include "music/MusicDatabase.h"
#include "music/infoscanner/MusicInfoScanner.h"
#include "settings/AdvancedSettings.h"
#include "test/TestAnnouncements.h"
#include "utils/URIUtils.h"

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr const char* DB_NAME = "TestMusicInfoScanner";

//! Scanner with its protected steps callable, without the GUI Start() needs.
class TestScanner : public MUSIC_INFO::CMusicInfoScanner
{
public:
  using ScanComplete = CMusicInfoScanner::ScanComplete;

  using CMusicInfoScanner::DoScan;
  using CMusicInfoScanner::RetrieveMusicInfo;

  void CleanOnUpdate() { m_bClean = true; }

  CMusicDatabase& Database() { return m_musicDatabase; }
};

class TestMusicInfoScanner : public testing::Test
{
protected:
  void SetUp() override
  {
    XFILE::CDirectory::RemoveRecursive(m_folder);

    m_settings.type = "sqlite3";
    m_settings.host = CSpecialProtocol::TranslatePath("special://temp/");
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
              Database().Connect(DB_NAME, m_settings, true));

    ASSERT_TRUE(Database().ExecuteQuery(Database().PrepareSQL(
        "INSERT INTO path (idPath, strPath, strHash) VALUES (1, '%s', 'hash')", m_folder.c_str())));
    ASSERT_TRUE(
        Database().ExecuteQuery("INSERT INTO album (idAlbum, strAlbum) VALUES (1, 'Album')"));
    ASSERT_TRUE(Database().ExecuteQuery(
        "INSERT INTO song (idSong, idAlbum, idPath, strTitle, strFileName, iTimesPlayed) VALUES "
        "(1, 1, 1, 'Song', 'song.flac', 5)"));
  }

  void TearDown() override
  {
    Database().Close();
    XFILE::CFile::Delete(m_settings.host + DB_NAME + ".db");
    XFILE::CDirectory::RemoveRecursive(m_folder);
  }

  CMusicDatabase& Database() { return m_scanner.Database(); }

  std::string SongCount() { return Database().GetSingleValue("SELECT COUNT(*) FROM song"); }

  const std::string m_folder{
      CSpecialProtocol::TranslatePath("special://temp/TestMusicInfoScanner/")};
  CScopedAnnouncementManager m_announcements;
  DatabaseSettings m_settings;
  TestScanner m_scanner;
};
} // namespace

TEST_F(TestMusicInfoScanner, KeepsSongsOfFolderThatCannotBeListed)
{
  m_scanner.DoScan(m_folder);

  EXPECT_EQ("1", SongCount());
  std::string hash;
  EXPECT_TRUE(Database().GetPathHash(m_folder, hash));
  EXPECT_EQ("hash", hash);
}

TEST_F(TestMusicInfoScanner, CleanOnUpdateDropsSongsOfMissingFolder)
{
  m_scanner.CleanOnUpdate();
  m_scanner.DoScan(m_folder);

  EXPECT_EQ("0", SongCount());
}

TEST_F(TestMusicInfoScanner, CleanOnUpdateIgnoresAnOldListingOfTheParent)
{
  ASSERT_TRUE(XFILE::CDirectory::Create(m_folder));
  CFileItemList items;
  ASSERT_TRUE(XFILE::CDirectory::GetDirectory(URIUtils::GetParentPath(m_folder), items, "",
                                              XFILE::DIR_FLAG_DEFAULTS));
  ASSERT_TRUE(std::filesystem::remove(m_folder));

  m_scanner.CleanOnUpdate();
  m_scanner.DoScan(m_folder);

  EXPECT_EQ("0", SongCount());
}

TEST_F(TestMusicInfoScanner, DropsSongsOfEmptiedFolder)
{
  ASSERT_TRUE(XFILE::CDirectory::Create(m_folder));
  m_scanner.DoScan(m_folder);

  EXPECT_EQ("0", SongCount());
}

TEST_F(TestMusicInfoScanner, KeepsSongsOfFilesGoneSinceTheListing)
{
  CFileItemList items;
  items.SetPath(m_folder);
  items.Add(std::make_shared<CFileItem>(m_folder + "song.flac", false));

  EXPECT_FALSE(m_scanner.RetrieveMusicInfo(m_folder, items));
  EXPECT_EQ("1", SongCount());

  items[0]->SetCueDocument(std::make_shared<CCueDocument>());
  EXPECT_FALSE(m_scanner.RetrieveMusicInfo(m_folder, items));
  EXPECT_EQ("1", SongCount());
}

TEST_F(TestMusicInfoScanner, NoticesOneFolderOfACombinedSourceGoingAway)
{
  CFileItemList items;
  items.SetPath(XFILE::CMultiPathDirectory::ConstructMultiPath(
      std::vector<std::string>{URIUtils::GetParentPath(m_folder), m_folder}));
  ASSERT_TRUE(XFILE::CDirectory::Exists(items.GetPath(), false));
  items.Add(std::make_shared<CFileItem>(m_folder + "song.flac", false));

  EXPECT_FALSE(m_scanner.RetrieveMusicInfo(items.GetPath(), items));
}

TEST_F(TestMusicInfoScanner, MissingFileDoesNotHoldUpACombinedSource)
{
  const std::string folder{m_folder + "AC|DC/"};
  ASSERT_TRUE(XFILE::CDirectory::Create(m_folder));
  if (!XFILE::CDirectory::Create(folder))
    GTEST_SKIP() << "Cannot create a folder with a | in its name";

  CFileItemList items;
  items.SetPath(
      XFILE::CMultiPathDirectory::ConstructMultiPath(std::vector<std::string>{m_folder, folder}));
  items.Add(std::make_shared<CFileItem>(folder + "song.flac", false));

  EXPECT_EQ(0, m_scanner.RetrieveMusicInfo(items.GetPath(), items));
}

TEST_F(TestMusicInfoScanner, BrokenLinkDoesNotHoldUpItsFolder)
{
  ASSERT_TRUE(XFILE::CDirectory::Create(m_folder));
  std::error_code error;
  std::filesystem::create_symlink(m_folder + "missing.flac", m_folder + "song.flac", error);
  if (error)
    GTEST_SKIP() << "Cannot create symlink: " << error.message();

  m_scanner.DoScan(m_folder);

  std::string hash;
  EXPECT_TRUE(Database().GetPathHash(m_folder, hash));
  EXPECT_NE("hash", hash);
}

TEST_F(TestMusicInfoScanner, InternetStreamsAreNotLookedUp)
{
  CFileItemList items;
  items.SetPath("rss://127.0.0.1:1/feed");
  items.Add(std::make_shared<CFileItem>("http://127.0.0.1:1/episode.mp3", false));

  EXPECT_EQ(0, m_scanner.RetrieveMusicInfo(items.GetPath(), items));
}

TEST_F(TestMusicInfoScanner, StoppedScanEndsAtFolderThatCannotBeListed)
{
  m_scanner.CleanOnUpdate();
  m_scanner.Stop();

  EXPECT_EQ(TestScanner::ScanComplete::Stopped, m_scanner.DoScan(m_folder).first);
  EXPECT_EQ("1", SongCount());
}

TEST_F(TestMusicInfoScanner, StoppedScanKeepsSongs)
{
  ASSERT_TRUE(XFILE::CDirectory::Create(m_folder));
  XFILE::CFile file;
  ASSERT_TRUE(file.OpenForWrite(m_folder + "song.flac"));
  file.Close();

  m_scanner.Stop();
  m_scanner.DoScan(m_folder);

  EXPECT_EQ("1", SongCount());
  // The old hash makes the next scan read the folder again
  std::string hash;
  EXPECT_TRUE(Database().GetPathHash(m_folder, hash));
  EXPECT_EQ("hash", hash);
}
