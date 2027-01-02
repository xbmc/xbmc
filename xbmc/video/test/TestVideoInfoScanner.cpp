/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "FileItem.h"
#include "LangInfo.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "addons/AddonManager.h"
#include "addons/AddonVersion.h"
#include "addons/IAddon.h"
#include "addons/Scraper.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/Directory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Artwork.h"
#include "utils/StreamDetails.h"
#include "utils/URIUtils.h"
#include "video/FilenameAttributes.h"
#include "video/SetInfoTag.h"
#include "video/VideoDatabase.h"
#include "video/VideoDatabaseColumns.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/jobs/VideoLibraryRefreshingJob.h"
#include "video/jobs/VideoLibraryRefreshingSourceJob.h"
#include "video/jobs/VideoLibraryScanningJob.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;

namespace
{
constexpr const char* DB_NAME = "TestVideoInfoScanner";

constexpr const char* SCRAPER_ID = "metadata.test.videoinfoscanner";

//! A movie and tv show scraper whose search results, details and episode guides are files a test
//! writes. Each url it gives names a cache file, which is read in place of fetching the url.
constexpr const char* SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.test.videoinfoscanner" name="Test scraper" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies" library="scraper.xml"
             cachepersistence="01:00"/>
  <extension point="xbmc.metadata.scraper.tvshows" library="scraper.xml"
             cachepersistence="01:00"/>
  <extension point="xbmc.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>)";

//! Searching for a title reads search-<title>.xml, and each other function returns the content of
//! the file its url names
constexpr const char* SCRAPER_XML = R"(<?xml version="1.0" encoding="UTF-8"?>
<scraper framework="1.1">
  <CreateSearchUrl dest="3">
    <RegExp input="$$1" output="&lt;url cache=&quot;search-$$1.xml&quot;&gt;http://scraper.invalid/$$1&lt;/url&gt;" dest="3">
      <expression/>
    </RegExp>
  </CreateSearchUrl>
  <GetSearchResults dest="3">
    <RegExp input="$$1" output="$$1" dest="3"><expression/></RegExp>
  </GetSearchResults>
  <GetDetails dest="3">
    <RegExp input="$$1" output="$$1" dest="3"><expression/></RegExp>
  </GetDetails>
  <GetEpisodeList dest="3">
    <RegExp input="$$1" output="$$1" dest="3"><expression/></RegExp>
  </GetEpisodeList>
  <GetEpisodeDetails dest="3">
    <RegExp input="$$1" output="$$1" dest="3"><expression/></RegExp>
  </GetEpisodeDetails>
</scraper>)";

constexpr const char* OTHER_SCRAPER_ID = "metadata.alternative.videoinfoscanner";

//! Another movie and tv show scraper, which the add-on manager is given. It recognises a url to
//! other.invalid, whose content is read from other-<id>.xml. Its id sorts before metadata.local,
//! where the search for an nfo's url once stopped, so that it would be asked.
constexpr const char* OTHER_SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.alternative.videoinfoscanner" name="Other test scraper" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies" library="scraper.xml"/>
  <extension point="xbmc.metadata.scraper.tvshows" library="scraper.xml"/>
  <extension point="xbmc.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>)";

constexpr const char* OTHER_SCRAPER_XML = R"(<?xml version="1.0" encoding="UTF-8"?>
<scraper framework="1.1">
  <NfoUrl dest="3">
    <RegExp input="$$1" output="&lt;url cache=&quot;other-\1.xml&quot;&gt;http://other.invalid/\1&lt;/url&gt;" dest="3">
      <expression>other\.invalid/([0-9]+)</expression>
    </RegExp>
  </NfoUrl>
  <CreateSearchUrl dest="3">
    <RegExp input="$$1" output="&lt;url&gt;http://other.invalid/search&lt;/url&gt;" dest="3">
      <expression/>
    </RegExp>
  </CreateSearchUrl>
  <GetEpisodeList dest="3">
    <RegExp input="$$1" output="$$1" dest="3"><expression/></RegExp>
  </GetEpisodeList>
</scraper>)";

//! The test's database, named as CVideoDatabase::Open() names the one the settings give it
class TestDatabase : public CVideoDatabase
{
public:
  using CDatabase::GetSchemaVersion;
};

//! A refresh without its GUI, of the test's database
class TestRefreshingJob : public CVideoLibraryRefreshingJob
{
public:
  using CVideoLibraryRefreshingJob::CVideoLibraryRefreshingJob;
  using CVideoLibraryRefreshingJob::Work;
};

//! A refresh of a source of the test's database, whose movies are each refreshed with a database
//! of their own
class TestRefreshingSourceJob : public CVideoLibraryRefreshingSourceJob
{
public:
  using CVideoLibraryRefreshingSourceJob::CVideoLibraryRefreshingSourceJob;
  using CVideoLibraryRefreshingSourceJob::Work;
};

//! A scan without its GUI: Start() needs one, so the folders are scanned with DoScan()
class TestScanner : public CVideoInfoScanner
{
public:
  explicit TestScanner(const DatabaseSettings& settings,
                       bool ignoreVideoExtras = false,
                       bool clean = false)
  {
    m_database.Connect(settings.name, settings, false);
    m_similarVideoAction = SimilarVideoScanAction::NONE;
    m_ignoreVideoExtras = ignoreVideoExtras;
    m_bClean = clean;
  }

  //! Looks the videos up with this scraper, which the add-on manager doesn't know of. The path's
  //! scraper is looked for here before it is asked.
  void UseScraper(const ADDON::ScraperPtr& scraper)
  {
    m_scraperCache.try_emplace(scraper->ID() + ADDON::TranslateContent(scraper->Content()),
                               scraper);
  }

  //! As Start() and Process() do
  void Scan(const std::string& directory)
  {
    m_pathsToScan.insert(directory);
    std::vector<std::pair<int, std::string>> subPaths;
    m_database.GetSubPaths(directory, subPaths);
    for (const auto& [_, path] : subPaths)
      m_pathsToScan.insert(path);

    while (!m_pathsToScan.empty())
    {
      // A copy, as DoScan() first removes the path from the set
      const std::string folder{*m_pathsToScan.begin()};
      DoScan(folder);
      std::erase_if(m_pathsToScan,
                    [this, &folder](const std::string& path)
                    {
                      if (!path.starts_with(folder))
                        return false;
                      if (m_bClean)
                        m_pathsToClean.insert(m_database.GetPathId(path));
                      return true;
                    });
    }

    if (m_bClean)
      m_database.CleanDatabase(nullptr, m_pathsToClean, false);
  }

  //! As a scan adds the main playlists found on a disc, with grouping of similar videos on
  InfoRet AddPlaylists(const CFileItemList& playlists)
  {
    m_similarVideoAction = SimilarVideoScanAction::AUTO;
    return AddBlurayPlaylistVersions(playlists, nullptr, true, false);
  }

  //! Groups the similar videos it finds without asking
  void GroupSimilarVideos() { m_similarVideoAction = SimilarVideoScanAction::AUTO; }

  //! As a scan does with a movie it has added, with grouping of similar videos on
  std::pair<VersionConversionResult, int> GroupWithSimilar(int dbId)
  {
    GroupSimilarVideos();
    return ProcessVideoVersion(VideoDbContentType::MOVIES, dbId);
  }

  using CVideoInfoScanner::EnumerateSeriesFolder;
  using CVideoInfoScanner::GetMovieIdentifier;
  using EpisodeResult = CVideoInfoScanner::EpisodeResult;

  CVideoDatabase& Database() { return m_database; }
};

class TestVideoInfoScanner : public ::testing::Test
{
protected:
  void SetUp() override
  {
    // A folder of each test's own, as the directory cache may still hold another test's listing
    m_root = URIUtils::AddFileToFolder(
        CSpecialProtocol::TranslatePath("special://temp/TestVideoInfoScanner/"),
        ::testing::UnitTest::GetInstance()->current_test_info()->name());
    URIUtils::AddSlashAtEnd(m_root);
    XFILE::CDirectory::RemoveRecursive(m_root);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_root));

    // A refresh opens the database the settings name, as does the scanner it adds the video again
    // with, once the database manager has updated the profile's databases. The settings name the
    // test's database, which Open() gives its version.
    if (!CServiceBroker::GetDatabaseManager().CanOpen("MyVideos"))
    {
      ASSERT_TRUE(CServiceBroker::GetDatabaseManager().Initialize());
    }
    m_settings.type = "sqlite3";
    m_settings.name = DB_NAME;
    m_settings.host = CSpecialProtocol::TranslatePath("special://temp/");
    auto& videoDatabase{
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_databaseVideo};
    m_videoDatabase = videoDatabase;
    videoDatabase = m_settings;
    m_settings.name += std::to_string(m_db.GetSchemaVersion());
    ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
              m_db.Connect(m_settings.name, m_settings, true));

    // The test environment has no announcement manager. An unstarted one only queues them.
    m_previousAnnouncementManager = CServiceBroker::GetAnnouncementManager();
    CServiceBroker::RegisterAnnouncementManager(
        std::make_shared<ANNOUNCEMENT::CAnnouncementManager>());
    // Neither has it the cache of what discs hold, which reading a disc's playlists fills
    m_previousDiscCache = CServiceBroker::GetBlurayDiscCache();
    CServiceBroker::RegisterBlurayDiscCache(std::make_shared<XFILE::CBlurayDiscCache>());

    // A movie source using folder names, whose movies are read from their nfos. The clean looks
    // for each file's video source among the sources.
    CMediaSource source;
    source.FromNameAndPaths(m_root, {m_root});
    CMediaSourceSettings::GetInstance().GetSources("video")->push_back(source);
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='movies', strScraper='metadata.local', useFolderNames=1, "
        "scanRecursive=2147483647, noUpdate=0 WHERE idPath=%i",
        m_db.AddPath(m_root))));
  }

  void TearDown() override
  {
    std::erase_if(*CMediaSourceSettings::GetInstance().GetSources("video"),
                  [this](const CMediaSource& source) { return source.strPath == m_root; });
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoLibraryUseFastHash =
        m_fastHash;
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoScannerIgnoreErrors =
        m_ignoreErrors;
    if (!m_installedScraper.empty())
    {
      CServiceBroker::GetAddonMgr().UnloadAddon(SCRAPER_ID);
      XFILE::CDirectory::RemoveRecursive(m_installedScraper);
    }
    if (!m_otherScraper.empty())
    {
      CServiceBroker::GetAddonMgr().UnloadAddon(OTHER_SCRAPER_ID);
      XFILE::CDirectory::RemoveRecursive(m_otherScraper);
      XFILE::CDirectory::RemoveRecursive(ScraperCacheFolder(OTHER_SCRAPER_ID));
    }
    if (m_similarVideoAction >= 0)
      CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
          CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION, m_similarVideoAction);
    if (m_extractThumbs)
      CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
          CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, *m_extractThumbs);
    if (m_scraperInfo)
    {
      CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
          CSettings::SETTING_EVENTLOG_ENABLED, m_eventLog);
      XFILE::CDirectory::RemoveRecursive(m_scraperInfo->Path());
      XFILE::CDirectory::RemoveRecursive(ScraperCacheFolder());
    }

    CServiceBroker::UnregisterAnnouncementManager();
    if (m_previousAnnouncementManager)
      CServiceBroker::RegisterAnnouncementManager(m_previousAnnouncementManager);
    if (m_previousDiscCache)
      CServiceBroker::RegisterBlurayDiscCache(m_previousDiscCache);
    else
      CServiceBroker::UnregisterBlurayDiscCache();

    if (m_videoDatabase)
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_databaseVideo =
          *m_videoDatabase;
    m_db.Close();
    XFILE::CFile::Delete(m_settings.host + m_settings.name + ".db");
    XFILE::CDirectory::RemoveRecursive(m_root);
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

  //! A full nfo, so the movie is added without a scraper
  static void Nfo(const std::string& folder, const std::string& name, const std::string& title)
  {
    File(folder, name, "<movie><title>" + title + "</title></movie>");
  }

  //! A movie in a folder of its own, named by its folder's nfo
  static std::string FolderMovie(const std::string& folder, const std::string& file)
  {
    Nfo(folder, "movie.nfo", URIUtils::GetFileName(folder.substr(0, folder.size() - 1)));
    return File(folder, file);
  }

  //! A dvd folder rip
  //! \return the rip's VIDEO_TS.IFO
  static std::string DvdRip(const std::string& folder)
  {
    const std::string videoTs{Folder(folder, "VIDEO_TS")};
    const std::string disc{File(videoTs, "VIDEO_TS.IFO")};
    File(videoTs, "VTS_01_0.IFO");
    File(videoTs, "VTS_01_1.VOB");
    return disc;
  }

  //! What a scan makes of a disc rip in a folder depends on whether its folder was scanned before,
  //! which the hash of the folder holding it doesn't, so that the next scan doesn't look at it again
  void FolderHoldingADiscRipKeepsItsHash(bool dvd)
  {
    const std::string folder{Folder(m_root, "Film (2010)")};
    Nfo(folder, "movie.nfo", "Film");
    if (dvd)
      DvdRip(folder);
    else
      BlurayRip(folder);
    Scan();
    ASSERT_EQ(1, CountMovies());
    std::string first;
    ASSERT_TRUE(m_db.GetPathHash(m_root, first));

    Scan();

    std::string second;
    ASSERT_TRUE(m_db.GetPathHash(m_root, second));
    EXPECT_EQ(first, second);
  }

  //! A bluray folder rip, with the backup copy of its index that a BDMV folder holds
  //! \return the rip's index.bdmv
  static std::string BlurayRip(const std::string& folder)
  {
    const std::string bdmv{Folder(folder, "BDMV")};
    const std::string index{File(bdmv, "index.bdmv")};
    File(bdmv, "MovieObject.bdmv");
    File(Folder(bdmv, "BACKUP"), "index.bdmv");
    File(Folder(bdmv, "PLAYLIST"), "00000.mpls");
    File(Folder(bdmv, "STREAM"), "00000.m2ts");
    return index;
  }

  //! A bluray folder rip whose only playlist, of an hour, the disc cache holds as if it was read
  //! \return the rip's index.bdmv
  static std::string BlurayRipOfPlaylist(const std::string& folder, unsigned int playlist)
  {
    const std::string index{BlurayRip(folder)};
    XFILE::PlaylistInformation information;
    information.playlist = playlist;
    information.duration = std::chrono::hours{1};
    information.clips = {1};
    const auto title{std::make_shared<CFileItem>(
        URIUtils::GetBlurayPlaylistPath(index, static_cast<int>(playlist)), false)};
    CFileItemList titles;
    titles.Add(title);

    const auto cache{CServiceBroker::GetBlurayDiscCache()};
    const std::string disc{CURL{title->GetPath()}.GetHostName()};
    // As CBlurayDirectory identifies the disc, so that it doesn't drop what is cached
    struct __stat64 st = {};
    EXPECT_EQ(0, XFILE::CFile::Stat(index, &st));
    cache->CheckDisc(disc, std::to_string(st.st_mtime) + ":" + std::to_string(st.st_size));
    cache->SetMaps(disc, {{playlist, information}},
                   {{1, {.duration = information.duration, .playlists = {playlist}}}}, titles);
    return index;
  }

  //! Moves a folder's modified time on, as adding or removing a file does, a second or more later
  static void Touch(const std::string& folder)
  {
    const std::filesystem::path path{
        std::u8string{reinterpret_cast<const char8_t*>(folder.data()), folder.size()}};
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) +
                                               std::chrono::hours{1});
  }

  void Scan(bool ignoreVideoExtras = false, bool clean = false, const std::string& path = {})
  {
    TestScanner scanner{m_settings, ignoreVideoExtras, clean};
    if (m_scraperInfo)
      scanner.UseScraper(std::make_shared<ADDON::CScraper>(m_scraperInfo, m_scraperType));
    if (m_similarVideoAction >= 0)
      scanner.GroupSimilarVideos();
    scanner.Scan(path.empty() ? m_root : path);
  }

  //! Looks the source's videos up with the test scraper, rather than reading them only from their
  //! nfos. A failed lookup is passed over, as it would otherwise ask whether to carry on.
  void UseTestScraper(ADDON::AddonType type)
  {
    const std::string addon{Folder(
        CSpecialProtocol::TranslatePath("special://temp/TestVideoInfoScanner/"), SCRAPER_ID)};
    File(addon, "addon.xml", SCRAPER_ADDON);
    File(addon, "scraper.xml", SCRAPER_XML);
    m_scraperInfo = ADDON::CAddonInfoBuilder::Generate(addon);
    ASSERT_TRUE(m_scraperInfo);
    m_scraperType = type;

    ASSERT_TRUE(m_db.ExecuteQuery(
        m_db.PrepareSQL("UPDATE path SET strScraper='%s', strSettings='' WHERE idPath=%i",
                        SCRAPER_ID, m_db.GetPathId(m_root))));
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoScannerIgnoreErrors =
        true;
    // A video with no information found is logged as an event, which is sent to the GUI a test
    // doesn't have
    m_eventLog = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
        CSettings::SETTING_EVENTLOG_ENABLED);
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
        CSettings::SETTING_EVENTLOG_ENABLED, false);
  }

  //! Installs the test scraper, as a refresh finds the scraper of a path through the add-on manager
  void InstallTestScraper()
  {
    const std::string addons{CSpecialProtocol::TranslatePath("special://home/addons/")};
    static_cast<void>(XFILE::CDirectory::Create(addons));
    m_installedScraper = Folder(addons, SCRAPER_ID);
    File(m_installedScraper, "addon.xml", SCRAPER_ADDON);
    File(m_installedScraper, "scraper.xml", SCRAPER_XML);
    ASSERT_TRUE(CServiceBroker::GetAddonMgr().FindAddon(SCRAPER_ID, ADDON::ORIGIN_SYSTEM,
                                                        ADDON::CAddonVersion{"1.0.0"}));
  }

  //! Installs the other scraper. Neither scraper can fetch the url it recognises, nor does the
  //! other one find an episode guide.
  void InstallOtherScraper()
  {
    const std::string addons{CSpecialProtocol::TranslatePath("special://home/addons/")};
    static_cast<void>(XFILE::CDirectory::Create(addons));
    m_otherScraper = Folder(addons, OTHER_SCRAPER_ID);
    File(m_otherScraper, "addon.xml", OTHER_SCRAPER_ADDON);
    File(m_otherScraper, "scraper.xml", OTHER_SCRAPER_XML);
    // Found rather than loaded, as loading publishes an event through the job manager a test
    // doesn't have
    ASSERT_TRUE(CServiceBroker::GetAddonMgr().FindAddon(OTHER_SCRAPER_ID, ADDON::ORIGIN_SYSTEM,
                                                        ADDON::CAddonVersion{"1.0.0"}));
    ScraperFile("guide.xml", "<error/>", OTHER_SCRAPER_ID);
    ScraperFile("other-1.xml", "<error/>", OTHER_SCRAPER_ID);
    ScraperFile("other-1.xml", "<error/>");
  }

  static std::string ScraperCacheFolder(const std::string& scraper = SCRAPER_ID)
  {
    return URIUtils::AddFileToFolder(
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_cachePath, "scrapers",
        scraper);
  }

  //! What a test scraper returns for a url naming this file
  static void ScraperFile(const std::string& name,
                          const std::string& content,
                          const std::string& scraper = SCRAPER_ID)
  {
    static_cast<void>(XFILE::CDirectory::Create(ScraperCacheFolder(scraper)));
    File(ScraperCacheFolder(scraper), name, content);
  }

  //! Searching for the title finds it, with the details in details-<title>.xml
  static void Found(const std::string& title)
  {
    ScraperFile("search-" + title + ".xml",
                "<results><entity><title>" + title + "</title><url cache=\"details-" + title +
                    ".xml\">http://scraper.invalid/details/" + title + "</url></entity></results>");
  }

  //! Searching for the title fails, as when the site can't be reached
  static void SearchFails(const std::string& title)
  {
    ScraperFile("search-" + title + ".xml", "<error><message>Search failed</message></error>");
  }

  //! The title's details, once found
  static void Details(const std::string& title, const std::string& details)
  {
    ScraperFile("details-" + title + ".xml", details);
  }

  //! The title is found, but its details can't be retrieved
  static void DetailsFail(const std::string& title)
  {
    Found(title);
    Details(title, "<error/>");
  }

  bool IsExtraOf(const std::string& path, int idMovie)
  {
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(path)};
    return asset.m_assetType == VideoAssetType::EXTRA && asset.m_idMedia == idMovie;
  }

  bool IsVersionOf(const std::string& path, int idMovie)
  {
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(path)};
    return asset.m_assetType == VideoAssetType::VERSION && asset.m_idMedia == idMovie;
  }

  int CountExtras()
  {
    return m_db.GetSingleValueInt(m_db.PrepareSQL(
        "SELECT COUNT(*) FROM videoversion WHERE itemType=%i", VideoAssetType::EXTRA));
  }

  int CountMovies() { return m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"); }

  //! Searching for Film finds it, with its tmdb id
  static void FilmFound()
  {
    Found("Film");
    Details(
        "Film",
        R"(<details><title>Film</title><uniqueid type="tmdb" default="true">100</uniqueid></details>)");
  }

  //! Refreshes a movie as the information dialog does, or as a refresh of a source does each of
  //! its movies, from the movie as it was listed
  bool Refresh(const CVideoInfoTag& listed)
  {
    TestRefreshingJob refresh{std::make_shared<CFileItem>(listed), true, false};
    return refresh.Work(m_db);
  }

  //! "(Disc n)" is a localised string, which a test naming a movie by its disc loads
  struct Strings
  {
    Strings() : strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()}
    {
      loaded = strings.Load(g_langInfo.GetLanguagePath(), "resource.language.en_gb");
    }
    ~Strings() { strings.Clear(); }

    CLocalizeStrings& strings;
    bool loaded{false};
  };

  //! A movie of its own of the same film, as one disc of it added before grouping. An imdb id
  //! is given when it has one as well as its tmdb id.
  int AddFilm(const std::string& file, const std::string& imdb = {})
  {
    CVideoInfoTag tag;
    tag.m_strTitle = "Film";
    tag.m_strFileNameAndPath = file;
    tag.m_strPath = URIUtils::GetDirectory(file);
    tag.SetUniqueID("100", "tmdb", true);
    if (!imdb.empty())
      tag.SetUniqueID(imdb, "imdb");
    return m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{});
  }

  //! A movie of another film, which isn't grouped with that of AddFilm()
  int AddOtherFilm(const std::string& file)
  {
    CVideoInfoTag tag;
    tag.m_strTitle = "Other";
    tag.m_strFileNameAndPath = file;
    return m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{});
  }

  void SetVideoWidth(const std::string& file, int width)
  {
    auto* const video{new CStreamDetailVideo()};
    video->m_iWidth = width;
    video->m_iHeight = 1080;
    CStreamDetails streams;
    streams.AddStream(video); // takes ownership
    ASSERT_TRUE(m_db.SetStreamDetailsForFile(streams, file));
  }

  //! Refreshes a movie stored as a whole disc that another movie is on a playlist of. It's read
  //! again where it is, and the other movie stays as it was.
  void RefreshAMovieStoredAsADiscHoldingAnother(const std::string& disc,
                                                const std::string& playlist,
                                                const std::string& title)
  {
    const int idFilm{AddFilm(disc)};
    ASSERT_GT(idFilm, 0);
    m_db.AddTagToItem(idFilm, m_db.AddTag("Old"), MediaTypeMovie);
    CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::EXTRA, extra));
    m_db.SetPlayCount(CFileItem{disc, false}, 3);
    SetVideoWidth(disc, 1920);
    const int idOther{AddOtherFilm(playlist)};
    ASSERT_GT(idOther, 0);
    ASSERT_NE(idFilm, idOther);
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(2, CountMovies());
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ(disc, tag.m_strFileNameAndPath);
    EXPECT_EQ(title, tag.m_strTitle);
    EXPECT_TRUE(tag.m_tags.empty());
    EXPECT_EQ("100", tag.GetUniqueID("tmdb"));
    EXPECT_EQ(3, tag.GetPlayCount());
    EXPECT_EQ(1920, tag.m_streamDetails.GetVideoWidth());
    EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
    EXPECT_EQ(idOther, m_db.GetMovieId(playlist));
    EXPECT_EQ("Other", m_db.GetMovieTitle(idOther));
  }

  //! A movie without art is given a thumbnail generated from the video, and a test has no texture
  //! cache to cache it in
  void DontExtractThumbs()
  {
    const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
    m_extractThumbs = settings->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB);
    settings->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, false);
  }

  //! Groups the similar videos found without asking, as the setting's default does
  void GroupSimilarVideosAutomatically()
  {
    const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
    m_similarVideoAction = settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION);
    settings->SetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION,
                     static_cast<int>(SimilarVideoScanAction::AUTO));
  }

  //! A refresh removes a movie before adding it again, so one whose details can't be read is
  //! kept. The movie has no nfo, or one that overrides some of the details it is looked up for.
  void RefreshThatCantReadTheDetails(bool overrideNfo)
  {
    UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
    InstallTestScraper();
    const std::string folder{Folder(m_root, "Afilm")};
    const std::string film{File(folder, "Afilm.mkv")};
    if (overrideNfo)
      File(folder, "Afilm.nfo", "<movie override=\"true\"><title>Afilm</title></movie>");
    Found("Afilm");
    Details("Afilm", "<details><title>Afilm</title></details>");
    Scan();
    const int idMovie{m_db.GetMovieId(film)};
    ASSERT_GT(idMovie, 0);

    DetailsFail("Afilm");
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idMovie));
    TestRefreshingJob refresh{std::make_shared<CFileItem>(tag), true, false};
    refresh.Work(m_db);

    EXPECT_EQ(idMovie, m_db.GetMovieId(film));
  }

  std::string m_root;
  DatabaseSettings m_settings;
  std::optional<DatabaseSettings> m_videoDatabase;
  TestDatabase m_db;
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_previousAnnouncementManager;
  std::shared_ptr<XFILE::CBlurayDiscCache> m_previousDiscCache;
  const bool m_fastHash{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoLibraryUseFastHash};
  const bool m_ignoreErrors{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoScannerIgnoreErrors};
  ADDON::AddonInfoPtr m_scraperInfo;
  ADDON::AddonType m_scraperType{ADDON::AddonType::SCRAPER_MOVIES};
  bool m_eventLog{false};
  std::string m_otherScraper;
  std::string m_installedScraper;
  int m_similarVideoAction{-1};
  std::optional<bool> m_extractThumbs;
};
} // namespace

// The backup copy of the index is matched too by a pattern found anywhere in the path, as an air
// date is
TEST_F(TestVideoInfoScanner, ABlurayRipOfADatedEpisodeIsOneEpisode)
{
  const std::string show{Folder(m_root, "Show")};
  BlurayRip(Folder(show, "Show.2023-11-05"));

  TestScanner scanner{m_settings};
  CFileItem item{show, true};
  EPISODELIST episodes;
  EXPECT_EQ(TestScanner::EpisodeResult::FOUND_EPISODES,
            scanner.EnumerateSeriesFolder(&item, episodes));

  EXPECT_EQ(1U, episodes.size());
}

TEST_F(TestVideoInfoScanner, AddingASetLeavesTheDatabaseAsItWas)
{
  TestScanner scanner{m_settings};
  CVideoDatabase& database{scanner.Database()};
  ASSERT_TRUE(database.IsOpen());

  CSetInfoTag set;
  set.SetTitle("Collection");
  EXPECT_TRUE(scanner.AddSet(set));

  // Close() only closes once it has been called as often as Open()
  database.Close();
  EXPECT_FALSE(database.IsOpen());
}

TEST_F(TestVideoInfoScanner, ACancelledScanDoesNotHideTheSameScanAskedForAgain)
{
  CVideoLibraryScanningJob cancelled{m_root};
  const CVideoLibraryScanningJob again{m_root};
  ASSERT_TRUE(cancelled.Equals(&again));

  cancelled.Cancel();

  EXPECT_FALSE(cancelled.Equals(&again));
}

// Movies

TEST_F(TestVideoInfoScanner, AMovieIsAddedFromItsNfo)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_EQ("Film (2010)", m_db.GetSingleValue("SELECT c00 FROM movie"));
}

TEST_F(TestVideoInfoScanner, AMovieAddedToAScannedFolderIsFound)
{
  Nfo(m_root, "First.nfo", "First");
  File(m_root, "First.mkv");
  Scan();
  ASSERT_EQ(1, CountMovies());

  Nfo(m_root, "Second.nfo", "Second");
  const std::string second{File(m_root, "Second.mkv")};
  Touch(m_root);
  Scan();

  EXPECT_GT(m_db.GetMovieId(second), 0);
  EXPECT_EQ(2, CountMovies());
}

TEST_F(TestVideoInfoScanner, AnUnchangedFolderAddsNothingAgain)
{
  FolderMovie(Folder(m_root, "Film (2010)"), "Film (2010).mkv");
  Scan();

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM files"));
}

TEST_F(TestVideoInfoScanner, AMovieDeletedIsCleanedOnUpdate)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  Scan();
  ASSERT_EQ(1, CountMovies());

  ASSERT_TRUE(XFILE::CFile::Delete(movie));
  Touch(folder);
  Scan(false, true);

  EXPECT_EQ(0, CountMovies());
}

TEST_F(TestVideoInfoScanner, AFileStackIsOneMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010) cd1.mkv");
  File(folder, "Film (2010) cd2.mkv");

  Scan();

  ASSERT_EQ(1, CountMovies());
  EXPECT_TRUE(m_db.GetSingleValue("SELECT strFileName FROM movie_view").starts_with("stack://"));
}

TEST_F(TestVideoInfoScanner, AFolderStackIsOneMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  File(Folder(folder, "Film CD1"), "Film.mkv");
  File(Folder(folder, "Film CD2"), "Film.mkv");

  Scan();

  ASSERT_EQ(1, CountMovies());
  EXPECT_TRUE(m_db.GetSingleValue("SELECT strFileName FROM movie_view").starts_with("stack://"));
}

TEST_F(TestVideoInfoScanner, AFolderHoldingADiscRipKeepsItsHash)
{
  FolderHoldingADiscRipKeepsItsHash(false);
}

TEST_F(TestVideoInfoScanner, AFolderHoldingADvdRipKeepsItsHash)
{
  FolderHoldingADiscRipKeepsItsHash(true);
}

// A disc joining the movie of another disc of it makes the movie span the discs, so it isn't
// named by the one it was added from
TEST_F(TestVideoInfoScanner, AMovieADiscJoinsIsNotNamedByItsOtherDisc)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(Folder(folder, "Disc 1"), "Film.mkv")};
  Scan();
  const int idMovie{m_db.GetMovieId(first)};
  ASSERT_GT(idMovie, 0);
  ASSERT_EQ("Film (Disc 1)", m_db.GetMovieTitle(idMovie));

  const std::string second{File(Folder(folder, "Disc 2"), "Film.mkv")};
  Touch(folder);
  Scan();

  EXPECT_EQ(idMovie, m_db.GetMovieId(second));
  EXPECT_EQ("Film", m_db.GetMovieTitle(idMovie));
}

TEST_F(TestVideoInfoScanner, ABlurayFolderRipIsOneMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  const std::string disc{BlurayRip(folder)};

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_GT(m_db.GetMovieId(disc), 0);
}

#ifdef HAVE_LIBBLURAY
// An exported nfo of a stack of a bluray and a dvd records each version on the bluray by its
// playlist: each is that playlist, and the movie keeps the stack
TEST_F(TestVideoInfoScanner, TheVersionsAnNfoRecordsForAStackAreThePlaylistsOfItsBluray)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string bluray{BlurayRip(Folder(folder, "Part 1"))};
  const std::string dvd{DvdRip(Folder(folder, "Part 2"))};
  // With the streamdetails an export writes, which spare reading the discs
  const std::string streamDetails{"<fileinfo><streamdetails><video><codec>h264</codec>"
                                  "<durationinseconds>600</durationinseconds></video>"
                                  "</streamdetails></fileinfo>"};
  std::string nfo{"<movies><movie><title>Film</title>" + streamDetails + "</movie>"};
  for (const int playlist : {805, 806})
    nfo += "<movie><title>Film</title><playlist>" + std::to_string(playlist) +
           "</playlist><videoassettitle>Version " + std::to_string(playlist) +
           "</videoassettitle><videoassettype>1</videoassettype>" + streamDetails + "</movie>";
  File(URIUtils::GetDirectory(bluray), "index.nfo", nfo + "</movies>");

  Scan();

  ASSERT_EQ(1, CountMovies());
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ(idMovie, m_db.GetMovieId("stack://" + bluray + " , " + dvd));
  EXPECT_TRUE(IsVersionOf(URIUtils::GetBlurayPlaylistPath(bluray, 805), idMovie));
  EXPECT_TRUE(IsVersionOf(URIUtils::GetBlurayPlaylistPath(bluray, 806), idMovie));
}

// An entry of an exported nfo of a stack that differs from the movie only on a part the stack has
// lost is placed on the movie's file, so is skipped rather than take it
TEST_F(TestVideoInfoScanner, AnNfoEntryOfAStackOnTheMoviesFileIsSkipped)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string bluray{BlurayRip(Folder(folder, "Part 1"))};
  const std::string dvd{DvdRip(Folder(folder, "Part 2"))};
  const std::string streamDetails{"<fileinfo><streamdetails><video><codec>h264</codec>"
                                  "<durationinseconds>600</durationinseconds></video>"
                                  "</streamdetails></fileinfo>"};
  const std::string part1{"<part><file>index.bdmv</file><playlist>800</playlist></part>"};
  File(URIUtils::GetDirectory(bluray), "index.nfo",
       "<movies><movie><title>Film</title><stack>" + part1 + "</stack>" + streamDetails +
           "</movie><movie><title>Film</title><stack>" + part1 +
           "<part><file>../../Part 3/BDMV/index.bdmv</file><playlist>801</playlist></part>"
           "</stack><videoassettitle>Director's Cut</videoassettitle>"
           "<videoassettype>1</videoassettype>" +
           streamDetails + "</movie></movies>");

  Scan();

  ASSERT_EQ(1, CountMovies());
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  const std::string movie{"stack://" + URIUtils::GetBlurayPlaylistPath(bluray, 800) + " , " + dvd};
  EXPECT_EQ(idMovie, m_db.GetMovieId(movie));
  // The entry would otherwise have renamed the movie's only version
  EXPECT_TRUE(IsVersionOf(movie, idMovie));
  EXPECT_NE("Director's Cut", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM videoversion"));
}
#endif

TEST_F(TestVideoInfoScanner, PlaylistsOfADiscAlreadyInTheLibraryKeepTheirMovie)
{
  const std::string disc{File(Folder(m_root, "Film (2010)"), "FILM.iso")};
  const std::string main{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const std::string other{URIUtils::GetBlurayPlaylistPath(disc, 800)};

  CVideoInfoTag tag;
  tag.m_strTitle = "Film";
  tag.m_strFileNameAndPath = main;
  tag.m_strPath = URIUtils::GetDirectory(main);
  const int idMovie{m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);
  CFileItem version{other, false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));

  CFileItemList playlists;
  playlists.Add(std::make_shared<CFileItem>(main, false));
  playlists.Add(std::make_shared<CFileItem>(other, false));
  TestScanner scanner{m_settings};
  EXPECT_EQ(CInfoScanner::InfoRet::HAVE_ALREADY, scanner.AddPlaylists(playlists));

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(idMovie, m_db.GetMovieId(main));
  EXPECT_EQ(idMovie, m_db.GetMovieId(other));
}

// The discs of a movie, added as movies of their own, become one as one of them is added again
TEST_F(TestVideoInfoScanner, DiscsOfAMovieInItsFolderBecomeOneMovie)
{
  GroupSimilarVideosAutomatically();
  const std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  const std::string first{URIUtils::AddFileToFolder(folder, "Disc 1", "Film.mkv")};
  const std::string second{URIUtils::AddFileToFolder(folder, "Disc 2", "Film.mkv")};
  const std::string third{URIUtils::AddFileToFolder(folder, "Disc 3", "Film.mkv")};
  const int idFirst{AddFilm(first)};
  ASSERT_GT(idFirst, 0);
  ASSERT_GT(AddFilm(third), 0);
  const int idSecond{AddFilm(second)};
  ASSERT_GT(idSecond, 0);

  TestScanner scanner{m_settings};
  EXPECT_EQ(VersionConversionResult::SUCCESS, scanner.GroupWithSimilar(idSecond).first);

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(idFirst, m_db.GetMovieId(first));
  EXPECT_EQ(idFirst, m_db.GetMovieId(second));
  EXPECT_EQ(idFirst, m_db.GetMovieId(third));
}

// The movie of the lowest disc of those already in the library is kept, though the disc added is
// lower, as they may hold what the user set on them
TEST_F(TestVideoInfoScanner, ALowerDiscAddedJoinsTheMovieOfTheLowestDiscAlreadyThere)
{
  GroupSimilarVideosAutomatically();
  const std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  const std::string first{URIUtils::AddFileToFolder(folder, "Disc 1", "Film.mkv")};
  const std::string second{URIUtils::AddFileToFolder(folder, "Disc 2", "Film.mkv")};
  const std::string third{URIUtils::AddFileToFolder(folder, "Disc 3", "Film.mkv")};
  ASSERT_GT(AddFilm(third), 0);
  const int idSecond{AddFilm(second)};
  ASSERT_GT(idSecond, 0);
  const int idFirst{AddFilm(first)};
  ASSERT_GT(idFirst, 0);

  TestScanner scanner{m_settings};
  EXPECT_EQ(VersionConversionResult::SUCCESS, scanner.GroupWithSimilar(idFirst).first);

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(idSecond, m_db.GetMovieId(first));
  EXPECT_EQ(idSecond, m_db.GetMovieId(second));
  EXPECT_EQ(idSecond, m_db.GetMovieId(third));
}

// A copy elsewhere may be kept apart on purpose, so only the disc beside the movie joins it
TEST_F(TestVideoInfoScanner, ACopyOfAMovieInAnotherFolderStaysApart)
{
  GroupSimilarVideosAutomatically();
  const std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  const std::string first{URIUtils::AddFileToFolder(folder, "Disc 1", "Film.mkv")};
  const std::string second{URIUtils::AddFileToFolder(folder, "Disc 2", "Film.mkv")};
  const std::string copy{URIUtils::AddFileToFolder(m_root, "Film Copy (2010)", "Film.mkv")};
  const int idFirst{AddFilm(first)};
  ASSERT_GT(idFirst, 0);
  const int idCopy{AddFilm(copy)};
  ASSERT_GT(idCopy, 0);
  const int idSecond{AddFilm(second)};
  ASSERT_GT(idSecond, 0);

  TestScanner scanner{m_settings};
  EXPECT_EQ(VersionConversionResult::SUCCESS, scanner.GroupWithSimilar(idSecond).first);

  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(idFirst, m_db.GetMovieId(second));
  EXPECT_EQ(idCopy, m_db.GetMovieId(copy));
}

// Without a movie beside it, there is no telling which of several similar movies it belongs to
TEST_F(TestVideoInfoScanner, AMovieWithSeveralSimilarMoviesElsewhereStaysApart)
{
  GroupSimilarVideosAutomatically();
  const int idMovie{AddFilm(URIUtils::AddFileToFolder(m_root, "Film (2010)", "Film.mkv"))};
  ASSERT_GT(idMovie, 0);
  ASSERT_GT(AddFilm(URIUtils::AddFileToFolder(m_root, "Film Copy (2010)", "Film.mkv")), 0);
  ASSERT_GT(AddFilm(URIUtils::AddFileToFolder(m_root, "Film Other (2010)", "Film.mkv")), 0);

  TestScanner scanner{m_settings};
  EXPECT_EQ(VersionConversionResult::CANCELLED, scanner.GroupWithSimilar(idMovie).first);

  EXPECT_EQ(3, CountMovies());
}

// A stack plays the discs of a movie in turn, so isn't one of them, and stays apart as they become
// one movie
TEST_F(TestVideoInfoScanner, AStackOfTheDiscsOfAMovieStaysApartAsTheyBecomeOne)
{
  GroupSimilarVideosAutomatically();
  const std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  const std::string first{URIUtils::AddFileToFolder(folder, "Disc 1", "Film.mkv")};
  const std::string second{URIUtils::AddFileToFolder(folder, "Disc 2", "Film.mkv")};
  const std::string stack{"stack://" + first + " , " + second};
  const int idFirst{AddFilm(first)};
  ASSERT_GT(idFirst, 0);
  const int idSecond{AddFilm(second)};
  ASSERT_GT(idSecond, 0);
  const int idStack{AddFilm(stack)};
  ASSERT_GT(idStack, 0);

  TestScanner scanner{m_settings};
  EXPECT_EQ(VersionConversionResult::SUCCESS, scanner.GroupWithSimilar(idFirst).first);

  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(idSecond, m_db.GetMovieId(first));
  EXPECT_EQ(idStack, m_db.GetMovieId(stack));
}

// The discs beside a movie are compared with each other as well as with it, as it may lack the
// kind of id they differ by
TEST_F(TestVideoInfoScanner, DiscsBesideAMovieWithConflictingIdsStayApart)
{
  GroupSimilarVideosAutomatically();
  const std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  ASSERT_GT(AddFilm(URIUtils::AddFileToFolder(folder, "Disc 1", "Film.mkv"), "tt0000001"), 0);
  ASSERT_GT(AddFilm(URIUtils::AddFileToFolder(folder, "Disc 2", "Film.mkv"), "tt0000002"), 0);
  const int idThird{AddFilm(URIUtils::AddFileToFolder(folder, "Disc 3", "Film.mkv"))};
  ASSERT_GT(idThird, 0);

  TestScanner scanner{m_settings};
  EXPECT_EQ(VersionConversionResult::CANCELLED, scanner.GroupWithSimilar(idThird).first);

  EXPECT_EQ(3, CountMovies());
}

TEST_F(TestVideoInfoScanner, ADvdFolderRipIsOneMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  const std::string videoTs{Folder(folder, "VIDEO_TS")};
  const std::string disc{File(videoTs, "VIDEO_TS.IFO")};
  File(videoTs, "VTS_01_0.IFO");
  File(videoTs, "VTS_01_1.VOB");

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_GT(m_db.GetMovieId(disc), 0);
}

TEST_F(TestVideoInfoScanner, AFolderHoldingANomediaFileIsSkipped)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  File(folder, ".nomedia");

  Scan();

  EXPECT_EQ(0, CountMovies());
}

TEST_F(TestVideoInfoScanner, ATrailerIsTheMoviesTrailerNotAMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string trailer{File(folder, "Film (2010)-trailer.mkv")};

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(trailer, m_db.GetSingleValue("SELECT c19 FROM movie"));
}

TEST_F(TestVideoInfoScanner, ASampleIsNotAMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  File(Folder(folder, "Sample"), "sample.mkv");

  Scan();

  EXPECT_EQ(1, CountMovies());
}

TEST_F(TestVideoInfoScanner, AMovieIsAddedToTheSetItsNfoNames)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  File(folder, "movie.nfo", "<movie><title>Film</title><set><name>Films</name></set></movie>");
  File(folder, "Film (2010).mkv");

  Scan();

  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie JOIN sets ON sets.idSet = "
                                      "movie.idSet WHERE sets.strSet = 'Films'"));
}

TEST_F(TestVideoInfoScanner, AnEditionInTheFileNameNamesTheMoviesVersion)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010) [edition=Director's Cut].mkv")};

  Scan();

  EXPECT_EQ("Director's Cut", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
}

// The identifier a movie is looked up by. Only a python scraper is given one, which the test
// scraper isn't, so the identifier is asked for directly.

namespace
{
class TestVideoInfoScannerMovieIdentifier : public TestVideoInfoScanner
{
protected:
  void SetUp() override
  {
    TestVideoInfoScanner::SetUp();
    m_metadataSources = AdvancedSettings()->m_videoScannerMetadataSources;
    AdvancedSettings()->m_videoScannerMetadataSources = {"tmdb", "imdb"};
  }

  void TearDown() override
  {
    AdvancedSettings()->m_videoScannerMetadataSources = m_metadataSources;
    TestVideoInfoScanner::TearDown();
  }

  static std::shared_ptr<CAdvancedSettings> AdvancedSettings()
  {
    return CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  }

  bool GetMovieIdentifier(const std::string& path, bool bDirNames)
  {
    const TestScanner scanner{m_settings};
    return scanner.GetMovieIdentifier(CFileItem{path, false}, bDirNames,
                                      CFilenameAttributes{URIUtils::GetFileName(path), nullptr},
                                      m_identifierType, m_identifier);
  }

  std::string m_identifierType;
  std::string m_identifier;

private:
  std::unordered_set<std::string> m_metadataSources;
};
} // namespace

TEST_F(TestVideoInfoScannerMovieIdentifier, TheFolderNameGivesTheIdentifierWhenFolderNamesAreUsed)
{
  const std::string movie{URIUtils::AddFileToFolder(m_root, "Film (2010) {tmdb=603}", "ww.mkv")};

  ASSERT_TRUE(GetMovieIdentifier(movie, true));
  EXPECT_EQ("tmdb", m_identifierType);
  EXPECT_EQ("603", m_identifier);
}

TEST_F(TestVideoInfoScannerMovieIdentifier, TheFolderNameGivesNoIdentifierWhenFolderNamesAreNotUsed)
{
  const std::string movie{URIUtils::AddFileToFolder(m_root, "Film (2010) {tmdb=603}", "ww.mkv")};

  EXPECT_FALSE(GetMovieIdentifier(movie, false));
}

TEST_F(TestVideoInfoScannerMovieIdentifier, TheFileNameGivesTheIdentifierBeforeTheFolderName)
{
  const std::string movie{URIUtils::AddFileToFolder(m_root, "Film (2010) {tmdb=603}",
                                                    "Film (2010) {imdb=tt0133093}.mkv")};

  ASSERT_TRUE(GetMovieIdentifier(movie, true));
  EXPECT_EQ("imdb", m_identifierType);
  EXPECT_EQ("tt0133093", m_identifier);
}

// Movies looked up with a scraper

TEST_F(TestVideoInfoScanner, AMovieIsAddedFromTheScraper)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  Found("Film");
  Details("Film", "<details><title>Film from the scraper</title></details>");
  const std::string movie{File(m_root, "Film.mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_EQ("Film from the scraper", m_db.GetSingleValue("SELECT c00 FROM movie"));
}

TEST_F(TestVideoInfoScanner, AFailedSearchDoesNotStopTheScan)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  SearchFails("Afilm");
  File(m_root, "Afilm.mkv");
  Nfo(m_root, "Bfilm.nfo", "Bfilm");
  const std::string second{File(m_root, "Bfilm.mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(second), 0);
  EXPECT_EQ(1, CountMovies());
}

TEST_F(TestVideoInfoScanner, AnUnchangedFolderIsLookedUpAgainAfterASearchFailed)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  SearchFails("Afilm");
  const std::string first{File(m_root, "Afilm.mkv")};
  Nfo(m_root, "Bfilm.nfo", "Bfilm");
  File(m_root, "Bfilm.mkv");
  Scan();
  ASSERT_EQ(1, CountMovies());

  Found("Afilm");
  Details("Afilm", "<details><title>Afilm</title></details>");
  Scan();

  EXPECT_GT(m_db.GetMovieId(first), 0);
  EXPECT_EQ(2, CountMovies());
}

TEST_F(TestVideoInfoScanner, AnUnchangedFolderIsLookedUpAgainAfterDetailsFailed)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  DetailsFail("Afilm");
  const std::string first{File(m_root, "Afilm.mkv")};
  Nfo(m_root, "Bfilm.nfo", "Bfilm");
  File(m_root, "Bfilm.mkv");
  Scan();
  ASSERT_EQ(1, CountMovies());

  Details("Afilm", "<details><title>Afilm</title></details>");
  Scan();

  EXPECT_GT(m_db.GetMovieId(first), 0);
  EXPECT_EQ(2, CountMovies());
}

// A refresh removes a movie before adding it again, so one whose details can't be read is kept
TEST_F(TestVideoInfoScanner, ARefreshThatCantReadTheDetailsKeepsTheMovie)
{
  RefreshThatCantReadTheDetails(false);
}

// An override nfo gives some of the details, and the rest are still looked up
TEST_F(TestVideoInfoScanner, ARefreshWithAnOverrideNfoThatCantReadTheDetailsKeepsTheMovie)
{
  RefreshThatCantReadTheDetails(true);
}

// A refresh adds the movie again for the same files, so the next scan doesn't look at its folders
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheHashesOfTheMoviesFolders)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  const std::string folder{Folder(m_root, "Afilm")};
  const std::string film{File(folder, "Afilm.mkv")};
  Found("Afilm");
  Details("Afilm", "<details><title>Afilm</title></details>");
  Scan();
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(film)));
  std::string root;
  ASSERT_TRUE(m_db.GetPathHash(m_root, root));
  ASSERT_FALSE(root.empty());

  ASSERT_TRUE(Refresh(tag));

  EXPECT_GT(m_db.GetMovieId(film), 0);
  std::string hash;
  EXPECT_TRUE(m_db.GetPathHash(m_root, hash));
  EXPECT_EQ(root, hash);
}

// A refresh adds a disc of a movie again, which is titled with its disc, and gives it back the
// movie's other disc
TEST_F(TestVideoInfoScanner, ARefreshOfADiscGivesTheMovieBackItsOtherDisc)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(Folder(folder, "Disc 1"), "Film.mkv")};
  Scan();
  const int idMovie{m_db.GetMovieId(first)};
  ASSERT_GT(idMovie, 0);
  const std::string second{File(Folder(folder, "Disc 2"), "Film.mkv")};
  Touch(folder);
  Scan();
  ASSERT_EQ(idMovie, m_db.GetMovieId(second));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idMovie));

  ASSERT_TRUE(Refresh(tag));

  EXPECT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetMovieId(first)};
  ASSERT_GT(idRefreshed, 0);
  EXPECT_EQ(idRefreshed, m_db.GetMovieId(second));
  EXPECT_EQ("Film", m_db.GetMovieTitle(idRefreshed));
}

// The image can't be read, and is still found by its name as the disc its playlists are on
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieStoredAsAnImageHoldingAnother)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string image{File(Folder(Folder(m_root, "Film (2010)"), "Disc 1"), "FILM.iso")};
  RefreshAMovieStoredAsADiscHoldingAnother(image, URIUtils::GetBlurayPlaylistPath(image, 801),
                                           "Film (Disc 1)");
}

#ifdef HAVE_LIBBLURAY
// The disc's main playlist isn't chosen for it, which may be the other movie's
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieStoredAsABlurayRipHoldingAnother)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  RefreshAMovieStoredAsADiscHoldingAnother(disc, URIUtils::GetBlurayPlaylistPath(disc, 801),
                                           "Film");
}
#endif

// The other movie is stored as the disc, so the disc is that movie to a scan
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieOnAPlaylistOfADiscStoredAsAnother)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string disc{File(Folder(m_root, "Film (2010)"), "FILM.iso")};
  const int idOther{AddOtherFilm(disc)};
  ASSERT_GT(idOther, 0);
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  ASSERT_NE(idOther, idFilm);
  m_db.SetPlayCount(CFileItem{film, false}, 3);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(2, CountMovies());
  EXPECT_EQ("Other", m_db.GetMovieTitle(idOther));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(film)));
  EXPECT_EQ(film, tag.m_strFileNameAndPath);
  EXPECT_EQ("Film", tag.m_strTitle);
  EXPECT_EQ(3, tag.GetPlayCount());
}

// Whatever playlist an nfo names for the movie, even one that is another movie's. What it holds of
// that playlist, such as what was watched of it, isn't the movie's. Nor does an nfo with versions
// make it join a movie of the same film.
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscLeavesItOnItsFile)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  // Searched for by the name of the folder, where there is no full nfo
  Found("Override");
  Details("Override", "<details><title>Film</title></details>");
  const std::string details{
      "<title>New</title><playcount>2</playcount><dateadded>2001-02-03 04:05:06</dateadded>"
      "<videoassettitle>Cut</videoassettitle><fileinfo>"
      "<streamdetails><video><width>720</width><height>576</height></video></streamdetails>"
      "</fileinfo><uniqueid type=\"tmdb\" default=\"true\">100</uniqueid>"};
  for (const auto& [name, nfo, itsOwn] :
       {std::tuple{"Free", "<movie>" + details + "<playlist>802</playlist></movie>", false},
        std::tuple{"Full", "<movie>" + details + "<playlist>801</playlist></movie>", false},
        std::tuple{"Override",
                   "<movie override=\"true\">" + details + "<playlist>801</playlist></movie>",
                   false},
        std::tuple{"Version",
                   "<movie>" + details +
                       "<hasvideoversions>true</hasvideoversions><playlist>801</playlist></movie>",
                   false},
        std::tuple{"Own", "<movie>" + details + "</movie>", true}})
  {
    SCOPED_TRACE(name);
    const std::string folder{Folder(m_root, name)};
    int idSame{-1};
    if (std::string{name} == "Version")
    {
      idSame = AddFilm(File(Folder(m_root, "Elsewhere"), "Film.mkv"));
      ASSERT_GT(idSame, 0);
    }
    const std::string disc{BlurayRip(folder)};
    const int idFilm{AddFilm(disc)};
    ASSERT_GT(idFilm, 0);
    m_db.SetPlayCount(CFileItem{disc, false}, 3);
    SetVideoWidth(disc, 1920);
    const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 801)};
    const int idOther{AddOtherFilm(playlist)};
    ASSERT_GT(idOther, 0);
    File(folder, "movie.nfo", nfo);
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idOther));
    EXPECT_EQ("Other", tag.m_strTitle);
    EXPECT_EQ(playlist, tag.m_strFileNameAndPath);
    EXPECT_EQ(0, tag.GetPlayCount());
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ("New", tag.m_strTitle);
    EXPECT_EQ(disc, tag.m_strFileNameAndPath);
    EXPECT_EQ(itsOwn ? 2 : 3, tag.GetPlayCount());
    EXPECT_EQ(itsOwn ? 720 : 1920, tag.m_streamDetails.GetVideoWidth());
    EXPECT_EQ(itsOwn, m_db.GetVideoVersionInfo(disc).m_assetTypeName == "Cut");
    EXPECT_EQ(itsOwn, tag.m_dateAdded.GetAsDBDate() == "2001-02-03");
    ASSERT_TRUE(m_db.DeleteMovie(idFilm)); // The film of the next nfo has the same id
    if (idSame > 0)
    {
      ASSERT_TRUE(m_db.DeleteMovie(idSame));
    }
  }
}

// The other movie is stored as the disc, so an entry of the nfo without a playlist is about that
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnAPlaylistTakesNothingOfTheDiscFromItsNfo)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  // Searched for by the name of the folder, where there is no full nfo
  Found("Override");
  Details("Override", "<details><title>Film</title></details>");
  const std::string details{"<title>New</title><playcount>2</playcount><videoassettitle>Cut"
                            "</videoassettitle>"};
  for (const auto& [name, nfo] :
       {std::pair{"Full", "<movie>" + details + "</movie>"},
        std::pair{"Override", "<movie override=\"true\">" + details + "</movie>"},
        std::pair{"Later",
                  "<movies><movie><title>New</title><playlist>801</playlist></movie><movie>" +
                      details + "</movie></movies>"}})
  {
    SCOPED_TRACE(name);
    const std::string folder{Folder(m_root, name)};
    const std::string disc{BlurayRip(folder)};
    const int idOther{AddOtherFilm(disc)};
    ASSERT_GT(idOther, 0);
    const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 801)};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    m_db.SetPlayCount(CFileItem{film, false}, 3);
    File(folder, "movie.nfo", nfo);
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ("New", tag.m_strTitle);
    EXPECT_EQ(film, tag.m_strFileNameAndPath);
    EXPECT_EQ(3, tag.GetPlayCount());
    EXPECT_NE("Cut", m_db.GetVideoVersionInfo(film).m_assetTypeName);
    EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(disc).m_idMedia);
    ASSERT_TRUE(m_db.DeleteMovie(idFilm)); // The film of the next nfo has the same id
  }
}

#ifdef HAVE_LIBBLURAY
// The edition chosen in the version manager, where the nfo gives none. The disc can be read here,
// which names what it finds the standard edition.
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscKeepsItsEdition)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  XFILE::BlurayPlaylistInformation read;
  XFILE::PlayItemInformation& playItem{read.playItems.emplace_back()};
  playItem.outTime = std::chrono::hours{1};
  playItem.angleClips.emplace_back(1, "M2TS");
  read.clipStreamsRead = true;
  const std::string cached{CURL{film}.GetHostName()};
  CServiceBroker::GetBlurayDiscCache()->SetPlaylistInfo(cached, 800, read);
  CServiceBroker::GetBlurayDiscCache()->SetPlaylistStreamInfo(cached, 800, {});
  CFileItem found{film, false};
  ASSERT_TRUE(XFILE::CDiscDirectoryHelper::ReadResolvedPlaylist(found));
  ASSERT_FALSE(found.GetVideoInfoTag()->GetAssetInfo().GetTitle().empty());
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 801)), 0);
  m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                       m_db.AddOrValidateVideoVersionType("Workprint"));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(film).m_idMedia);
  EXPECT_EQ("Workprint", m_db.GetVideoVersionInfo(film).m_assetTypeName);
}
#endif

// Nor does a later entry of the nfo make a file or version of another movie a version of it, or
// move it to the playlist of its default version
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscLeavesEachMovieItsFile)
{
  for (const auto& [name, entry] :
       {std::pair{"Untitled", "<playlist>801</playlist>"},
        std::pair{"Other", "<playlist>800</playlist><videoassettitle>Cut</videoassettitle>"},
        std::pair{"Other's version",
                  "<playlist>803</playlist><videoassettitle>Cut</videoassettitle>"},
        std::pair{"Default", "<playlist>802</playlist><videoassettitle>Cut</videoassettitle>"
                             "<isdefaultvideoversion>true</isdefaultvideoversion>"}})
  {
    SCOPED_TRACE(name);
    const std::string folder{Folder(m_root, name)};
    const std::string disc{BlurayRip(folder)};
    const std::string other{URIUtils::GetBlurayPlaylistPath(disc, 800)};
    const int idOther{AddOtherFilm(other)};
    ASSERT_GT(idOther, 0);
    CFileItem otherVersion{URIUtils::GetBlurayPlaylistPath(disc, 803), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idOther, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, otherVersion));
    const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 801)};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                         m_db.AddOrValidateVideoVersionType("Theatrical"));
    File(folder, "movie.nfo",
         "<movies><movie><title>New</title><playlist>800</playlist></movie><movie><title>New"
         "</title>" +
             std::string{entry} + "</movie></movies>");
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    EXPECT_EQ("New", m_db.GetMovieTitle(idFilm));
    EXPECT_EQ(m_db.GetVideoVersionInfo(film).m_idFile, m_db.GetFileIdByMovie(idFilm));
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(film)};
    EXPECT_EQ(idFilm, asset.m_idMedia);
    EXPECT_EQ(VideoAssetType::VERSION, asset.m_assetType);
    EXPECT_EQ("Theatrical", asset.m_assetTypeName);
    EXPECT_EQ("Other", m_db.GetMovieTitle(idOther));
    EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(other).m_idMedia);
    EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(otherVersion.GetPath()).m_idMedia);
  }
}

// Each entry of the nfo goes to the file it is about, whatever the entry before it was and also if
// the disc can't be read, or nowhere if that is no file of the movie
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscPutsEachNfoEntryOnItsFile)
{
  const std::string cut{"<movie><title>New</title><playlist>802</playlist><videoassettitle>Cut"
                        "</videoassettitle><playcount>5</playcount></movie>"};
  const std::string noPlaylist{"<movie><title>New</title><videoassettitle>Workprint"
                               "</videoassettitle><playcount>7</playcount></movie>"};
  for (const auto& [name, file, entries, edition, playCount, added] :
       {std::tuple{"Version", "Film.iso", cut, "Theatrical", 3, "Cut"},
        std::tuple{"Disc", "Film.iso", cut + noPlaylist, "Workprint", 7, "Cut"},
        std::tuple{"Playlist", "", noPlaylist + cut + noPlaylist, "Theatrical", 3, "Cut"},
        std::tuple{"File", "Film.mkv", cut, "Theatrical", 3, ""}})
  {
    SCOPED_TRACE(name);
    const std::string folder{Folder(m_root, name)};
    const std::string disc{std::string{name} == "Playlist" ? BlurayRip(folder)
                                                           : File(folder, "Film.iso")};
    const std::string film{std::string{file}.empty() ? URIUtils::GetBlurayPlaylistPath(disc, 801)
                                                     : File(folder, file)};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    const int idOther{AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 800))};
    ASSERT_GT(idOther, 0);
    ASSERT_NE(idFilm, idOther);
    m_db.SetPlayCount(CFileItem{film, false}, 3);
    m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                         m_db.AddOrValidateVideoVersionType("Theatrical"));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
    if (std::string{name} == "File")
    {
      // The disc holds only another version of the movie, which is asked for
      CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 803), false};
      ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                     VideoAssetType::VERSION, version));
      ASSERT_TRUE(m_db.GetMovieInfo(version.GetPath(), listed));
    }
    File(folder, "movie.nfo",
         "<movies><movie><title>New</title><playlist>800</playlist></movie>" + entries +
             "</movies>");

    ASSERT_TRUE(Refresh(listed));

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ("New", tag.m_strTitle);
    EXPECT_EQ(film, tag.m_strFileNameAndPath);
    EXPECT_EQ(playCount, tag.GetPlayCount());
    const VideoAssetInfo own{m_db.GetVideoVersionInfo(film)};
    EXPECT_EQ(idFilm, own.m_idMedia);
    EXPECT_EQ(VideoAssetType::VERSION, own.m_assetType);
    EXPECT_EQ(edition, own.m_assetTypeName);
    const VideoAssetInfo entry{
        m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, 802))};
    EXPECT_EQ(added, entry.m_assetTypeName);
    if (entry.m_assetType != VideoAssetType::UNKNOWN)
    {
      EXPECT_EQ(idFilm, entry.m_idMedia);
    }
  }
}

// An edition of the nfo that has the name of an extra known before isn't that extra, which would hide
// the movie from the lists
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscTakesNoExtraForItsEdition)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 800)), 0);
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  for (const char* name : {"Workprint", "Cut"})
  {
    ASSERT_GT(m_db.AddVideoVersionType(name, VideoAssetTypeOwner::AUTO, VideoAssetType::EXTRA), 0);
  }
  File(folder, "movie.nfo",
       "<movies><movie><title>New</title><playlist>801</playlist><videoassettitle>Workprint"
       "</videoassettitle></movie><movie><title>New</title><playlist>802</playlist>"
       "<videoassettitle>Cut</videoassettitle></movie></movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ("Workprint", m_db.GetVideoVersionInfo(film).m_assetTypeName);
  EXPECT_EQ("Cut",
            m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, 802)).m_assetTypeName);
  EXPECT_EQ(2, m_db.GetSingleValueInt(
                   m_db.PrepareSQL("SELECT COUNT(*) FROM movie_view WHERE idMovie = %i AND "
                                   "videoVersionTypeItemType = %i",
                                   idFilm, static_cast<int>(VideoAssetType::VERSION))));
}

// Nor do the movie's other versions lose their names to an entry without one, or its extras become
// versions by an entry
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscKeepsTheNamesOfItsVersionsAndExtras)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 800)), 0);
  const int idFilm{AddFilm(URIUtils::GetBlurayPlaylistPath(disc, 801))};
  ASSERT_GT(idFilm, 0);
  CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 802), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm,
                                 m_db.AddOrValidateVideoVersionType("Cut"), VideoAssetType::VERSION,
                                 version));
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 803), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm,
                                 m_db.AddOrValidateVideoVersionType("Interview"),
                                 VideoAssetType::EXTRA, extra));
  File(folder, "movie.nfo",
       "<movies><movie><title>New</title><playlist>801</playlist></movie><movie><title>New</title>"
       "<playlist>802</playlist></movie><movie><title>New</title><videoassettitle>Scene"
       "</videoassettitle><playlist>803</playlist></movie></movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ("New", m_db.GetMovieTitle(idFilm));
  EXPECT_EQ("Cut", m_db.GetVideoVersionInfo(version.GetPath()).m_assetTypeName);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
  const VideoAssetInfo kept{m_db.GetVideoVersionInfo(extra.GetPath())};
  EXPECT_EQ(idFilm, kept.m_idMedia);
  EXPECT_EQ(VideoAssetType::EXTRA, kept.m_assetType);
  EXPECT_EQ("Interview", kept.m_assetTypeName);
}

// Asked for by the file of another of its versions, as from the file view, the movie keeps its own.
// The folder stored for it goes by the settings of that file, which are those of the version too or
// others, by which movies aren't named by their folders.
TEST_F(TestVideoInfoScanner, ARefreshOfAVersionOnASharedDiscIsOfTheMoviesOwnFile)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  // Searched for by the name of the folder, where there is no full nfo
  Found("First");
  Details("First", "<details><title>Film</title></details>");
  Found("Second");
  Details("Second", "<details><title>Film</title></details>");
  for (const bool sameSettings : {true, false})
  {
    SCOPED_TRACE(sameSettings);
    const std::string folder{Folder(m_root, sameSettings ? "Film (2010)" : "Films")};
    if (!sameSettings)
    {
      ASSERT_TRUE(m_db.ExecuteQuery(
          m_db.PrepareSQL("UPDATE path SET strContent='movies', strScraper='%s', strSettings='', "
                          "useFolderNames=0, scanRecursive=0, noUpdate=0 WHERE idPath=%i",
                          SCRAPER_ID, m_db.AddPath(folder))));
    }
    const std::string film{File(folder, "Film.mkv")};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    const std::string disc{File(Folder(m_root, sameSettings ? "First" : "Second"), "FILM.iso")};
    ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 800)), 0);
    CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 801), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo(version.GetPath(), listed));
    ASSERT_EQ(version.GetPath(), listed.m_strFileNameAndPath);

    ASSERT_TRUE(Refresh(listed));

    const int idRefreshed{m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia};
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
    EXPECT_EQ(film, tag.m_strFileNameAndPath);
    EXPECT_EQ(sameSettings ? folder : film,
              m_db.GetSingleValue(m_db.PrepareSQL("SELECT c%02d FROM movie WHERE idMovie = %i",
                                                  VIDEODB_ID_BASEPATH, idRefreshed)));
    ASSERT_TRUE(m_db.DeleteMovie(idRefreshed)); // The next one has the same id
  }
}

// The first entry of the nfo is written before the second fails
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscThatFailsKeepsIt)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  File(folder, "movie.nfo",
       "<movies><movie><title>Film</title></movie><movie><title>Film</title><playlist>802"
       "</playlist><videoassettitle>Cut</videoassettitle></movie></movies>");
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  const int idOther{AddOtherFilm(playlist)};
  ASSERT_GT(idOther, 0);
  CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER no_version BEFORE INSERT ON videoversion "
                                "BEGIN SELECT RAISE(ABORT, 'refused'); END"));

  EXPECT_FALSE(Refresh(listed));

  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(playlist).m_idMedia);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(disc).m_idMedia);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
}

// Nor does it get what the nfo says was watched, if its details can't be stored
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscThatFailsKeepsWhatWasWatched)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  File(
      folder, "movie.nfo",
      "<movie><title>New</title><playcount>7</playcount><resume><position>600</position><total>3600"
      "</total></resume></movie>");
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 801)), 0);
  m_db.SetPlayCount(CFileItem{disc, false}, 3);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER no_details BEFORE UPDATE ON movie "
                                "BEGIN SELECT RAISE(ABORT, 'refused'); END"));

  EXPECT_FALSE(Refresh(listed));

  ASSERT_TRUE(m_db.ExecuteQuery("DROP TRIGGER no_details"));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("Film", tag.m_strTitle);
  EXPECT_EQ(3, tag.GetPlayCount());
  EXPECT_FALSE(tag.GetResumePoint().IsSet());
}

#ifdef HAVE_LIBBLURAY
// The other movie is on the disc's main playlist only by a version or an extra, its own file being
// elsewhere
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieOnADiscHoldingAVersionOrExtraOfAnother)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  for (const auto& [type, playlist] :
       {std::pair{VideoAssetType::VERSION, -1}, std::pair{VideoAssetType::VERSION, 801},
        std::pair{VideoAssetType::EXTRA, -1}, std::pair{VideoAssetType::EXTRA, 801}})
  {
    SCOPED_TRACE(static_cast<int>(type));
    SCOPED_TRACE(playlist);
    const std::string folder{Folder(m_root, "Film " + std::to_string(static_cast<int>(type)) +
                                                std::to_string(playlist))};
    const std::string disc{BlurayRipOfPlaylist(folder, 800)};
    const std::string film{playlist < 0 ? disc : URIUtils::GetBlurayPlaylistPath(disc, playlist)};
    const std::string other{File(Folder(folder, "Other"), "Other.mkv")};
    const int idOther{AddOtherFilm(other)};
    ASSERT_GT(idOther, 0);
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    CFileItem asset{URIUtils::GetBlurayPlaylistPath(disc, 800), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idOther, VIDEO_VERSION_ID_DEFAULT,
                                   type, asset));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    const int idRefreshed{m_db.GetVideoVersionInfo(film).m_idMedia};
    EXPECT_NE(idOther, idRefreshed);
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
    EXPECT_EQ(film, tag.m_strFileNameAndPath);
    EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(asset.GetPath()).m_idMedia);
    EXPECT_EQ(type, m_db.GetVideoVersionInfo(asset.GetPath()).m_assetType);
  }
}
#endif

// The movie refreshed is as it was listed, as by the information dialog, which a scan may have
// added extras to since. The database is asked which assets it has.
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheExtrasAddedSinceTheMovieWasListed)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  Scan();
  const int idMovie{m_db.GetMovieId(movie)};
  ASSERT_GT(idMovie, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));
  const std::string trailer{File(Folder(folder, "Extras"), "Trailer.mkv")};
  Touch(folder);
  Scan();
  ASSERT_TRUE(IsExtraOf(trailer, idMovie));

  ASSERT_TRUE(Refresh(listed));

  const int idRefreshed{m_db.GetMovieId(movie)};
  ASSERT_GT(idRefreshed, 0);
  EXPECT_TRUE(IsExtraOf(trailer, idRefreshed));
  EXPECT_EQ(1, CountExtras());
}

// The refresh of a disc added as a movie of its own merges it into the movie of the lowest disc,
// where it becomes the default version. That movie is still refreshed from its own disc.
TEST_F(TestVideoInfoScanner, ARefreshOfASourceRefreshesEachDiscOfAMovie)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(Folder(folder, "Disc 1"), "Film.mkv")};
  const std::string second{File(Folder(folder, "Disc 2"), "Film.mkv")};
  // listed in the order they are added
  ASSERT_GT(AddFilm(second), 0);
  ASSERT_GT(AddFilm(first), 0);

  TestRefreshingSourceJob refresh{m_root};
  ASSERT_TRUE(refresh.Work(m_db));

  EXPECT_EQ(1, CountMovies());
  const int idMovie{m_db.GetMovieId(first)};
  EXPECT_EQ(idMovie, m_db.GetMovieId(second));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idMovie));
  EXPECT_EQ(first, tag.m_strFileNameAndPath);
}

// Merging the discs of a film as an earlier disc is refreshed makes the movie of a later one a
// version, which is still refreshed from its own disc. The disc refreshed last is the default.
TEST_F(TestVideoInfoScanner, ARefreshOfASourceRefreshesADiscMergedBeforeItsTurn)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(Folder(folder, "Disc 1"), "Film.mkv")};
  const std::string second{File(Folder(folder, "Disc 2"), "Film.mkv")};
  const std::string third{File(Folder(folder, "Disc 3"), "Film.mkv")};
  // listed in the order they are added: refreshing Disc 2 merges Disc 3 into Disc 1 first
  ASSERT_GT(AddFilm(second), 0);
  ASSERT_GT(AddFilm(first), 0);
  ASSERT_GT(AddFilm(third), 0);
  // only a refresh of Disc 3 reads this
  File(URIUtils::GetDirectory(third), "Film.nfo",
       R"(<movie override="true"><title>Third refreshed</title></movie>)");

  TestRefreshingSourceJob refresh{m_root};
  ASSERT_TRUE(refresh.Work(m_db));

  EXPECT_EQ(1, CountMovies());
  const int idMovie{m_db.GetMovieId(first)};
  EXPECT_EQ(idMovie, m_db.GetMovieId(second));
  EXPECT_EQ(idMovie, m_db.GetMovieId(third));
  EXPECT_EQ("Third refreshed", m_db.GetMovieTitle(idMovie));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idMovie));
  EXPECT_EQ(third, tag.m_strFileNameAndPath);
}

// An nfo naming the movie's url gives none of its details, which the refresh reads before it
// removes the movie
TEST_F(TestVideoInfoScanner, ARefreshWithAUrlNfoThatCantReadTheDetailsKeepsTheMovie)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallOtherScraper();
  ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE path SET strScraper='%s' WHERE idPath=%i",
                                                OTHER_SCRAPER_ID, m_db.GetPathId(m_root))));
  const std::string folder{Folder(m_root, "Afilm")};
  const std::string film{File(folder, "Afilm.mkv")};
  // A url that the path's scraper recognises, but whose details it can't fetch
  File(folder, "Afilm.nfo", "http://other.invalid/1");
  CVideoInfoTag tag;
  tag.m_strTitle = "Afilm";
  tag.m_strFileNameAndPath = film;
  tag.m_strPath = folder;
  const int idMovie{m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);

  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idMovie));
  TestRefreshingJob refresh{std::make_shared<CFileItem>(tag), true, false};
  refresh.Work(m_db);

  EXPECT_EQ(idMovie, m_db.GetMovieId(film));
}

// A url is only taken from the scraper chosen for the path, which is the one it is fetched with
TEST_F(TestVideoInfoScanner, AMovieIsLookedUpWithItsPathsScraperWhenItsNfoNamesAnother)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallOtherScraper();
  Found("Film");
  Details("Film", "<details><title>Film from the path's scraper</title></details>");
  // A url that only the other scraper recognises
  File(m_root, "Film.nfo", "http://other.invalid/1");
  const std::string movie{File(m_root, "Film.mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_EQ("Film from the path's scraper", m_db.GetSingleValue("SELECT c00 FROM movie"));
}

// TV shows

namespace
{
class TestVideoInfoScannerTvShows : public TestVideoInfoScanner
{
protected:
  void SetUp() override
  {
    TestVideoInfoScanner::SetUp();

    // A tv show source, each of whose folders holds a show
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='tvshows', useFolderNames=0, scanRecursive=0 WHERE idPath=%i",
        m_db.AddPath(m_root))));

    // An episode is given a thumbnail generated from the video, and a test has no texture cache to
    // cache it in
    Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, false);
  }

  void TearDown() override
  {
    if (m_textureCache)
    {
      // First, as its jobs are cancelled with the job manager
      CServiceBroker::UnregisterTextureCache();
      CServiceBroker::GetJobManager()->CancelJobs();
      CServiceBroker::GetJobManager()->Restart();
      CServiceBroker::UnregisterJobManager();
      if (m_previousJobManager)
        CServiceBroker::RegisterJobManager(m_previousJobManager);
    }
    Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, m_extractThumb);
    TestVideoInfoScanner::TearDown();
  }

  static std::shared_ptr<CSettings> Settings()
  {
    return CServiceBroker::GetSettingsComponent()->GetSettings();
  }

  //! A show with a full nfo, so it is added without a scraper
  std::string Show(const std::string& name)
  {
    const std::string show{Folder(m_root, name)};
    File(show, "tvshow.nfo", "<tvshow><title>" + name + "</title></tvshow>");
    return show;
  }

  //! An episode with a full nfo
  static std::string Episode(const std::string& folder, const std::string& name)
  {
    File(folder, URIUtils::ReplaceExtension(name, ".nfo"),
         "<episodedetails><title>" + name + "</title></episodedetails>");
    return File(folder, name);
  }

  //! Caches the art a scan finds, as the cast's thumbs are, in a texture cache of the test's own
  void UseTextureCache()
  {
    m_previousJobManager = CServiceBroker::GetJobManager();
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
    CServiceBroker::RegisterTextureCache(std::make_shared<CTextureCache>());
    m_textureCache = true;
  }

  //! A refresh of a show with all its episodes removes it before adding it again, so one whose
  //! details can't be read is kept. The show has no nfo, or one that overrides some of the
  //! details it is looked up for.
  void RefreshThatCantReadTheDetails(bool overrideNfo)
  {
    UseTestScraper(ADDON::AddonType::SCRAPER_TVSHOWS);
    InstallTestScraper();
    Found("Show");
    Details("Show", "<details><title>Show</title></details>");
    const std::string show{Folder(m_root, "Show")};
    const std::string episode{Episode(Folder(show, "Season 1"), "Show S01E01.mkv")};
    Scan();
    const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
    ASSERT_GT(idShow, 0);
    ASSERT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);

    if (overrideNfo)
      File(show, "tvshow.nfo", R"(<tvshow override="true"><title>Show</title></tvshow>)");
    DetailsFail("Show");
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetTvShowInfo({}, tag, idShow));
    TestRefreshingJob refresh{std::make_shared<CFileItem>(tag), true, true};
    refresh.Work(m_db);

    EXPECT_EQ(idShow, m_db.GetSingleValueInt("SELECT idShow FROM tvshow"));
    EXPECT_EQ(1, CountShows());
    EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
  }

  int CountShows() { return m_db.GetSingleValueInt("SELECT COUNT(*) FROM tvshow"); }
  int CountEpisodes() { return m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"); }

  const bool m_extractThumb{Settings()->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB)};
  bool m_textureCache{false};
  std::shared_ptr<CJobManager> m_previousJobManager;
};
} // namespace

TEST_F(TestVideoInfoScannerTvShows, AShowIsAddedWithItsEpisodes)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string first{Episode(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};

  Scan();

  EXPECT_EQ(1, CountShows());
  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}

// The local scraper has no episode guide to look an episode up in
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeWithoutAnNfoIsNotAdded)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  File(season, "Show S01E02.mkv");

  Scan();

  EXPECT_EQ(1, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeAddedToAScannedSeasonIsFound)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  const std::string second{Episode(season, "Show S01E02.mkv")};
  Touch(season);
  Scan();

  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AnUnchangedShowAddsNothingAgain)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Episode(season, "Show S01E02.mkv");
  Scan();

  Scan();

  EXPECT_EQ(1, CountShows());
  EXPECT_EQ(2, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AFileOfTwoEpisodesIsTwoEpisodes)
{
  const std::string episodes{Episode(Folder(Show("Show"), "Season 1"), "Show S01E01E02.mkv")};

  Scan();

  EXPECT_GT(m_db.GetEpisodeId(episodes, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(episodes, 2, 1), 0);
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(DISTINCT idFile) FROM episode"));
}

TEST_F(TestVideoInfoScannerTvShows, ASpecialIsInSeasonZero)
{
  const std::string special{Episode(Folder(Show("Show"), "Specials"), "Show S00E01.mkv")};

  Scan();

  EXPECT_GT(m_db.GetEpisodeId(special, 1, 0), 0);
}

TEST_F(TestVideoInfoScannerTvShows, ABlurayRipInAShowIsOneEpisode)
{
  const std::string show{Show("Show")};
  BlurayRip(Folder(show, "Show.S01E01"));

  TestScanner scanner{m_settings};
  CFileItem item{show, true};
  EPISODELIST episodes;
  EXPECT_EQ(TestScanner::EpisodeResult::FOUND_EPISODES,
            scanner.EnumerateSeriesFolder(&item, episodes));

  ASSERT_EQ(1U, episodes.size());
  EXPECT_EQ(1, episodes[0].iSeason);
  EXPECT_EQ(1, episodes[0].iEpisode);
}

TEST_F(TestVideoInfoScannerTvShows, AShowsCastHaveTheThumbsInItsActorsFolder)
{
  UseTextureCache();
  // A show's item is its folder, rather than a file in the folder
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><actor><name>Actor Name</name></actor></tvshow>");
  const std::string thumb{File(Folder(show, ".actors"), "Actor_Name.jpg")};
  Episode(Folder(show, "Season 1"), "Show S01E01.mkv");

  Scan();

  EXPECT_EQ(thumb, m_db.GetSingleValue(
                       "SELECT url FROM art WHERE media_type = 'actor' AND type = 'thumb'"));
}

// TV shows looked up with a scraper

TEST_F(TestVideoInfoScannerTvShows, AShowWhoseDetailsFailedIsLookedUpAgain)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_TVSHOWS);
  DetailsFail("Show");
  const std::string episode{Episode(Folder(Folder(m_root, "Show"), "Season 1"), "Show S01E01.mkv")};
  Scan();
  ASSERT_EQ(0, CountShows());
  EXPECT_EQ(0, CountEpisodes());

  Details("Show", "<details><title>Show</title></details>");
  Scan();

  EXPECT_EQ(1, CountShows());
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

// A refresh of a show with all its episodes removes it before adding it again, so one whose
// details can't be read is kept
TEST_F(TestVideoInfoScannerTvShows, ARefreshThatCantReadTheDetailsKeepsTheShow)
{
  RefreshThatCantReadTheDetails(false);
}

// An override nfo gives some of the details, and the rest are still looked up
TEST_F(TestVideoInfoScannerTvShows, ARefreshWithAnOverrideNfoThatCantReadTheDetailsKeepsTheShow)
{
  RefreshThatCantReadTheDetails(true);
}

// A refresh of an episode adds it again for the same file, so the next scan doesn't look at its
// show's folder again
TEST_F(TestVideoInfoScannerTvShows, ARefreshOfAnEpisodeKeepsTheHashOfItsShowsFolder)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_TVSHOWS);
  InstallTestScraper();
  Found("Show");
  Details("Show", "<details><title>Show</title></details>");
  const std::string show{Folder(m_root, "Show")};
  const std::string episode{Episode(Folder(show, "Season 1"), "Show S01E01.mkv")};
  Scan();
  const int idEpisode{m_db.GetEpisodeId(episode, 1, 1)};
  ASSERT_GT(idEpisode, 0);
  std::string hash;
  ASSERT_TRUE(m_db.GetPathHash(show, hash));
  ASSERT_FALSE(hash.empty());

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idEpisode));
  TestRefreshingJob refresh{std::make_shared<CFileItem>(tag), true, false};
  ASSERT_TRUE(refresh.Work(m_db));

  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
  std::string after;
  EXPECT_TRUE(m_db.GetPathHash(show, after));
  EXPECT_EQ(hash, after);
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeWithAnNfoIsAddedWhenTheEpisodeGuideFails)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_TVSHOWS);
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide><url cache=\"guide.xml\">"
       "http://scraper.invalid/guide</url></episodeguide></tvshow>");
  ScraperFile("guide.xml", "<error/>");
  const std::string season{Folder(show, "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  Scan();
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  ASSERT_EQ(1, CountEpisodes());

  ScraperFile("guide.xml", "<episodeguide><episode><title>First</title><url cache=\"first.xml\">"
                           "http://scraper.invalid/first</url><epnum>1</epnum><season>1</season>"
                           "</episode></episodeguide>");
  ScraperFile("first.xml", "<details><title>First</title></details>");
  Scan();

  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeWhoseDetailsFailedIsLookedUpAgain)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_TVSHOWS);
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide><url cache=\"guide.xml\">"
       "http://scraper.invalid/guide</url></episodeguide></tvshow>");
  ScraperFile("guide.xml", "<episodeguide><episode><title>First</title><url cache=\"first.xml\">"
                           "http://scraper.invalid/first</url><epnum>1</epnum><season>1</season>"
                           "</episode></episodeguide>");
  ScraperFile("first.xml", "<error/>");
  const std::string season{Folder(show, "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  Scan();
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  ASSERT_EQ(1, CountEpisodes());

  ScraperFile("first.xml", "<details><title>First</title></details>");
  Scan();

  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}

// A show's episodes are looked up in the episode guide stored when it was added, which only the
// scraper that added it understands
TEST_F(TestVideoInfoScannerTvShows, AnExistingShowKeepsItsScraperWhenItsNfoNamesAnother)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_TVSHOWS);
  InstallOtherScraper();
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide><url cache=\"guide.xml\">"
       "http://scraper.invalid/guide</url></episodeguide></tvshow>");
  ScraperFile("guide.xml",
              "<episodeguide><episode><title>First</title><url cache=\"first.xml\">"
              "http://scraper.invalid/first</url><epnum>1</epnum><season>1</season></episode>"
              "<episode><title>Second</title><url cache=\"second.xml\">"
              "http://scraper.invalid/second</url><epnum>2</epnum><season>1</season></episode>"
              "</episodeguide>");
  ScraperFile("first.xml", "<details><title>First</title></details>");
  ScraperFile("second.xml", "<details><title>Second</title></details>");
  const std::string season{Folder(show, "Season 1")};
  File(season, "Show S01E01.mkv");
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  // A url that only the other scraper recognises
  File(show, "tvshow.nfo", "http://other.invalid/1");
  const std::string second{File(season, "Show S01E02.mkv")};
  Touch(season);
  Scan();

  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}
