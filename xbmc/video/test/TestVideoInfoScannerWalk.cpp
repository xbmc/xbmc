/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dbwrappers/test/DatabaseTestUtils.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/IDirectory.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoScannerWalk.h"
#include "video/VideoUtils.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

TEST(TestVideoInfoScannerWalk, ARecordIsReadAsItWasStored)
{
  const FolderRecord stored{
      .cfg = "abc", .mtime = 1793970048, .digest = "0123", .hasSubfolders = true, .noMedia = true};

  const std::optional<FolderRecord> read{FolderRecord::Parse(stored.Format())};

  ASSERT_TRUE(read);
  EXPECT_EQ("abc", read->cfg);
  EXPECT_EQ(1793970048, read->mtime);
  EXPECT_EQ("0123", read->digest);
  EXPECT_TRUE(read->hasSubfolders);
  EXPECT_TRUE(read->noMedia);
  EXPECT_EQ(stored.Format(), read->Format());
}

TEST(TestVideoInfoScannerWalk, ARecordWithoutItsTimeKeepsNone)
{
  const std::optional<FolderRecord> read{FolderRecord::Parse("2|abc|?|0123|")};

  ASSERT_TRUE(read);
  EXPECT_FALSE(read->mtime);
  EXPECT_FALSE(read->hasSubfolders);
  EXPECT_EQ("2|abc|?|0123|", read->Format());
}

TEST(TestVideoInfoScannerWalk, AnythingButARecordIsNone)
{
  EXPECT_FALSE(FolderRecord::Parse(""));
  EXPECT_FALSE(FolderRecord::Parse("0123456789abcdef0123456789abcdef"));
  EXPECT_FALSE(FolderRecord::Parse("1|abc|1793970048|0123|"));
  EXPECT_FALSE(FolderRecord::Parse("2|abc|1793970048|0123"));
  EXPECT_FALSE(FolderRecord::Parse("2|abc|x179|0123|"));
}

TEST(TestVideoInfoScannerWalk, AFolderIsUnchangedUnlistedOnlyByItsKnownTimeAndSettings)
{
  const FolderRecord record{.cfg = "abc", .mtime = 100, .digest = "0123"};

  EXPECT_TRUE(record.UnchangedUnlisted("abc", 100, true));
  EXPECT_FALSE(record.UnchangedUnlisted("abc", 101, true));
  EXPECT_FALSE(record.UnchangedUnlisted("abd", 100, true));
  EXPECT_FALSE(record.UnchangedUnlisted("abc", std::nullopt, true));
  // A record without its time, as one whose time couldn't be read, is listed again
  FolderRecord withoutTime{record};
  withoutTime.mtime.reset();
  EXPECT_FALSE(withoutTime.UnchangedUnlisted("abc", std::nullopt, true));
  // Without the fast hash, the time doesn't stand for what the folder holds
  EXPECT_FALSE(record.UnchangedUnlisted("abc", 100, false));

  FolderRecord withSubfolders{record};
  withSubfolders.hasSubfolders = true;
  EXPECT_FALSE(withSubfolders.UnchangedUnlisted("abc", 100, true));
}

TEST(TestVideoInfoScannerWalk, AListingIsUnchangedByItsDigestAndSettings)
{
  const FolderRecord record{.cfg = "abc", .mtime = 100, .digest = "0123"};

  EXPECT_TRUE(record.UnchangedListing("abc", "0123"));
  EXPECT_FALSE(record.UnchangedListing("abc", "0124"));
  EXPECT_FALSE(record.UnchangedListing("abd", "0123"));
  EXPECT_FALSE(FolderRecord{.cfg = "abc"}.UnchangedListing("abc", ""));
}

// As the RAR add-on tells them, leaving them out of a listing as it lists a set from its first volume.
// GetItems() doesn't take them for archives that couldn't be read; a test build has no RAR add-on to
// leave them out.
TEST(TestVideoInfoScannerWalk, ARarSetsLaterVolumesAreToldByTheirNames)
{
  for (const char* const path :
       {"smb://host/Show/Show.part2.rar", "smb://host/Show/Show.part02.rar",
        "smb://host/Show/Show.part10.rar"})
    EXPECT_TRUE(IsLaterRarVolume(path)) << path;
  for (const char* const path :
       {"smb://host/Show/Show.part1.rar", "smb://host/Show/Show.part01.rar",
        "smb://host/Show/Show.rar", "smb://host/Show/Show.part2.zip",
        "smb://host/Show/Show.partb.rar", "smb://host/Show/Show part2.rar",
        "smb://host/Show.part2.rar/Show.rar", "smb://host/Show/SHOW.PART3.RAR",
        "smb://host/Films/Kill.Bill.Part2.rar"})
    EXPECT_FALSE(IsLaterRarVolume(path)) << path;
}

namespace
{
class TestDirectorySnapshot : public ::testing::Test
{
protected:
  void SetUp() override
  {
    XFILE::CDirectory::RemoveRecursive(m_folder);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_folder));
  }

  void TearDown() override { XFILE::CDirectory::RemoveRecursive(m_folder); }

  static std::string File(const std::string& folder, const std::string& name)
  {
    const std::string path{URIUtils::AddFileToFolder(folder, name)};
    XFILE::CFile file;
    EXPECT_TRUE(file.OpenForWrite(path, true));
    file.Close();
    return path;
  }

  static std::string Folder(const std::string& parent, const std::string& name)
  {
    std::string folder{URIUtils::AddFileToFolder(parent, name)};
    URIUtils::AddSlashAtEnd(folder);
    EXPECT_TRUE(XFILE::CDirectory::Create(folder));
    return folder;
  }

  //! \brief A listing of items put in the directory cache, as the file system can't give them all
  std::shared_ptr<const CDirectorySnapshot> TakeFromCache(const CFileItemList& items,
                                                          bool showHidden = false) const
  {
    g_directoryCache.SetDirectory(CURL{m_folder}, items, XFILE::CacheType::ALWAYS);
    auto snapshot{CDirectorySnapshot::Take(m_folder, showHidden)};
    g_directoryCache.ClearDirectory(CURL{m_folder});
    return snapshot;
  }

  //! \brief A listing from the directory cache of a Film.mkv in each of \p folders, as a multipath
  //! lists them
  std::shared_ptr<const CDirectorySnapshot> TakeFilms(const std::vector<std::string>& folders) const
  {
    CFileItemList items;
    for (const std::string& folder : folders)
      items.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(m_folder, folder, "Film.mkv"),
                                            false));
    return TakeFromCache(items);
  }

  const std::string m_folder{
      CSpecialProtocol::TranslatePath("special://temp/TestDirectorySnapshot/")};
};
} // namespace

// Hidden files are entries too, as .nomedia is
TEST_F(TestDirectorySnapshot, EveryEntryIsInTheListing)
{
  File(m_folder, "Film.mkv");
  File(m_folder, ".nomedia");
  Folder(m_folder, "Extras");

  const auto snapshot{CDirectorySnapshot::Take(m_folder, false)};

  ASSERT_TRUE(snapshot);
  EXPECT_EQ(3U, snapshot->Entries().size());
  EXPECT_TRUE(snapshot->HasNoMedia());
  EXPECT_TRUE(snapshot->Find("extras", true));
  EXPECT_FALSE(snapshot->Find("extras", false));
  EXPECT_FALSE(snapshot->Find("Other.mkv", false));
  EXPECT_TRUE(snapshot->GetDiscPath().empty());
}

// As CInfoScanner::HasNoMedia() finds it, which a folder of the name isn't, nor another case of the
// name where the file system tells names of different cases apart
TEST_F(TestDirectorySnapshot, OnlyAFileNamedNomediaHoldsNoMedia)
{
  Folder(m_folder, ".nomedia");
  const std::string other{Folder(m_folder, "Other")};
  File(other, ".NOMEDIA");

  const auto folder{CDirectorySnapshot::Take(m_folder, false)};
  const auto otherFolder{CDirectorySnapshot::Take(other, false)};
  ASSERT_TRUE(folder && otherFolder);
  EXPECT_FALSE(folder->HasNoMedia());
  EXPECT_EQ(XFILE::CFile::Exists(URIUtils::AddFileToFolder(other, ".nomedia"), false),
            otherFolder->HasNoMedia());
}

TEST_F(TestDirectorySnapshot, TheSameListingHasTheSameDigestAndAnotherAnother)
{
  File(m_folder, "Film.mkv");
  const auto first{CDirectorySnapshot::Take(m_folder, false)};
  const auto again{CDirectorySnapshot::Take(m_folder, false)};
  File(m_folder, "Film.nfo");
  const auto changed{CDirectorySnapshot::Take(m_folder, false)};

  ASSERT_TRUE(first && again && changed);
  EXPECT_EQ(first->Digest(), again->Digest());
  EXPECT_NE(first->Digest(), changed->Digest());
}

TEST_F(TestDirectorySnapshot, WhetherAnEntryIsHiddenIsPartOfTheDigest)
{
  // Listed from the directory cache, as the file system's attribute can't be set everywhere
  const auto take{[this](bool hidden)
                  {
                    CFileItemList items;
                    items.Add(std::make_shared<CFileItem>(
                        URIUtils::AddFileToFolder(m_folder, "Film.mkv"), false));
                    items[0]->SetProperty("file:hidden", hidden);
                    return TakeFromCache(items);
                  }};

  const auto hidden{take(true)};
  const auto shown{take(false)};

  ASSERT_TRUE(hidden && shown);
  ASSERT_TRUE(hidden->Find("Film.mkv", false));
  EXPECT_TRUE(hidden->Find("Film.mkv", false)->hidden);
  EXPECT_NE(hidden->Digest(), shown->Digest());
}

// Two entries of one name, as a multipath lists them, give the same digest in either order
TEST_F(TestDirectorySnapshot, EntriesOfOneNameGiveTheSameDigestInEitherOrder)
{
  const auto inOrder{TakeFilms({"First", "Second"})};
  const auto reversed{TakeFilms({"Second", "First"})};

  ASSERT_TRUE(inOrder && reversed);
  ASSERT_EQ(2U, inOrder->Entries().size());
  EXPECT_EQ(inOrder->Digest(), reversed->Digest());
}

// A multipath can move a file between its folders, keeping its name, size and time
TEST_F(TestDirectorySnapshot, AnEntryMovedToAnotherFolderOfAMultipathChangesTheDigest)
{
  const auto first{TakeFilms({"First"})};
  const auto second{TakeFilms({"Second"})};

  ASSERT_TRUE(first && second);
  EXPECT_NE(first->Digest(), second->Digest());
}

TEST_F(TestDirectorySnapshot, ItsItemsAreThoseOfTheMask)
{
  File(m_folder, "Film.mkv");
  File(m_folder, "Film.nfo");
  File(m_folder, ".nomedia");
  Folder(m_folder, "Extras");

  const auto snapshot{CDirectorySnapshot::Take(m_folder, false)};
  ASSERT_TRUE(snapshot);
  CFileItemList items;
  snapshot->GetItems(items, ".mkv", false);

  // The video and the folder; neither the nfo nor the hidden file
  EXPECT_EQ(2, items.Size());
  EXPECT_EQ(m_folder, items.GetPath());
}

// The items of a path substituted by another are those of the mask as the directory of the other
// filters them (a UPnP one allows any), as CDirectory::GetDirectory() gives them
TEST_F(TestDirectorySnapshot, TheItemsOfASubstitutedPathAreThoseOfTheMask)
{
  File(m_folder, "Film.mkv");
  File(m_folder, "Film.nfo");
  const std::string path{"substituted://host/Films/"};
  auto& substitutions{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_pathSubstitutions};
  substitutions.emplace_back(path, m_folder);
  const auto snapshot{CDirectorySnapshot::Take(path, false)};
  CFileItemList items;
  if (snapshot)
    snapshot->GetItems(items, ".mkv", false);
  substitutions.pop_back();

  ASSERT_TRUE(snapshot);
  ASSERT_EQ(1, items.Size());
  EXPECT_EQ("Film.mkv", URIUtils::GetFileName(items[0]->GetPath()));
}

TEST_F(TestDirectorySnapshot, AHiddenEntryIsAnItemOnlyWhereHiddenFilesAreShown)
{
  // Listed from the directory cache, as the file system's attribute can't be set everywhere
  CFileItemList listed;
  listed.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(m_folder, "Film.mkv"), false));
  listed[0]->SetProperty("file:hidden", true);
  const auto hidden{TakeFromCache(listed, false)};
  const auto shown{TakeFromCache(listed, true)};
  ASSERT_TRUE(hidden && shown);

  CFileItemList items;
  hidden->GetItems(items, ".mkv", false);
  EXPECT_TRUE(items.IsEmpty());
  shown->GetItems(items, ".mkv", false);
  EXPECT_EQ(1, items.Size());
}

namespace
{
//! A disc structure file, in a folder of the disc's, or in the folder holding the disc
class TestDirectorySnapshotDisc
  : public TestDirectorySnapshot,
    public ::testing::WithParamInterface<std::pair<std::string, std::string>>
{
public:
  static std::vector<std::pair<std::string, std::string>> Files()
  {
    return {
        {"VIDEO_TS", "VIDEO_TS.IFO"},
        {"", "video_ts.ifo"},
#ifdef HAVE_LIBBLURAY
        {"BDMV", "index.bdmv"},
#endif
    };
  }
};
} // namespace

// As the file system matches names, which may take another case for the same name
TEST_P(TestDirectorySnapshotDisc, ADiscIsFoundAsGetOpticalMediaPathFindsIt)
{
  const auto& [folder, file]{GetParam()};
  File(folder.empty() ? m_folder : Folder(m_folder, folder), file);

  const auto snapshot{CDirectorySnapshot::Take(m_folder, false)};
  ASSERT_TRUE(snapshot);
  // Asked as the scan asks it, while the directory cache holds the listing, which matches names by
  // case where the file system may not
  const std::string disc{snapshot->GetDiscPath()};
  // As Stack() finds it in a folder it hasn't listed
  g_directoryCache.ClearDirectory(CURL{m_folder});
  EXPECT_EQ(KODI::VIDEO::UTILS::GetOpticalMediaPath(CFileItem{m_folder, true}), disc);
}

INSTANTIATE_TEST_SUITE_P(TestDirectorySnapshot,
                         TestDirectorySnapshotDisc,
                         ::testing::ValuesIn(TestDirectorySnapshotDisc::Files()));

#ifdef HAVE_LIBBLURAY

// A disc's file is found by its own name, though a folder of the name in another case is listed
// beside it, as a file system telling cases apart may hold both
TEST_F(TestDirectorySnapshot, ADiscsFileIsFoundBesideAFolderOfItsNameInAnotherCase)
{
  const std::string index{File(m_folder, "index.bdmv")};
  // Where the file system doesn't tell the cases apart, no folder is made, though Windows says the
  // name is there already
  const std::string folder{URIUtils::AddFileToFolder(m_folder, "Index.bdmv")};
  if (!XFILE::CDirectory::Create(folder) || !XFILE::CDirectory::Exists(folder, false))
    GTEST_SKIP() << "the file system doesn't tell the names' cases apart";

  const auto snapshot{CDirectorySnapshot::Take(m_folder, false)};
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(2U, snapshot->Entries().size());
  EXPECT_EQ(index, snapshot->GetDiscPath());
}
#endif

TEST(TestVideoInfoScannerWalk, ProgressRunsOnceOverASource)
{
  CScanProgress progress;
  progress.Start({"smb://host/Movies/"}, "smb://host/Movies/");
  progress.Found(3);
  EXPECT_FLOAT_EQ(0.f, progress.Percentage());

  progress.Finished();
  EXPECT_FLOAT_EQ(25.f, progress.Percentage());

  // Folders found make the whole larger, which holds the bar where it is
  progress.Found(4);
  EXPECT_FLOAT_EQ(25.f, progress.Percentage());

  progress.Finished(3);
  EXPECT_FLOAT_EQ(50.f, progress.Percentage());
  EXPECT_FLOAT_EQ(56.25f, progress.Percentage(0.5f));

  progress.Finished(4);
  EXPECT_FLOAT_EQ(100.f, progress.Percentage());
}

// A file listed without its stat has the time the listing reports, but not a folder, whose time
// decides whether it is listed again
TEST_F(TestDirectorySnapshot, AFileListedWithoutItsStatHasTheTimeTheListingReports)
{
  CFileItemList items;
  for (const auto& [name, folder] :
       {std::pair{"Film.mkv", false}, std::pair{"Stat.mkv", false}, std::pair{"Folder/", true}})
  {
    items.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(m_folder, name), folder));
    items[items.Size() - 1]->SetDateTime(time_t{1793970048});
  }
  items[1]->SetProperty(XFILE::DIR_PROPERTY_STAT_MTIME, int64_t{100});

  const auto snapshot{TakeFromCache(items)};

  ASSERT_TRUE(snapshot);
  const DirectoryEntry* const film{snapshot->Find("Film.mkv", false)};
  const DirectoryEntry* const stat{snapshot->Find("Stat.mkv", false)};
  const DirectoryEntry* const folder{snapshot->Find("Folder", true)};
  ASSERT_TRUE(film && stat && folder);
  EXPECT_EQ(items[0]->GetDateTime().GetAsSecondsSinceEpoch(), film->mtime);
  EXPECT_EQ(100, stat->mtime);
  EXPECT_FALSE(folder->mtime);
}

TEST(TestVideoInfoScannerWalk, EachSourceHasABarOfItsOwn)
{
  CScanProgress progress;
  progress.Start({"smb://host/Films/", "smb://host/Movies/"}, "smb://host/Films/");
  progress.Found(99);
  progress.Finished(100);
  EXPECT_FLOAT_EQ(100.f, progress.Percentage());

  // The next source starts again, its folders found as it is listed
  progress.Start({"smb://host/Movies/"}, "smb://host/Movies/");
  EXPECT_FLOAT_EQ(0.f, progress.Percentage());
  progress.Found(9);
  progress.Finished(5);
  EXPECT_FLOAT_EQ(50.f, progress.Percentage());
  progress.Finished(5);
  EXPECT_FLOAT_EQ(100.f, progress.Percentage());
}

TEST(TestVideoInfoScannerWalk, TheFoldersBelowASourceTheScanWasAskedToScanAreKnown)
{
  CScanProgress progress;
  // A source of the library, rescanned with the folders of it the library holds
  progress.Start({"smb://host/Movies/", "smb://host/Movies/A/", "smb://host/Movies/B/",
                  "smb://host/Movies/B/Disc 1/", "smb://host/TV/"},
                 "smb://host/Movies/");
  progress.Finished(2);
  EXPECT_FLOAT_EQ(50.f, progress.Percentage());
  progress.Finished(2);
  EXPECT_FLOAT_EQ(100.f, progress.Percentage());
}

// The rows stored in a transaction rolled back are forgotten, so that the table has the folders as
// the database has them
TEST(TestVideoInfoScannerWalk, TheRecordsStoredInATransactionRolledBackAreForgotten)
{
  const DatabaseSettings settings{TestDatabaseSettings()};
  const std::string name{"TestVideoInfoScannerWalkRecords"};
  XFILE::CFile::Delete(settings.host + name + ".db");
  CVideoDatabase db;
  ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED, db.Connect(name, settings, true));
  const std::string source{"smb://host/TV/"};
  ASSERT_GT(db.AddPath(source), 0);
  const std::string show{source + "Show/"};
  const std::string season{show + "Season 1/"};
  const FolderRecord record{.cfg = "cfg", .mtime = 1, .digest = "digest"};
  CScanPathTable table{db};
  table.Load(source);

  ASSERT_TRUE(db.BeginTransaction());
  {
    const CScanPathTable::CStoring storing{table};
    table.Store(season, record);
    ASSERT_GT(table.PathId(season), 0);
    db.RollbackTransaction();
  }

  EXPECT_EQ(-1, table.PathId(season));
  EXPECT_EQ(-1, table.PathId(show));
  EXPECT_FALSE(table.Record(season));

  // Stored again, each folder is added again, linked to the folder holding it
  ASSERT_TRUE(db.BeginTransaction());
  {
    CScanPathTable::CStoring storing{table};
    table.Store(season, record);
    ASSERT_TRUE(db.CommitTransaction());
    storing.Keep();
  }
  EXPECT_EQ(db.GetPathId(season), table.PathId(season));
  EXPECT_GT(table.PathId(show), 0);
  EXPECT_EQ(table.PathId(show),
            db.GetSingleValueInt(
                db.PrepareSQL("SELECT idParentPath FROM path WHERE strPath='%s'", season.c_str())));
  ASSERT_TRUE(table.Record(season));
  EXPECT_EQ("digest", table.Record(season)->digest);

  db.Close();
  XFILE::CFile::Delete(settings.host + name + ".db");
}

TEST(TestVideoInfoScannerWalk, AFolderLeftOutTakesNoShareOfTheBar)
{
  CScanProgress progress;
  progress.Start({"smb://host/Collections/"}, "smb://host/Collections/");
  progress.Found();
  progress.LeaveOut();
  EXPECT_FLOAT_EQ(50.f, progress.Percentage(0.5f));

  progress.Finished();
  EXPECT_FLOAT_EQ(100.f, progress.Percentage());
}
