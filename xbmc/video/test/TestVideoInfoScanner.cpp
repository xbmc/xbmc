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
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Artwork.h"
#include "utils/URIUtils.h"
#include "video/FilenameAttributes.h"
#include "video/SetInfoTag.h"
#include "video/VideoDatabase.h"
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

  //! The playlists that an nfo names of the discs in the folders Part 1 and Part 2 beside it
  static std::string StackOfPlaylists(int first, int second)
  {
    return "<stack><part><file>Part 1/BDMV/index.bdmv</file><playlist>" + std::to_string(first) +
           "</playlist></part><part><file>Part 2/BDMV/index.bdmv</file><playlist>" +
           std::to_string(second) + "</playlist></part></stack>";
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

#ifdef HAVE_LIBBLURAY
// A movie that an older version stored as a stack of whole discs is added again as the stack of
// their playlists, and keeps what was watched of it
TEST_F(TestVideoInfoScanner, ARefreshKeepsWhatWasWatchedOfAStackOfDiscs)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  CVideoInfoTag listed;
  listed.m_strTitle = "Film";
  listed.m_strFileNameAndPath = discs;
  listed.m_strPath = folder;
  const int idMovie{m_db.SetDetailsForMovie(listed, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 2);
  CBookmark resume;
  resume.timeInSeconds = 4000.0;
  resume.totalTimeInSeconds = 7200.0;
  ASSERT_TRUE(m_db.AddBookMarkToFile(discs, resume, CBookmark::RESUME));
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));
  // Watched once more while the refresh waited for its turn
  m_db.SetPlayCount(CFileItem{discs, false}, 3);

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(discs)));
  EXPECT_EQ("stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                URIUtils::GetBlurayPlaylistPath(second, 801),
            tag.m_strFileNameAndPath);
  EXPECT_EQ(3, tag.GetPlayCount());
  EXPECT_DOUBLE_EQ(4000.0, tag.GetResumePoint().timeInSeconds);
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM files"));
}

// The stack becomes a version of a movie beside it as it is added again. What was watched of the
// stack isn't that movie's.
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsLeavesTheMovieItJoinsUnwatched)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  const std::string beside{File(Folder(folder, "Extended"), "Film.mkv")};
  const int idBeside{AddFilm(beside)};
  ASSERT_GT(idBeside, 0);
  const int idStack{AddFilm(discs)};
  ASSERT_GT(idStack, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 3);
  // A version elsewhere, which goes to that movie with the stack
  CFileItem cut{File(Folder(folder, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idStack, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, cut));
  // The movie added last would give its id to the stack added again, and with it the version
  ASSERT_GT(AddOtherFilm(File(Folder(m_root, "Other"), "Other.mkv")), 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idStack));

  // The version added doesn't take the movie's own file's place
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const bool newIsDefault{settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT)};
  settings->SetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT, false);
  const auto item{std::make_shared<CFileItem>(listed)};
  const bool refreshed{TestRefreshingJob{item, true, false}.Work(m_db)};
  settings->SetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT, newIsDefault);
  ASSERT_TRUE(refreshed);

  ASSERT_EQ(2, CountMovies());
  EXPECT_EQ(m_db.GetMovieId(discs), m_db.GetMovieId(beside));
  EXPECT_EQ(m_db.GetMovieId(cut.GetPath()), m_db.GetMovieId(beside));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetFileInfo(beside, tag));
  EXPECT_EQ(0, tag.GetPlayCount());

  // The item refreshed is still the stack, which is what it plays
  const std::string playlists{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                              URIUtils::GetBlurayPlaylistPath(second, 801)};
  EXPECT_EQ(playlists, item->GetVideoInfoTag()->m_strFileNameAndPath);
  EXPECT_EQ(playlists, item->GetDynPath());
  EXPECT_EQ(3, item->GetVideoInfoTag()->GetPlayCount());
}

// A version on playlists of the same discs is still the movie's as it was before the refresh, so
// isn't taken for the movie being in the library already
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsWithAVersionOfTheSameDiscsIsAddedAgain)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  const int idMovie{AddFilm(discs)};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 3);
  CFileItem version{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                        URIUtils::GetBlurayPlaylistPath(second, 802),
                    false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ(idRefreshed, m_db.GetMovieId(version.GetPath()));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
  EXPECT_EQ(3, tag.GetPlayCount());
  EXPECT_EQ(2, m_db.GetSingleValueInt(m_db.PrepareSQL(
                   "SELECT COUNT(*) FROM videoversion WHERE idMedia=%i", idRefreshed)));
}

// An nfo gives the discs two versions, so it isn't known which was watched. The movie refreshed is
// the one added again.
TEST_F(TestVideoInfoScanner, ARefreshFindsAStackOfDiscsOfTwoVersions)
{
  DontExtractThumbs();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idMovie{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idMovie, 0);
  std::string nfo{"<movies>"};
  for (const int playlist : {801, 802})
    nfo += "<movie><title>Film</title>" + StackOfPlaylists(800, playlist) +
           "<videoassettitle>Cut " + std::to_string(playlist) + "</videoassettitle></movie>";
  File(folder, "movie.nfo", nfo + "</movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  const auto item{std::make_shared<CFileItem>(listed)};
  ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));

  ASSERT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ(2, m_db.GetSingleValueInt(m_db.PrepareSQL(
                   "SELECT COUNT(*) FROM videoversion WHERE idMedia=%i", idRefreshed)));
  EXPECT_EQ(idRefreshed, item->GetVideoInfoTag()->m_iDbId);
}

// The play count and last played date that an nfo gives stay when the stack of discs hadn't been
// watched. A movie watched in part has the date alone.
TEST_F(TestVideoInfoScanner, ARefreshKeepsThePlayCountOfTheNfoOfAStackOfDiscs)
{
  for (const int playCount : {1, 0})
  {
    SCOPED_TRACE(playCount);
    const std::string folder{Folder(m_root, "Film " + std::to_string(playCount))};
    const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
    const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
    const int idMovie{AddFilm("stack://" + first + " , " + second)};
    ASSERT_GT(idMovie, 0);
    File(folder, "movie.nfo",
         "<movie><title>Film</title><playcount>" + std::to_string(playCount) +
             "</playcount><lastplayed>2020-05-06</lastplayed>" + StackOfPlaylists(800, 801) +
             "</movie>");
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(1, CountMovies());
    const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
    EXPECT_EQ("stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                  URIUtils::GetBlurayPlaylistPath(second, 801),
              tag.m_strFileNameAndPath);
    EXPECT_EQ(playCount, tag.GetPlayCount());
    EXPECT_EQ("2020-05-06", tag.m_lastPlayed.GetAsDBDate());
    ASSERT_TRUE(m_db.DeleteMovie(idRefreshed));
  }
}

// One watched in part has a date of its own, which that of the nfo doesn't replace
TEST_F(TestVideoInfoScanner, ARefreshKeepsWhenAStackOfDiscsWasLastPlayed)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idMovie{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(m_db.ExecuteQuery("UPDATE files SET lastPlayed='2026-12-24 20:15:00'"));
  File(folder, "movie.nfo",
       "<movie><title>Film</title><playcount>1</playcount>"
       "<lastplayed>2020-05-06</lastplayed>" +
           StackOfPlaylists(800, 801) + "</movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
  EXPECT_EQ(1, tag.GetPlayCount());
  EXPECT_EQ("2026-12-24 20:15:00", tag.m_lastPlayed.GetAsDBDateTime());
}

// Another movie is on other playlists of the same discs. The movie refreshed is still known, and
// gets back its version elsewhere.
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsHoldingAnotherMovieKeepsItsVersions)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idMovie{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{File(Folder(folder, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  // With a file of its own already, as that of a version made a movie has
  const std::string other{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                          URIUtils::GetBlurayPlaylistPath(second, 802)};
  ASSERT_GT(m_db.AddFile(other), 0);
  const int idOther{AddOtherFilm(other)};
  ASSERT_GT(idOther, 0);
  ASSERT_NE(idMovie, idOther);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(2, CountMovies());
  const int idRefreshed{m_db.GetSingleValueInt(
      m_db.PrepareSQL("SELECT idMovie FROM movie WHERE idMovie<>%i", idOther))};
  EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
}

// The playlists chosen for the stack are those of a movie that was watched more often, which it
// joins. That movie keeps what was watched of it.
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsKeepsWhatWasWatchedOfTheMovieOnItsPlaylists)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  const int idMovie{AddFilm(discs)};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 2);
  // With a file of its own already, as that of a version made a movie has
  const std::string playlists{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                              URIUtils::GetBlurayPlaylistPath(second, 801)};
  ASSERT_GT(m_db.AddFile(playlists), 0);
  const int idOther{AddFilm(playlists)};
  ASSERT_GT(idOther, 0);
  ASSERT_NE(idMovie, idOther);
  m_db.SetPlayCount(CFileItem{playlists, false}, 5);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idOther));
  EXPECT_EQ(5, tag.GetPlayCount());
}

// A play count that an nfo gives a movie there isn't its own, so the stack's plays still go to it
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsIsWatchedOnTheUnwatchedMovieOfItsNfo)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  const int idMovie{AddFilm(discs)};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 2);
  const std::string playlists{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                              URIUtils::GetBlurayPlaylistPath(second, 801)};
  ASSERT_GT(m_db.AddFile(playlists), 0);
  ASSERT_NE(idMovie, AddFilm(playlists));
  File(folder, "movie.nfo",
       "<movie><title>Film</title><playcount>1</playcount>" + StackOfPlaylists(800, 801) +
           "</movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetFileInfo(playlists, tag));
  EXPECT_EQ(2, tag.GetPlayCount());
}

// The stack is played while its refresh waits, on other playlists than the refresh chooses, with
// another movie on the same discs
TEST_F(TestVideoInfoScanner, ARefreshKeepsWhatWasWatchedOfAStackPlayedBesideAnotherMovie)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const auto playlists{[&first, &second](int playlist)
                       {
                         return "stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                                URIUtils::GetBlurayPlaylistPath(second, playlist);
                       }};
  const int idMovie{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idMovie, 0);
  ASSERT_GT(m_db.AddFile(playlists(802)), 0);
  const int idOther{AddOtherFilm(playlists(802))};
  ASSERT_NE(idMovie, idOther);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));
  m_db.BeginTransaction();
  ASSERT_GT(m_db.SetFileForMedia(playlists(803), VideoDbContentType::MOVIES, idMovie,
                                 {.m_idFile = listed.m_iFileId, .m_playCount = 3}),
            0);
  m_db.CommitTransaction();

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(2, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag,
                                m_db.GetSingleValueInt(m_db.PrepareSQL(
                                    "SELECT idMovie FROM movie WHERE idMovie<>%i", idOther))));
  EXPECT_EQ(playlists(801), tag.m_strFileNameAndPath);
  EXPECT_EQ(3, tag.GetPlayCount());
}

// Nor is a movie there that has bookmarks, but was never watched, given those of the stack
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsKeepsTheBookmarksOfTheMovieOnItsPlaylists)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  const std::string playlists{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                              URIUtils::GetBlurayPlaylistPath(second, 801)};
  const int idMovie{AddFilm(discs)};
  ASSERT_GT(idMovie, 0);
  ASSERT_GT(m_db.AddFile(playlists), 0);
  ASSERT_NE(idMovie, AddFilm(playlists));
  for (const auto& [file, time] : {std::pair{discs, 100.0}, std::pair{playlists, 500.0}})
  {
    CBookmark bookmark;
    bookmark.timeInSeconds = time;
    bookmark.totalTimeInSeconds = 7200.0;
    ASSERT_TRUE(m_db.AddBookMarkToFile(file, bookmark, CBookmark::STANDARD));
  }
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  VECBOOKMARKS bookmarks;
  m_db.GetBookMarksForFile(playlists, bookmarks);
  ASSERT_EQ(1, bookmarks.size());
  EXPECT_DOUBLE_EQ(500.0, bookmarks[0].timeInSeconds);
}

// That movie also joins a similar one in the refresh, which changes its id but not what was watched
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsKeepsWhatWasWatchedOfAMovieThatJoinsAnother)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  ASSERT_GT(AddFilm(File(Folder(folder, "Extended"), "Film.mkv")), 0);
  const int idMovie{AddFilm(discs)};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 2);
  const std::string playlists{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                              URIUtils::GetBlurayPlaylistPath(second, 801)};
  ASSERT_GT(m_db.AddFile(playlists), 0);
  ASSERT_NE(idMovie, AddFilm(playlists));
  m_db.SetPlayCount(CFileItem{playlists, false}, 5);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetFileInfo(playlists, tag));
  EXPECT_EQ(5, tag.GetPlayCount());
}

// The playlists chosen for the discs are those of a movie already, and another is on others. The
// refreshed one joins the first, with its version elsewhere.
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsHoldingTwoOtherMoviesKeepsItsVersions)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idMovie{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{File(Folder(folder, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  const std::string chosen{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                           URIUtils::GetBlurayPlaylistPath(second, 801)};
  const std::string others{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 802) + " , " +
                           URIUtils::GetBlurayPlaylistPath(second, 802)};
  ASSERT_GT(m_db.AddFile(chosen), 0);
  ASSERT_GT(m_db.AddFile(others), 0);
  const int idChosen{AddFilm(chosen)};
  ASSERT_NE(idMovie, idChosen);
  ASSERT_NE(idChosen, AddOtherFilm(others));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(2, CountMovies());
  EXPECT_EQ(idChosen, m_db.GetVideoVersionInfo(chosen).m_idMedia);
  EXPECT_EQ(idChosen, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
}

// An nfo gives the discs two versions, and the first is a movie already. It still isn't known which
// was watched.
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsLeavesTwoVersionsUnwatchedBesideAnotherMovie)
{
  DontExtractThumbs();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const std::string discs{"stack://" + first + " , " + second};
  const int idMovie{AddFilm(discs)};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{discs, false}, 2);
  std::vector<std::string> versions;
  std::string nfo{"<movies>"};
  for (const int playlist : {801, 802})
  {
    versions.emplace_back("stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                          URIUtils::GetBlurayPlaylistPath(second, playlist));
    nfo += "<movie><title>Film</title>" + StackOfPlaylists(800, playlist) +
           "<videoassettitle>Cut " + std::to_string(playlist) + "</videoassettitle></movie>";
  }
  File(folder, "movie.nfo", nfo + "</movies>");
  ASSERT_GT(m_db.AddFile(versions[0]), 0);
  ASSERT_NE(idMovie, AddOtherFilm(versions[0]));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  for (const std::string& version : versions)
  {
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetFileInfo(version, tag));
    EXPECT_EQ(0, tag.GetPlayCount()) << version;
  }
}

// The versions an nfo gives the discs go to a movie beside them. The item refreshed is one of them.
TEST_F(TestVideoInfoScanner, ARefreshFindsAStackOfDiscsOfTwoVersionsOfAMovieBesideIt)
{
  DontExtractThumbs();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idBeside{AddFilm(File(Folder(folder, "Extended"), "Film.mkv"))};
  ASSERT_GT(idBeside, 0);
  const int idMovie{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idMovie, 0);
  std::string nfo{"<movies>"};
  for (const int playlist : {801, 802})
    nfo += "<movie><title>Film</title><uniqueid type=\"tmdb\" default=\"true\">100</uniqueid>"
           "<hasvideoversions>true</hasvideoversions>" +
           StackOfPlaylists(800, playlist) + "<videoassettitle>Cut " + std::to_string(playlist) +
           "</videoassettitle></movie>";
  File(folder, "movie.nfo", nfo + "</movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  const auto item{std::make_shared<CFileItem>(listed)};
  ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(idBeside, item->GetVideoInfoTag()->m_iDbId);
  EXPECT_TRUE(URIUtils::IsStack(item->GetVideoInfoTag()->m_strFileNameAndPath));
}

// The disc is played while its refresh waits, on another playlist than the refresh chooses
TEST_F(TestVideoInfoScanner, ARefreshKeepsWhatWasWatchedOfADiscPlayedOnAnotherPlaylist)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  const int idMovie{AddFilm(disc)};
  ASSERT_GT(idMovie, 0);
  m_db.SetPlayCount(CFileItem{disc, false}, 2);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));
  m_db.BeginTransaction();
  ASSERT_GT(m_db.SetFileForMedia(URIUtils::GetBlurayPlaylistPath(disc, 801),
                                 VideoDbContentType::MOVIES, idMovie,
                                 {.m_idFile = listed.m_iFileId, .m_playCount = 3}),
            0);
  m_db.CommitTransaction();

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
  EXPECT_EQ(URIUtils::GetBlurayPlaylistPath(disc, 800), tag.m_strFileNameAndPath);
  EXPECT_EQ(3, tag.GetPlayCount());
}

// Another version was made the default after that, so the movie isn't found on the disc by its own
// file
TEST_F(TestVideoInfoScanner, ARefreshKeepsWhatWasWatchedOfADiscThatIsNoLongerTheDefault)
{
  UseTestScraper(ADDON::AddonType::SCRAPER_MOVIES);
  InstallTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  const int idMovie{AddFilm(disc)};
  ASSERT_GT(idMovie, 0);
  CFileItem cut{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, cut));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));
  m_db.BeginTransaction();
  ASSERT_GT(m_db.SetFileForMedia(URIUtils::GetBlurayPlaylistPath(disc, 801),
                                 VideoDbContentType::MOVIES, idMovie,
                                 {.m_idFile = listed.m_iFileId, .m_playCount = 3}),
            0);
  m_db.CommitTransaction();
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(cut.GetPath()).m_idFile));

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetFileInfo(URIUtils::GetBlurayPlaylistPath(disc, 800), tag));
  EXPECT_EQ(3, tag.GetPlayCount());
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
