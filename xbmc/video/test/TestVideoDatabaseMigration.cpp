/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "dbwrappers/dataset.h"
#include "dbwrappers/test/DatabaseTestUtils.h"
#include "filesystem/File.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "video/Bookmark.h"
#include "video/VideoDatabase.h"
#include "video/VideoDatabaseMigration.h"
#include "video/VideoManagerTypes.h"

#include <algorithm>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr int ASSET_VERSION{1};
constexpr int ASSET_EXTRA{2};
constexpr int OWNER_SYSTEM{0};
constexpr int OWNER_USER{2};

constexpr int SYSTEM_VERSION_TYPE{VIDEO_VERSION_ID_DEFAULT + 2};
constexpr int SYSTEM_EXTRAS_TYPE{VIDEO_EXTRA_ID_BEGIN + 1};
constexpr int SHARED_TYPE{50000}; // user type used by versions and an extra, flagged as extras
constexpr int QUALITY_TYPE{50001}; // user type used only by versions, flagged as extras
constexpr int EXTRAS_TYPE{50002}; // user type used only by extras

//! The steps are for UpdateTables() only, the tests call them directly.
class CRepairableDatabase : public CVideoDatabase
{
public:
  void RepairAssetTypes(int fromVersion)
  {
    KODI::DATABASE::MIGRATION::RepairVideoAssetTypesV154(*this, *m_pDS, *m_pDS2, fromVersion);
  }

  void StoreStreamLanguagesAsTags()
  {
    KODI::DATABASE::MIGRATION::StoreStreamLanguagesAsTagsV157(*this, *m_pDS, *m_pDS2);
  }
};

/*!
 * Upgrades from schema < 131 by Kodi 22 builds turned versions and their types into extras
 * (https://github.com/xbmc/xbmc/issues/29918). The tests damage a database the same way and
 * repair it.
 */
class TestVideoDatabaseMigration : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_name = StringUtils::Format("TestVideoDatabaseMigration{}",
                                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
    XFILE::CFile::Delete(m_settings.host + m_name + ".db");
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED, m_db.Connect(m_name, m_settings, true));
    ASSERT_TRUE(m_db.ExecuteQuery("INSERT INTO path (idPath, strPath) VALUES (1, '/movies/')"));

    // The steps flagged every system type of versions as extras
    ASSERT_TRUE(m_db.ExecuteQuery(StringUtils::Format(
        "UPDATE videoversiontype SET itemType = {} WHERE owner = {}", ASSET_EXTRA, OWNER_SYSTEM)));
  }

  void TearDown() override
  {
    m_db.Close();
    XFILE::CFile::Delete(m_settings.host + m_name + ".db");
  }

  void AddMovie(int idMovie, int idFile, int itemType, int idType)
  {
    ASSERT_TRUE(m_db.ExecuteQuery(
        StringUtils::Format("INSERT INTO movie (idMovie, idFile, c00) VALUES ({}, {}, 'Movie {}')",
                            idMovie, idFile, idMovie)));
    AddAsset(idMovie, idFile, itemType, idType, true);
  }

  //! \param isDefault whether the asset is on the movie's own file, as the upgrade to 159 sets it
  void AddAsset(int idMovie, int idFile, int itemType, int idType, bool isDefault = false)
  {
    ASSERT_TRUE(m_db.ExecuteQuery(StringUtils::Format(
        "INSERT INTO files (idFile, idPath, strFilename) VALUES ({}, 1, 'file{}.mkv')", idFile,
        idFile)));
    ASSERT_TRUE(m_db.ExecuteQuery(StringUtils::Format(
        "INSERT INTO videoversion (idFile, idMedia, media_type, itemType, idType, filePath, "
        "isDefault) VALUES ({}, {}, 'movie', {}, {}, '', {})",
        idFile, idMovie, itemType, idType, isDefault ? 1 : 0)));
  }

  void AddUserType(int id, const std::string& name)
  {
    ASSERT_TRUE(m_db.ExecuteQuery(StringUtils::Format(
        "INSERT INTO videoversiontype (id, name, owner, itemType) VALUES ({}, '{}', {}, {})", id,
        name, OWNER_USER, ASSET_EXTRA)));
  }

  int AssetItemType(int idFile)
  {
    return m_db.GetSingleValueInt(
        StringUtils::Format("SELECT itemType FROM videoversion WHERE idFile = {}", idFile));
  }

  int AssetTypeId(int idFile)
  {
    return m_db.GetSingleValueInt(
        StringUtils::Format("SELECT idType FROM videoversion WHERE idFile = {}", idFile));
  }

  int TypeItemType(int idType)
  {
    return m_db.GetSingleValueInt(
        StringUtils::Format("SELECT itemType FROM videoversiontype WHERE id = {}", idType));
  }

  int TypeOwner(int idType)
  {
    return m_db.GetSingleValueInt(
        StringUtils::Format("SELECT owner FROM videoversiontype WHERE id = {}", idType));
  }

  //! Every asset has a type of its own item type, so movie_view lists it
  void ExpectEveryAssetMatchesItsType()
  {
    EXPECT_EQ(0, m_db.GetSingleValueInt("SELECT count(*) FROM videoversion vv "
                                        "LEFT JOIN videoversiontype vvt "
                                        "  ON vvt.id = vv.idType AND vvt.itemType = vv.itemType "
                                        "WHERE vvt.id IS NULL"));
  }

  //! System types are types of versions, except the system types of extras
  void ExpectTheSystemTypesKeepTheirItemType()
  {
    EXPECT_EQ(0, m_db.GetSingleValueInt(StringUtils::Format(
                     "SELECT count(*) FROM videoversiontype WHERE owner = {} AND itemType <> {} "
                     "AND id NOT BETWEEN {} AND {}",
                     OWNER_SYSTEM, ASSET_VERSION, VIDEO_EXTRA_ID_BEGIN, VIDEO_EXTRA_ID_END)));
    EXPECT_LT(0, m_db.GetSingleValueInt(StringUtils::Format(
                     "SELECT count(*) FROM videoversiontype WHERE id BETWEEN {} AND {}",
                     VIDEO_EXTRA_ID_BEGIN, VIDEO_EXTRA_ID_END)));
    EXPECT_EQ(0, m_db.GetSingleValueInt(StringUtils::Format(
                     "SELECT count(*) FROM videoversiontype WHERE id BETWEEN {} AND {} "
                     "AND (owner <> {} OR itemType <> {})",
                     VIDEO_EXTRA_ID_BEGIN, VIDEO_EXTRA_ID_END, OWNER_SYSTEM, ASSET_EXTRA)));
  }

  //! The assets of a database upgraded by Kodi 22 from 123 to 130, or damaged before 134
  void AddDamagedAssets()
  {
    AddUserType(SHARED_TYPE, "Shared");
    AddUserType(QUALITY_TYPE, "Quality");
    AddUserType(EXTRAS_TYPE, "My extras");

    // Upgraded from < v123: the default version became an extra
    AddMovie(1, 100, ASSET_EXTRA, VIDEO_VERSION_ID_DEFAULT);
    // Default version, alternate version and extra sharing a type
    AddMovie(2, 200, ASSET_VERSION, SHARED_TYPE);
    AddAsset(2, 201, ASSET_VERSION, SHARED_TYPE);
    AddAsset(2, 202, ASSET_EXTRA, SHARED_TYPE);
    // Alternate version on a type only versions use; extras on a system type of versions, a user
    // type of extras and a system type of extras
    AddMovie(3, 300, ASSET_VERSION, VIDEO_VERSION_ID_DEFAULT);
    AddAsset(3, 301, ASSET_VERSION, QUALITY_TYPE);
    AddAsset(3, 302, ASSET_EXTRA, SYSTEM_VERSION_TYPE);
    AddAsset(3, 303, ASSET_EXTRA, EXTRAS_TYPE);
    AddAsset(3, 304, ASSET_EXTRA, SYSTEM_EXTRAS_TYPE);
  }

  void ExpectTheDamagedAssetsAreRepaired()
  {
    EXPECT_EQ(3,
              m_db.GetSingleValueInt("SELECT count(*) FROM movie_view WHERE isDefaultVersion = 1"));
    ExpectEveryAssetMatchesItsType();
    ExpectTheSystemTypesKeepTheirItemType();

    EXPECT_EQ(ASSET_VERSION, AssetItemType(100));

    // The shared type is kept by the versions; the extra gets an extras type of the same name
    EXPECT_EQ(ASSET_VERSION, TypeItemType(SHARED_TYPE));
    EXPECT_EQ(SHARED_TYPE, AssetTypeId(200));
    EXPECT_EQ(SHARED_TYPE, AssetTypeId(201));
    const int sharedExtrasType{AssetTypeId(202)};
    EXPECT_NE(SHARED_TYPE, sharedExtrasType);
    EXPECT_EQ(ASSET_EXTRA, TypeItemType(sharedExtrasType));
    EXPECT_EQ("Shared", m_db.GetSingleValue(StringUtils::Format(
                            "SELECT name FROM videoversiontype WHERE id = {}", sharedExtrasType)));

    EXPECT_EQ(ASSET_VERSION, TypeItemType(QUALITY_TYPE));
    EXPECT_EQ(QUALITY_TYPE, AssetTypeId(301));

    const int systemCopyType{AssetTypeId(302)};
    EXPECT_EQ(OWNER_USER, TypeOwner(systemCopyType));
    EXPECT_EQ(ASSET_EXTRA, TypeItemType(systemCopyType));

    EXPECT_EQ(EXTRAS_TYPE, AssetTypeId(303));
    EXPECT_EQ(ASSET_EXTRA, TypeItemType(EXTRAS_TYPE));

    EXPECT_EQ(SYSTEM_EXTRAS_TYPE, AssetTypeId(304));
  }

  const DatabaseSettings m_settings{TestDatabaseSettings()};
  std::string m_name;
  CRepairableDatabase m_db;
};
} // unnamed namespace

TEST_F(TestVideoDatabaseMigration, AnUpgradeFromBefore123GetsItsVersionsBack)
{
  AddMovie(1, 100, ASSET_EXTRA, VIDEO_VERSION_ID_DEFAULT);
  AddMovie(2, 200, ASSET_EXTRA, VIDEO_VERSION_ID_DEFAULT);

  m_db.RepairAssetTypes(121);

  EXPECT_EQ(2,
            m_db.GetSingleValueInt("SELECT count(*) FROM movie_view WHERE isDefaultVersion = 1"));
  EXPECT_EQ(ASSET_VERSION, AssetItemType(100));
  EXPECT_EQ(ASSET_VERSION, AssetItemType(200));
  ExpectEveryAssetMatchesItsType();
  ExpectTheSystemTypesKeepTheirItemType();
}

TEST_F(TestVideoDatabaseMigration, AnUpgradeFrom123To130IsRepaired)
{
  AddDamagedAssets();

  m_db.RepairAssetTypes(125);

  ExpectTheDamagedAssetsAreRepaired();
}

TEST_F(TestVideoDatabaseMigration, DamageFromAnEarlierUpgradeIsRepaired)
{
  AddDamagedAssets();

  m_db.RepairAssetTypes(153);

  ExpectTheDamagedAssetsAreRepaired();
}

TEST_F(TestVideoDatabaseMigration, AnUpgradeFrom131To133IsLeftAlone)
{
  AddDamagedAssets();

  m_db.RepairAssetTypes(132);

  EXPECT_EQ(ASSET_EXTRA, AssetItemType(100));
  EXPECT_EQ(ASSET_EXTRA, TypeItemType(VIDEO_VERSION_ID_DEFAULT));
  EXPECT_EQ(SHARED_TYPE, AssetTypeId(202));
}

TEST_F(TestVideoDatabaseMigration, StreamLanguagesAreRewrittenAsTags)
{
  const auto addStream =
      [this](int id, int type, const std::string& column, const std::string& language)
  {
    ASSERT_TRUE(m_db.ExecuteQuery(StringUtils::Format(
        "INSERT INTO streamdetails (idFile, iStreamType, {}) VALUES ({}, {}, '{}')", column, id,
        type, language)));
  };
  addStream(1, 0, "strVideoLanguage", "eng");
  addStream(2, 1, "strAudioLanguage", "por");
  addStream(3, 1, "strAudioLanguage", "chi");
  addStream(4, 2, "strSubtitleLanguage", "ger");
  // Neither has an ISO 639-1 code, and both are already the tag
  addStream(5, 2, "strSubtitleLanguage", "und");
  addStream(6, 1, "strAudioLanguage", "rue");
  addStream(7, 1, "strAudioLanguage", "");

  m_db.StoreStreamLanguagesAsTags();

  const auto language = [this](int id, const std::string& column)
  {
    return m_db.GetSingleValue(
        StringUtils::Format("SELECT {} FROM streamdetails WHERE idFile = {}", column, id));
  };
  EXPECT_EQ("en", language(1, "strVideoLanguage"));
  EXPECT_EQ("pt", language(2, "strAudioLanguage"));
  EXPECT_EQ("zh", language(3, "strAudioLanguage"));
  EXPECT_EQ("de", language(4, "strSubtitleLanguage"));
  EXPECT_EQ("und", language(5, "strSubtitleLanguage"));
  EXPECT_EQ("rue", language(6, "strAudioLanguage"));
  EXPECT_EQ("", language(7, "strAudioLanguage"));
}

namespace
{
/*!
 * \brief Upgrades the test database named \p baseName as Kodi does at startup: points the video
 * database settings at it and reinitialises CDatabaseManager, then puts both back.
 * \return whether the database manager initialised
 */
bool UpgradeThroughManager(const std::string& baseName)
{
  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  DatabaseSettings& target{advancedSettings->m_databaseVideo};
  const DatabaseSettings restore{target};

  const DatabaseSettings test{TestDatabaseSettings()};
  target.type = test.type;
  target.host = test.host;
  target.name = baseName;

  CDatabaseManager& manager{CServiceBroker::GetDatabaseManager()};
  manager.Deinitialize();
  const bool initialized{manager.Initialize()};

  target = restore;
  manager.Deinitialize();

  return initialized;
}

//! \brief An upgraded video database, read row by row.
class CUpgradedDatabase : public CVideoDatabase
{
public:
  //! The schema the upgrade ends at, which CVideoDatabase does not make public
  using CDatabase::GetSchemaVersion;

  //! \brief The rows \p sql returns, sorted, one per line, with their fields separated by '|'.
  std::string Rows(const std::string& sql)
  {
    std::vector<std::string> rows;
    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      std::string row;
      for (int i = 0; i < m_pDS->fieldCount(); ++i)
      {
        if (i > 0)
          row += '|';
        row += m_pDS->fv(i).get_isNull() ? "NULL" : m_pDS->fv(i).get_asString();
      }
      rows.emplace_back(std::move(row));
      m_pDS->next();
    }
    m_pDS->close();
    std::ranges::sort(rows);
    return StringUtils::Join(rows, "\n");
  }
};

const std::string ROOT{"/test/migration/"};

//! \brief The library of the upgrade tests, at the paths Kodi stores.
struct LibraryPaths
{
  const std::string tv{ROOT + "tv/"};
  const std::string image{ROOT + "Film.iso"};
  const std::string playlist800{URIUtils::GetBlurayPlaylistPath(image, 800)};
  const std::string playlist801{URIUtils::GetBlurayPlaylistPath(image, 801)};
  const std::string playlist805{URIUtils::GetBlurayPlaylistPath(image, 805)};
  const std::string archive{tv + "Show.rar"};
  const std::string member3{URIUtils::CreateArchivePath("rar", CURL(archive), "S01E03.mkv").Get()};
  const std::string member4{URIUtils::CreateArchivePath("rar", CURL(archive), "S01E04.mkv").Get()};
  const std::string member56{
      URIUtils::CreateArchivePath("rar", CURL(archive), "S01E05E06.mkv").Get()};
  const std::string stack{"stack://" + ROOT + "Part1.avi , " + ROOT + "Part2.avi"};
};

std::string FolderOf(const std::string& path)
{
  return path.substr(0, path.rfind('/') + 1);
}

std::string NameOf(const std::string& path)
{
  return path.substr(path.rfind('/') + 1);
}

constexpr int EXTENDED_VERSION_TYPE{VIDEO_VERSION_ID_DEFAULT + 1};

/*!
 * \brief Restates the tables the 158 and 159 upgrades change as 157 defined them, over a database
 * Connect() built at the current schema, and adds the library the tests upgrade:
 * - S01E01E02.mkv holds episodes 1 and 2, with a resume point, an episode bookmark of episode 1,
 *   a chapter bookmark, stream details and settings;
 * - playlists 00800 and 00801 of Film.iso are the theatrical and extended versions of movie 1, and
 *   00805 was only played from the Files view, as was the image itself;
 * - Show.rar holds episode 3 (resume point), episode 4 (watched) and S01E05E06.mkv, which holds
 *   episodes 5 and 6 with settings and a chapter bookmark of its own;
 * - a stack is movie 2;
 * - Other.mkv is in no library, with two resume points.
 */
void Build157(CDatabase& db, const LibraryPaths& paths)
{
  db.DropAnalytics();

  constexpr int VERSION{static_cast<int>(VideoAssetType::VERSION)};
  constexpr int STANDARD{static_cast<int>(CBookmark::STANDARD)};
  constexpr int RESUME{static_cast<int>(CBookmark::RESUME)};
  constexpr int EPISODE{static_cast<int>(CBookmark::EPISODE)};

  std::vector<std::string> statements{
      "DROP TABLE videoversion",
      "DROP TABLE bookmark",
      "DROP TABLE streamdetails",
      "DROP TABLE settings",
      "CREATE TABLE videoversion (idFile INTEGER PRIMARY KEY, idMedia INTEGER, media_type TEXT, "
      "itemType INTEGER, idType INTEGER)",
      "CREATE TABLE bookmark ( idBookmark integer primary key, idFile integer, "
      "timeInSeconds double, totalTimeInSeconds double, thumbNailImage text, player text, "
      "playerState text, type integer)",
      "CREATE TABLE streamdetails (idFile integer, iStreamType integer, "
      "strVideoCodec text, fVideoAspect float, iVideoWidth integer, iVideoHeight integer, "
      "strAudioCodec text, iAudioChannels integer, strAudioLanguage text, "
      "strSubtitleLanguage text, iVideoDuration integer, strStereoMode text, "
      "strVideoLanguage text, strHdrType text, strHdrDetail text, iSource integer, iVersion "
      "integer, iFlags integer)",
      "CREATE TABLE settings ( idFile integer, Deinterlace bool,"
      "ViewMode integer, PixelRatio float, VerticalShift float, AudioStream "
      "integer, SubtitleStream integer,"
      "SubtitleDelay float, SubtitlesOn bool, Brightness float, Contrast float, Gamma float,"
      "VolumeAmplification float, AudioDelay float, ResumeTime integer,"
      "Sharpness float, NoiseReduction float, NonLinStretch bool, PostProcess bool,"
      "ScalingMethod integer, DeinterlaceMode integer, StereoMode integer, StereoInvert bool, "
      "VideoStream integer,"
      "TonemapMethod integer, TonemapParam float, Orientation integer, CenterMixLevel integer, "
      "Hue float, Saturation float,"
      "DeclaredAspect float, DeclaredOn text, DetectedWhenDeclared float)",
      "UPDATE version SET idVersion = 157",
  };

  const auto path = [&statements](int id, const std::string& path)
  {
    statements.emplace_back(
        StringUtils::Format("INSERT INTO path (idPath, strPath) VALUES ({}, '{}')", id, path));
  };
  path(1, ROOT);
  path(2, paths.tv);
  path(3, FolderOf(paths.playlist800));
  path(4, FolderOf(paths.member3));

  const auto file = [&statements](int id, int idPath, const std::string& name,
                                  const std::string& playCount, const std::string& lastPlayed)
  {
    statements.emplace_back(StringUtils::Format(
        "INSERT INTO files (idFile, idPath, strFilename, playCount, lastPlayed, dateAdded) "
        "VALUES ({}, {}, '{}', {}, {}, '2020-01-01 00:00:00')",
        id, idPath, name, playCount, lastPlayed));
  };
  file(2, 2, "S01E01E02.mkv", "1", "'2024-02-01 10:00:00'");
  file(3, 1, NameOf(paths.image), "NULL", "'2024-02-15 10:00:00'");
  file(4, 3, NameOf(paths.playlist800), "1", "'2024-03-01 10:00:00'");
  file(5, 3, NameOf(paths.playlist801), "NULL", "'2024-03-02 10:00:00'");
  file(6, 3, NameOf(paths.playlist805), "2", "'2024-03-03 10:00:00'");
  file(7, 4, NameOf(paths.member3), "NULL", "NULL");
  file(8, 4, NameOf(paths.member4), "1", "'2024-04-01 10:00:00'");
  file(9, 4, NameOf(paths.member56), "NULL", "NULL");
  file(10, 1, paths.stack, "NULL", "NULL");
  file(11, 1, "Other.mkv", "NULL", "NULL");

  statements.emplace_back("INSERT INTO movie (idMovie, idFile, c00) VALUES (1, 4, 'Film')");
  statements.emplace_back("INSERT INTO movie (idMovie, idFile, c00) VALUES (2, 10, 'Stacked')");
  // episode 1's episode bookmark is bookmark 3
  for (const auto& [idEpisode, idFile, bookmark] :
       std::vector<std::tuple<int, int, std::string>>{{1, 2, "'3'"},
                                                      {2, 2, "NULL"},
                                                      {3, 7, "NULL"},
                                                      {4, 8, "NULL"},
                                                      {5, 9, "NULL"},
                                                      {6, 9, "NULL"}})
    statements.emplace_back(
        StringUtils::Format("INSERT INTO episode (idEpisode, idFile, idShow, c12, c13, c17) "
                            "VALUES ({}, {}, 1, '1', '{}', {})",
                            idEpisode, idFile, idEpisode, bookmark));

  for (const auto& [idFile, idMovie, idType] :
       std::vector<std::tuple<int, int, int>>{{4, 1, VIDEO_VERSION_ID_DEFAULT},
                                              {5, 1, EXTENDED_VERSION_TYPE},
                                              {10, 2, VIDEO_VERSION_ID_DEFAULT}})
    statements.emplace_back(StringUtils::Format(
        "INSERT INTO videoversion (idFile, idMedia, media_type, itemType, idType) "
        "VALUES ({}, {}, 'movie', {}, {})",
        idFile, idMovie, VERSION, idType));

  for (const auto& [idBookmark, idFile, seconds, type] :
       std::vector<std::tuple<int, int, int, int>>{{1, 2, 1800, RESUME},
                                                   {2, 2, 300, STANDARD},
                                                   {3, 2, 0, EPISODE},
                                                   {5, 3, 3000, RESUME},
                                                   {6, 4, 1000, RESUME},
                                                   {7, 6, 600, RESUME},
                                                   {8, 7, 120, RESUME},
                                                   {9, 9, 50, STANDARD},
                                                   {11, 10, 900, RESUME},
                                                   {50, 11, 40, RESUME},
                                                   {51, 11, 45, RESUME}})
    statements.emplace_back(StringUtils::Format(
        "INSERT INTO bookmark (idBookmark, idFile, timeInSeconds, totalTimeInSeconds, "
        "playerState, type) VALUES ({}, {}, {}, 7200, 'state{}', {})",
        idBookmark, idFile, seconds, idBookmark, type));

  for (const auto& [idFile, duration] :
       std::vector<std::pair<int, int>>{{2, 3600}, {4, 7000}, {5, 7100}, {6, 600}, {7, 1300}})
    statements.emplace_back(StringUtils::Format(
        "INSERT INTO streamdetails (idFile, iStreamType, iVideoDuration) VALUES ({}, 0, {})",
        idFile, duration));

  for (const auto& [idFile, audio, subtitle] :
       std::vector<std::tuple<int, int, int>>{{2, 2, 0}, {4, 3, 0}, {6, 5, 0}, {9, 0, 2}})
    statements.emplace_back(StringUtils::Format(
        "INSERT INTO settings (idFile, AudioStream, SubtitleStream) VALUES ({}, {}, {})", idFile,
        audio, subtitle));

  statements.emplace_back("INSERT INTO stacktimes (idFile, times) VALUES (10, '1000,2000')");

  // Version art is keyed by the version's file; file 99 has no version
  for (const auto& [idFile, url] :
       std::vector<std::pair<int, std::string>>{{4, "theatrical"}, {5, "extended"}, {99, "orphan"}})
    statements.emplace_back(StringUtils::Format(
        "INSERT INTO art (media_id, media_type, type, url) VALUES ({}, 'videoversion', 'poster', "
        "'{}')",
        idFile, url));

  for (const auto& sql : statements)
    ASSERT_TRUE(db.ExecuteQuery(sql)) << sql;
}

//! \brief As MySQL leaves the 158 upgrade killed after it dropped the old version table, and
//! before it renamed the new one: MySQL commits every DDL statement.
void InterruptBeforeTheRename(CDatabase& db)
{
  for (const char* sql : {"CREATE TABLE videoversion_new "
                          "(idVersion INTEGER PRIMARY KEY, idFile INTEGER, idMedia INTEGER, "
                          "media_type TEXT, itemType INTEGER, idType INTEGER)",
                          "INSERT INTO videoversion_new (idFile, idMedia, media_type, itemType, "
                          "idType) SELECT idFile, idMedia, media_type, itemType, idType "
                          "FROM videoversion ORDER BY idFile",
                          "DROP TABLE videoversion"})
    ASSERT_TRUE(db.ExecuteQuery(sql)) << sql;
}

//! \brief As MySQL leaves the 158 upgrade killed before it added the last of its columns.
void InterruptBeforeTheLastColumn(CDatabase& db)
{
  ASSERT_NO_FATAL_FAILURE(InterruptBeforeTheRename(db));
  for (const char* sql : {"ALTER TABLE videoversion_new RENAME TO videoversion",
                          "ALTER TABLE bookmark ADD idVersion INTEGER",
                          "ALTER TABLE streamdetails ADD idVersion INTEGER"})
    ASSERT_TRUE(db.ExecuteQuery(sql)) << sql;
}

/*!
 * \brief Upgrades the library of Build157() from 157 through CDatabaseManager, as Kodi does at
 * startup.
 */
class TestVideoDatabaseUpgradeFrom157 : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_base = StringUtils::Format("TestVideoDatabaseUpgrade{}",
                                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
    RemoveDatabases(m_base);
    ASSERT_NO_FATAL_FAILURE(Create157(m_base));
  }

  void TearDown() override
  {
    m_db.Close();
    RemoveDatabases(m_base);
  }

  void RemoveDatabases(const std::string& base) const
  {
    for (const int version : {157, m_db.GetSchemaVersion()})
      XFILE::CFile::Delete(StringUtils::Format("{}{}{}.db", m_settings.host, base, version));
  }

  //! \brief Creates \p base at 157 with the library, then lets \p interrupt leave it as an
  //! interrupted upgrade would.
  void Create157(const std::string& base, void (*interrupt)(CDatabase&) = nullptr)
  {
    CVideoDatabase db;
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
              db.Connect(base + "157", m_settings, true));
    ASSERT_NO_FATAL_FAILURE(Build157(db, m_paths));
    if (interrupt)
      ASSERT_NO_FATAL_FAILURE(interrupt(db));
    db.Close();
  }

  //! \brief Upgrades \p base and opens the upgraded copy in \p db.
  void Upgrade(const std::string& base, CUpgradedDatabase& db) const
  {
    db.Close();
    ASSERT_TRUE(UpgradeThroughManager(base));
    ASSERT_EQ(
        CDatabase::ConnectionState::STATE_CONNECTED,
        db.Connect(StringUtils::Format("{}{}", base, db.GetSchemaVersion()), m_settings, false));
    ASSERT_EQ(db.GetSchemaVersion(), db.GetSingleValueInt("SELECT idVersion FROM version"));
  }

  void Upgrade() { Upgrade(m_base, m_db); }

  //! \brief Every table the upgrades change, row by row.
  static std::string Snapshot(CUpgradedDatabase& db)
  {
    std::string snapshot;
    for (const char* table : {"path", "files", "movie", "episode", "videoversion", "bookmark",
                              "streamdetails", "settings", "stacktimes", "art", "version"})
      snapshot += StringUtils::Format("{}:\n{}\n", table,
                                      db.Rows(StringUtils::Format("SELECT * FROM {}", table)));
    return snapshot;
  }

  int Int(const std::string& sql) const { return m_db.GetSingleValueInt(sql); }

  std::string Text(const std::string& sql) const { return m_db.GetSingleValue(sql); }

  //! \return the id of the files row of \p name in \p folder, 0 if there is none
  int FileId(const std::string& folder, const std::string& name) const
  {
    return Int(StringUtils::Format("SELECT idFile FROM files JOIN path ON path.idPath = "
                                   "files.idPath WHERE strPath = '{}' AND strFilename = '{}'",
                                   folder, name));
  }

  int FileId(const std::string& path) const { return FileId(FolderOf(path), NameOf(path)); }

  //! \return the id of the version of \p type of a media item, 0 if there is none
  int VersionId(const std::string& mediaType,
                int idMedia,
                int idType = VIDEO_VERSION_ID_DEFAULT) const
  {
    return Int(StringUtils::Format("SELECT idVersion FROM videoversion WHERE media_type = '{}' "
                                   "AND idMedia = {} AND idType = {}",
                                   mediaType, idMedia, idType));
  }

  std::string VersionText(const std::string& field, int idVersion) const
  {
    return Text(
        StringUtils::Format("SELECT {} FROM videoversion WHERE idVersion = {}", field, idVersion));
  }

  int VersionInt(const std::string& field, int idVersion) const
  {
    return Int(
        StringUtils::Format("SELECT {} FROM videoversion WHERE idVersion = {}", field, idVersion));
  }

  const DatabaseSettings m_settings{TestDatabaseSettings()};
  const LibraryPaths m_paths;
  std::string m_base;
  CUpgradedDatabase m_db;
};

constexpr int STANDARD{static_cast<int>(CBookmark::STANDARD)};
constexpr int RESUME{static_cast<int>(CBookmark::RESUME)};
} // unnamed namespace

//! A resume point of a file holding two episodes names a position in the file, not in either.
TEST_F(TestVideoDatabaseUpgradeFrom157, AMultiEpisodeFileLosesItsResumePointOnly)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int file{FileId(m_paths.tv, "S01E01E02.mkv")};
  const int episode1{VersionId("episode", 1)};
  const int episode2{VersionId("episode", 2)};
  ASSERT_EQ(2, file);
  ASSERT_GT(episode1, 0);
  ASSERT_GT(episode2, 0);

  EXPECT_EQ(0, Int(StringUtils::Format(
                   "SELECT count(*) FROM bookmark WHERE idFile = {} AND type = {}", file, RESUME)));
  EXPECT_EQ(episode1, Int("SELECT idVersion FROM bookmark WHERE idBookmark = 3"));

  // Each episode has the file's stream details, and the file keeps none of its own
  for (const int version : {episode1, episode2})
  {
    EXPECT_EQ(3600, Int(StringUtils::Format(
                        "SELECT iVideoDuration FROM streamdetails WHERE idVersion = {}", version)));
    EXPECT_EQ(1, VersionInt("playCount", version));
    EXPECT_EQ("2024-02-01 10:00:00", VersionText("lastPlayed", version));
    EXPECT_EQ(1, VersionInt("isDefault", version));
    EXPECT_EQ(file, VersionInt("idFile", version));
    EXPECT_EQ(1, Int(StringUtils::Format(
                     "SELECT count(*) FROM videoversion WHERE idVersion = {} AND filePath = ''",
                     version)));
  }
  EXPECT_EQ(
      0, Int(StringUtils::Format(
             "SELECT count(*) FROM streamdetails WHERE idFile = {} AND idVersion IS NULL", file)));

  // Both episodes played with the file's settings and chapter bookmark, and take a copy each; the
  // file keeps its own for when it is played as itself
  for (const int version : {episode1, episode2})
  {
    EXPECT_EQ(2, Int(StringUtils::Format(
                     "SELECT AudioStream FROM settings WHERE idFile = {} AND idVersion = {}", file,
                     version)));
    EXPECT_EQ(300, Int(StringUtils::Format("SELECT timeInSeconds FROM bookmark WHERE idFile = {} "
                                           "AND idVersion = {} AND type = {}",
                                           file, version, STANDARD)));
  }
  EXPECT_EQ(2,
            Int(StringUtils::Format(
                "SELECT AudioStream FROM settings WHERE idFile = {} AND idVersion IS NULL", file)));
  EXPECT_EQ(300, Int(StringUtils::Format("SELECT timeInSeconds FROM bookmark WHERE idFile = {} "
                                         "AND idVersion IS NULL AND type = {}",
                                         file, STANDARD)));
}

//! Two playlists of one image that are two versions of a movie become two versions on the image.
TEST_F(TestVideoDatabaseUpgradeFrom157, TwoPlaylistsOfAnImageBecomeTwoVersionsOnTheImage)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int image{FileId(m_paths.image)};
  const int theatrical{VersionId("movie", 1)};
  const int extended{VersionId("movie", 1, EXTENDED_VERSION_TYPE)};
  ASSERT_EQ(3, image) << "the image's own row was not kept";
  ASSERT_GT(theatrical, 0);
  ASSERT_GT(extended, 0);

  EXPECT_EQ(image, VersionInt("idFile", theatrical));
  EXPECT_EQ(image, VersionInt("idFile", extended));
  EXPECT_EQ(m_paths.playlist800, VersionText("filePath", theatrical));
  EXPECT_EQ(m_paths.playlist801, VersionText("filePath", extended));
  EXPECT_EQ(0, FileId(m_paths.playlist800));
  EXPECT_EQ(0, FileId(m_paths.playlist801));

  // The movie's file was the theatrical playlist, which makes it the default version
  EXPECT_EQ(1, VersionInt("isDefault", theatrical));
  EXPECT_EQ(0, VersionInt("isDefault", extended));
  EXPECT_EQ(image, Int("SELECT idFile FROM movie WHERE idMovie = 1"));

  // Each keeps its playlist's watched state; the image shows any watched and the latest play of
  // itself and its playlists
  EXPECT_EQ(1, VersionInt("playCount", theatrical));
  EXPECT_EQ(1, Int(StringUtils::Format(
                   "SELECT count(*) FROM videoversion WHERE idVersion = {} AND playCount IS NULL",
                   extended)));
  EXPECT_EQ("2024-03-01 10:00:00", VersionText("lastPlayed", theatrical));
  EXPECT_EQ("2024-03-02 10:00:00", VersionText("lastPlayed", extended));
  EXPECT_EQ(1, Int(StringUtils::Format("SELECT playCount FROM files WHERE idFile = {}", image)));
  EXPECT_EQ("2024-03-02 10:00:00",
            Text(StringUtils::Format("SELECT lastPlayed FROM files WHERE idFile = {}", image)));

  // The theatrical version keeps its resume point, settings and stream details, on the image
  EXPECT_EQ(1000, Int(StringUtils::Format("SELECT timeInSeconds FROM bookmark WHERE idVersion = "
                                          "{} AND idFile = {} AND type = {}",
                                          theatrical, image, RESUME)));
  EXPECT_EQ(3, Int(StringUtils::Format(
                   "SELECT AudioStream FROM settings WHERE idVersion = {} AND idFile = {}",
                   theatrical, image)));
  EXPECT_EQ(7000, Int(StringUtils::Format("SELECT iVideoDuration FROM streamdetails WHERE "
                                          "idVersion = {} AND idFile = {}",
                                          theatrical, image)));
  EXPECT_EQ(7100, Int(StringUtils::Format("SELECT iVideoDuration FROM streamdetails WHERE "
                                          "idVersion = {} AND idFile = {}",
                                          extended, image)));

  // Version art is keyed by the version, and art of a file that is no version is gone
  EXPECT_EQ("theatrical", Text(StringUtils::Format("SELECT url FROM art WHERE media_type = "
                                                   "'videoversion' AND media_id = {}",
                                                   theatrical)));
  EXPECT_EQ("extended", Text(StringUtils::Format("SELECT url FROM art WHERE media_type = "
                                                 "'videoversion' AND media_id = {}",
                                                 extended)));
  EXPECT_EQ(0, Int("SELECT count(*) FROM art WHERE url = 'orphan'"));
}

//! A playlist only played from the Files view is no version, and keeps its row and its state.
TEST_F(TestVideoDatabaseUpgradeFrom157, APlaylistNoVersionHasKeepsItsOwnRow)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  EXPECT_EQ(6, FileId(m_paths.playlist805));
  EXPECT_EQ(2, Int("SELECT playCount FROM files WHERE idFile = 6"));
  EXPECT_EQ(600, Int(StringUtils::Format("SELECT timeInSeconds FROM bookmark WHERE idFile = 6 "
                                         "AND type = {} AND idVersion IS NULL",
                                         RESUME)));
  EXPECT_EQ(5, Int("SELECT AudioStream FROM settings WHERE idFile = 6 AND idVersion IS NULL"));
  EXPECT_EQ(600,
            Int("SELECT iVideoDuration FROM streamdetails WHERE idFile = 6 AND idVersion IS NULL"));
  EXPECT_EQ(0, Int(StringUtils::Format("SELECT count(*) FROM videoversion WHERE filePath = '{}'",
                                       m_paths.playlist805)));

  // None of it becomes the image's own
  const int image{FileId(m_paths.image)};
  EXPECT_EQ(0,
            Int(StringUtils::Format(
                "SELECT count(*) FROM bookmark WHERE idFile = {} AND timeInSeconds = 600", image)));
  EXPECT_EQ(0, Int(StringUtils::Format(
                   "SELECT count(*) FROM settings WHERE idFile = {} AND AudioStream = 5", image)));
  EXPECT_EQ(0, Int(StringUtils::Format(
                   "SELECT count(*) FROM streamdetails WHERE idFile = {} AND iVideoDuration = 600",
                   image)));
}

//! An image played as itself keeps that state as its own, which none of its versions reads.
TEST_F(TestVideoDatabaseUpgradeFrom157, AnImageKeepsItsOwnStateBesideItsVersions)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int image{FileId(m_paths.image)};
  ASSERT_EQ(3, image);
  EXPECT_EQ(3000, Int(StringUtils::Format("SELECT timeInSeconds FROM bookmark WHERE idFile = {} "
                                          "AND type = {} AND idVersion IS NULL",
                                          image, RESUME)));
  // Beside it, the theatrical version has its own, and the extended version none
  EXPECT_EQ(2,
            Int(StringUtils::Format("SELECT count(*) FROM bookmark WHERE idFile = {} AND type = {}",
                                    image, RESUME)));
  EXPECT_EQ(1000, Int(StringUtils::Format(
                      "SELECT timeInSeconds FROM bookmark WHERE idVersion = {} AND type = {}",
                      VersionId("movie", 1), RESUME)));
  EXPECT_EQ(
      0, Int(StringUtils::Format("SELECT count(*) FROM bookmark WHERE idVersion = {} AND type = {}",
                                 VersionId("movie", 1, EXTENDED_VERSION_TYPE), RESUME)));
}

//! The members of an archive that are episodes become versions on the archive.
TEST_F(TestVideoDatabaseUpgradeFrom157, ArchiveMembersBecomeVersionsOnTheArchive)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int archive{FileId(m_paths.archive)};
  const int episode3{VersionId("episode", 3)};
  const int episode4{VersionId("episode", 4)};
  ASSERT_GT(archive, 0) << "the archive has no files row";

  EXPECT_EQ(m_paths.member3, VersionText("filePath", episode3));
  EXPECT_EQ(m_paths.member4, VersionText("filePath", episode4));
  for (const int idEpisode : {3, 4, 5, 6})
    EXPECT_EQ(archive, Int(StringUtils::Format("SELECT idFile FROM episode WHERE idEpisode = {}",
                                               idEpisode)));

  EXPECT_EQ(120, Int(StringUtils::Format("SELECT timeInSeconds FROM bookmark WHERE idVersion = "
                                         "{} AND idFile = {} AND type = {}",
                                         episode3, archive, RESUME)));
  EXPECT_EQ(1300, Int(StringUtils::Format(
                      "SELECT iVideoDuration FROM streamdetails WHERE idVersion = {}", episode3)));
  EXPECT_EQ(1, Int(StringUtils::Format(
                   "SELECT count(*) FROM videoversion WHERE idVersion = {} AND playCount IS NULL",
                   episode3)));
  EXPECT_EQ(1, VersionInt("playCount", episode4));
  EXPECT_EQ(1, Int(StringUtils::Format("SELECT playCount FROM files WHERE idFile = {}", archive)));

  // The members' rows go, and so does their folder in the archive
  EXPECT_EQ(0, Int("SELECT count(*) FROM files WHERE idPath = 4"));
  EXPECT_EQ(0, Int("SELECT count(*) FROM path WHERE idPath = 4"));
}

//! The settings and chapter bookmarks of a member holding two episodes were both episodes'.
TEST_F(TestVideoDatabaseUpgradeFrom157, AMemberHoldingTwoEpisodesGivesEachItsSettings)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int archive{FileId(m_paths.archive)};
  ASSERT_GT(archive, 0);

  for (const int version : {VersionId("episode", 5), VersionId("episode", 6)})
  {
    EXPECT_EQ(m_paths.member56, VersionText("filePath", version));
    EXPECT_EQ(2, Int(StringUtils::Format(
                     "SELECT SubtitleStream FROM settings WHERE idVersion = {} AND idFile = {}",
                     version, archive)));
    EXPECT_EQ(50, Int(StringUtils::Format(
                      "SELECT timeInSeconds FROM bookmark WHERE idVersion = {} AND type = {}",
                      version, STANDARD)));
  }

  // The archive takes none of them, which its other members would read
  EXPECT_EQ(0,
            Int(StringUtils::Format(
                "SELECT count(*) FROM settings WHERE idFile = {} AND idVersion IS NULL", archive)));
  EXPECT_EQ(0,
            Int(StringUtils::Format(
                "SELECT count(*) FROM bookmark WHERE idFile = {} AND idVersion IS NULL", archive)));
}

//! A stack stays the file it is.
TEST_F(TestVideoDatabaseUpgradeFrom157, AStackKeepsItsFileAndItsState)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int version{VersionId("movie", 2)};
  EXPECT_EQ(10, FileId(ROOT, m_paths.stack));
  EXPECT_EQ(10, VersionInt("idFile", version));
  EXPECT_EQ(
      1, Int(StringUtils::Format(
             "SELECT count(*) FROM videoversion WHERE idVersion = {} AND filePath = ''", version)));
  EXPECT_EQ(1, VersionInt("isDefault", version));
  EXPECT_EQ(900, Int(StringUtils::Format(
                     "SELECT timeInSeconds FROM bookmark WHERE idVersion = {} AND type = {}",
                     version, RESUME)));
  EXPECT_EQ("1000,2000", Text("SELECT times FROM stacktimes WHERE idFile = 10"));
}

//! A file in no library keeps its resume point, the newest of two.
TEST_F(TestVideoDatabaseUpgradeFrom157, AFileInNoLibraryKeepsItsNewestResumePoint)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());

  const int file{FileId(ROOT, "Other.mkv")};
  ASSERT_EQ(11, file);
  EXPECT_EQ(1, Int(StringUtils::Format(
                   "SELECT count(*) FROM bookmark WHERE idFile = {} AND type = {}", file, RESUME)));
  EXPECT_EQ(45, Int(StringUtils::Format(
                    "SELECT timeInSeconds FROM bookmark WHERE idFile = {} AND type = {} "
                    "AND idVersion IS NULL",
                    file, RESUME)));
}

/*!
 * An upgrade interrupted after CreateAnalytics() began leaves everything committed on MySQL but the
 * version, and CDatabaseManager upgrades the copy again, in place.
 */
TEST_F(TestVideoDatabaseUpgradeFrom157, RunningTheUpgradeAgainChangesNothing)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());
  const std::string upgraded{Snapshot(m_db)};

  ASSERT_TRUE(m_db.ExecuteQuery("UPDATE version SET idVersion = 157"));
  m_db.Close();
  // Without the old database, only the copy in place can be upgraded
  ASSERT_TRUE(XFILE::CFile::Delete(m_settings.host + m_base + "157.db"));

  ASSERT_NO_FATAL_FAILURE(Upgrade());
  EXPECT_EQ(upgraded, Snapshot(m_db));
}

//! The rebuilt version table, interrupted before its rename, is renamed rather than lost.
TEST_F(TestVideoDatabaseUpgradeFrom157, AnUpgradeInterruptedBeforeTheRenameEndsTheSame)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());
  const std::string uninterrupted{Snapshot(m_db)};
  m_db.Close();

  const std::string base{m_base + "Interrupted"};
  RemoveDatabases(base);
  ASSERT_NO_FATAL_FAILURE(Create157(base, InterruptBeforeTheRename));

  CUpgradedDatabase interrupted;
  ASSERT_NO_FATAL_FAILURE(Upgrade(base, interrupted));
  EXPECT_EQ(uninterrupted, Snapshot(interrupted));

  interrupted.Close();
  RemoveDatabases(base);
}

//! An upgrade that finds some of its columns added adds the rest.
TEST_F(TestVideoDatabaseUpgradeFrom157, AnUpgradeInterruptedBeforeItsLastColumnEndsTheSame)
{
  ASSERT_NO_FATAL_FAILURE(Upgrade());
  const std::string uninterrupted{Snapshot(m_db)};
  m_db.Close();

  const std::string base{m_base + "Interrupted"};
  RemoveDatabases(base);
  ASSERT_NO_FATAL_FAILURE(Create157(base, InterruptBeforeTheLastColumn));

  CUpgradedDatabase interrupted;
  ASSERT_NO_FATAL_FAILURE(Upgrade(base, interrupted));
  EXPECT_EQ(uninterrupted, Snapshot(interrupted));

  interrupted.Close();
  RemoveDatabases(base);
}
