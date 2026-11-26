/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "imagefiles/ImageFileURL.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/ArtTypes.h"
#include "utils/Artwork.h"
#include "utils/ItemProperties.h"
#include "utils/RegExp.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoInfoScannerArt.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#if defined(TARGET_POSIX)
#include <unistd.h>
#endif

using namespace KODI::VIDEO;

namespace
{
constexpr const char* DB_NAME = "TestVideoInfoScannerArt";

//! A scan without its GUI: Start() needs one, so the folders are scanned with DoScan()
class TestScanner : public CVideoInfoScanner
{
public:
  explicit TestScanner(const DatabaseSettings& settings, bool ignoreVideoExtras = true)
  {
    m_database.Connect(DB_NAME, settings, false);
    m_similarVideoAction = SimilarVideoScanAction::NONE;
    m_ignoreVideoExtras = ignoreVideoExtras;
  }

  //! As Start() and Process() do
  void Scan(const std::string& directory)
  {
    m_pathsToScan.insert(directory);
    while (!m_pathsToScan.empty())
    {
      // A copy, as DoScan() first removes the path from the set
      const std::string folder{*m_pathsToScan.begin()};
      DoScan(folder);
      std::erase_if(m_pathsToScan,
                    [&folder](const std::string& path) { return path.starts_with(folder); });
    }
  }
};

class TestVideoInfoScannerArt : public ::testing::Test
{
protected:
  void SetUp() override
  {
    // A folder of each test's own, as the directory cache may still hold another test's listing
    m_root = URIUtils::AddFileToFolder(
        CSpecialProtocol::TranslatePath("special://temp/TestVideoInfoScannerArt/"),
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    URIUtils::AddSlashAtEnd(m_root);
    XFILE::CDirectory::RemoveRecursive(m_root);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_root));

    m_settings.type = "sqlite3";
    m_settings.name = DB_NAME;
    m_settings.host = CSpecialProtocol::TranslatePath("special://temp/");
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED, m_db.Connect(DB_NAME, m_settings, true));

    // The test environment has no cache of what discs hold, which a look-up reading a disc fills
    m_previousDiscCache = CServiceBroker::GetBlurayDiscCache();
    CServiceBroker::RegisterBlurayDiscCache(std::make_shared<XFILE::CBlurayDiscCache>());

    // One of the test's own, so a scan's announcements go nowhere
    m_previousAnnouncementManager = CServiceBroker::GetAnnouncementManager();
    CServiceBroker::RegisterAnnouncementManager(
        std::make_shared<ANNOUNCEMENT::CAnnouncementManager>());

    // The art a scan finds is cached, in a texture cache of the test's own
    m_previousJobManager = CServiceBroker::GetJobManager();
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
    CServiceBroker::RegisterTextureCache(std::make_shared<CTextureCache>());
    // ..but not a thumbnail generated from the video
    Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, false);

    // A movie source using folder names, whose movies are read from their nfos
    CMediaSource source;
    source.FromNameAndPaths(m_root, {m_root});
    CMediaSourceSettings::GetInstance()
        .GetSources(KODI::MEDIA::MediaSection::VIDEO)
        .push_back(source);
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='movies', strScraper='metadata.local', useFolderNames=1, "
        "scanRecursive=2147483647, noUpdate=0 WHERE idPath=%i",
        m_db.AddPath(m_root))));
  }

  void TearDown() override
  {
    std::erase_if(CMediaSourceSettings::GetInstance().GetSources(KODI::MEDIA::MediaSection::VIDEO),
                  [this](const CMediaSource& source) { return source.strPath == m_root; });
    Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, m_extractThumb);
    Settings()->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, m_movieSetsFolder);
    Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL, m_artworkLevel);
    Settings()->SetList(CSettings::SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST, m_movieArtWhitelist);

    // First, as its jobs are cancelled with the job manager
    CServiceBroker::UnregisterTextureCache();
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
    if (m_previousJobManager)
      CServiceBroker::RegisterJobManager(m_previousJobManager);

    CServiceBroker::UnregisterAnnouncementManager();
    if (m_previousAnnouncementManager)
      CServiceBroker::RegisterAnnouncementManager(m_previousAnnouncementManager);
    if (m_previousDiscCache)
      CServiceBroker::RegisterBlurayDiscCache(m_previousDiscCache);
    else
      CServiceBroker::UnregisterBlurayDiscCache();

    m_db.Close();
    XFILE::CFile::Delete(m_settings.host + DB_NAME + ".db");
    XFILE::CDirectory::RemoveRecursive(m_root);
  }

  static std::shared_ptr<CSettings> Settings()
  {
    return CServiceBroker::GetSettingsComponent()->GetSettings();
  }

  //! Art of the types the CUSTOM artwork level adds for movies, versions and sets
  static void SetMovieArtWhitelist(const std::vector<std::string>& artTypes)
  {
    Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL,
                       CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_CUSTOM);
    Settings()->SetList(CSettings::SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST,
                        {artTypes.begin(), artTypes.end()});
  }

  static std::string Folder(const std::string& parent, const std::string& name)
  {
    std::string folder{URIUtils::AddFileToFolder(parent, name)};
    URIUtils::AddSlashAtEnd(folder);
    EXPECT_TRUE(XFILE::CDirectory::Create(folder));
    return folder;
  }

  static std::string File(const std::string& folder,
                          const std::string& name,
                          const std::string& content = {})
  {
    const std::string path{URIUtils::AddFileToFolder(folder, name)};
    XFILE::CFile file;
    EXPECT_TRUE(file.OpenForWrite(path, true));
    if (!content.empty())
      file.Write(content.data(), content.size());
    file.Close();
    return path;
  }

  //! An nfo, as exported, holding a version for each of playlists 800 and 801
  static std::string TwoVersionsNfo()
  {
    // With the streamdetails an export writes, which spare reading the playlist from the disc
    const std::string streamDetails{"<fileinfo><streamdetails><video><codec>h264</codec>"
                                    "<durationinseconds>6000</durationinseconds></video>"
                                    "</streamdetails></fileinfo>"};
    return "<movies>"
           "<movie><title>M3GAN</title><playlist>800</playlist>"
           "<hasvideoversions>true</hasvideoversions>" +
           streamDetails +
           "</movie>"
           "<movie><title>M3GAN</title><playlist>801</playlist>"
           "<videoassettitle>Extended</videoassettitle>" +
           streamDetails +
           "</movie>"
           "</movies>";
  }

  //! An nfo, as exported, holding the movie (playlist 800) and an extra of it (playlist 805)
  static std::string MovieAndExtraNfo()
  {
    const std::string streamDetails{"<fileinfo><streamdetails><video><codec>h264</codec>"
                                    "<durationinseconds>600</durationinseconds></video>"
                                    "</streamdetails></fileinfo>"};
    return "<movies>"
           "<movie><title>M3GAN</title><playlist>800</playlist>" +
           streamDetails +
           "</movie>"
           "<movie><title>M3GAN</title><playlist>805</playlist>"
           "<videoassettitle>Featurette</videoassettitle><videoassettype>2</videoassettype>" +
           streamDetails +
           "</movie>"
           "</movies>";
  }

  //! The art of the movie's extra
  std::string ExtraArt(const std::string& type)
  {
    return m_db.GetSingleValue(m_db.PrepareSQL(
        "SELECT art.url FROM art JOIN videoversion ON art.media_id = videoversion.idFile "
        "WHERE art.media_type='videoversion' AND art.type='%s' AND videoversion.itemType=%i",
        type.c_str(), static_cast<int>(VideoAssetType::EXTRA)));
  }

  //! A bluray folder rip of two versions, in the movie's folder or in a folder of its own there
  //! \return the folder holding BDMV
  std::string BlurayRipWithTwoVersions(const std::string& discFolder = {})
  {
    std::string folder{Folder(m_root, "M3GAN")};
    if (!discFolder.empty())
      folder = Folder(folder, discFolder);
    const std::string bdmv{Folder(folder, "BDMV")};
    File(bdmv, "index.bdmv");
    File(bdmv, "MovieObject.bdmv");
    const std::string playlists{Folder(bdmv, "PLAYLIST")};
    File(playlists, "00800.mpls");
    File(playlists, "00801.mpls");
    File(Folder(bdmv, "STREAM"), "00000.m2ts");
    File(bdmv, "index.nfo", TwoVersionsNfo());
    return folder;
  }

  //! A bluray ISO of two versions, M3GAN.iso
  //! \return the folder holding the ISO
  std::string IsoWithTwoVersions()
  {
    const std::string folder{Folder(m_root, "M3GAN")};
    File(folder, "M3GAN.iso");
    File(folder, "M3GAN.nfo", TwoVersionsNfo());
    return folder;
  }

  void Scan(bool ignoreVideoExtras = true)
  {
    TestScanner scanner{m_settings, ignoreVideoExtras};
    scanner.Scan(m_root);
  }

  //! A movie, M3GAN, with a bluray folder rip in its extras folder, Extras\Bonus, whose export
  //! records it as the given extras of the movie, each playing one of the disc's playlists
  //! \return the folder holding the bonus disc's BDMV
  std::string MovieWithABonusDisc(const std::vector<std::pair<int, std::string>>& extras)
  {
    const std::string folder{Folder(m_root, "M3GAN")};
    File(folder, "movie.nfo", "<movie><title>M3GAN</title></movie>");
    File(folder, "M3GAN.mkv");
    const std::string bonus{Folder(Folder(folder, "Extras"), "Bonus")};
    const std::string bdmv{Folder(bonus, "BDMV")};
    File(bdmv, "index.bdmv");
    File(bdmv, "MovieObject.bdmv");
    File(Folder(bdmv, "STREAM"), "00000.m2ts");
    const std::string playlists{Folder(bdmv, "PLAYLIST")};
    // With the streamdetails an export writes, which spare reading the playlist from the disc
    std::string nfo{"<movies>"};
    for (const auto& [playlist, title] : extras)
    {
      File(playlists, StringUtils::Format("{:05}.mpls", playlist));
      nfo += StringUtils::Format(
          "<movie><title>M3GAN</title><playlist>{}</playlist>"
          "<videoassettitle>{}</videoassettitle><videoassettype>2</videoassettype>"
          "<fileinfo><streamdetails><video><codec>h264</codec>"
          "<durationinseconds>600</durationinseconds></video></streamdetails></fileinfo>"
          "</movie>",
          playlist, title);
    }
    File(bdmv, "index.nfo", nfo + "</movies>");
    return bonus;
  }

  //! The art of the movie's extra playing the given playlist of its disc
  std::string ExtraArt(int playlist, const std::string& type)
  {
    return m_db.GetSingleValue(m_db.PrepareSQL(
        "SELECT art.url FROM art JOIN videoversion ON art.media_id = videoversion.idFile "
        "  JOIN files ON files.idFile = videoversion.idFile "
        "WHERE art.media_type='videoversion' AND art.type='%s' AND videoversion.itemType=%i AND "
        "files.strFilename='%s'",
        type.c_str(), static_cast<int>(VideoAssetType::EXTRA),
        StringUtils::Format("{:05}.mpls", playlist).c_str()));
  }

  //! The art of the movie, which is the version of playlist 800
  std::string MovieArt(const std::string& type)
  {
    return m_db.GetSingleValue(m_db.PrepareSQL(
        "SELECT url FROM art WHERE media_type='movie' AND type='%s'", type.c_str()));
  }

  //! The art of the movie's other version, of playlist 801
  std::string VersionArt(const std::string& type)
  {
    return m_db.GetSingleValue(m_db.PrepareSQL(
        "SELECT art.url FROM art "
        "  JOIN videoversion ON art.media_id = videoversion.idFile "
        "  JOIN movie ON videoversion.idMedia = movie.idMovie "
        "WHERE art.media_type='videoversion' AND art.type='%s' AND videoversion.idFile <> "
        "movie.idFile",
        type.c_str()));
  }

  //! A movie of a set, Saga, whose information folder holds a poster, a clearlogo and a discart
  //! \return the set's information folder
  std::string MovieOfASetWithArt()
  {
    const std::string sets{Folder(m_root, "Sets")};
    Settings()->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, sets);
    const std::string saga{Folder(sets, "Saga")};
    for (const std::string image : {"poster.jpg", "clearlogo.png", "discart.png"})
      File(saga, image);
    const std::string folder{Folder(m_root, "First")};
    File(folder, "First.mkv");
    File(folder, "First.nfo", "<movie><title>First</title><set><name>Saga</name></set></movie>");
    return saga;
  }

  //! The art of the set, Saga
  KODI::ART::Artwork SetArt()
  {
    KODI::ART::Artwork art;
    m_db.GetArtForItem(m_db.GetSingleValueInt("SELECT idSet FROM sets WHERE strSet='Saga'"),
                       KODI::MEDIA::TYPE::VIDEO_COLLECTION, art);
    return art;
  }

  std::string m_root;
  DatabaseSettings m_settings;
  CVideoDatabase m_db;
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_previousAnnouncementManager;
  std::shared_ptr<CJobManager> m_previousJobManager;
  std::shared_ptr<XFILE::CBlurayDiscCache> m_previousDiscCache;
  const bool m_extractThumb{Settings()->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB)};
  const bool m_retrieveAllArt{
      Settings()->GetBool(CSettings::SETTING_VIDEOLIBRARY_RETRIEVEALLARTONEXPORT)};
  const std::string m_movieSetsFolder{
      Settings()->GetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER)};
  const int m_artworkLevel{Settings()->GetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL)};
  const std::vector<CVariant> m_movieArtWhitelist{
      Settings()->GetList(CSettings::SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST)};
};
} // namespace

#if defined(TARGET_POSIX)
// An actors folder that couldn't be listed is listed again by the next video, rather than taken as
// holding no thumbs for the rest of the scan
TEST_F(TestVideoInfoScannerArt, AnActorsFolderThatCouldntBeListedIsListedAgain)
{
  if (geteuid() == 0)
    GTEST_SKIP() << "root lists a folder whatever its permissions";
  const std::string actors{Folder(m_root, ".actors")};
  const std::string thumb{File(actors, "Actor_Name.jpg")};
  const std::filesystem::path folder{actors};
  const CVideoInfoScannerArt art;
  std::vector<SActorInfo> cast(1);
  cast[0].strName = "Actor Name";

  std::filesystem::permissions(folder, std::filesystem::perms::none);
  art.FetchActorThumbs(cast, actors);
  std::filesystem::permissions(folder, std::filesystem::perms::owner_all);
  ASSERT_EQ("", cast[0].thumb);

  art.FetchActorThumbs(cast, actors);
  EXPECT_EQ(thumb, cast[0].thumb);
}
#endif

TEST_F(TestVideoInfoScannerArt, EachVersionOfABlurayRipHasItsOwnArtBesideBDMV)
{
  const std::string folder{BlurayRipWithTwoVersions()};
  const std::string poster800{File(folder, "index-00800-poster.jpg")};
  const std::string poster801{File(folder, "index-00801-poster.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster800, MovieArt("poster"));
  EXPECT_EQ(poster801, VersionArt("poster"));
}

TEST_F(TestVideoInfoScannerArt, EachVersionOfABlurayRipInADiscFolderHasItsOwnArtBesideBDMV)
{
  const std::string folder{BlurayRipWithTwoVersions("disc 1")};
  const std::string poster800{File(folder, "index-00800-poster.jpg")};
  const std::string poster801{File(folder, "00801-poster.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster800, MovieArt("poster"));
  EXPECT_EQ(poster801, VersionArt("poster"));
}

// A test's ISO can't be read as a disc, so its second version isn't added. The first, the movie,
// is the version of playlist 800 all the same.
TEST_F(TestVideoInfoScannerArt, AVersionOfAnIsoHasItsOwnArtBesideIt)
{
  const std::string folder{IsoWithTwoVersions()};
  const std::string poster800{File(folder, "M3GAN-00800-poster.jpg")};
  File(folder, "M3GAN-00801-poster.jpg");

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster800, MovieArt("poster"));
}

// Several ISOs can share a folder, so the playlist alone can't say which one the art is for
TEST_F(TestVideoInfoScannerArt, AnIsosVersionsArtIsNotNamedByItsPlaylistAlone)
{
  const std::string folder{IsoWithTwoVersions()};
  File(folder, "00800-poster.jpg");

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ("", MovieArt("poster"));
}

// With movies not in folders of their own, several ISOs can share one: each has only the art
// named after it, and none named by a playlist alone, nor the folder's plain art
TEST_F(TestVideoInfoScannerArt, EachOfSeveralIsosInAFolderHasOnlyTheArtNamedAfterIt)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET useFolderNames=0 WHERE idPath=%i", m_db.GetPathId(m_root))));
  // A and B have versions (of which a test's ISO gives only the first), C has none
  const std::string streamDetails{"<fileinfo><streamdetails><video><codec>h264</codec>"
                                  "<durationinseconds>6000</durationinseconds></video>"
                                  "</streamdetails></fileinfo>"};
  for (const std::string title : {"A", "B"})
  {
    File(m_root, title + ".iso");
    File(m_root, title + ".nfo",
         "<movies><movie><title>" + title +
             "</title><playlist>800</playlist><hasvideoversions>true</hasvideoversions>" +
             streamDetails + "</movie><movie><title>" + title + "</title><playlist>801</playlist>" +
             streamDetails + "</movie></movies>");
  }
  File(m_root, "C.iso");
  File(m_root, "C.nfo", "<movie><title>C</title></movie>");
  File(m_root, "D.iso");
  File(m_root, "D.nfo", "<movie><title>D</title></movie>");

  const std::string posterA{File(m_root, "A-00800-poster.jpg")};
  const std::string posterB{File(m_root, "B-00800-poster.jpg")};
  const std::string posterC{File(m_root, "C-poster.jpg")};
  File(m_root, "00800-poster.jpg");
  File(m_root, "poster.jpg");

  Scan();

  const auto posterOf = [this](const std::string& title)
  {
    return m_db.GetSingleValue(
        m_db.PrepareSQL("SELECT art.url FROM art JOIN movie ON art.media_id = movie.idMovie "
                        "WHERE art.media_type='movie' AND art.type='poster' AND movie.c00='%s'",
                        title.c_str()));
  };
  ASSERT_EQ(4, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(posterA, posterOf("A"));
  EXPECT_EQ(posterB, posterOf("B"));
  EXPECT_EQ(posterC, posterOf("C"));
  EXPECT_EQ("", posterOf("D"));
}

// The art named for the movie wins over the folder's plain art, whichever the folder lists first:
// here, in a listing in name order, the plain art comes last
TEST_F(TestVideoInfoScannerArt, AMovieInAFolderOfItsOwnPrefersItsOwnPoster)
{
  const std::string folder{Folder(m_root, "M3GAN")};
  File(folder, "M3GAN.mkv");
  File(folder, "M3GAN.nfo", "<movie><title>M3GAN</title></movie>");
  const std::string poster{File(folder, "M3GAN-poster.jpg")};
  File(folder, "poster.jpg");
  const std::string fanart{File(folder, "fanart.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster, MovieArt("poster"));
  EXPECT_EQ(fanart, MovieArt("fanart"));
}

// A disc without versions has the plain art beside BDMV, and none named for a version
TEST_F(TestVideoInfoScannerArt, ABlurayRipWithoutVersionsHasThePlainArtBesideBDMV)
{
  const std::string folder{Folder(m_root, "M3GAN")};
  const std::string bdmv{Folder(folder, "BDMV")};
  File(bdmv, "index.bdmv");
  File(bdmv, "index.nfo", "<movie><title>M3GAN</title></movie>");
  const std::string poster{File(folder, "poster.jpg")};
  File(folder, "index-00800-poster.jpg");
  File(folder, "00800-fanart.jpg");

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster, MovieArt("poster"));
  EXPECT_EQ("", MovieArt("fanart"));
}

TEST_F(TestVideoInfoScannerArt, AVersionOfAnIsoInADiscFolderHasItsOwnArtBesideIt)
{
  const std::string folder{Folder(Folder(m_root, "M3GAN"), "disc 1")};
  File(folder, "M3GAN.iso");
  File(folder, "M3GAN.nfo", TwoVersionsNfo());
  const std::string poster800{File(folder, "M3GAN-00800-poster.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster800, MovieArt("poster"));
}

TEST_F(TestVideoInfoScannerArt, AVersionsArtCanBeNamedByItsPlaylistAlone)
{
  const std::string folder{BlurayRipWithTwoVersions()};
  const std::string poster800{File(folder, "00800-poster.jpg")};
  const std::string poster801{File(folder, "00801-poster.jpg")};

  Scan();

  EXPECT_EQ(poster800, MovieArt("poster"));
  EXPECT_EQ(poster801, VersionArt("poster"));
}

TEST_F(TestVideoInfoScannerArt, AVersionsIndexNamedArtWinsOverAnyOther)
{
  const std::string folder{BlurayRipWithTwoVersions()};
  const std::string poster800{File(folder, "index-00800-poster.jpg")};
  File(folder, "00800-poster.jpg");
  File(folder, "poster.jpg");

  Scan();

  EXPECT_EQ(poster800, MovieArt("poster"));
}

TEST_F(TestVideoInfoScannerArt, AVersionsPlaylistNamedArtWinsOverThePlainArt)
{
  const std::string folder{BlurayRipWithTwoVersions()};
  const std::string poster801{File(folder, "00801-poster.jpg")};
  File(folder, "poster.jpg");

  Scan();

  EXPECT_EQ(poster801, VersionArt("poster"));
}

TEST_F(TestVideoInfoScannerArt, AVersionWithoutArtOfItsOwnHasThePlainArtBesideBDMV)
{
  const std::string folder{BlurayRipWithTwoVersions()};
  File(folder, "index-00800-poster.jpg");
  const std::string poster{File(folder, "poster.jpg")};
  const std::string fanart{File(folder, "fanart.jpg")};

  Scan();

  EXPECT_EQ(fanart, MovieArt("fanart"));
  EXPECT_EQ(poster, VersionArt("poster"));
  EXPECT_EQ(fanart, VersionArt("fanart"));
}

// At the CUSTOM artwork level, a version has the types the movie whitelist adds, as its movie has
TEST_F(TestVideoInfoScannerArt, AVersionHasTheArtTheMovieWhitelistAdds)
{
  SetMovieArtWhitelist({"clearlogo"});
  const std::string folder{BlurayRipWithTwoVersions()};
  const std::string clearlogo800{File(folder, "00800-clearlogo.png")};
  const std::string clearlogo801{File(folder, "00801-clearlogo.png")};
  File(folder, "00801-discart.png");

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(clearlogo800, MovieArt("clearlogo"));
  EXPECT_EQ(clearlogo801, VersionArt("clearlogo"));
  EXPECT_EQ("", VersionArt("discart"));
}

// An extra of the movie on its disc, such as a featurette, has its own art beside BDMV, but not
// the plain art there, which is the movie's
TEST_F(TestVideoInfoScannerArt, AnExtraOfABlurayRipHasOnlyItsOwnArt)
{
  const std::string folder{Folder(m_root, "M3GAN")};
  const std::string bdmv{Folder(folder, "BDMV")};
  File(bdmv, "index.bdmv");
  File(bdmv, "MovieObject.bdmv");
  const std::string playlists{Folder(bdmv, "PLAYLIST")};
  File(playlists, "00800.mpls");
  File(playlists, "00805.mpls");
  File(Folder(bdmv, "STREAM"), "00000.m2ts");
  File(bdmv, "index.nfo", MovieAndExtraNfo());
  const std::string poster{File(folder, "poster.jpg")};
  const std::string fanart{File(folder, "fanart.jpg")};
  const std::string extraPoster{File(folder, "index-00805-poster.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster, MovieArt("poster"));
  EXPECT_EQ(fanart, MovieArt("fanart"));
  EXPECT_EQ(extraPoster, ExtraArt("poster"));
  EXPECT_EQ("", ExtraArt("fanart"));
}

// An extra on the movie's ISO, which the movie's nfo records, has only the art named for its
// playlist: none named after the ISO, nor the plain art beside it, which are the movie's. It is
// looked for as the scan of the nfo looks for it, as a test's ISO can't be read as a disc, so the
// scan would add only the nfo's first entry.
TEST_F(TestVideoInfoScannerArt, AnExtraOfAnIsoHasOnlyItsOwnArt)
{
  const std::string folder{Folder(m_root, "M3GAN")};
  const std::string iso{File(folder, "M3GAN.iso")};
  File(folder, "M3GAN-poster.jpg");
  File(folder, "M3GAN-fanart.jpg");
  File(folder, "poster.jpg");
  File(folder, "fanart.jpg");
  const std::string poster805{File(folder, "M3GAN-00805-poster.jpg")};

  CFileItem extra{URIUtils::GetBlurayPlaylistPath(iso, 805), false};
  extra.GetVideoInfoTag()->m_strFileNameAndPath = extra.GetPath();
  extra.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::EXTRA);
  extra.SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST, 805);
  const CVideoInfoScannerArt art;
  art.GetArtwork(&extra, ADDON::ContentType::MOVIE_VERSIONS, true, true, "");

  EXPECT_EQ(poster805, extra.GetArt("poster"));
  EXPECT_FALSE(extra.HasArt("fanart"));
}

#ifdef HAVE_LIBBLURAY
// A bonus disc in the extras folder that an export records as several extras is shared by them, so
// each has only the art named for its playlist, and none of that beside the disc, named after it
TEST_F(TestVideoInfoScannerArt, AnExtraOfSeveralOnABonusDiscHasNoneOfTheDiscsArt)
{
  const std::string bonus{MovieWithABonusDisc({{1, "Making Of"}, {2, "Deleted Scenes"}})};
  File(bonus, "poster.jpg");
  File(bonus, "fanart.jpg");
  const std::string makingOfPoster{File(bonus, "index-00001-poster.jpg")};

  Scan(false);

  ASSERT_EQ(2, m_db.GetSingleValueInt(
                   m_db.PrepareSQL("SELECT COUNT(*) FROM videoversion WHERE itemType=%i",
                                   static_cast<int>(VideoAssetType::EXTRA))));
  EXPECT_EQ(makingOfPoster, ExtraArt(1, "poster"));
  EXPECT_EQ("", ExtraArt(1, "fanart"));
  EXPECT_EQ("", ExtraArt(2, "poster"));
  EXPECT_EQ("", ExtraArt(2, "fanart"));
}
#endif

// The only extra an export records on a bonus disc has the art named after the disc, as the export
// names it so
TEST_F(TestVideoInfoScannerArt, TheOnlyExtraOnABonusDiscHasTheDiscsArt)
{
  const std::string bonus{MovieWithABonusDisc({{1, "Making Of"}})};
  const std::string poster{File(bonus, "poster.jpg")};

  Scan(false);

  EXPECT_EQ(poster, ExtraArt(1, "poster"));
}

#ifdef HAVE_LIBBLURAY
// A movie whose disc holds an extra but no other version is exported with the plain art a scan
// reads, and the extra with art named for its playlist, so each has its own art again when the
// library is scanned anew from the export
TEST_F(TestVideoInfoScannerArt, AMovieAndItsExtraOnADiscHaveTheirArtAgainAfterAnExport)
{
  const std::string folder{Folder(m_root, "M3GAN")};
  const std::string bdmv{Folder(folder, "BDMV")};
  File(bdmv, "index.bdmv");
  File(bdmv, "MovieObject.bdmv");
  const std::string playlists{Folder(bdmv, "PLAYLIST")};
  File(playlists, "00800.mpls");
  File(playlists, "00805.mpls");
  File(Folder(bdmv, "STREAM"), "00000.m2ts");
  File(bdmv, "index.nfo", MovieAndExtraNfo());
  Scan();
  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  const int idExtra{
      m_db.GetSingleValueInt(m_db.PrepareSQL("SELECT idFile FROM videoversion WHERE itemType=%i",
                                             static_cast<int>(VideoAssetType::EXTRA)))};
  ASSERT_GT(idExtra, 0);

  // Art chosen for each from elsewhere: a 2x2 image
  const std::vector<unsigned char> pngBytes{
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
      0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xfd,
      0xd4, 0x9a, 0x73, 0x00, 0x00, 0x00, 0x0f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60,
      0x60, 0xf8, 0x0f, 0x46, 0x60, 0x0a, 0x00, 0x17, 0xf6, 0x03, 0xfd, 0x7e, 0xeb, 0x37, 0xf3,
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
  const std::string png(pngBytes.begin(), pngBytes.end());
  const std::string images{Folder(m_root, "images")};
  ASSERT_TRUE(m_db.SetArtForItem(idMovie, KODI::MEDIA::TYPE::MOVIE, "poster",
                                 File(images, "movie.png", png)));
  ASSERT_TRUE(m_db.SetArtForItem(idExtra, KODI::MEDIA::TYPE::VIDEO_VERSION, "poster",
                                 File(images, "extra.png", png)));

  Settings()->SetBool(CSettings::SETTING_VIDEOLIBRARY_RETRIEVEALLARTONEXPORT, true);
  m_db.ExportToXML(m_root, false, true, false, true);
  Settings()->SetBool(CSettings::SETTING_VIDEOLIBRARY_RETRIEVEALLARTONEXPORT, m_retrieveAllArt);

  // The image exported, as a .png copied or a .jpg cached
  const auto exported = [&folder](const std::string& name)
  {
    for (const char* extension : {".png", ".jpg"})
    {
      if (const std::string image{URIUtils::AddFileToFolder(folder, name + extension)};
          XFILE::CFile::Exists(image))
        return image;
    }
    return std::string{};
  };
  const std::string moviePoster{exported("poster")};
  const std::string extraPoster{exported("index-00805-poster")};
  EXPECT_NE("", moviePoster);
  EXPECT_NE("", extraPoster);
  EXPECT_EQ("", exported("index-00800-poster"));

  // The library scanned anew, from the exported nfo and art
  ASSERT_TRUE(m_db.DeleteMovie(idMovie));
  XFILE::CDirectory::RemoveRecursive(images);
  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(moviePoster, MovieArt("poster"));
  EXPECT_EQ(extraPoster, ExtraArt("poster"));
}
#endif

// Each movie of a set takes the set's details from its set.nfo and its art from its folder
TEST_F(TestVideoInfoScannerArt, EachMovieOfASetHasWhatItsInformationFolderHolds)
{
  const std::string sets{Folder(m_root, "Sets")};
  const std::string saga{Folder(sets, "Saga")};
  File(saga, "set.nfo", "<set><title>Saga</title><overview>From the set's nfo</overview></set>");
  const std::string poster{File(saga, "poster.jpg")};
  Settings()->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, sets);
  for (const std::string name : {"First", "Second"})
  {
    const std::string folder{Folder(m_root, name)};
    File(folder, name + ".mkv");
    File(folder, name + ".nfo",
         "<movie><title>" + name + "</title><set><name>Saga</name></set></movie>");
  }
  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie JOIN sets ON movie.idSet = "
                                      "sets.idSet WHERE sets.strSet = 'Saga'"));
  EXPECT_EQ("From the set's nfo",
            m_db.GetSingleValue("SELECT strOverview FROM sets WHERE strSet = 'Saga'"));
  EXPECT_EQ(poster, m_db.GetSingleValue(
                        "SELECT url FROM art WHERE media_type = 'set' AND type = 'poster'"));
}

// A set's information folder is read once for each set, not again for each of its movies
TEST_F(TestVideoInfoScannerArt, AMovieSetsFolderIsReadOnceForEachSet)
{
  const std::string sets{Folder(m_root, "Sets")};
  const std::string saga{Folder(sets, "Saga")};
  File(saga, "set.nfo", "<set><title>Saga</title><overview>Read first</overview></set>");
  Settings()->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, sets);

  const CVideoInfoScannerArt art;
  const auto first{art.GetMovieSetFolder("Saga")};
  File(saga, "set.nfo", "<set><title>Saga</title><overview>Read again</overview></set>");
  const auto second{art.GetMovieSetFolder("Saga")};

  EXPECT_EQ(saga, first->path);
  ASSERT_TRUE(second->nfo);
  EXPECT_EQ("Read first", second->nfo->GetOverview());

  // Nor is one whose set has none looked for again
  EXPECT_TRUE(art.GetMovieSetFolder("Trilogy")->path.empty());
  Folder(sets, "Trilogy");
  EXPECT_TRUE(art.GetMovieSetFolder("Trilogy")->path.empty());
}

// The folder of the sets, or a set's nfo, that couldn't be read, as from a share that is waking up, is
// read again for the set's next movie
TEST_F(TestVideoInfoScannerArt, AMovieSetsFolderThatCouldntBeReadIsReadAgain)
{
  Settings()->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER,
                        URIUtils::AddFileToFolder(m_root, "Sets/"));
  const CVideoInfoScannerArt art;
  EXPECT_TRUE(art.GetMovieSetFolder("Saga")->path.empty());

  const std::string saga{Folder(Folder(m_root, "Sets"), "Saga")};
  File(saga, "set.nfo", "<");
  const auto unread{art.GetMovieSetFolder("Saga")};
  EXPECT_EQ(saga, unread->path);
  EXPECT_FALSE(unread->nfo);

  File(saga, "set.nfo", "<set><title>Saga</title><overview>Read again</overview></set>");
  const auto read{art.GetMovieSetFolder("Saga")};
  ASSERT_TRUE(read->nfo);
  EXPECT_EQ("Read again", read->nfo->GetOverview());
  // What was handed out before stays as it was
  EXPECT_FALSE(unread->nfo);
}

// A movie in a folder of its own has the art named after its file, and the folder's
TEST_F(TestVideoInfoScannerArt, AMovieInAFolderOfItsOwnHasItsArtAndTheFolders)
{
  const std::string folder{Folder(m_root, "Film (2020)")};
  File(folder, "Film (2020).mkv");
  File(folder, "Film (2020).nfo", "<movie><title>Film</title></movie>");
  const std::string poster{File(folder, "Film (2020)-poster.jpg")};
  const std::string fanart{File(folder, "fanart.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"));
  EXPECT_EQ(poster, MovieArt("poster"));
  EXPECT_EQ(fanart, MovieArt("fanart"));
}

// The art in a set's information folder follows the artwork level, as a movie's does: none at the
// NONE level...
TEST_F(TestVideoInfoScannerArt, ASetHasNoArtAtTheArtworkLevelNone)
{
  MovieOfASetWithArt();
  Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL,
                     CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE);

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM sets"));
  EXPECT_EQ(KODI::ART::Artwork{}, SetArt());
}

// ...and at the CUSTOM level only a set's own types and those the whitelist adds
TEST_F(TestVideoInfoScannerArt, ASetHasItsOwnArtAndTheWhitelistsAtTheArtworkLevelCustom)
{
  const std::string saga{MovieOfASetWithArt()};
  SetMovieArtWhitelist({"clearlogo"});

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM sets"));
  EXPECT_EQ((KODI::ART::Artwork{{"clearlogo", URIUtils::AddFileToFolder(saga, "clearlogo.png")},
                                {"poster", URIUtils::AddFileToFolder(saga, "poster.jpg")}}),
            SetArt());
}

// So does the art a set's set.nfo names, taken where its folder holds none, and the scraper's art
// for a set, taken without a folder for it. At the ALL level, all of it is taken.
TEST_F(TestVideoInfoScannerArt, ASetsArtFromItsNfoOrItsScraperFollowsTheArtworkLevel)
{
  const std::string sets{Folder(m_root, "Sets")};
  File(Folder(sets, "Saga"), "set.nfo",
       "<set><title>Saga</title><art><poster>poster.jpg</poster><clearlogo>clearlogo.png"
       "</clearlogo><discart>discart.png</discart></art></set>");
  // The set's art, from the folder given, or from the scraper without one
  const auto setArt = [](const std::string& setsFolder)
  {
    Settings()->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, setsFolder);
    CVideoInfoTag tag;
    tag.m_set.SetTitle("Saga");
    // As a scraper gives it with a movie's details, other than set.nfo's, so each is told apart
    tag.m_strPictureURL.SetData(
        "<thumb aspect=\"set.poster\">http://images.invalid/poster.jpg</thumb>"
        "<thumb aspect=\"set.clearlogo\">http://images.invalid/clearlogo.png</thumb>"
        "<thumb aspect=\"set.discart\">http://images.invalid/discart.png</thumb>");
    CVideoInfoScanner::UpdateSetInTag(tag);
    return tag.m_set.GetArt();
  };

  for (const std::string& setsFolder : {sets, std::string{}})
  {
    SCOPED_TRACE(setsFolder.empty() ? "the scraper's" : "set.nfo's");
    // Only the source the set's art is to come from
    const std::string at{setsFolder.empty() ? "http://images.invalid/" : ""};
    Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL,
                       CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_ALL);
    EXPECT_EQ((KODI::ART::Artwork{{"clearlogo", at + "clearlogo.png"},
                                  {"discart", at + "discart.png"},
                                  {"poster", at + "poster.jpg"}}),
              setArt(setsFolder));
    Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL,
                       CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE);
    EXPECT_EQ(KODI::ART::Artwork{}, setArt(setsFolder));
    SetMovieArtWhitelist({"clearlogo"});
    EXPECT_EQ(
        (KODI::ART::Artwork{{"clearlogo", at + "clearlogo.png"}, {"poster", at + "poster.jpg"}}),
        setArt(setsFolder));
  }
}

namespace
{
class TestVideoInfoScannerArtTvShows : public TestVideoInfoScannerArt
{
protected:
  void SetUp() override
  {
    TestVideoInfoScannerArt::SetUp();

    // A tv show source, each of whose folders holds a show
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='tvshows', useFolderNames=0, scanRecursive=0 WHERE idPath=%i",
        m_db.GetPathId(m_root))));
  }

  void TearDown() override
  {
    AdvancedSettings()->m_caseSensitiveLocalArtMatch = m_caseSensitiveLocalArtMatch;
    TestVideoInfoScannerArt::TearDown();
  }

  static std::shared_ptr<CAdvancedSettings> AdvancedSettings()
  {
    return CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  }

  //! The nfo of each of the given episodes of season 1 of a file or disc of several, in \p folder
  //! and named as an export names them: <base>-S01E01.nfo
  void EpisodeNfos(const std::string& folder,
                   const std::string& base,
                   const std::vector<std::pair<int, std::string>>& episodes)
  {
    for (const auto& [episode, title] : episodes)
      File(folder, StringUtils::Format("{}-S01E{:02}.nfo", base, episode),
           StringUtils::Format("<episodedetails><title>{}</title><season>1</season>"
                               "<episode>{}</episode></episodedetails>",
                               title, episode));
  }

  //! A show holding a bluray folder rip of episodes 1 and 2 of season 1, each read from its nfo
  //! \return the folder holding BDMV
  std::string BlurayRipOfTwoEpisodes()
  {
    const std::string show{Folder(m_root, "Show")};
    File(show, "tvshow.nfo", "<tvshow><title>Show</title></tvshow>");
    const std::string folder{Folder(show, "Show.S01E01E02")};
    const std::string bdmv{Folder(folder, "BDMV")};
    File(bdmv, "index.bdmv");
    File(bdmv, "MovieObject.bdmv");
    File(Folder(bdmv, "PLAYLIST"), "00000.mpls");
    File(Folder(bdmv, "STREAM"), "00000.m2ts");
    EpisodeNfos(bdmv, "index", {{1, "First"}, {2, "Second"}});
    return folder;
  }

  //! A show holding a dvd folder rip of episodes 3 and 4 of season 1, each read from its nfo
  //! \return the folder holding VIDEO_TS
  std::string DvdRipOfTwoEpisodes()
  {
    const std::string show{Folder(m_root, "Show")};
    File(show, "tvshow.nfo", "<tvshow><title>Show</title></tvshow>");
    const std::string folder{Folder(show, "Show.S01E03E04")};
    const std::string videoTs{Folder(folder, "VIDEO_TS")};
    File(videoTs, "VIDEO_TS.IFO");
    EpisodeNfos(videoTs, "VIDEO_TS", {{3, "Third"}, {4, "Fourth"}});
    return folder;
  }

  //! A show holding an ISO of episodes 5 and 6 of season 1, each read from its nfo
  //! \return the folder holding the ISO
  std::string IsoOfTwoEpisodes()
  {
    const std::string show{Folder(m_root, "Show")};
    File(show, "tvshow.nfo", "<tvshow><title>Show</title></tvshow>");
    File(show, "Show.S01E05E06.iso");
    EpisodeNfos(show, "Show.S01E05E06", {{5, "Fifth"}, {6, "Sixth"}});
    return show;
  }

  //! A show of an episode in each of the given seasons, each read from its nfo
  //! \return the show's folder
  std::string Show(const std::vector<int>& seasons)
  {
    const std::string show{Folder(m_root, "Show")};
    File(show, "tvshow.nfo", "<tvshow><title>Show</title></tvshow>");
    for (const int season : seasons)
      Episode(show, season);
    return show;
  }

  void Episode(const std::string& show, int season)
  {
    const std::string name{StringUtils::Format("Show S{:02}E01", season)};
    File(show, name + ".mkv");
    File(show, name + ".nfo", "<episodedetails><title>" + name + "</title></episodedetails>");
  }

  //! Moves a folder's modified time a day on, as a later change to it would
  static void MoveOn(const std::string& folder)
  {
    const std::filesystem::path path{
        std::u8string{reinterpret_cast<const char8_t*>(folder.data()), folder.size()}};
    std::filesystem::last_write_time(path,
                                     std::filesystem::last_write_time(path) + std::chrono::days{1});
  }

  std::string SeasonArt(int season, const std::string& type)
  {
    return m_db.GetSingleValue(
        m_db.PrepareSQL("SELECT art.url FROM art JOIN seasons ON art.media_id = seasons.idSeason "
                        "WHERE art.media_type='season' AND art.type='%s' AND seasons.season=%i",
                        type.c_str(), season));
  }

  std::string EpisodeArt(int episode, const std::string& type)
  {
    return m_db.GetSingleValue(
        m_db.PrepareSQL("SELECT art.url FROM art JOIN episode ON art.media_id = episode.idEpisode "
                        "WHERE art.media_type='episode' AND art.type='%s' AND episode.c13='%i'",
                        type.c_str(), episode));
  }

  const bool m_caseSensitiveLocalArtMatch{AdvancedSettings()->m_caseSensitiveLocalArtMatch};
};
} // namespace

TEST_F(TestVideoInfoScannerArtTvShows, EachEpisodeOfABlurayRipHasItsOwnArtBesideBDMV)
{
  const std::string folder{BlurayRipOfTwoEpisodes()};
  const std::string thumb1{File(folder, "index-S01E01-thumb.jpg")};
  const std::string thumb2{File(folder, "index-S01E02-thumb.jpg")};
  File(folder, "thumb.jpg");

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(thumb1, EpisodeArt(1, "thumb"));
  EXPECT_EQ(thumb2, EpisodeArt(2, "thumb"));
}

TEST_F(TestVideoInfoScannerArtTvShows, AnEpisodeOfSeveralOnADiscDoesNotHaveThePlainArtBesideBDMV)
{
  const std::string folder{BlurayRipOfTwoEpisodes()};
  File(folder, "thumb.jpg");

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ("", EpisodeArt(1, "thumb"));
  EXPECT_EQ("", EpisodeArt(2, "thumb"));
}

TEST_F(TestVideoInfoScannerArtTvShows, AnEpisodesArtCanBeNamedByItsEpisodeAlone)
{
  const std::string folder{BlurayRipOfTwoEpisodes()};
  const std::string thumb1{File(folder, "S01E01-thumb.jpg")};
  File(folder, "S01E02-thumb.jpg");
  const std::string thumb2{File(folder, "index-S01E02-thumb.jpg")};

  Scan();

  EXPECT_EQ(thumb1, EpisodeArt(1, "thumb"));
  EXPECT_EQ(thumb2, EpisodeArt(2, "thumb"));
}

TEST_F(TestVideoInfoScannerArtTvShows, EachEpisodeOfADvdRipHasItsOwnArtBesideVIDEO_TS)
{
  const std::string folder{DvdRipOfTwoEpisodes()};
  const std::string thumb3{File(folder, "VIDEO_TS-S01E03-thumb.jpg")};
  const std::string thumb4{File(folder, "S01E04-thumb.jpg")};
  File(folder, "thumb.jpg");

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(thumb3, EpisodeArt(3, "thumb"));
  EXPECT_EQ(thumb4, EpisodeArt(4, "thumb"));
}

// Several ISOs can share a folder, so the episode alone can't say which one the art is for
TEST_F(TestVideoInfoScannerArtTvShows, EachEpisodeOfAnIsoHasItsOwnArtBesideIt)
{
  const std::string folder{IsoOfTwoEpisodes()};
  const std::string thumb5{File(folder, "Show.S01E05E06-S01E05-thumb.jpg")};
  File(folder, "S01E06-thumb.jpg");

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(thumb5, EpisodeArt(5, "thumb"));
  EXPECT_EQ("", EpisodeArt(6, "thumb"));
}

// A disc of one episode has the plain art beside BDMV, as it always had
TEST_F(TestVideoInfoScannerArtTvShows, ABlurayRipOfOneEpisodeHasThePlainArtBesideBDMV)
{
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo", "<tvshow><title>Show</title></tvshow>");
  const std::string folder{Folder(show, "Show.S01E09")};
  const std::string bdmv{Folder(folder, "BDMV")};
  File(bdmv, "index.bdmv");
  File(bdmv, "index.nfo",
       "<episodedetails><title>Ninth</title><season>1</season><episode>9</episode>"
       "</episodedetails>");
  const std::string thumb{File(folder, "thumb.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(thumb, EpisodeArt(9, "thumb"));
}

// Episodes of several in a video file have the art named after the file and the episode, and
// none named by the episode alone, as several files can share the folder
TEST_F(TestVideoInfoScannerArtTvShows, EachEpisodeOfAVideoFileHasItsOwnArtBesideIt)
{
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo", "<tvshow><title>Show</title></tvshow>");
  File(show, "Show.S01E07E08.mkv");
  EpisodeNfos(show, "Show.S01E07E08", {{7, "Seventh"}, {8, "Eighth"}});
  const std::string thumb7{File(show, "Show.S01E07E08-S01E07-thumb.jpg")};
  File(show, "S01E08-thumb.jpg");

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(thumb7, EpisodeArt(7, "thumb"));
  EXPECT_EQ("", EpisodeArt(8, "thumb"));
}

// A new show's seasons have the art its folder holds for them, worked out as the show is added
TEST_F(TestVideoInfoScannerArtTvShows, ANewShowsSeasonsHaveTheArtOfItsFolder)
{
  const std::string show{Show({1, 2})};
  const std::string all{File(show, "season-all-poster.jpg")};
  const std::string first{File(show, "season01-poster.jpg")};

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(all, SeasonArt(-1, "poster"));
  EXPECT_EQ(first, SeasonArt(1, "poster"));
  EXPECT_EQ("", SeasonArt(2, "poster"));
}

// Season art added to a known show's folder is taken by the next scan of it
TEST_F(TestVideoInfoScannerArtTvShows, SeasonArtAddedToAKnownShowsFolderIsTaken)
{
  const std::string show{Show({1})};
  File(show, "season01-poster.jpg");
  Scan();
  ASSERT_EQ("", SeasonArt(-1, "poster"));
  const std::string all{File(show, "season-all-poster.jpg")};
  MoveOn(show);

  Scan();

  EXPECT_EQ(all, SeasonArt(-1, "poster"));
}

// A season a later scan adds to a show has the art the show's folder holds for it
TEST_F(TestVideoInfoScannerArtTvShows, ASeasonALaterScanAddsHasTheArtOfTheShowsFolder)
{
  const std::string show{Show({1})};
  Scan();
  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  Episode(show, 2);
  const std::string second{File(show, "season02-poster.jpg")};
  MoveOn(show);

  Scan();

  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(second, SeasonArt(2, "poster"));
}

// With local art matched in any case, a season's art named with a capital is found, and counts
// as a season of the show's, as one without does
TEST_F(TestVideoInfoScannerArtTvShows, ASeasonsArtNamedWithACapitalIsFound)
{
  AdvancedSettings()->m_caseSensitiveLocalArtMatch = false;
  const std::string show{Show({1})};
  const std::string poster1{File(show, "Season01-poster.jpg")};
  const std::string poster2{File(show, "Season02-poster.jpg")};

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(poster1, SeasonArt(1, "poster"));
  EXPECT_EQ(poster2, SeasonArt(2, "poster"));
}

TEST_F(TestVideoInfoScannerArtTvShows, AnImageNamedLikeASeasonInsideAnotherNameAddsNoSeason)
{
  const std::string show{Show({1})};
  File(show, "preseason03-poster.jpg");

  Scan();

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(0, m_db.GetSingleValueInt("SELECT COUNT(*) FROM seasons WHERE season > 1"));
}

// By default "season" is matched in its case and the rest of the name in any, as a season's art is
// looked up. Whichever the setting asks for, it is matched so with one regexp cache for both.
TEST_F(TestVideoInfoScannerArtTvShows, ASeasonsArtIsCountedInTheCaseItIsMatchedIn)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string poster1{File(show, "season01-poster.JPG")};
  const std::string poster2{File(show, "Season02-poster.jpg")};
  CVideoInfoTag tag;
  tag.m_strPath = show;
  KODI::REGEXP::RegExpCache cache;
  const auto seasonsArt = [&tag, &cache]
  {
    KODI::ART::SeasonsArtwork art;
    CVideoInfoScannerArt::GetSeasonThumbs(tag, art, {"poster"}, true,
                                          CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::YES,
                                          &cache);
    return art;
  };

  KODI::ART::SeasonsArtwork matchedInCase{seasonsArt()};
  EXPECT_FALSE(matchedInCase.contains(2));
  EXPECT_EQ(poster1, matchedInCase[1]["poster"]);

  AdvancedSettings()->m_caseSensitiveLocalArtMatch = false;
  KODI::ART::SeasonsArtwork matchedInAnyCase{seasonsArt()};
  EXPECT_EQ(poster2, matchedInAnyCase[2]["poster"]);
}

// A thumb made from a frame of the video is told from the rest of the art shown in the library, as
// decoding the frame competes with a scan
TEST(TestVideoInfoScannerArtPriority, AThumbMadeFromAFrameOfTheVideoIsAFrame)
{
  const std::string video{"smb://host/TV/Show/Show S01E01.mkv"};

  EXPECT_EQ(ArtPriority::FRAME,
            PriorityOfArt(KODI::ART::TYPE::THUMB,
                          CVideoThumbLoader::GetEmbeddedThumbURL(CFileItem{video, false})));
  EXPECT_EQ(ArtPriority::LIST,
            PriorityOfArt(KODI::ART::TYPE::THUMB, "https://image.tmdb.org/t/p/original/still.jpg"));
  EXPECT_EQ(ArtPriority::LIST,
            PriorityOfArt(KODI::ART::TYPE::THUMB, "smb://host/TV/Show/Show S01E01-thumb.jpg"));
  // An image the video holds is read from it, not decoded
  EXPECT_EQ(ArtPriority::LIST, PriorityOfArt(KODI::ART::TYPE::POSTER,
                                             IMAGE_FILES::URLFromFile(video, "video_poster")));
  EXPECT_EQ(
      ArtPriority::BACKGROUND,
      PriorityOfArt(KODI::ART::TYPE::FANART, "https://image.tmdb.org/t/p/original/fanart.jpg"));
}

// A scan caches a thumb made from a frame of the video as it finds it, as it does the rest of the
// art shown in the library, unless the frames are to be extracted after the scrape
TEST(TestVideoInfoScannerArtPriority, AFrameIsCachedAsFoundUnlessFramesAreExtractedAfterTheScrape)
{
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const auto advanced{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const int timing{settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING)};
  const bool framesAfterScrape{advanced->m_bVideoLibraryExtractFramesAfterScrape};
  // In the background, after the scrape
  settings->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING, 1);

  advanced->m_bVideoLibraryExtractFramesAfterScrape = false;
  {
    const CVideoInfoScannerArt art;
    EXPECT_TRUE(art.CachedAsFound(ArtPriority::FRAME));
    EXPECT_TRUE(art.CachedAsFound(ArtPriority::LIST));
    EXPECT_FALSE(art.CachedAsFound(ArtPriority::BACKGROUND));
  }

  advanced->m_bVideoLibraryExtractFramesAfterScrape = true;
  {
    const CVideoInfoScannerArt art;
    EXPECT_FALSE(art.CachedAsFound(ArtPriority::FRAME));
    EXPECT_TRUE(art.CachedAsFound(ArtPriority::LIST));
    EXPECT_FALSE(art.CachedAsFound(ArtPriority::BACKGROUND));
  }

  advanced->m_bVideoLibraryExtractFramesAfterScrape = framesAfterScrape;
  settings->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING, timing);
}
