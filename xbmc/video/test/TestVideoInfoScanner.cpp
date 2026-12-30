/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DatabaseManager.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "URL.h"
#include "addons/AddonManager.h"
#include "addons/AddonVersion.h"
#include "addons/IAddon.h"
#include "addons/Scraper.h"
#include "addons/ScraperCalls.h"
#include "events/EventLog.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/bluray/PlaylistStructure.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif
#include "imagefiles/ImageFileURL.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/generic/ILanguageInvocationHandler.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "interfaces/generic/ScriptRunner.h"
#include "jobs/JobManager.h"
#include "language/LanguageLoader.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestAnnouncements.h"
#include "test/TestUtils.h"
#include "utils/Artwork.h"
#include "utils/JSONVariantParser.h"
#include "utils/StreamDetails.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XMLUtils.h"
#include "video/FilenameAttributes.h"
#include "video/SetInfoTag.h"
#include "video/VideoDatabase.h"
#include "video/VideoDatabaseColumns.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoInfoScannerArt.h"
#include "video/VideoInfoScannerStreams.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"
#include "video/jobs/VideoLibraryRefreshingJob.h"
#include "video/jobs/VideoLibraryRefreshingSourceJob.h"
#include "video/jobs/VideoLibraryScanningJob.h"
#include "video/tags/IVideoInfoTagLoader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef TARGET_WINDOWS
#include <windows.h>
#endif

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::SCAN;

namespace
{
constexpr const char* DB_NAME = "TestVideoInfoScanner";

constexpr const char* SCRAPER_ID = "metadata.test.videoinfoscanner";

constexpr const char* SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.test.videoinfoscanner" name="Test scraper" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies" library="scraper.py"/>
  <extension point="xbmc.metadata.scraper.tvshows" library="scraper.py"/>
  <extension point="xbmc.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>)";

constexpr const char* OTHER_SCRAPER_ID = "metadata.alternative.videoinfoscanner";

constexpr const char* OTHER_SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.alternative.videoinfoscanner" name="Other test scraper" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies" library="scraper.py"/>
  <extension point="xbmc.metadata.scraper.tvshows" library="scraper.py"/>
  <extension point="xbmc.addon.metadata">
    <platform>all</platform>
  </extension>
</addon>)";

constexpr std::string_view OTHER_URL{"http://other.invalid/"};

constexpr const char* SITES = "special://temp/TestVideoInfoScanner/sites/";

std::string SiteFolder(const std::string& scraper)
{
  return URIUtils::AddFileToFolder(CSpecialProtocol::TranslatePath(SITES), scraper);
}

struct SRuns
{
  std::mutex lock;
  std::vector<int> threads;
};

/*!
 \brief Stands in for the python interpreter running a test scraper, answering each call from the
 pages of the scraper's site:
 - a search for a title: the page search-<title>, a <results> element holding an <entity> with the
   <title> and <url> of each video found. A search without a page finds nothing.
 - details: the page the url names, a <details> element holding them as an nfo would. Details
   asked for by ids, rather than by a url, are read from the page <type>-<id> of the first id that
   has one.
 - an episode guide: the page the url names, an <episodeguide> element holding an <episode> with
   the <title>, <season>, <epnum> and <url> of each episode.
 - an nfo: other-<n> for the url other.invalid/<n> in it, which only the other scraper recognises.
 A page holding <error/> fails the call, as a site that doesn't answer does; so does asking for
 details or an episode guide that has no page.
 */
class CSiteInvoker : public ILanguageInvoker
{
public:
  CSiteInvoker(ILanguageInvocationHandler* handler, SRuns& runs)
    : ILanguageInvoker(handler),
      m_runs(runs)
  {
  }

protected:
  bool execute(const std::string& script, const std::vector<std::string>& arguments) override
  {
    setState(InvokerStateRunning);
    {
      std::unique_lock lock(m_runs.lock);
      m_runs.threads.push_back(GetId());
    }

    const CURL call{arguments[0] + arguments[2]};
    const int handle{std::stoi(arguments[1])};
    const std::string site{SiteFolder(call.GetHostName())};
    const std::string action{call.GetOption("action")};
    if (action == "find")
      Find(handle, site, call.GetOption("title"));
    else if (action == "getdetails" || action == "getepisodedetails")
      Details(handle, site, call.GetOption("url"), call.GetOption("uniqueIDs"));
    else if (action == "getepisodelist")
      Guide(handle, site, call.GetOption("url"));
    else if (action == "NfoUrl")
      NfoUrl(handle, call.GetHostName(), call.GetOption("nfo"));
    else
      XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);

    setState(InvokerStateScriptDone);
    return true;
  }

  bool stop(bool abort) override { return true; }

private:
  static bool Page(const std::string& site, const std::string& url, CXBMCTinyXML& page)
  {
    const std::string path{URIUtils::AddFileToFolder(site, url)};
    return !url.empty() && XFILE::CFile::Exists(path) && page.LoadFile(path) &&
           page.RootElement() != nullptr;
  }

  static bool IsError(const CXBMCTinyXML& page)
  {
    return page.RootElement()->ValueStr() == "error";
  }

  static void Find(int handle, const std::string& site, const std::string& title)
  {
    CXBMCTinyXML page;
    const bool found{Page(site, "search-" + title, page)};
    if (found && !IsError(page))
    {
      for (const TiXmlElement* entity = page.RootElement()->FirstChildElement("entity"); entity;
           entity = entity->NextSiblingElement("entity"))
      {
        std::string name;
        std::string url;
        XMLUtils::GetString(entity, "title", name);
        XMLUtils::GetString(entity, "url", url);
        CFileItem result{url, false};
        result.SetLabel(name);
        XFILE::CPluginDirectory::AddItem(handle, &result, 0);
      }
    }
    XFILE::CPluginDirectory::EndOfDirectory(handle, !found || !IsError(page), false, false);
  }

  static void Details(int handle,
                      const std::string& site,
                      const std::string& url,
                      const std::string& ids)
  {
    CXBMCTinyXML page;
    bool found{Page(site, url, page)};
    CVariant uniqueIDs;
    if (url.empty() && CJSONVariantParser::Parse(ids, uniqueIDs))
    {
      for (auto it = uniqueIDs.begin_map(); !found && it != uniqueIDs.end_map(); ++it)
        found = Page(site, it->first + "-" + it->second.asString(), page);
    }

    CFileItem details{url, false};
    if (!found || IsError(page))
    {
      XFILE::CPluginDirectory::SetResolvedUrl(handle, false, &details);
      return;
    }
    details.GetVideoInfoTag()->Load(page.RootElement(), false);
    XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &details);
  }

  static void Guide(int handle, const std::string& site, const std::string& url)
  {
    CXBMCTinyXML page;
    if (!Page(site, url, page) || IsError(page))
    {
      XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
      return;
    }
    for (const TiXmlElement* episode = page.RootElement()->FirstChildElement("episode"); episode;
         episode = episode->NextSiblingElement("episode"))
    {
      std::string title;
      std::string episodeUrl;
      XMLUtils::GetString(episode, "title", title);
      XMLUtils::GetString(episode, "url", episodeUrl);
      CFileItem item{episodeUrl, false};
      CVideoInfoTag& tag{*item.GetVideoInfoTag()};
      XMLUtils::GetInt(episode, "season", tag.m_iSeason);
      XMLUtils::GetInt(episode, "epnum", tag.m_iEpisode);
      tag.SetTitle(title);
      XFILE::CPluginDirectory::AddItem(handle, &item, 0);
    }
    XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
  }

  static void NfoUrl(int handle, const std::string& scraper, const std::string& nfo)
  {
    if (const size_t at{nfo.find(OTHER_URL)};
        scraper == OTHER_SCRAPER_ID && at != std::string::npos)
    {
      CFileItem url{"other-" + nfo.substr(at + OTHER_URL.size()), false};
      XFILE::CPluginDirectory::AddItem(handle, &url, 1);
    }
    XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
  }

  SRuns& m_runs;
};

class CSiteHandler : public ILanguageInvocationHandler
{
public:
  std::shared_ptr<ILanguageInvoker> CreateInvoker() override
  {
    return std::make_shared<CSiteInvoker>(this, m_runs);
  }

  SRuns m_runs;
};

//! The test's database, named as CVideoDatabase::Open() names the one the settings give it
class TestDatabase : public CVideoDatabase
{
public:
  using CDatabase::GetSchemaVersion;

  bool CommitTransaction() override
  {
    return CVideoDatabase::CommitTransaction() && !std::exchange(m_losesAnswer, false);
  }

  //! The next commit is made but seems to fail, as when MySQL loses the connection meanwhile
  bool m_losesAnswer{false};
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
    // As Process() has a scan read the streams
    m_streams.ReadAfterScan(m_advancedSettings->m_bVideoLibraryExtractStreamDetailsAfterScrape);
  }

  using CVideoInfoScanner::CanLookUpMovieAlongside;
  using CVideoInfoScanner::DiscReaders;
  using CVideoInfoScanner::LookUpThreads;
  using CVideoInfoScanner::ReadEpisodeDisc;
  using CVideoInfoScanner::ReadExtrasDiscs;
  using CVideoInfoScanner::ReadMovieDisc;
  using CVideoInfoScanner::ShowsLookedUpAhead;

  //! Has the library's files without streams read in the background, as Process() does once the
  //! scan is done
  void ReadLeftStreams() { ReadDeferredStreams(); }

  //! Keeps a show's episodes in one transaction while the scan waits for the next, so that a test
  //! knows which of them it holds
  void HoldEpisodesWhileWaiting()
  {
    m_commitBeforeWaiting = false;
    // by their number alone, however long a slow machine takes to write them
    m_batchLimit.time = std::chrono::hours{1};
  }
  //! Commits a show's episodes once a transaction holds \p episodes
  void LimitBatches(size_t episodes) { m_batchLimit.items = episodes; }
  //! Commits a show's episodes once a transaction has been written for \p time
  void LimitBatchTime(std::chrono::milliseconds time) { m_batchLimit.time = time; }
  //! Writes \p path in a batch of its own, as an episode is written, calling \p held while the
  //! batch's transaction holds the database
  bool WritePathInABatch(const std::string& path, const std::function<void()>& held)
  {
    // Held open for the batch, as the scanner does
    m_database.Open();
    bool written{false};
    {
      CScanWriteBatch batch{m_database, m_batchLimit, [this] { ++m_batchTransactions; }};
      if (batch.BeginItem() && m_database.AddPath(path) >= 0)
      {
        held();
        written = batch.Commit();
      }
    }
    m_database.Close();
    return written;
  }
  //! Looks the movies of \p folders beside each other up together, rather than of 64
  void LimitFoldersLookedUpTogether(size_t folders) { m_foldersLookedUpTogether = folders; }
  //! The transactions a show's episodes were committed in, or failed to be
  unsigned int EpisodeTransactions() const { return m_batchTransactions; }
  //! Has the scan's connection check references, which defer a check until the commit
  bool CheckReferences() { return m_database.ExecuteQuery("PRAGMA foreign_keys=ON"); }

  //! The folders a scan would plan with \p directory, itself included, \p budget of them below it
  size_t FoldersPlannedWith(const std::string& directory, size_t budget)
  {
    const std::unique_ptr<DirectoryScan> scan{PlanDirectory(directory)};
    if (scan->leftAlone || !CanScanAlongside(*scan))
      return 0;
    PlanAhead(*scan, budget);
    return CountPlanned(*scan);
  }

  //! The progress shown once \p directory, which the scan was asked to scan, is listed and \p share
  //! of the first folder it holds is done
  float ProgressOnceListed(const std::string& directory, float share)
  {
    m_progress.Start({directory}, directory);
    const std::unique_ptr<DirectoryScan> scan{PlanDirectory(directory)};
    return m_progress.Percentage(share);
  }

  using CVideoInfoScanner::AddPathsToScan;
  using CVideoInfoScanner::FolderTime;
  using CVideoInfoScanner::ForgetListings;
  using CVideoInfoScanner::ListedTimeIsOwn;
  using CVideoInfoScanner::m_pathsToScan;
  using CVideoInfoScanner::ReadModifiedTime;
  using CVideoInfoScanner::ScannedSubfolders;
  using CVideoInfoScanner::ScraperForPath;
  using CVideoInfoScanner::Snapshot;

  //! As Start() and Process() do, but for the clean where \p stoppedBeforeTheClean
  void Scan(const std::string& directory, bool stoppedBeforeTheClean = false)
  {
    const CScriptRunner::CAbandonWhen abandonOnStop{m_bStop};
    const ADDON::CScraperCalls::CScope gate{m_scraperCalls};
    AddPathsToScan(directory);

    while (!m_pathsToScan.empty())
    {
      // A copy, as DoScan() first removes the path from the set
      const std::string folder{*m_pathsToScan.begin()};
      m_progress.Start(m_pathsToScan, folder);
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

    if (m_bClean && !stoppedBeforeTheClean)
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

  using CVideoInfoScanner::CollectShowFiles;
  using CVideoInfoScanner::EnumerateSeriesFolder;
  using CVideoInfoScanner::FolderSettings;
  using CVideoInfoScanner::FolderUnchanged;
  using CVideoInfoScanner::GetMovieIdentifier;
  using CVideoInfoScanner::ScraperCallMade;
  using CVideoInfoScanner::ShowDiscs;
  using CVideoInfoScanner::SourceName;
  using CVideoInfoScanner::StoreShowRecords;
  using EpisodeResult = CVideoInfoScanner::EpisodeResult;
  using ScanSummary = CVideoInfoScanner::ScanSummary;

  const ScanSummary& Summary() const { return m_summary; }

  CVideoDatabase& Database() { return m_database; }

  float Progress() { return m_progress.Percentage(); }
};

//! A scan whose listings a test steps in on
class HookedScanner : public TestScanner
{
public:
  using TestScanner::TestScanner;

  //! Called each time the scan asks for a folder's listing: false fails it
  std::function<bool(const std::string& folder)> beforeListing;

  //! Whether a listing gives \p folder its own time, in place of the protocol's answer
  std::function<bool(const std::string& folder)> listedTimeIsOwn;

  std::shared_ptr<const CDirectorySnapshot> Snapshot(const std::string& folder) override
  {
    return beforeListing && !beforeListing(folder) ? nullptr : TestScanner::Snapshot(folder);
  }

  bool ListedTimeIsOwn(const std::string& folder) const override
  {
    return listedTimeIsOwn ? listedTimeIsOwn(folder) : TestScanner::ListedTimeIsOwn(folder);
  }

  //! Called with a folder each time the discs of its movies are about to be queued to be read
  //! ahead, as their look-ups are set up
  std::function<void(const std::string& folder)> beforeQueuingDiscs;

  void ReadDiscsAhead(const ItemLookups& batch) override
  {
    if (beforeQueuingDiscs)
      beforeQueuingDiscs(batch.items->GetPath());
    TestScanner::ReadDiscsAhead(batch);
  }
};

//! A scan that can't read a folder's time, as a UPnP server gives none
class TimelessScanner : public TestScanner
{
public:
  TimelessScanner(const DatabaseSettings& settings, const std::string& folder, bool clean)
    : TestScanner{settings, false, clean}
  {
    // As a time that couldn't be read, which the scan doesn't read again
    m_listedTimes.try_emplace(folder, std::nullopt);
  }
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
    AdvancedSettings()->m_bVideoLibraryUseFastHash = m_fastHash;
    AdvancedSettings()->m_moviesExcludeFromScanRegExps = m_excludes;
    AdvancedSettings()->m_tvshowExcludeFromScanRegExps = m_tvExcludes;
    AdvancedSettings()->m_tvshowEnumRegExps = m_tvRules;
    AdvancedSettings()->m_bVideoLibraryExtractStreamDetailsAfterScrape = m_streamsAfterScrape;
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
        CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, m_extractFlags);
    if (m_standIn)
    {
      std::vector<int> threads;
      {
        std::unique_lock lock(m_handler.m_runs.lock);
        threads = m_handler.m_runs.threads;
      }
      const auto end{std::chrono::steady_clock::now() + std::chrono::seconds{5}};
      for (const int id : threads)
      {
        while (Scripts().IsRunning(id) && std::chrono::steady_clock::now() < end)
          std::this_thread::sleep_for(std::chrono::milliseconds{1});
        EXPECT_FALSE(Scripts().IsRunning(id));
      }
      Scripts().UnregisterLanguageInvocationHandler(&m_handler);
    }
    for (const auto& [id, folder] : m_installedScrapers)
    {
      CServiceBroker::GetAddonMgr().UnloadAddon(id);
      XFILE::CDirectory::RemoveRecursive(folder);
    }
    XFILE::CDirectory::RemoveRecursive(CSpecialProtocol::TranslatePath(SITES));
    if (m_similarVideoAction >= 0)
      CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
          CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION, m_similarVideoAction);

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

  static std::shared_ptr<CAdvancedSettings> AdvancedSettings()
  {
    return CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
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

  //! A video file that can be probed, of one video stream 320 pixels wide
  static std::string Video(const std::string& folder, const std::string& name)
  {
    const std::string path{URIUtils::AddFileToFolder(folder, name)};
    EXPECT_TRUE(XFILE::CFile::Copy(
        XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv"), path));
    return path;
  }

  //! An English subtitle for a video, named by it
  static void Subtitle(const std::string& video)
  {
    File(URIUtils::GetDirectory(video),
         URIUtils::ReplaceExtension(URIUtils::GetFileName(video), ".en.srt"),
         "1\n00:00:00,000 --> 00:00:01,000\nHello\n");
  }

  //! Has a scan read the streams of the videos it adds once it is done
  static void ReadStreamsAfterScrape()
  {
    CServiceBroker::GetSettingsComponent()
        ->GetAdvancedSettings()
        ->m_bVideoLibraryExtractStreamDetailsAfterScrape = true;
  }

  //! The streams the library holds for a file, none where it holds none
  CStreamDetails Streams(const std::string& file)
  {
    CStreamDetails streams;
    m_db.GetStreamDetails(file, streams);
    return streams;
  }

  //! The files of the library whose streams are left to read, as the reads in the background list
  //! them
  std::vector<StreamsToRead> StreamsLeftToRead() { return CStreamsAfterScan::FilesToRead(m_db); }

  //! A dvd folder rip
  //! \return the rip's VIDEO_TS.IFO
  static std::string DvdRip(const std::string& folder)
  {
    const std::string videoTs{Folder(folder, "VIDEO_TS")};
    const std::string disc{File(videoTs, "VIDEO_TS.IFO")};
    File(videoTs, "VTS_01_0.IFO");
    File(videoTs, "VTS_01_1.VOB");
    ListWithItsTime(videoTs);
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
    const std::optional<FolderRecord> first{Record(m_root)};
    ASSERT_TRUE(first);

    Scan();

    // What the listing held. The folder's time is read again where the file system updated it late.
    const std::optional<FolderRecord> second{Record(m_root)};
    ASSERT_TRUE(second);
    EXPECT_EQ(first->digest, second->digest);
    EXPECT_EQ(first->cfg, second->cfg);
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
    ListWithItsTime(bdmv);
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
    cache->CheckDisc(disc, XFILE::CBlurayDiscCache::GetFingerprint(index));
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

  //! An AVCHD folder rip, with the backup copies that its BDMV folder holds. Its index, movie
  //! object, playlists and streams all have video extensions.
  //! \return the rip's INDEX.BDM
  static std::string AvchdRip(const std::string& folder)
  {
    const std::string bdmv{Folder(folder, "BDMV")};
    const std::string index{File(bdmv, "INDEX.BDM")};
    File(bdmv, "MOVIEOBJ.BDM");
    File(Folder(bdmv, "PLAYLIST"), "00000.MPL");
    File(Folder(bdmv, "STREAM"), "00001.MTS");
    const std::string backup{Folder(bdmv, "BACKUP")};
    File(backup, "INDEX.BDM");
    File(backup, "MOVIEOBJ.BDM");
    File(Folder(backup, "PLAYLIST"), "00000.MPL");
    ListWithItsTime(bdmv);
    return index;
  }

  //! Has Windows list a folder with the time it has now, as Settle() does with another. Its parent
  //! would list it with that time later, perhaps between two scans, to the second of which the
  //! listing would have changed.
  static void ListWithItsTime(const std::string& folder) { MoveTime(folder, std::chrono::days{0}); }

  //! Moves a folder's modified time on, as adding or removing a file does, a second or more later.
  //! A day on, as an hour on in the hour before the clocks go back is the same local time, which
  //! the hash of the folder holding it uses.
  static void Touch(const std::string& folder) { MoveTime(folder, std::chrono::days{1}); }

  //! Sets a folder's modified time explicitly, a day back. Windows gives the time a folder's parent
  //! lists it with from the parent's index, which it updates late after a file is added, but at
  //! once when the time is set.
  static void Settle(const std::string& folder) { MoveTime(folder, -std::chrono::days{1}); }

  static std::filesystem::path FsPath(const std::string& path)
  {
    return std::u8string{reinterpret_cast<const char8_t*>(path.data()), path.size()};
  }

  static void MoveTime(const std::string& folder, std::chrono::days days)
  {
    std::filesystem::last_write_time(FsPath(folder),
                                     std::filesystem::last_write_time(FsPath(folder)) + days);
  }

  //! Makes a change in a folder and puts the folder's modified time back, as it was before the
  //! change, so that the folder looks as it did to a scan deciding from its time alone
  static void KeepingItsTime(const std::string& folder, const std::function<void()>& change)
  {
    const auto time{std::filesystem::last_write_time(FsPath(folder))};
    change();
    std::filesystem::last_write_time(FsPath(folder), time);
  }

  //! A zip of an empty Film.srt, which holds nothing of the video extensions
  static std::string ZipOfSubtitles()
  {
    std::string zip{ZipOfAFilm()};
    StringUtils::Replace(zip, "Film.mkv", "Film.srt");
    return zip;
  }

  //! A zip of an empty Film.mkv, compressed: an archive of one stored video is listed as the video
  static std::string ZipOfAFilm()
  {
    constexpr unsigned char zip[]{
        0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x21, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x46, 0x69, 0x6c, 0x6d, 0x2e, 0x6d, 0x6b, 0x76, 0x03, 0x00, 0x50, 0x4b, 0x01, 0x02, 0x14,
        0x00, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x21, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x46, 0x69, 0x6c, 0x6d,
        0x2e, 0x6d, 0x6b, 0x76, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
        0x00, 0x36, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00};
    return {reinterpret_cast<const char*>(zip), sizeof(zip)};
  }

  //! What the scan recorded for a folder
  std::optional<FolderRecord> Record(const std::string& folder)
  {
    return FolderRecord::Parse(m_db.GetSingleValue(
        m_db.PrepareSQL("SELECT strHash FROM path WHERE strPath='%s'", folder.c_str())));
  }

  //! Scans the source holding a movie, makes \p change, adds a second movie without moving the
  //! source's time, and scans again
  //! \return the second movie's file
  std::string MovieAddedKeepingItsTime(const std::function<void()>& change = {})
  {
    Nfo(m_root, "First.nfo", "First");
    File(m_root, "First.mkv");
    Settle(m_root);
    Scan();
    EXPECT_EQ(1, CountMovies());
    EXPECT_TRUE(Record(m_root));
    if (change)
      change();

    std::string second;
    KeepingItsTime(m_root,
                   [this, &second]
                   {
                     Nfo(m_root, "Second.nfo", "Second");
                     second = File(m_root, "Second.mkv");
                   });
    Scan();
    return second;
  }

  //! \return What the scan did
  TestScanner::ScanSummary Scan(bool ignoreVideoExtras = false,
                                bool clean = false,
                                const std::string& path = {})
  {
    TestScanner scanner{m_settings, ignoreVideoExtras, clean};
    if (m_similarVideoAction >= 0)
      scanner.GroupSimilarVideos();
    scanner.Scan(path.empty() ? m_root : path);
    return scanner.Summary();
  }

  static CScriptInvocationManager& Scripts() { return CScriptInvocationManager::GetInstance(); }

  void InstallScraper(const std::string& id, const std::string& addonXml)
  {
    if (!m_standIn)
    {
      ASSERT_FALSE(Scripts().HasLanguageInvoker("scraper.py"))
          << "python scripts are run by python";
      Scripts().RegisterLanguageInvocationHandler(&m_handler, ".py");
      m_standIn = true;
    }

    const std::string addons{CSpecialProtocol::TranslatePath("special://home/addons/")};
    static_cast<void>(XFILE::CDirectory::Create(addons));
    const std::string folder{Folder(addons, id)};
    File(folder, "addon.xml", addonXml);
    File(folder, "scraper.py");
    m_installedScrapers.emplace_back(id, folder);
    // Found rather than loaded, as loading publishes an event through the job manager a test
    // doesn't have
    ASSERT_TRUE(CServiceBroker::GetAddonMgr().FindAddon(id, ADDON::ORIGIN_SYSTEM,
                                                        ADDON::CAddonVersion{"1.0.0"}));
  }

  //! Looks the source's videos up with the test scraper, rather than reading them only from their
  //! nfos
  void UseTestScraper()
  {
    InstallScraper(SCRAPER_ID, SCRAPER_ADDON);
    ASSERT_TRUE(m_db.ExecuteQuery(
        m_db.PrepareSQL("UPDATE path SET strScraper='%s', strSettings='' WHERE idPath=%i",
                        SCRAPER_ID, m_db.GetPathId(m_root))));
  }

  void InstallOtherScraper() { InstallScraper(OTHER_SCRAPER_ID, OTHER_SCRAPER_ADDON); }

  //! Scans as a scan stopped before its clean, which cleans nothing, then with a clean in which only
  //! \p other has changed, so that the clean is of the folders the first queued, not of all
  void CleanAfterAScanStoppedBeforeItsClean(const std::string& other,
                                            const std::function<int()>& count)
  {
    const int before{count()};
    TestScanner{m_settings, false, true}.Scan(m_root, true);
    ASSERT_EQ(before, count());
    File(other, "Notes.txt");
    Touch(other);
    Scan(false, true);
  }

  static void Page(const std::string& url,
                   const std::string& content,
                   const std::string& scraper = SCRAPER_ID)
  {
    const std::string site{SiteFolder(scraper)};
    static_cast<void>(XFILE::CDirectory::Create(CSpecialProtocol::TranslatePath(SITES)));
    static_cast<void>(XFILE::CDirectory::Create(site));
    File(site, url, content);
  }

  static void Found(const std::string& title)
  {
    Page("search-" + title, "<results><entity><title>" + title + "</title><url>details-" + title +
                                "</url></entity></results>");
  }

  //! Searching for the title fails, as when the site can't be reached
  static void SearchFails(const std::string& title) { Page("search-" + title, "<error/>"); }

  //! The title's details, once found
  static void Details(const std::string& title, const std::string& details)
  {
    Page("details-" + title, details);
  }

  //! The title is found, but its details can't be retrieved
  static void DetailsFail(const std::string& title)
  {
    Found(title);
    Details(title, "<error/>");
  }

  //! The title is found, with details titling it "<title> from the scraper"
  static void FoundFromTheScraper(const std::string& title)
  {
    Found(title);
    Details(title, "<details><title>" + title + " from the scraper</title></details>");
  }

  bool IsExtraOf(const std::string& path, int idMovie)
  {
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(path)};
    return asset.m_assetType == VideoAssetType::EXTRA && asset.m_idMedia == idMovie;
  }

  int CountExtras()
  {
    return m_db.GetSingleValueInt(m_db.PrepareSQL(
        "SELECT COUNT(*) FROM videoversion WHERE itemType=%i", VideoAssetType::EXTRA));
  }

  int CountMovies() { return m_db.GetSingleValueInt("SELECT COUNT(*) FROM movie"); }

  //! As changing a source's content to tv shows does, its movies kept
  void GiveTvShows(const std::string& source)
  {
    EXPECT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='tvshows', scanRecursive=0, useFolderNames=0 WHERE idPath=%i",
        m_db.GetPathId(source))));
    SScanSettings settings;
    const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(source, settings)};
    ASSERT_TRUE(scraper);
    m_db.SetScraperForPath(source, scraper, settings);
  }

  //! The edition of the library's only video, found without its path, as a stack's is long
  std::string OnlyEdition()
  {
    return m_db.GetSingleValue("SELECT videoversiontype.name FROM videoversion JOIN "
                               "videoversiontype ON videoversiontype.id = videoversion.idType");
  }

  //! Searching for Film finds it, with its tmdb id, which a refresh looks it up by
  static void FilmFound()
  {
    static constexpr const char* FILM{
        R"(<details><title>Film</title><uniqueid type="tmdb" default="true">100</uniqueid></details>)"};
    Found("Film");
    Details("Film", FILM);
    Page("tmdb-100", FILM);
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
      loaded = strings.Load(KODI::LANGUAGE::CLanguageLoader::GetLanguagePath(),
                            "resource.language.en_gb");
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
    m_db.AddTagToItem(idFilm, m_db.AddTag("Old"), KODI::MEDIA::TYPE::MOVIE);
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

  //! Groups the similar videos found without asking, as the setting's default does
  void GroupSimilarVideosAutomatically()
  {
    const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
    m_similarVideoAction = settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION);
    settings->SetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION,
                     static_cast<int>(SimilarVideoScanAction::AUTO));
  }

  //! A file added or deleted below an extras folder changes only the folder holding it. The movie
  //! is a file in its folder, or a disc structure the folder holds. The file is in a folder \p below
  //! the extras folder, or in the extras folder itself.
  void ScanChangesBelowTheExtras(bool disc = false, const std::string& below = "Featurettes")
  {
    const std::string folder{Folder(m_root, "Film (2010)")};
    if (disc)
    {
      Nfo(folder, "movie.nfo", "Film");
      BlurayRip(folder);
    }
    else
      FolderMovie(folder, "Film (2010).mkv");
    const std::string extras{Folder(folder, "Extras")};
    const std::string changed{below.empty() ? extras : Folder(extras, below)};
    File(changed, "Trailer.mkv");
    Settle(extras);
    Scan();
    ASSERT_EQ(1, CountMovies());
    ASSERT_EQ(1, CountExtras());
    const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};

    const std::string interview{File(changed, "Interview.mkv")};
    Touch(changed);
    Scan();
    EXPECT_TRUE(IsExtraOf(interview, idMovie));
    EXPECT_EQ(2, CountExtras());

    ASSERT_TRUE(XFILE::CFile::Delete(interview));
    Touch(changed);
    Scan(false, true);
    EXPECT_EQ(1, CountExtras());
    EXPECT_EQ(-1, m_db.GetVideoVersionInfo(interview).m_assetTypeId);
  }

  //! The extras a bonus disc names are its playlists, as a refresh adds them, so its folder is
  //! known only by them. A video added beside the disc changes neither the movie's folder nor the
  //! library. The disc is an image, or a folder rip.
  void VideoAddedBesideABonusDisc(bool rip)
  {
    const std::string folder{Folder(m_root, "Film (2010)")};
    const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
    const std::string bonus{Folder(folder, "Bonus Disc")};
    Scan();
    const int idMovie{m_db.GetMovieId(movie)};
    ASSERT_GT(idMovie, 0);

    ASSERT_TRUE(
        m_db.ExecuteQuery(m_db.PrepareSQL("DELETE FROM path WHERE strPath='%s'", bonus.c_str())));
    const std::string disc{rip ? URIUtils::AddFileToFolder(bonus, "BDMV", "index.bdmv")
                               : URIUtils::AddFileToFolder(bonus, "BONUS.iso")};
    CFileItem playlist{URIUtils::GetBlurayPlaylistPath(disc, 1), false};
    ASSERT_TRUE(
        m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie,
                           m_db.AddOrValidateVideoVersionType("Featurette", VideoAssetType::EXTRA),
                           VideoAssetType::EXTRA, playlist));

    const std::string interview{File(bonus, "Interview.mkv")};
    Scan();

    EXPECT_TRUE(IsExtraOf(interview, idMovie));
  }

  //! A refresh removes a movie before adding it again, so one whose details can't be read is
  //! kept. The movie has no nfo, or one that overrides some of the details it is looked up for.
  void RefreshThatCantReadTheDetails(bool overrideNfo)
  {
    UseTestScraper();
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
    EXPECT_FALSE(refresh.RemovedItem());
  }

  std::string m_root;
  DatabaseSettings m_settings;
  std::optional<DatabaseSettings> m_videoDatabase;
  TestDatabase m_db;
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_previousAnnouncementManager;
  std::shared_ptr<XFILE::CBlurayDiscCache> m_previousDiscCache;
  const bool m_fastHash{AdvancedSettings()->m_bVideoLibraryUseFastHash};
  const std::vector<std::string> m_excludes{AdvancedSettings()->m_moviesExcludeFromScanRegExps};
  const std::vector<std::string> m_tvExcludes{AdvancedSettings()->m_tvshowExcludeFromScanRegExps};
  const SETTINGS_TVSHOWLIST m_tvRules{AdvancedSettings()->m_tvshowEnumRegExps};
  const bool m_extractFlags{CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS)};
  const CScopedSetting m_showHidden{CSettings::SETTING_FILELISTS_SHOWHIDDEN};
  const bool m_streamsAfterScrape{
      AdvancedSettings()->m_bVideoLibraryExtractStreamDetailsAfterScrape};
  CSiteHandler m_handler;
  bool m_standIn{false};
  std::vector<std::pair<std::string, std::string>> m_installedScrapers;
  int m_similarVideoAction{-1};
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

// The rip's index and movie object are both dated by its folder
TEST_F(TestVideoInfoScanner, AnAvchdRipOfADatedEpisodeIsOneEpisode)
{
  const std::string show{Folder(m_root, "Show")};
  AvchdRip(Folder(show, "Show.2023-11-05"));

  TestScanner scanner{m_settings};
  CFileItem item{show, true};
  EPISODELIST episodes;
  EXPECT_EQ(TestScanner::EpisodeResult::FOUND_EPISODES,
            scanner.EnumerateSeriesFolder(&item, episodes));

  ASSERT_EQ(1U, episodes.size());
  EXPECT_EQ("2023-11-05", episodes[0].cDate.GetAsDBDate());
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

// UPnP refreshes its containers from an update's type and id, not from its item
TEST_F(TestVideoInfoScanner, AnAddedMovieIsAnnouncedByTypeAndId)
{
  const std::string movie{FolderMovie(Folder(m_root, "Film (2010)"), "Film (2010).mkv")};
  const auto announcements{std::make_shared<CQueuedAnnouncements>()};
  const CScopedAnnouncementManager registered{announcements};

  Scan();

  EXPECT_EQ(1, announcements->CountUpdated(KODI::MEDIA::TYPE::MOVIE, m_db.GetMovieId(movie)));
}

// A measurement of a file's picture that read nothing is stored with its movie too, so that the
// file isn't measured again
TEST_F(TestVideoInfoScanner, AMeasurementOfAMoviesPictureThatReadNothingIsStored)
{
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const bool measure{settings->GetBool(CSettings::SETTING_VIDEOSCREEN_EXTRACTCONTENTGEOMETRY)};
  const bool onScan{settings->GetBool(CSettings::SETTING_VIDEOSCREEN_CONTENTGEOMETRYONSCAN)};
  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_EXTRACTCONTENTGEOMETRY, true);
  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_CONTENTGEOMETRYONSCAN, true);
  const std::string movie{FolderMovie(Folder(m_root, "Film (2010)"), "Film (2010).mkv")};

  Scan();
  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_EXTRACTCONTENTGEOMETRY, measure);
  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_CONTENTGEOMETRYONSCAN, onScan);

  const int idFile{m_db.GetFileId(CFileItem{movie, false})};
  ASSERT_GT(idFile, 0);
  const auto record{m_db.GetStoredContentGeometry(idFile)};
  ASSERT_TRUE(record.has_value());
  EXPECT_FALSE(record->HasReading());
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
  const auto summary{Scan()};

  EXPECT_GT(m_db.GetMovieId(second), 0);
  EXPECT_EQ(2, CountMovies());
  ASSERT_EQ(1u, summary.added.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::MOVIE, summary.added[0].type);
  ASSERT_EQ(1u, summary.existing.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::MOVIE, summary.existing[0].type);
}

TEST_F(TestVideoInfoScanner, AnUnchangedFolderAddsNothingAgain)
{
  FolderMovie(Folder(m_root, "Film (2010)"), "Film (2010).mkv");
  Scan();

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM files"));
}

// A folder without folders to scan is decided by its modified time, without listing it
TEST_F(TestVideoInfoScanner, AFolderWhoseTimeHasNotMovedIsNotListedAgain)
{
  // Passed over by its time, which only the fast hash does
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  EXPECT_EQ(-1, m_db.GetMovieId(MovieAddedKeepingItsTime()));
}

TEST_F(TestVideoInfoScanner, AFolderHashedBeforeRecordsIsListedAgain)
{
  const std::string second{MovieAddedKeepingItsTime(
      [this] { ASSERT_TRUE(m_db.SetPathHash(m_root, "0123456789abcdef0123456789abcdef")); })};

  EXPECT_GT(m_db.GetMovieId(second), 0);
  EXPECT_TRUE(Record(m_root));
}

// A source's recursion made deeper takes effect on the folders already recorded, though it isn't one of
// a folder's settings: a folder holding folders is always listed, and each folder it holds is decided
// by its own record, or scanned where it has none
TEST_F(TestVideoInfoScanner, AMovieBeyondTheSourcesRecursionIsFoundOnceItGoesDeeper)
{
  const auto recurse{
      [this](int depth)
      {
        ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
            "UPDATE path SET scanRecursive=%i WHERE strPath='%s'", depth, m_root.c_str())));
      }};
  const std::string group{Folder(m_root, "Group")};
  const std::string folder{Folder(group, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  Settle(folder);
  Settle(group);
  recurse(1);
  Scan();
  ASSERT_EQ(0, CountMovies());

  recurse(2147483647);
  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
}

// An extras folder a scan ignores isn't a folder of its movie's to scan, so the movie's folder can be
// passed over by its time. Extras switched on take effect on the folders already recorded, as
// whether they are ignored is one of a folder's settings.
TEST_F(TestVideoInfoScanner, ExtrasIgnoredBeforeAreAddedOnceTheyAreNot)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  const std::string trailer{File(extras, "Trailer.mkv")};
  Settle(extras);
  Settle(folder);
  Scan(true);
  ASSERT_EQ(1, CountMovies());
  ASSERT_EQ(0, CountExtras());
  std::optional<FolderRecord> record{Record(folder)};
  ASSERT_TRUE(record);
  EXPECT_FALSE(record->hasSubfolders);

  Scan();

  EXPECT_TRUE(IsExtraOf(trailer, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
  record = Record(folder);
  ASSERT_TRUE(record);
  EXPECT_TRUE(record->hasSubfolders);
}

// A scan ignoring extras adds a part of what one adding them does, and has no folder to scan that such
// a scan hasn't, so it takes the records of one for its own: switching extras off lists no folder
// again. Nor does switching them back on, as the records are still those of a scan adding extras.
TEST_F(TestVideoInfoScanner, SwitchingExtrasOffListsNoFolderAgain)
{
  // Passed over by its time, which only the fast hash does
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());
  const std::optional<FolderRecord> added{Record(folder)};
  ASSERT_TRUE(added);

  const auto listings{[this, &folder](bool ignoreVideoExtras)
                      {
                        HookedScanner scanner{m_settings, ignoreVideoExtras};
                        int listed{0};
                        scanner.beforeListing = [&folder, &listed](const std::string& path)
                        {
                          if (path == folder)
                            ++listed;
                          return true;
                        };
                        scanner.Scan(m_root);
                        return listed;
                      }};
  EXPECT_EQ(0, listings(true));
  const std::optional<FolderRecord> record{Record(folder)};
  ASSERT_TRUE(record);
  EXPECT_EQ(added->cfg, record->cfg);
  EXPECT_EQ(0, listings(false));
}

// A folder whose only folder to scan is its extras holds none for a scan ignoring them, which
// records it so, and the scans after it pass the folder over by its time
TEST_F(TestVideoInfoScanner, AFolderHoldingOnlyExtrasIsPassedOverOnceExtrasAreSwitchedOff)
{
  // Passed over by its time, which only the fast hash does
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Trailer.mkv");
  Settle(extras);
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountExtras());
  Scan(true);

  HookedScanner scanner{m_settings, true};
  bool listed{false};
  scanner.beforeListing = [&folder, &listed](const std::string& path)
  {
    listed = listed || path == folder;
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_FALSE(listed);
}

// As above for a folder holding a disc, which the scan of the folder holding it records, whether or
// not the folder's time has moved since the scan that added the extras
TEST_F(TestVideoInfoScanner, ADiscsFolderHoldingExtrasIsPassedOverOnceExtrasAreSwitchedOff)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string film{Folder(m_root, "Film (2010)")};
  const std::string moved{Folder(m_root, "Moved (2011)")};
  for (const std::string& folder : {film, moved})
  {
    Nfo(folder, "movie.nfo", URIUtils::GetFileName(folder.substr(0, folder.size() - 1)));
    DvdRip(folder);
    const std::string extras{Folder(folder, "Extras")};
    File(extras, "Trailer.mkv");
    Settle(extras);
    Settle(folder);
  }
  Scan();
  ASSERT_EQ(2, CountMovies());
  ASSERT_EQ(2, CountExtras());
  Touch(moved);
  Scan(true);

  HookedScanner scanner{m_settings, true};
  std::vector<std::string> listed;
  scanner.beforeListing = [&listed](const std::string& path)
  {
    listed.emplace_back(path);
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_EQ(0, std::ranges::count(listed, film));
  EXPECT_EQ(0, std::ranges::count(listed, moved));
}

#ifdef HAVE_LIBBLURAY
// As above for a bluray rip stored by its playlist, of a movie whose default version is another file:
// the rip's index, which the scan has of it where the folder holding it is unchanged, has no movie
TEST_F(TestVideoInfoScanner, ABlurayRipHoldingExtrasIsPassedOverOnceExtrasAreSwitchedOff)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  const std::string disc{BlurayRip(folder)};
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Trailer.mkv");
  Settle(extras);
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountExtras());
  ASSERT_TRUE(Record(folder));
  const int idMovie{m_db.GetMovieId(disc)};
  ASSERT_GT(idMovie, 0);
  const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE files SET idPath=%i, strFilename='%s' WHERE idFile=%i",
                      m_db.AddPath(URIUtils::GetDirectory(playlist)),
                      URIUtils::GetFileName(playlist).c_str(), m_db.AddFile(disc))));
  ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE movie SET idFile=%i WHERE idMovie=%i",
                                                m_db.AddFile("/elsewhere/Film.mkv"), idMovie)));
  ASSERT_LT(m_db.GetMovieId(disc), 0);
  Scan(true);

  HookedScanner scanner{m_settings, true};
  bool listed{false};
  scanner.beforeListing = [&folder, &listed](const std::string& path)
  {
    listed = listed || path == folder;
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_FALSE(listed);
}
#endif

// Content removed from a source while it is scanned: the scan adds nothing more of it, nor records
// a folder as scanned, so that all of it is found once the content is set again
TEST_F(TestVideoInfoScanner, ASourceWhoseContentIsRemovedWhileScannedIsAddedNoFurther)
{
  for (const std::string name : {"A Film (2001)", "B Film (2002)", "C Film (2003)"})
    FolderMovie(Folder(m_root, name), name + ".mkv");
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);

  HookedScanner scanner{m_settings};
  int atTheChange{-1};
  scanner.beforeListing = [this, &atTheChange](const std::string& path)
  {
    if (atTheChange < 0 && path.find("B Film") != std::string::npos)
    {
      m_db.SetScraperForPath(m_root, nullptr, {});
      atTheChange = CountMovies();
    }
    return true;
  };
  scanner.Scan(m_root);
  ASSERT_GE(atTheChange, 0);
  EXPECT_EQ(atTheChange, CountMovies());

  m_db.SetScraperForPath(m_root, scraper, settings);
  Scan();
  EXPECT_EQ(3, CountMovies());
}

// Its own content alone was changed, so what comes after it in the listing is still added
TEST_F(TestVideoInfoScanner, AFolderExcludedWhileItsSourceIsListedLeavesTheRestToBeAdded)
{
  const std::string excluded{Folder(m_root, "A Folder")};
  // Known to the library, so read with the rest of the source as the scan begins
  ASSERT_GT(m_db.AddPath(excluded), 0);
  Nfo(m_root, "Film.nfo", "Film");
  File(m_root, "Film.mkv");

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [this, &excluded, &done](const std::string& path)
  {
    if (!done && path == m_root)
    {
      SScanSettings settings;
      settings.exclude = true;
      m_db.SetScraperForPath(excluded, nullptr, settings);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ(1, CountMovies());
}

TEST_F(TestVideoInfoScanner, ContentSetOnAnotherPathDoesNotStopAScan)
{
  for (const std::string name : {"A Film (2001)", "B Film (2002)", "C Film (2003)"})
    FolderMovie(Folder(m_root, name), name + ".mkv");
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);

  HookedScanner scanner{m_settings};
  scanner.beforeListing = [this, &scraper, &settings](const std::string& path)
  {
    m_db.SetScraperForPath("/elsewhere/", scraper, settings);
    return true;
  };
  scanner.Scan(m_root);
  EXPECT_EQ(3, CountMovies());

  // What it scanned meanwhile is left to the next scan to record
  Scan();
  EXPECT_EQ(3, CountMovies());
  EXPECT_TRUE(Record(m_root));
}

// Extras are ignored, and an extras folder is given content of its own once its movie's folder has
// been decided, which clears that folder's record. The record made before isn't stored in its place:
// it says that the folder holds none to scan, so later scans would pass the new source over.
TEST_F(TestVideoInfoScanner, AnExtrasFolderMadeASourceWhileItsMoviesFolderIsScannedIsScannedLater)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  Nfo(extras, "Other.nfo", "Other");
  File(extras, "Other.mkv");
  Settle(extras);
  Settle(folder);
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root)};
  ASSERT_TRUE(scraper);

  HookedScanner scanner{m_settings, true};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!std::exchange(done, done || path == extras) && path == extras)
    {
      SScanSettings settings;
      settings.recurse = 0;
      m_db.SetScraperForPath(extras, scraper, settings);
    }
    return true;
  };
  scanner.Scan(m_root);
  ASSERT_TRUE(done);
  EXPECT_FALSE(Record(folder));

  Nfo(extras, "Third.nfo", "Third");
  const std::string third{File(extras, "Third.mkv")};
  Scan(true);
  EXPECT_GT(m_db.GetMovieId(third), 0);
  EXPECT_TRUE(Record(folder)->hasSubfolders);
}

// An extras folder of a movie's folder unchanged but for its time is given content of its own as the
// folder is decided, which clears the folder's record. It isn't stored again with the new time: it says
// that the folder holds none to scan, so later scans would pass the new source over.
TEST_F(TestVideoInfoScanner, AFolderWhoseTimeMovedIsNotRecordedOnceAnExtrasFolderOfItIsMadeASource)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  Settle(extras);
  Settle(folder);
  Scan(true);
  ASSERT_TRUE(Record(folder));
  Touch(folder);

  HookedScanner scanner{m_settings, true};
  scanner.beforeListing = [&](const std::string& path)
  {
    const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root)};
    SScanSettings settings;
    settings.recurse = 0;
    m_db.SetScraperForPath(extras, scraper, settings);
    return true;
  };
  std::shared_ptr<const CDirectorySnapshot> listing;
  EXPECT_TRUE(scanner.FolderUnchanged(folder, listing));

  EXPECT_FALSE(Record(folder));
}

// Extras are added once the folders beside their folder are scanned. One given content of its own
// meanwhile is a source, whose videos aren't added as extras, nor is it recorded as scanned.
TEST_F(TestVideoInfoScanner, AnExtrasFolderMadeASourceBeforeItsExtrasAreAddedIsLeftToItsScan)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string film{FolderMovie(folder, "Film (2010).mkv")};
  const std::string extras{Folder(folder, "Extras")};
  Nfo(extras, "Other.nfo", "Other");
  const std::string other{File(extras, "Other.mkv")};
  Settle(extras);
  Settle(folder);
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root)};
  ASSERT_TRUE(scraper);

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    // The movie is added, so the extras folder is looked at to be added to it
    if (!done && path == extras && m_db.GetMovieId(film) > 0)
    {
      SScanSettings settings;
      settings.parent_name = true;
      settings.parent_name_root = true;
      settings.recurse = 0;
      m_db.SetScraperForPath(extras, scraper, settings);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);
  ASSERT_TRUE(done);
  EXPECT_EQ(0, CountExtras());
  EXPECT_FALSE(Record(extras));

  Scan();
  EXPECT_GT(m_db.GetMovieId(other), 0);
  EXPECT_EQ(2, CountMovies());
}

// The records its extras gave an extras folder, and those below it, are for the content of the folder
// above. With the same scraper and settings they would show a scan of the new source nothing to do.
TEST_F(TestVideoInfoScanner, AVideoLeftOutOfTheExtrasIsAddedOnceItsFolderIsMadeASource)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string folder{Folder(m_root, "Film (2010)")};
  File(folder, "movie.nfo",
       "<movie><title>Film (2010)</title><videoassettype>1</videoassettype></movie>");
  File(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  const std::string below{Folder(extras, "Below")};
  Nfo(extras, "Featurette.nfo", "Featurette");
  const std::string featurette{File(extras, "Featurette.mkv")};
  Nfo(below, "Interview.nfo", "Interview");
  const std::string interview{File(below, "Interview.mkv")};
  Settle(below);
  Settle(extras);
  Settle(folder);
  Scan();
  ASSERT_EQ(0, CountExtras());
  ASSERT_TRUE(Record(extras));
  ASSERT_TRUE(Record(below));
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root)};
  ASSERT_TRUE(scraper);

  SScanSettings settings;
  settings.parent_name = true;
  settings.parent_name_root = true;
  m_db.SetScraperForPath(extras, scraper, settings);
  EXPECT_FALSE(Record(extras));
  EXPECT_FALSE(Record(below));
  Scan();
  EXPECT_GT(m_db.GetMovieId(featurette), 0);
  EXPECT_GT(m_db.GetMovieId(interview), 0);

  // One that had content keeps the records made for it, so that a new setting doesn't list it all again
  ASSERT_TRUE(Record(below));
  settings.noupdate = true;
  m_db.SetScraperForPath(extras, scraper, settings);
  EXPECT_TRUE(Record(below));
}

// The source was given tv shows as it was listed for movies. A file in it is an episode, left to the
// scan of the tv shows, rather than a show to be looked up.
TEST_F(TestVideoInfoScanner, AFileListedForMoviesIsNotAShowOnceItsSourceIsGivenTvShows)
{
  File(m_root, "Show S01E01.nfo", "<tvshow><title>Show</title></tvshow>");
  File(m_root, "Show S01E01.mkv");
  // Looked at after the listing, for which the content is read again
  Folder(m_root, "Extras");

  HookedScanner scanner{m_settings, true};
  bool done{false};
  scanner.beforeListing = [this, &done](const std::string& path)
  {
    if (!done)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM tvshow"));
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM episode"));
  EXPECT_FALSE(Record(m_root));
}

// As above for a season in a show's folder, which was given tv shows as it was listed
TEST_F(TestVideoInfoScanner, ASeasonInAFolderListedForMoviesIsNotAShowOnceItIsGivenTvShows)
{
  const std::string show{Folder(m_root, "Alpha")};
  const std::string season{Folder(show, "Season 1")};
  File(season, "tvshow.nfo", "<tvshow><title>Season 1</title></tvshow>");
  File(season, "Alpha S01E01.mkv");

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!done && path == show)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(show);

  ASSERT_TRUE(done);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM tvshow"));
  EXPECT_FALSE(Record(show));
}

// A disc beside folders was added as a movie, and its source given tv shows as the first of the folders
// was scanned. The disc's folder isn't recorded as scanned for those, or an update would pass it over.
TEST_F(TestVideoInfoScanner, ADiscsFolderAddedForMoviesIsNotRecordedOnceItsSourceIsGivenTvShows)
{
  const std::string rip{Folder(m_root, "Zulu S01E01")};
  Nfo(rip, "movie.nfo", "Zulu");
  DvdRip(rip);
  const std::string film{Folder(m_root, "Alpha (2010)")};
  FolderMovie(film, "Alpha (2010).mkv");
  Folder(film, "Sub");
  // Scanned once the source holds tv shows, for which its content is read again
  FolderMovie(Folder(m_root, "Bravo (2010)"), "Bravo (2010).mkv");

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    // The movies of the source itself, as the disc is, are added before its folders are scanned
    if (!done && path.find("Sub") != std::string::npos && CountMovies() > 0)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_FALSE(Record(rip));
}

// Nor are the videos of an extras folder added, once the source holds no movies, as it may be a show
// called "Extras"
TEST_F(TestVideoInfoScanner, ExtrasAreNotAddedOnceTheirSourceIsGivenTvShows)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string film{FolderMovie(folder, "Film (2010).mkv")};
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Interview.mkv");
  // Scanned before the extras are added
  File(Folder(folder, "Other"), "Other.txt");

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!done && path == extras && m_db.GetMovieId(film) > 0)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ(0, CountExtras());
  EXPECT_FALSE(Record(extras));
}

// Content is set in steps, the records it puts out of date cleared after the change is first counted. One
// read and stored between the two would stay, so none is stored while a change is written.
TEST_F(TestVideoInfoScanner, NoFolderIsRecordedWhileContentIsBeingSet)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  {
    const CVideoDatabase::CContentChange change;
    Scan();
  }
  EXPECT_EQ(1, CountMovies());
  EXPECT_FALSE(Record(folder));
  EXPECT_FALSE(Record(m_root));

  Scan();
  EXPECT_TRUE(Record(folder));
  EXPECT_TRUE(Record(m_root));
}

// The fast hash and the recursion aren't a folder's settings, so that changing either doesn't list
// every folder again. Showing hidden files is, as it changes which are scanned, though not the
// listings they are in, and so is whether extras are ignored, for a folder of movies.
TEST_F(TestVideoInfoScanner, OnlySettingsThatChangeWhatIsAddedAreAFoldersSettings)
{
  const auto settings{[this] { return TestScanner{m_settings}.FolderSettings(m_root); }};
  const std::string before{settings()};
  ASSERT_FALSE(before.empty());
  EXPECT_NE(before, TestScanner(m_settings, true).FolderSettings(m_root));

  AdvancedSettings()->m_bVideoLibraryUseFastHash = !m_fastHash;
  EXPECT_EQ(before, settings());
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET scanRecursive=5 WHERE strPath='%s'", m_root.c_str())));
  EXPECT_EQ(before, settings());
  const auto guiSettings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  guiSettings->SetBool(CSettings::SETTING_FILELISTS_SHOWHIDDEN,
                       !guiSettings->GetBool(CSettings::SETTING_FILELISTS_SHOWHIDDEN));
  EXPECT_NE(before, settings());
}

// An extras folder holding .nomedia adds nothing, also once its movie's folder has changed while it
// hasn't, which passes it over by its record
TEST_F(TestVideoInfoScanner, AnExtrasFolderHoldingNomediaAddsNothingOnceItsMoviesFolderChanges)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  File(extras, ".nomedia");
  File(extras, "Interview.mkv");
  Settle(extras);
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());
  ASSERT_EQ(0, CountExtras());

  File(folder, "fanart.jpg");
  Touch(folder);
  Scan();

  EXPECT_EQ(0, CountExtras());
}

// Content set on an extras folder once its movie's folder has been recorded clears that folder's
// record, so that the next update lists it and scans the extras folder, now a source of its own. An
// extras folder with content set on it is scanned with extras ignored, so its movie's folder isn't
// passed over by its time while a movie is added to it.
TEST_F(TestVideoInfoScanner, AMovieAddedToAnExtrasFolderMadeASourceIsFoundWithExtrasIgnored)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  Nfo(extras, "Other.nfo", "Other");
  File(extras, "Other.mkv");
  Settle(extras);
  Settle(folder);
  Scan(true);
  ASSERT_EQ(1, CountMovies());

  // As setting content on a folder does, which then scans that folder
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root)};
  ASSERT_TRUE(scraper);
  KODI::VIDEO::SScanSettings settings;
  settings.recurse = 0;
  m_db.SetScraperForPath(extras, scraper, settings);
  Scan(true, false, extras);
  ASSERT_EQ(2, CountMovies());

  Nfo(extras, "Third.nfo", "Third");
  const std::string third{File(extras, "Third.mkv")};
  Scan(true);
  EXPECT_GT(m_db.GetMovieId(third), 0);

  Nfo(extras, "Fourth.nfo", "Fourth");
  const std::string fourth{File(extras, "Fourth.mkv")};
  Touch(extras);
  Scan(true);
  EXPECT_GT(m_db.GetMovieId(fourth), 0);
  EXPECT_EQ(4, CountMovies());
}

// A disc's folder whose time has moved, its listing unchanged, is recorded with its new time, so that
// the next update passes it over by its time rather than listing it again
TEST_F(TestVideoInfoScanner, ADiscsFolderWhoseTimeMovedIsRecordedWithIt)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  DvdRip(folder);
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());
  const std::optional<FolderRecord> before{Record(folder)};
  ASSERT_TRUE(before);
  ASSERT_TRUE(before->mtime);

  Touch(folder);
  Scan();

  const std::optional<FolderRecord> after{Record(folder)};
  ASSERT_TRUE(after);
  EXPECT_EQ(TestScanner::ReadModifiedTime(folder), after->mtime);
  EXPECT_NE(before->mtime, after->mtime);
}

TEST_F(TestVideoInfoScanner, AFolderScannedWithOtherSettingsIsListedAgain)
{
  auto& excludes{AdvancedSettings()->m_moviesExcludeFromScanRegExps};
  std::optional<FolderRecord> before;
  const std::string second{MovieAddedKeepingItsTime(
      [this, &before, &excludes]
      {
        before = Record(m_root);
        excludes.emplace_back("matches-nothing-in-this-test");
      })};

  EXPECT_GT(m_db.GetMovieId(second), 0);
  const std::optional<FolderRecord> after{Record(m_root)};
  ASSERT_TRUE(before && after);
  EXPECT_NE(before->cfg, after->cfg);
}

// A folder is recorded before the folder holding it, and is linked to it all the same
TEST_F(TestVideoInfoScanner, AFolderIsLinkedToTheFolderHoldingIt)
{
  const std::string collection{Folder(m_root, "Collection")};
  const std::string empty{Folder(collection, "Empty")};

  Scan();

  const int idCollection{m_db.GetPathId(collection)};
  ASSERT_GT(idCollection, 0);
  ASSERT_GT(m_db.GetPathId(empty), 0);
  EXPECT_EQ(idCollection, m_db.GetSingleValueInt(m_db.PrepareSQL(
                              "SELECT idParentPath FROM path WHERE strPath='%s'", empty.c_str())));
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

// So that it is looked at again once it can be, rather than passed over by its time
TEST_F(TestVideoInfoScanner, AFolderThatCantBeListedLosesItsRecord)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  Scan();
  ASSERT_TRUE(Record(folder));

  ASSERT_TRUE(XFILE::CDirectory::RemoveRecursive(folder));
  Scan(false, false, folder);

  EXPECT_FALSE(Record(folder));
}

// A folder's time is the one read before it was listed, so that its record never holds a later
// time than its listing: a video added between the two would otherwise be passed over by its time
TEST_F(TestVideoInfoScanner, AFoldersTimeIsTheOneReadBeforeItWasListed)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Settle(folder);
  const std::optional<int64_t> before{TestScanner::ReadModifiedTime(folder)};
  ASSERT_TRUE(before);

  HookedScanner scanner{m_settings};
  scanner.listedTimeIsOwn = [](const std::string&) { return true; };
  ASSERT_TRUE(scanner.Snapshot(folder));
  Touch(folder);
  // Nor is it the time a listing of its parent taken since gives
  ASSERT_TRUE(scanner.Snapshot(m_root));

  EXPECT_EQ(before, scanner.FolderTime(folder));
}

// A folder whose time couldn't be read has none for the rest of the scan, rather than a time read
// later, which a listing taken in between may not show
TEST_F(TestVideoInfoScanner, AFolderWhoseTimeCouldntBeReadHasNoneForTheRestOfTheScan)
{
  std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  URIUtils::AddSlashAtEnd(folder);
  TestScanner scanner{m_settings};
  ASSERT_FALSE(scanner.FolderTime(folder));

  Folder(m_root, "Film (2010)");

  EXPECT_FALSE(scanner.FolderTime(folder));
}

// A folder that couldn't be listed is listed again when next asked for, as a listing taken before
// the scan reaches the folder may have failed only for a moment
TEST_F(TestVideoInfoScanner, AFolderThatCouldntBeListedIsListedAgain)
{
  std::string folder{URIUtils::AddFileToFolder(m_root, "Film (2010)")};
  URIUtils::AddSlashAtEnd(folder);
  TestScanner scanner{m_settings};
  ASSERT_FALSE(scanner.Snapshot(folder));

  Folder(m_root, "Film (2010)");

  EXPECT_TRUE(scanner.Snapshot(folder));
}

// The times read below a folder the scan has left are read again, but not those of the folders
// beside it
TEST_F(TestVideoInfoScanner, OnlyTheTimesBelowAFolderTheScanHasLeftAreReadAgain)
{
  const std::string left{Folder(m_root, "Film")};
  const std::string below{Folder(left, "Extras")};
  // After the others by name
  const std::string beside{Folder(m_root, "Film2")};
  TestScanner scanner{m_settings};
  const std::optional<int64_t> leftTime{scanner.FolderTime(left)};
  const std::optional<int64_t> belowTime{scanner.FolderTime(below)};
  const std::optional<int64_t> besideTime{scanner.FolderTime(beside)};
  for (const std::string& folder : {left, below, beside})
    Touch(folder);

  scanner.ForgetListings(left);

  EXPECT_NE(leftTime, scanner.FolderTime(left));
  EXPECT_NE(belowTime, scanner.FolderTime(below));
  EXPECT_EQ(besideTime, scanner.FolderTime(beside));
}

TEST_F(TestVideoInfoScanner, AnExcludeOfTwoAlternativesIsNotTheSameSettingAsTwoExcludes)
{
  auto& excludes{AdvancedSettings()->m_moviesExcludeFromScanRegExps};
  excludes = {"-trailer", "-sample"};
  const std::string two{TestScanner{m_settings}.FolderSettings(m_root)};
  excludes = {"-trailer|-sample"};
  const std::string one{TestScanner{m_settings}.FolderSettings(m_root)};

  ASSERT_FALSE(two.empty());
  EXPECT_NE(two, one);
}

// A movie's folder is decided by its own time, read from the folder, rather than the one its parent's
// listing gave it, which can be old
TEST_F(TestVideoInfoScanner, AMoviesFolderIsDecidedByItsOwnTimeNotItsParentsListing)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  Settle(folder);
  Scan();
  ASSERT_TRUE(Record(folder));
  CFileItemList stale;
  ASSERT_TRUE(XFILE::CDirectory::GetDirectory(m_root, stale, "", XFILE::DIR_FLAG_GET_HIDDEN));

  File(folder, "Film (2010).mkv");
  Touch(folder);
  g_directoryCache.SetDirectory(CURL{m_root}, stale, XFILE::CacheType::ALWAYS);
  Scan();
  g_directoryCache.ClearDirectory(CURL{m_root});

  EXPECT_EQ(1, CountMovies());
}

TEST_F(TestVideoInfoScanner, OnlyAnNfsListingGivesEachFolderItsOwnTime)
{
  TestScanner scanner{m_settings};
  EXPECT_TRUE(scanner.ListedTimeIsOwn("nfs://server/export/Movies/Film (2010)/"));
  EXPECT_FALSE(scanner.ListedTimeIsOwn("smb://server/share/Movies/Film (2010)/"));
  EXPECT_FALSE(scanner.ListedTimeIsOwn(m_root));
}

// A substituted folder is listed through its substitute, whose protocol says whether the listing
// gives each folder its own time. The folder a substitution starts at is in no listing of it.
TEST_F(TestVideoInfoScanner, ASubstitutedFolderIsListedWithItsSubstitutesTimes)
{
  auto& substitutions{AdvancedSettings()->m_pathSubstitutions};
  substitutions.emplace_back("nfs://server/export/Movies/", m_root);
  substitutions.emplace_back("smb://server/share/Movies/", "nfs://server/export/Movies/");
  // By a folder beside it, so that both are in the folder listed
  substitutions.emplace_back("nfs://server/other/Kids/", "nfs://server/other/Family/");
  TestScanner scanner{m_settings};
  const bool nfsReadLocally{scanner.ListedTimeIsOwn("nfs://server/export/Movies/Film (2010)/")};
  const bool smbReadOverNfs{scanner.ListedTimeIsOwn("smb://server/share/Movies/Film (2010)/")};
  const bool listedOverSmb{scanner.ListedTimeIsOwn("smb://server/share/Movies/")};
  const bool listedAsKids{scanner.ListedTimeIsOwn("nfs://server/other/Kids/")};
  const bool belowKids{scanner.ListedTimeIsOwn("nfs://server/other/Kids/Film (2010)/")};
  substitutions.resize(substitutions.size() - 3);

  EXPECT_FALSE(nfsReadLocally);
  EXPECT_TRUE(smbReadOverNfs);
  EXPECT_FALSE(listedOverSmb);
  EXPECT_FALSE(listedAsKids);
  EXPECT_TRUE(belowKids);
}

TEST_F(TestVideoInfoScanner, AMovieDeletedIsCleanedByTheScanAfterOneStoppedBeforeItsClean)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string other{Folder(m_root, "Other (2011)")};
  FolderMovie(other, "Other (2011).mkv");
  Scan();
  ASSERT_EQ(2, CountMovies());

  ASSERT_TRUE(XFILE::CFile::Delete(movie));
  Touch(folder);
  CleanAfterAScanStoppedBeforeItsClean(other, [this] { return CountMovies(); });

  EXPECT_EQ(1, CountMovies());
}

// An emptied folder whose time can't be read, as a UPnP server's, isn't recorded where an update
// cleans either: every scan lists it, but its record would show the listing unchanged
TEST_F(TestVideoInfoScanner, AFolderWithNoTimeEmptiedIsCleanedAfterAScanStoppedBeforeItsClean)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string other{Folder(m_root, "Other (2011)")};
  FolderMovie(other, "Other (2011).mkv");
  Scan();
  ASSERT_EQ(2, CountMovies());

  ASSERT_TRUE(XFILE::CFile::Delete(movie));
  Touch(folder);
  TimelessScanner{m_settings, folder, true}.Scan(m_root, true);
  ASSERT_EQ(2, CountMovies());
  File(other, "Notes.txt");
  Touch(other);
  TimelessScanner{m_settings, folder, true}.Scan(m_root);

  EXPECT_EQ(1, CountMovies());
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

// A zip holding no video, as one of subtitles, isn't an archive that couldn't be read, so the folder
// holding it is recorded
TEST_F(TestVideoInfoScanner, AFolderHoldingAZipOfSubtitlesIsRecorded)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  File(folder, "Subtitles.zip", ZipOfSubtitles());
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());

  EXPECT_TRUE(Record(folder));
}

// An archive read as its folder is listed is one that could be read, though a zip of subtitles
// beside it was left out of the listing, so the folder holding both is recorded
TEST_F(TestVideoInfoScanner, AFolderHoldingAMovieZipBesideAZipOfSubtitlesIsRecorded)
{
  UseTestScraper();
  Found("Film");
  Details("Film", "<details><title>Film</title></details>");
  const std::string folder{Folder(m_root, "Film")};
  File(folder, "Film.zip", ZipOfAFilm());
  File(folder, "Subtitles.zip", ZipOfSubtitles());
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());

  EXPECT_TRUE(Record(folder));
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

// A part added to a folder of a folder stack changes the stack, though not the listing of the folder
// holding the parts
TEST_F(TestVideoInfoScanner, APartAddedToAFolderStackIsFound)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  File(Folder(folder, "Film CD1"), "Film.mkv");
  File(Folder(folder, "Film CD2"), "Film.mkv");
  const std::string third{Folder(folder, "Film CD3")};
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());

  KeepingItsTime(third, [&third] { File(third, "Film.mkv"); });
  Scan();

  EXPECT_EQ(1, m_db.GetSingleValueInt(
                   "SELECT COUNT(*) FROM movie_view WHERE strFileName LIKE '%Film CD3%'"));
}

// A folder-stack part is told by the label its listing gives it, as Stack() tells it, where the
// listing names the folder otherwise, as a UPnP one names it by its object id
TEST_F(TestVideoInfoScanner, APartAddedToAFolderStackLabelledAsOneIsFound)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  CFileItemList listing;
  listing.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(folder, "movie.nfo"), false));
  std::vector<std::string> parts;
  for (const char* const label : {"Film CD1", "Film CD2", "Film CD3"})
  {
    parts.emplace_back(Folder(folder, std::to_string(parts.size() + 1)));
    const auto part{std::make_shared<CFileItem>(parts.back(), true)};
    part->SetLabel(label);
    listing.Add(part);
  }
  File(parts[0], "Film.mkv");
  File(parts[1], "Film.mkv");
  Settle(folder);
  // The folder's listing from the directory cache, as its server gave it
  const auto scan{[this, &folder, &listing]
                  {
                    g_directoryCache.SetDirectory(CURL{folder}, listing, XFILE::CacheType::ALWAYS);
                    Scan();
                    g_directoryCache.ClearDirectory(CURL{folder});
                  }};
  scan();
  ASSERT_EQ(1, CountMovies());

  KeepingItsTime(parts[2], [&parts] { File(parts[2], "Film.mkv"); });
  scan();

  // By the part's own path, as Windows separates it by backslashes
  EXPECT_EQ(1, m_db.GetSingleValueInt(m_db.PrepareSQL(
                   "SELECT COUNT(*) FROM movie_view WHERE strFileName LIKE '%%%s%%'",
                   URIUtils::AddFileToFolder(parts[2], "Film.mkv").c_str())));
}

// The labels of a folder stack's parts order them, so parts whose labels a server swaps, as a UPnP
// one may while their paths, sizes and times stay as they were, are stacked again in their new order
TEST_F(TestVideoInfoScanner, AFolderStackWhosePartsSwapLabelsIsStackedAgain)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  const std::vector<std::string> parts{Folder(folder, "1"), Folder(folder, "2")};
  File(parts[0], "Film.mkv");
  File(parts[1], "Film.mkv");
  Settle(folder);
  // The folder's listing from the directory cache, as its server gave it, the parts labelled in turn
  const auto scan{[this, &folder, &parts](const std::vector<std::string>& labels)
                  {
                    CFileItemList listing;
                    listing.Add(std::make_shared<CFileItem>(
                        URIUtils::AddFileToFolder(folder, "movie.nfo"), false));
                    for (size_t part = 0; part < parts.size(); ++part)
                    {
                      const auto item{std::make_shared<CFileItem>(parts[part], true)};
                      item->SetLabel(labels[part]);
                      listing.Add(item);
                    }
                    g_directoryCache.SetDirectory(CURL{folder}, listing, XFILE::CacheType::ALWAYS);
                    Scan();
                    g_directoryCache.ClearDirectory(CURL{folder});
                  }};
  scan({"Film CD1", "Film CD2"});
  ASSERT_EQ(1, CountMovies());

  scan({"Film CD2", "Film CD1"});

  // By the parts' own paths, as Windows separates them by backslashes
  EXPECT_EQ(1, m_db.GetSingleValueInt(m_db.PrepareSQL(
                   "SELECT COUNT(*) FROM movie_view WHERE strFileName = 'stack://%s , %s'",
                   URIUtils::AddFileToFolder(parts[1], "Film.mkv").c_str(),
                   URIUtils::AddFileToFolder(parts[0], "Film.mkv").c_str())));
}

#ifdef HAVE_LIBBLURAY
TEST_F(TestVideoInfoScanner, AFolderHoldingADiscRipKeepsItsHash)
{
  FolderHoldingADiscRipKeepsItsHash(false);
}
#endif

TEST_F(TestVideoInfoScanner, AFolderHoldingADvdRipKeepsItsHash)
{
  FolderHoldingADiscRipKeepsItsHash(true);
}

namespace
{
//! An archive whose movie the scraper didn't know, alone in its folder or beside a movie it found
class TestVideoInfoScannerArchiveMovie : public TestVideoInfoScanner,
                                         public ::testing::WithParamInterface<bool>
{
};

std::string BesideAFoundMovieName(const ::testing::TestParamInfo<bool>& info)
{
  return info.param ? "BesideAMovieFound" : "Alone";
}
} // namespace

// An archive whose movie the scraper didn't know leaves the folder holding it unrecorded, though a
// movie beside it was found, so that the next scan looks the movie up again, as it does a movie file
// the scraper didn't know
TEST_P(TestVideoInfoScannerArchiveMovie, AMovieInAnArchiveTheScraperDidntKnowIsLookedUpAgain)
{
  UseTestScraper();
  Page("search-Film", "<results></results>");
  const std::string folder{Folder(m_root, "Film")};
  File(folder, "Film.zip", ZipOfAFilm());
  const int found{GetParam() ? 1 : 0};
  if (GetParam())
  {
    // A folder of several movies, each looked up by its file's name
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET useFolderNames=0 WHERE idPath=%i", m_db.GetPathId(m_root))));
    Found("Other");
    Details("Other", "<details><title>Other</title></details>");
    File(folder, "Other.mkv");
  }
  Settle(folder);
  Scan();
  ASSERT_EQ(found, CountMovies());

  Found("Film");
  Details("Film", "<details><title>Film</title></details>");
  Scan();

  EXPECT_EQ(found + 1, CountMovies());
}

INSTANTIATE_TEST_SUITE_P(TestVideoInfoScanner,
                         TestVideoInfoScannerArchiveMovie,
                         ::testing::Bool(),
                         BesideAFoundMovieName);

// An archive that couldn't be listed leaves the folder holding it unrecorded, though the movie beside
// it was found, so that the next scan looks in the archive again
TEST_F(TestVideoInfoScanner, AFolderHoldingAnArchiveThatCouldntBeListedIsNotRecorded)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  File(folder, "Bonus.zip", ZipOfAFilm());
  Settle(folder);

  // As one not yet readable
  HookedScanner scanner{m_settings};
  scanner.beforeListing = [](const std::string& folder)
  { return !URIUtils::IsArchive(CURL(folder)); };
  scanner.Scan(m_root);

  ASSERT_EQ(1, CountMovies());
  EXPECT_FALSE(Record(folder));
}

// An archive that can't be read as the folder holding it is listed leaves the folder unrecorded, so
// that the next scan looks in the archive again
TEST_F(TestVideoInfoScanner, AMovieInAnArchiveThatCouldntBeReadAtFirstIsFound)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = false;
  UseTestScraper();
  Found("Film");
  Details("Film", "<details><title>Film</title></details>");
  const std::string folder{Folder(m_root, "Film")};
  const std::string zip{ZipOfAFilm()};
  const std::string archive{File(folder, "Film.zip", std::string(zip.size(), '\0'))};
  Settle(folder);
  Scan();
  ASSERT_EQ(0, CountMovies());

  KeepingItsTime(folder, [&] { KeepingItsTime(archive, [&] { File(folder, "Film.zip", zip); }); });
  Scan();

  EXPECT_EQ(1, CountMovies());
}

namespace
{
//! A test whose rule both settings of the fast hash take a branch of their own for
class TestVideoInfoScannerFastHash : public TestVideoInfoScanner,
                                     public ::testing::WithParamInterface<bool>
{
protected:
  void SetUp() override
  {
    TestVideoInfoScanner::SetUp();
    AdvancedSettings()->m_bVideoLibraryUseFastHash = GetParam();
  }
};

std::string FastHashName(const ::testing::TestParamInfo<bool>& info)
{
  return info.param ? "WithTheFastHash" : "WithoutTheFastHash";
}
} // namespace

// A folder holding a movie in an archive, scanned again with nothing changed, then once another
// archive is added to it
TEST_P(TestVideoInfoScannerFastHash, MoviesInArchivesAreFound)
{
  UseTestScraper();
  Found("Film");
  Details("Film", "<details><title>Film</title></details>");
  const std::string folder{Folder(m_root, "Film")};
  File(folder, "Film.zip", ZipOfAFilm());
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());

  EXPECT_GE(Scan().unchangedDirectories, 1u);
  EXPECT_EQ(1, CountMovies());

  File(folder, "Other.zip", ZipOfAFilm());
  Touch(folder);
  Scan();
  EXPECT_EQ(2, CountMovies());
}

// The folder holding .nomedia is the only folder of its parent. Deleting the file changes the
// folder's time, not its parent's.
TEST_P(TestVideoInfoScannerFastHash, AFolderWhoseNomediaFileIsDeletedIsScanned)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string noMedia{File(folder, ".nomedia")};
  Scan();
  ASSERT_EQ(0, CountMovies());

  KeepingItsTime(m_root,
                 [&noMedia, &folder]
                 {
                   ASSERT_TRUE(XFILE::CFile::Delete(noMedia));
                   Touch(folder);
                 });
  Scan();

  EXPECT_EQ(1, CountMovies());
}

INSTANTIATE_TEST_SUITE_P(TestVideoInfoScanner,
                         TestVideoInfoScannerFastHash,
                         ::testing::Bool(),
                         FastHashName);

// An extras folder's records are listed before its extras are read, so that a video arriving between
// the two is added by the scan whose record shows it, rather than recorded as if it had been
TEST_F(TestVideoInfoScanner, AnExtraArrivingAsItsFolderIsReadIsAdded)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Trailer.mkv");
  Settle(extras);
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountExtras());

  // The movie's folder changes, and its extras folder only as the scan comes to read it
  File(folder, "fanart.jpg");
  Touch(folder);
  HookedScanner scanner{m_settings};
  scanner.beforeListing = [&extras, arrived = false](const std::string& folder) mutable
  {
    if (!arrived && folder == extras)
      arrived = !File(extras, "Interview.mkv").empty();
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_EQ(2, CountExtras());
}

TEST_F(TestVideoInfoScanner, AFolderWhoseRowCouldntBeReadIsLookedUpAgain)
{
  TestScanner scanner{m_settings};
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE path RENAME TO path_away"));
  const bool found{scanner.ScraperForPath(m_root) != nullptr};
  ASSERT_TRUE(m_db.ExecuteQuery("ALTER TABLE path_away RENAME TO path"));
  ASSERT_FALSE(found);

  EXPECT_TRUE(scanner.ScraperForPath(m_root));
}

// A multipath's folders are those its listing gives, as it merges a folder of each of its paths,
// rather than its path with a folder's name after it
TEST_F(TestVideoInfoScanner, AMultipathsFolderIsTheOneItsListingGives)
{
  const std::string first{Folder(m_root, "First")};
  const std::string second{Folder(m_root, "Second")};
  Folder(first, "Season 1");
  Folder(second, "Season 1");
  const std::string multipath{
      XFILE::CMultiPathDirectory::ConstructMultiPath(std::vector<std::string>{first, second})};
  CFileItemList items;
  ASSERT_TRUE(XFILE::CDirectory::GetDirectory(multipath, items, "", XFILE::DIR_FLAG_DEFAULTS));
  ASSERT_EQ(1, items.Size());
  std::string season{items[0]->GetPath()};
  URIUtils::AddSlashAtEnd(season);

  TestScanner scanner{m_settings};
  const auto snapshot{scanner.Snapshot(multipath)};
  ASSERT_TRUE(snapshot);
  const std::vector<std::string> subfolders{scanner.ScannedSubfolders(*snapshot, {}, true)};

  ASSERT_EQ(1U, subfolders.size());
  EXPECT_EQ(season, subfolders[0]);
}

// A disc joining the movie of another disc of it makes the movie span the discs, so it isn't
// named by the one it was added from
TEST_F(TestVideoInfoScanner, AMovieADiscJoinsIsNotNamedByItsOtherDisc)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper();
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

#ifdef HAVE_LIBBLURAY
TEST_F(TestVideoInfoScanner, ABlurayFolderRipIsOneMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  const std::string disc{BlurayRip(folder)};

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_GT(m_db.GetMovieId(disc), 0);
}
#endif

// A bluray's streams are read from its playlist as the scan chooses it, so the disc isn't probed.
// Its subtitles are looked for all the same, as the player looks for them: beside the folder
// holding the disc, named by that folder.
TEST_F(TestVideoInfoScanner, ABlurayRipHasTheSubtitleBesideIt)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  File(folder, "Film (2010).en.srt", "1\n00:00:00,000 --> 00:00:01,000\nHello\n");
  // The disc's main playlist, with the streams the scan has read from it
  const auto playlist{std::make_shared<CFileItem>(URIUtils::GetBlurayPlaylistPath(disc, 0), false)};
  playlist->GetVideoInfoTag()->SetTitle("Film");
  auto* video{new CStreamDetailVideo()};
  video->m_iWidth = 1920;
  playlist->GetVideoInfoTag()->m_streamDetails.AddStream(video);
  CFileItemList playlists;
  playlists.Add(playlist);

  TestScanner scanner{m_settings};
  ASSERT_EQ(CInfoScanner::InfoRet::ADDED, scanner.AddPlaylists(playlists));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(playlist->GetDynPath())));
  ASSERT_TRUE(m_db.GetStreamDetails(tag));
  EXPECT_EQ(1920, tag.m_streamDetails.GetVideoWidth());
  EXPECT_EQ(1, tag.m_streamDetails.GetSubtitleStreamCount());
  EXPECT_EQ("eng", tag.m_streamDetails.GetSubtitleLanguage(1).AsIso6392B());
}

// A stack of bluray rips has the streams of its first disc's playlist, and the subtitle the player
// loads as it plays that disc: beside the folder holding the disc, named by that folder
TEST_F(TestVideoInfoScanner, ABlurayStackHasItsFirstDiscsSubtitle)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  const std::string first{Folder(m_root, "Film (2010) Disc 1")};
  const std::string second{Folder(m_root, "Film (2010) Disc 2")};
  const std::string firstDisc{BlurayRip(first)};
  const std::string secondDisc{BlurayRip(second)};
  File(first, "Film (2010) Disc 1.en.srt", "1\n00:00:00,000 --> 00:00:01,000\nHello\n");
  File(second, "Film (2010) Disc 2.de.srt", "1\n00:00:00,000 --> 00:00:01,000\nHallo\n");
  // The stack of the discs' main playlists, with the streams the scan has read from the first
  const std::string playlists{"stack://" + URIUtils::GetBlurayPlaylistPath(firstDisc, 0) + " , " +
                              URIUtils::GetBlurayPlaylistPath(secondDisc, 0)};
  const auto stack{std::make_shared<CFileItem>(playlists, false)};
  stack->GetVideoInfoTag()->SetTitle("Film");
  auto* video{new CStreamDetailVideo()};
  video->m_iWidth = 1920;
  stack->GetVideoInfoTag()->m_streamDetails.AddStream(video);
  CFileItemList stacks;
  stacks.Add(stack);

  TestScanner scanner{m_settings};
  ASSERT_EQ(CInfoScanner::InfoRet::ADDED, scanner.AddPlaylists(stacks));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(stack->GetDynPath())));
  ASSERT_TRUE(m_db.GetStreamDetails(tag));
  EXPECT_EQ(1920, tag.m_streamDetails.GetVideoWidth());
  EXPECT_EQ(1, tag.m_streamDetails.GetSubtitleStreamCount());
  EXPECT_EQ("eng", tag.m_streamDetails.GetSubtitleLanguage(1).AsIso6392B());
}

#ifdef HAVE_LIBBLURAY
// An exported nfo of a stack of a bluray and a dvd records each extra on the bluray by its
// playlist: each is that playlist, and the movie keeps the stack
TEST_F(TestVideoInfoScanner, TheExtrasAnNfoRecordsForAStackAreThePlaylistsOfItsBluray)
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
           "</playlist><videoassettitle>Extra " + std::to_string(playlist) +
           "</videoassettitle><videoassettype>2</videoassettype>" + streamDetails + "</movie>";
  File(URIUtils::GetDirectory(bluray), "index.nfo", nfo + "</movies>");

  Scan();

  ASSERT_EQ(1, CountMovies());
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ(idMovie, m_db.GetMovieId("stack://" + bluray + " , " + dvd));
  EXPECT_TRUE(IsExtraOf(URIUtils::GetBlurayPlaylistPath(bluray, 805), idMovie));
  EXPECT_TRUE(IsExtraOf(URIUtils::GetBlurayPlaylistPath(bluray, 806), idMovie));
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
           "</stack><videoassettitle>Extra</videoassettitle><videoassettype>2</videoassettype>" +
           streamDetails + "</movie></movies>");

  Scan();

  ASSERT_EQ(1, CountMovies());
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  const std::string movie{"stack://" + URIUtils::GetBlurayPlaylistPath(bluray, 800) + " , " + dvd};
  EXPECT_EQ(idMovie, m_db.GetMovieId(movie));
  EXPECT_EQ(VideoAssetType::VERSION, m_db.GetVideoVersionInfo(movie).m_assetType);
  EXPECT_EQ(0, CountExtras());
}
#endif

// A scan reading the streams once it is done adds its videos without them, and reading their files
// then writes what a scan probing them as it adds the videos does, their subtitles too. The file of
// a movie's extra is read then too.
TEST_F(TestVideoInfoScanner, StreamsReadOnceTheScanIsDoneAreThoseReadAsAVideoIsAdded)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  const std::string first{Folder(m_root, "First (2010)")};
  Nfo(first, "movie.nfo", "First");
  const std::string firstMovie{Video(first, "First (2010).mkv")};
  Subtitle(firstMovie);
  Scan();
  const CStreamDetails probedAsAdded{Streams(firstMovie)};
  ASSERT_EQ(320, probedAsAdded.GetVideoWidth());
  ASSERT_EQ(1, probedAsAdded.GetSubtitleStreamCount());

  ReadStreamsAfterScrape();
  const std::string second{Folder(m_root, "Second (2011)")};
  Nfo(second, "movie.nfo", "Second");
  const std::string secondMovie{Video(second, "Second (2011).mkv")};
  Subtitle(secondMovie);
  const std::string trailer{Video(Folder(second, "Extras"), "Trailer.mkv")};
  Touch(m_root);
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  const int idMovie{m_db.GetMovieId(secondMovie)};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(IsExtraOf(trailer, idMovie));
  EXPECT_FALSE(Streams(secondMovie).HasItems());
  EXPECT_FALSE(Streams(trailer).HasItems());

  const std::vector<StreamsToRead> files{StreamsLeftToRead()};
  ASSERT_EQ(2U, files.size());
  // Nor are they listed further once that is stopped, as each may wait on a name server
  int asked{0};
  EXPECT_TRUE(CStreamsAfterScan::FilesToRead(m_db, [&asked] { return ++asked > 1; }).empty());
  EXPECT_EQ(2, asked);
  for (const StreamsToRead& file : files)
    EXPECT_TRUE(CStreamsAfterScan::Read(file)) << file.file;

  EXPECT_TRUE(probedAsAdded == Streams(secondMovie));
  EXPECT_EQ(320, Streams(trailer).GetVideoWidth());
  // Read once
  EXPECT_FALSE(CStreamsAfterScan::Read(files.front()));
}

// The streams an nfo gives are written as the scan adds the movie, and its file is left alone
TEST_F(TestVideoInfoScanner, AScanReadingTheStreamsOnceDoneWritesAnNfosAsItAddsTheMovie)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string folder{Folder(m_root, "Film (2010)")};
  File(folder, "movie.nfo",
       "<movie><title>Film</title><fileinfo><streamdetails><video><codec>hevc</codec>"
       "<width>3840</width><height>2160</height></video></streamdetails></fileinfo></movie>");
  const std::string movie{Video(folder, "Film (2010).mkv")};

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  EXPECT_EQ(3840, Streams(movie).GetVideoWidth());
  EXPECT_TRUE(StreamsLeftToRead().empty());
}

// A bluray's streams are read from its playlist as the scan chooses it, and are written as the scan
// adds the movie, with the subtitle beside it
TEST_F(TestVideoInfoScanner, AScanReadingTheStreamsOnceDoneWritesABlurayPlaylistsAsItAddsTheMovie)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  File(folder, "Film (2010).en.srt", "1\n00:00:00,000 --> 00:00:01,000\nHello\n");
  const auto playlist{std::make_shared<CFileItem>(URIUtils::GetBlurayPlaylistPath(disc, 0), false)};
  playlist->GetVideoInfoTag()->SetTitle("Film");
  auto* video{new CStreamDetailVideo()};
  video->m_iWidth = 1920;
  playlist->GetVideoInfoTag()->m_streamDetails.AddStream(video);
  CFileItemList playlists;
  playlists.Add(playlist);

  TestScanner scanner{m_settings};
  ASSERT_EQ(CInfoScanner::InfoRet::ADDED, scanner.AddPlaylists(playlists));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(playlist->GetDynPath())));
  ASSERT_TRUE(m_db.GetStreamDetails(tag));
  EXPECT_EQ(1920, tag.m_streamDetails.GetVideoWidth());
  EXPECT_EQ(1, tag.m_streamDetails.GetSubtitleStreamCount());
  EXPECT_TRUE(StreamsLeftToRead().empty());
}

// The library holds no streams for a dvd rip, whose files can't be read for them, and none for a
// file only played, which is no video of the library: neither is listed to be read
TEST_F(TestVideoInfoScanner, OnlyFilesAScanWouldProbeAreLeftToReadForTheirStreams)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string disc{Folder(m_root, "Disc (2010)")};
  Nfo(disc, "movie.nfo", "Disc");
  const std::string ifo{DvdRip(disc)};
  const std::string film{Folder(m_root, "Film (2011)")};
  Nfo(film, "movie.nfo", "Film");
  const std::string movie{Video(film, "Film (2011).mkv")};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  ASSERT_GT(m_db.GetMovieId(ifo), 0);
  ASSERT_GT(m_db.AddFile(URIUtils::AddFileToFolder(m_root, "Played.mkv")), 0);

  std::vector<StreamsToRead> unknown;
  ASSERT_TRUE(m_db.GetFilesWithoutStreamDetails(unknown));
  ASSERT_EQ(2U, unknown.size());
  EXPECT_EQ(ifo, unknown[0].file);
  EXPECT_EQ(movie, unknown[1].file);
  EXPECT_EQ(-1, unknown[1].season);

  const std::vector<StreamsToRead> files{StreamsLeftToRead()};
  ASSERT_EQ(1U, files.size());
  EXPECT_EQ(movie, files[0].file);
  // The source holding it, looked at for whether it can be reached
  EXPECT_EQ(m_root, files[0].source);
}

namespace
{
//! Streams of one video stream of the width given
CStreamDetails StreamsOfWidth(int width)
{
  CStreamDetails streams;
  auto* video{new CStreamDetailVideo()};
  video->m_iWidth = width;
  streams.AddStream(video);
  return streams;
}

//! A file's streams are written by the read where it has none, and those it has are kept. A file
//! removed meanwhile gets none.
void ExpectStreamsWrittenOnlyWhereNone(CVideoDatabase& db, const std::string& file)
{
  const int idFile{db.AddFile(file, URIUtils::GetDirectory(file))};
  ASSERT_GE(idFile, 0);
  EXPECT_TRUE(db.SetStreamDetailsForFileIdWithoutAny(StreamsOfWidth(320), idFile));
  CStreamDetails stored;
  ASSERT_TRUE(db.GetStreamDetails(file, stored));
  EXPECT_EQ(320, stored.GetVideoWidth());

  // As a refresh from an nfo writes them
  ASSERT_TRUE(db.SetStreamDetailsForFileId(StreamsOfWidth(1920), idFile));
  EXPECT_FALSE(db.SetStreamDetailsForFileIdWithoutAny(StreamsOfWidth(320), idFile));
  ASSERT_TRUE(db.GetStreamDetails(file, stored));
  EXPECT_EQ(1920, stored.GetVideoWidth());

  // As a clean removes it, after the read looked its id up: the next file added may get that id
  ASSERT_TRUE(db.DeleteFile(idFile));
  EXPECT_FALSE(db.SetStreamDetailsForFileIdWithoutAny(StreamsOfWidth(320), idFile));
  EXPECT_EQ(0, db.GetSingleValueInt(
                   db.PrepareSQL("SELECT COUNT(*) FROM streamdetails WHERE idFile = %i", idFile)));
  EXPECT_FALSE(db.InTransaction());
}
} // namespace

TEST_F(TestVideoInfoScanner, AFilesStreamsAreWrittenOnlyWhereItHasNone)
{
  ExpectStreamsWrittenOnlyWhereNone(m_db, URIUtils::AddFileToFolder(m_root, "Film.mkv"));
}

#if defined(HAS_MYSQL) || defined(HAS_MARIADB)
/*!
 The same against a real MySQL server, whose locking read the SQLite test can't cover. Skipped
 unless pointed at one, as KODI_TEST_MYSQL_HOST, KODI_TEST_MYSQL_USER and KODI_TEST_MYSQL_PASS do.
 */
TEST(TestVideoInfoScannerStreamsMySQL, AFilesStreamsAreWrittenOnlyWhereItHasNone)
{
  const char* const host{std::getenv("KODI_TEST_MYSQL_HOST")};
  const char* const user{std::getenv("KODI_TEST_MYSQL_USER")};
  const char* const pass{std::getenv("KODI_TEST_MYSQL_PASS")};
  if (!host || !user || !pass)
    GTEST_SKIP() << "KODI_TEST_MYSQL_HOST, KODI_TEST_MYSQL_USER and KODI_TEST_MYSQL_PASS name no "
                    "MySQL server";

  DatabaseSettings settings;
  settings.type = "mysql";
  settings.host = host;
  settings.user = user;
  settings.pass = pass;
  if (const char* const port{std::getenv("KODI_TEST_MYSQL_PORT")})
    settings.port = port;
  // MySQL's statements, as Kodi takes from advancedsettings.xml where its library is on MySQL, which
  // a database connected to directly doesn't
  class CMySqlVideoDatabase : public CVideoDatabase
  {
  public:
    CMySqlVideoDatabase() { m_sqlite = false; }
  } db;
  ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
            db.Connect("kodi_test_streamsafterscan", settings, true));

  const std::string file{
      StringUtils::Format("/test/streamsafterscan/{}.mkv", StringUtils::CreateUUID())};
  ExpectStreamsWrittenOnlyWhereNone(db, file);
  // the file's own id, as it is in the library
  const int idFile{db.AddFile(file, URIUtils::GetDirectory(file))};
  EXPECT_TRUE(db.ExecuteQuery(db.PrepareSQL("DELETE FROM files WHERE idFile = %i", idFile)));
  db.Close();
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

// A movie the scraper finds, looked up alongside others, has its set's art from the set's
// information folder, which its look-up read
TEST_F(TestVideoInfoScanner, AMovieLookedUpAlongsideHasItsSetsInformationFolder)
{
  UseTestScraper();
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const std::string previous{settings->GetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER)};
  const std::string sets{Folder(m_root, "Sets")};
  File(Folder(sets, "Saga"), "set.nfo",
       "<set><title>Saga</title><art><poster>https://example.com/saga.jpg</poster></art></set>");
  settings->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, sets);
  for (const std::string name : {"First", "Second"})
  {
    Found(name);
    Details(name, "<details><title>" + name + "</title><set><name>Saga</name></set></details>");
    File(Folder(m_root, name), name + ".mkv");
  }

  Scan();
  settings->SetString(CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER, previous);

  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(
      "https://example.com/saga.jpg",
      m_db.GetSingleValue("SELECT url FROM art WHERE media_type = 'set' AND type = 'poster'"));
}

TEST_F(TestVideoInfoScanner, AnEditionInTheFileNameNamesTheMoviesVersion)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010) [edition=Director's Cut].mkv")};

  Scan();

  EXPECT_EQ("Director's Cut", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
}

TEST_F(TestVideoInfoScanner, AnEditionInTheFolderNameNamesTheMoviesVersion)
{
  const std::string folder{Folder(m_root, "Film (2010) {edition=Director's Cut}")};
  const std::string movie{FolderMovie(folder, "movie.mkv")};

  Scan();

  EXPECT_EQ("Director's Cut", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
}

TEST_F(TestVideoInfoScanner, AnEditionInTheFileNameWinsOverOneInTheFolderName)
{
  const std::string folder{Folder(m_root, "Film (2010) {edition=Director's Cut}")};
  const std::string movie{FolderMovie(folder, "Film (2010) {edition=Extended Edition}.mkv")};

  Scan();

  EXPECT_EQ("Extended Edition", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
}

// A '+' in a local folder's name is a '+', not a space as in a URL
TEST_F(TestVideoInfoScanner, AnEditionInTheFolderNameKeepsItsPlus)
{
  const std::string folder{Folder(m_root, "Film (2010) {edition=IMAX+}")};
  const std::string movie{FolderMovie(folder, "movie.mkv")};

  Scan();

  EXPECT_EQ("IMAX+", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
}

TEST_F(TestVideoInfoScanner, AnEditionInAStacksFolderNameKeepsItsPlus)
{
  const std::string folder{Folder(m_root, "Film (2010) {edition=IMAX+}")};
  FolderMovie(folder, "Film (2010) cd1.mkv");
  File(folder, "Film (2010) cd2.mkv");

  Scan();

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ("IMAX+", OnlyEdition());
}

// A folder stack is named by the name its part folders share, as its title is
TEST_F(TestVideoInfoScanner, AnEditionInAFolderStacksPartNamesKeepsItsPlus)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  File(Folder(folder, "Film {edition=IMAX+} CD1"), "Film.mkv");
  File(Folder(folder, "Film {edition=IMAX+} CD2"), "Film.mkv");

  Scan();

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ("IMAX+", OnlyEdition());
}

TEST_F(TestVideoInfoScanner, AnEditionInTheFolderNameIsNotUsedWithoutFolderNames)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET useFolderNames=0 WHERE idPath=%i", m_db.GetPathId(m_root))));
  const std::string folder{Folder(m_root, "Film (2010) {edition=Director's Cut}")};
  const std::string movie{FolderMovie(folder, "movie.mkv")};

  Scan();

  ASSERT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_NE("Director's Cut", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
}

// A disc's file names can't give its edition, so an edition name spelt out in its folder's name
// does. A movie file's folder name only gives one as an attribute. Only editions the library
// knows are looked for, and the built-in ones have no names without the language strings.
TEST_F(TestVideoInfoScanner, AnEditionNameInTheFolderNameNamesADiscsVersion)
{
  ASSERT_GT(m_db.AddVideoVersionType("Director's Cut", VideoAssetTypeOwner::USER,
                                     VideoAssetType::VERSION),
            0);
  const std::string folder{Folder(m_root, "Film (2010) Director's Cut")};
  Nfo(folder, "movie.nfo", "Film");
  const std::string disc{DvdRip(folder)};

  Scan();

  EXPECT_EQ("Director's Cut", m_db.GetVideoVersionInfo(disc).m_assetTypeName);
}

TEST_F(TestVideoInfoScanner, AnEditionNameInTheFolderNameDoesNotNameAFilesVersion)
{
  ASSERT_GT(m_db.AddVideoVersionType("Director's Cut", VideoAssetTypeOwner::USER,
                                     VideoAssetType::VERSION),
            0);
  const std::string folder{Folder(m_root, "Film (2010) Director's Cut")};
  const std::string movie{FolderMovie(folder, "movie.mkv")};

  Scan();

  ASSERT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_NE("Director's Cut", m_db.GetVideoVersionInfo(movie).m_assetTypeName);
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
  UseTestScraper();
  Found("Film");
  Details("Film", "<details><title>Film from the scraper</title></details>");
  const std::string movie{File(m_root, "Film.mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_EQ("Film from the scraper", m_db.GetSingleValue("SELECT c00 FROM movie"));
}

// The movies of a folder are looked up alongside each other, and each is added with its own
// details, one whose search failed among them
TEST_F(TestVideoInfoScanner, TheMoviesOfAFolderAreEachAddedWithTheirDetails)
{
  UseTestScraper();
  std::vector<std::string> movies;
  constexpr int count{8};
  for (int movie = 1; movie <= count; ++movie)
  {
    const std::string name{"Film" + std::to_string(movie)};
    if (movie == 4)
      SearchFails(name);
    else
      FoundFromTheScraper(name);
    movies.emplace_back(File(m_root, name + ".mkv"));
  }

  Scan();

  EXPECT_EQ(count - 1, CountMovies());
  for (int movie = 1; movie <= count; ++movie)
  {
    const int idMovie{m_db.GetMovieId(movies[movie - 1])};
    if (movie == 4)
    {
      EXPECT_EQ(-1, idMovie);
      continue;
    }
    ASSERT_GT(idMovie, 0) << movie;
    EXPECT_EQ("Film" + std::to_string(movie) + " from the scraper", m_db.GetMovieTitle(idMovie));
  }
  EXPECT_FALSE(Record(m_root));
}

TEST_F(TestVideoInfoScanner, ADiscIsLookedUpAlongsideOtherMovies)
{
  const TestScanner scanner{m_settings};

  EXPECT_TRUE(
      scanner.CanLookUpMovieAlongside(CFileItem{DvdRip(Folder(m_root, "Film (2010)")), false}));
  EXPECT_TRUE(scanner.CanLookUpMovieAlongside(
      CFileItem{URIUtils::AddFileToFolder(m_root, "Other (2011).iso"), false}));
}

TEST_F(TestVideoInfoScanner, TheDiscsOfFoldersBesideEachOtherAreEachAddedWithTheirDetails)
{
  UseTestScraper();
  std::vector<std::string> folders;
  std::vector<std::string> discs;
  constexpr int count{4};
  for (int movie = 1; movie <= count; ++movie)
  {
    const std::string name{"Film" + std::to_string(movie)};
    folders.emplace_back(Folder(m_root, name));
    if (movie == 2)
      SearchFails(name);
    else
      FoundFromTheScraper(name);
    discs.emplace_back(DvdRip(folders.back()));
  }

  Scan();

  EXPECT_EQ(count - 1, CountMovies());
  for (int movie = 1; movie <= count; ++movie)
  {
    const int idMovie{m_db.GetMovieId(discs[movie - 1])};
    if (movie == 2)
    {
      EXPECT_EQ(-1, idMovie);
      EXPECT_FALSE(Record(folders[movie - 1]));
      continue;
    }
    ASSERT_GT(idMovie, 0) << movie;
    EXPECT_EQ("Film" + std::to_string(movie) + " from the scraper", m_db.GetMovieTitle(idMovie));
  }
}

// Folders beside each other are looked up in bounded batches, so that a first scan of a large
// source doesn't hold every folder before its first movie is added
TEST_F(TestVideoInfoScanner, TheMoviesOfMoreFoldersThanAreLookedUpTogetherAreAllAdded)
{
  constexpr int count{70};
  std::vector<std::string> folders;
  for (int movie = 1; movie <= count; ++movie)
  {
    const std::string name{"Film" + std::to_string(movie)};
    folders.emplace_back(Folder(m_root, name));
    FolderMovie(folders.back(), name + ".mkv");
  }

  Scan();

  EXPECT_EQ(count, CountMovies());
  for (int movie = 1; movie <= count; ++movie)
    EXPECT_TRUE(Record(folders[movie - 1])) << movie;
}

// The movies of the folders beside each other are looked up alongside each other, each folder is
// recorded once its own movie is added, and a folder that holds another is scanned in its turn
TEST_F(TestVideoInfoScanner, TheMoviesOfFoldersBesideEachOtherAreEachAddedWithTheirDetails)
{
  UseTestScraper();
  std::vector<std::string> folders;
  std::vector<std::string> movies;
  constexpr int count{6};
  for (int movie = 1; movie <= count; ++movie)
  {
    const std::string name{"Film" + std::to_string(movie)};
    folders.emplace_back(Folder(m_root, name));
    if (movie == 3)
      SearchFails(name);
    else
      FoundFromTheScraper(name);
    movies.emplace_back(File(folders.back(), name + ".mkv"));
  }
  // A folder holding another folder of movies, scanned once those before it are
  const std::string collection{Folder(folders[3], "Collection")};
  Nfo(collection, "Inner.nfo", "Inner");
  const std::string inner{File(collection, "Inner.mkv")};
  // A movie folder with extras is still one holding no folder to scan
  const std::string trailer{File(Folder(folders[4], "Extras"), "Trailer.mkv")};

  Scan();

  EXPECT_EQ(count, CountMovies());
  EXPECT_GT(m_db.GetMovieId(inner), 0);
  for (int movie = 1; movie <= count; ++movie)
  {
    const int idMovie{m_db.GetMovieId(movies[movie - 1])};
    if (movie == 3)
    {
      EXPECT_EQ(-1, idMovie);
      EXPECT_FALSE(Record(folders[movie - 1]));
      continue;
    }
    ASSERT_GT(idMovie, 0) << movie;
    EXPECT_EQ("Film" + std::to_string(movie) + " from the scraper", m_db.GetMovieTitle(idMovie));
    EXPECT_TRUE(Record(folders[movie - 1])) << movie;
  }
  EXPECT_TRUE(IsExtraOf(trailer, m_db.GetMovieId(movies[4])));
}

// The movies of the folders a movie folder holds are looked up with those of the folders beside it,
// and added in their turn, so that the library is written to in the order of the folders
TEST_F(TestVideoInfoScanner, TheMoviesOfTheFoldersInAFolderAreEachAddedWithTheirDetails)
{
  UseTestScraper();
  const std::string collection{Folder(m_root, "Film2")};
  const std::vector<std::pair<std::string, std::string>> movies{
      {File(Folder(m_root, "Film1"), "Film1.mkv"), "Film1"},
      {File(Folder(collection, "Alpha"), "Alpha.mkv"), "Alpha"},
      {File(Folder(collection, "Beta"), "Beta.mkv"), "Beta"},
      {File(Folder(m_root, "Film3"), "Film3.mkv"), "Film3"}};
  for (const auto& [movie, name] : movies)
    FoundFromTheScraper(name);

  Scan();

  int previous{0};
  for (const auto& [movie, name] : movies)
  {
    const int idMovie{m_db.GetMovieId(movie)};
    ASSERT_GT(idMovie, previous) << movie;
    EXPECT_EQ(name + " from the scraper", m_db.GetMovieTitle(idMovie));
    previous = idMovie;
  }
}

// A folder planned ahead with the folder holding it isn't planned again in its turn, which would
// look the movies below it up twice: an update finds each folder of a tree unchanged once
TEST_F(TestVideoInfoScanner, AnUpdateFindsEachFolderOfATreeUnchangedOnce)
{
  const std::string collection{Folder(m_root, "Collection")};
  const std::string series{Folder(collection, "Series")};
  const std::string film{Folder(series, "Film (2010)")};
  FolderMovie(film, "Film (2010).mkv");
  // A folder to scan, so that the update lists the film's folder too
  const std::string other{Folder(film, "Other")};
  for (const std::string& folder : {other, film, series, collection})
    Settle(folder);
  Scan();

  const auto summary{Scan()};

  EXPECT_EQ(1, CountMovies());
  // The source, the collection, the series, the film's folder and the folder it holds
  EXPECT_EQ(5u, summary.unchangedDirectories);
}

TEST_F(TestVideoInfoScanner, TheProgressOfAScanEndsAtItsEnd)
{
  for (const std::string name : {"Film1", "Film2", "Film3"})
    FolderMovie(Folder(m_root, name), name + ".mkv");
  FolderMovie(Folder(Folder(m_root, "Collection"), "Film4"), "Film4.mkv");

  for (int scan = 0; scan < 2; ++scan)
  {
    TestScanner scanner{m_settings};
    scanner.Scan(m_root);
    EXPECT_FLOAT_EQ(100.f, scanner.Progress()) << scan;
  }
  EXPECT_EQ(4, CountMovies());
}

TEST_F(TestVideoInfoScanner, AFolderOfFoldersTakesNoShareOfTheProgress)
{
  const std::string collection{Folder(m_root, "Collection")};
  File(collection, "Film1 (2001).mkv");
  File(collection, "Film2 (2002).mkv");

  EXPECT_FLOAT_EQ(50.f, TestScanner{m_settings}.ProgressOnceListed(m_root, 0.5f));
}

TEST_F(TestVideoInfoScanner, AFailedSearchDoesNotStopTheScan)
{
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
  const std::string folder{Folder(m_root, "Afilm")};
  const std::string film{File(folder, "Afilm.mkv")};
  Found("Afilm");
  Details("Afilm", "<details><title>Afilm</title></details>");
  Scan();
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(film)));
  const std::optional<FolderRecord> root{Record(m_root)};
  ASSERT_TRUE(root);

  ASSERT_TRUE(Refresh(tag));

  EXPECT_GT(m_db.GetMovieId(film), 0);
  const std::optional<FolderRecord> again{Record(m_root)};
  ASSERT_TRUE(again);
  EXPECT_EQ(root->Format(), again->Format());
}

// A refresh, which hasn't listed the movie's folder itself, lists it afresh to find the movie's
// subtitles, though the cache holds the listing the scan took. The movie has an nfo, which is found
// by its name: without one, a listing of the folder is taken to look for any nfo in it.
TEST_F(TestVideoInfoScanner, ARefreshFindsASubtitleAddedSinceTheScan)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  const std::string folder{Folder(m_root, "Afilm")};
  Nfo(folder, "movie.nfo", "Afilm");
  const std::string film{URIUtils::AddFileToFolder(folder, "Afilm.mkv")};
  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv"), film));
  Scan();
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(film)));
  ASSERT_TRUE(m_db.GetStreamDetails(tag));
  ASSERT_EQ(0, tag.m_streamDetails.GetSubtitleStreamCount());
  // Added as another program adds it, unseen by the directory cache
  const std::string subtitle{URIUtils::AddFileToFolder(folder, "Afilm.en.srt")};
  {
    std::ofstream file{std::filesystem::path{
        std::u8string{reinterpret_cast<const char8_t*>(subtitle.data()), subtitle.size()}}};
    file << "1\n00:00:00,000 --> 00:00:01,000\nHello\n";
    ASSERT_TRUE(file.good());
  }

  ASSERT_TRUE(Refresh(tag));

  CVideoInfoTag refreshed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, refreshed, m_db.GetMovieId(film)));
  ASSERT_TRUE(m_db.GetStreamDetails(refreshed));
  EXPECT_EQ(1, refreshed.m_streamDetails.GetSubtitleStreamCount());
}

// A refresh lists the movie's folder afresh to look for an nfo of any name in it, though the cache
// holds the listing the scan took without it
TEST_F(TestVideoInfoScanner, ARefreshFindsAnNfoAddedSinceTheScan)
{
  UseTestScraper();
  const std::string folder{Folder(m_root, "Afilm")};
  const std::string film{File(folder, "Afilm.mkv")};
  Found("Afilm");
  Details("Afilm", "<details><title>Afilm</title></details>");
  Scan();
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetMovieId(film)));
  // Added as another program adds it, unseen by the directory cache
  const std::string nfo{URIUtils::AddFileToFolder(folder, "info.nfo")};
  {
    std::ofstream file{FsPath(nfo)};
    file << "<movie><title>Other</title></movie>";
    ASSERT_TRUE(file.good());
  }

  ASSERT_TRUE(Refresh(tag));

  EXPECT_EQ("Other", m_db.GetMovieTitle(m_db.GetMovieId(film)));
}

// A refresh adds a disc of a movie again, which is titled with its disc, and gives it back the
// movie's other disc
TEST_F(TestVideoInfoScanner, ARefreshOfADiscGivesTheMovieBackItsOtherDisc)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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

  ASSERT_EQ(1, CountMovies());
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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

#ifdef HAVE_LIBBLURAY
// A movie that can't be removed with the disc's versions is left as it was, whether the database
// fails to remove the movie or a version, or to read which versions it has or the file of one
TEST_F(TestVideoInfoScanner, ARefreshThatCannotRemoveTheMovieKeepsItsVersionsAndExtras)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  const int idFilm{AddFilm(URIUtils::GetBlurayPlaylistPath(disc, 800))};
  ASSERT_GT(idFilm, 0);
  CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 801), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 802), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  m_db.UpdateMovieTitle(idFilm, "Film (Disc 2)", VideoDbContentType::MOVIES);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  const std::string idVersion{std::to_string(m_db.GetVideoVersionInfo(version.GetPath()).m_idFile)};
  for (const auto& [failure, repair] :
       {std::pair<std::string, std::string>{"CREATE TRIGGER keep BEFORE DELETE ON movie "
                                            "BEGIN SELECT RAISE(ABORT, 'kept'); END",
                                            "DROP TRIGGER keep"},
        {"CREATE TRIGGER keep BEFORE DELETE ON videoversion WHEN old.idFile = " + idVersion +
             " BEGIN SELECT RAISE(ABORT, 'kept'); END",
         "DROP TRIGGER keep"},
        {"ALTER TABLE videoversiontype RENAME TO away",
         "ALTER TABLE away RENAME TO videoversiontype"},
        {"ALTER TABLE bookmark RENAME TO away", "ALTER TABLE away RENAME TO bookmark"}})
  {
    SCOPED_TRACE(failure);
    ASSERT_TRUE(m_db.ExecuteQuery(failure));
    Refresh(listed);
    ASSERT_TRUE(m_db.ExecuteQuery(repair));

    ASSERT_EQ(1, CountMovies());
    EXPECT_EQ("Film (Disc 2)", m_db.GetMovieTitle(idFilm));
    for (const std::string& path :
         {listed.m_strFileNameAndPath, version.GetPath(), extra.GetPath()})
      EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(path).m_idMedia) << path;
  }
}
#endif

// The removal seemed to fail, but the movie is gone, and the scan can't add it again. Its version
// goes with it, as it wouldn't be added again while it is attached to a movie that isn't there.
TEST_F(TestVideoInfoScanner, ARefreshAsksWhetherTheMovieIsGoneWhenItsRemovalFails)
{
  UseTestScraper();
  FilmFound();
  const int idFilm{AddFilm(File(Folder(m_root, "Film (2010)"), "Film.mkv"))};
  ASSERT_GT(idFilm, 0);
  CFileItem version{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER no_movie BEFORE INSERT ON movie "
                                "BEGIN SELECT RAISE(ABORT, 'refused'); END"));

  m_db.m_losesAnswer = true;
  TestRefreshingJob refresh{std::make_shared<CFileItem>(listed), true, false};
  EXPECT_FALSE(refresh.Work(m_db));

  EXPECT_FALSE(m_db.m_losesAnswer);
  EXPECT_TRUE(refresh.RemovedItem());
  EXPECT_EQ(0, CountMovies());
  EXPECT_FALSE(m_db.GetVideoVersionInfo(version.GetPath()).IsAsset());
}

// The image can't be read, and is still found by its name as the disc its playlists are on
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieStoredAsAnImageHoldingAnother)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper();
  FilmFound();
  const std::string image{File(Folder(Folder(m_root, "Film (2010)"), "Disc 1"), "FILM.iso")};
  RefreshAMovieStoredAsADiscHoldingAnother(image, URIUtils::GetBlurayPlaylistPath(image, 801),
                                           "Film (Disc 1)");
}

#ifdef HAVE_LIBBLURAY
// The disc's main playlist isn't chosen for it, which may be the other movie's
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieStoredAsABlurayRipHoldingAnother)
{
  UseTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  RefreshAMovieStoredAsADiscHoldingAnother(disc, URIUtils::GetBlurayPlaylistPath(disc, 801),
                                           "Film");
}
#endif

// The other movie is stored as the disc, so the disc is that movie to a scan
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieOnAPlaylistOfADiscStoredAsAnother)
{
  UseTestScraper();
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
  UseTestScraper();
  FilmFound();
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
  UseTestScraper();
  FilmFound();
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
  UseTestScraper();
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
  CServiceBroker::GetBlurayDiscCache()->SetClipStreamInfo(cached, XFILE::GetStreamClipFiles(read),
                                                          {});
  CFileItem found{film, false};
  ASSERT_TRUE(XFILE::CDiscDirectoryHelper::ReadResolvedPlaylist(found));
  ASSERT_FALSE(found.GetVideoInfoTag()->GetAssetInfo().GetTitle().empty());
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 801)), 0);
  m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                       m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(film).m_idMedia);
  EXPECT_EQ("Workprint", m_db.GetVideoVersionInfo(film).m_assetTypeName);
}
#endif

// Nor does a later entry of the nfo make its file an extra, which would leave it without a version,
// or a file or version of another movie a version of it, or move it to the playlist of its default
// version
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscLeavesEachMovieItsFile)
{
  for (const auto& [name, entry] :
       {std::pair{"Extra", "<playlist>801</playlist><videoassettitle>Trailer</videoassettitle>"
                           "<videoassettype>2</videoassettype>"},
        std::pair{"Untitled", "<playlist>801</playlist>"},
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
                         m_db.AddOrValidateVideoVersionType("Theatrical", VideoAssetType::VERSION));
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
    EXPECT_TRUE(asset.IsAsset(VideoAssetType::VERSION));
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
  const std::string trailer{"<movie><title>New</title><playlist>802</playlist><videoassettitle>"
                            "Trailer</videoassettitle><videoassettype>2</videoassettype></movie>"};
  const std::string noPlaylist{"<movie><title>New</title><videoassettitle>Workprint"
                               "</videoassettitle><playcount>7</playcount></movie>"};
  for (const auto& [name, file, entries, edition, playCount, added] :
       {std::tuple{"Extra", "Film.iso", trailer, "Theatrical", 3, "Trailer"},
        std::tuple{"Version", "Film.iso", cut, "Theatrical", 3, "Cut"},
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
                         m_db.AddOrValidateVideoVersionType("Theatrical", VideoAssetType::VERSION));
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
    EXPECT_TRUE(own.IsAsset(VideoAssetType::VERSION));
    EXPECT_EQ(edition, own.m_assetTypeName);
    const VideoAssetInfo entry{
        m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, 802))};
    EXPECT_EQ(added, entry.m_assetTypeName);
    if (entry.IsAsset())
    {
      EXPECT_EQ(idFilm, entry.m_idMedia);
    }
  }
}

// Nor do the movie's other versions and extras lose their names to an entry without one
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscKeepsTheNamesOfItsVersionsAndExtras)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  ASSERT_GT(AddOtherFilm(URIUtils::GetBlurayPlaylistPath(disc, 800)), 0);
  const int idFilm{AddFilm(URIUtils::GetBlurayPlaylistPath(disc, 801))};
  ASSERT_GT(idFilm, 0);
  CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 802), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm,
                                 m_db.AddOrValidateVideoVersionType("Cut", VideoAssetType::VERSION),
                                 VideoAssetType::VERSION, version));
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 803), false};
  ASSERT_TRUE(
      m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm,
                         m_db.AddOrValidateVideoVersionType("Interview", VideoAssetType::EXTRA),
                         VideoAssetType::EXTRA, extra));
  File(folder, "movie.nfo",
       "<movies><movie><title>New</title><playlist>801</playlist></movie><movie><title>New</title>"
       "<playlist>802</playlist></movie><movie><title>New</title><playlist>803</playlist>"
       "<videoassettype>2</videoassettype></movie></movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ("New", m_db.GetMovieTitle(idFilm));
  EXPECT_EQ("Cut", m_db.GetVideoVersionInfo(version.GetPath()).m_assetTypeName);
  EXPECT_TRUE(m_db.GetVideoVersionInfo(version.GetPath()).IsAsset(VideoAssetType::VERSION));
  EXPECT_EQ("Interview", m_db.GetVideoVersionInfo(extra.GetPath()).m_assetTypeName);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
}

#ifdef HAVE_LIBBLURAY
// Nor is an extra that the nfo gives a stack of discs taken for the movie's own file, which is the
// stack of the same discs. The refresh is asked for by the movie's version on the shared disc.
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnASharedDiscAddsTheExtrasOfItsStack)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRip(Folder(folder, "Part 1"))};
  const std::string second{BlurayRip(Folder(folder, "Part 2"))};
  const std::string stack{"stack://" + first + " , " + second};
  const int idFilm{AddFilm(stack)};
  ASSERT_GT(idFilm, 0);
  const std::string shared{File(Folder(m_root, "Shared"), "SHARED.iso")};
  CFileItem version{URIUtils::GetBlurayPlaylistPath(shared, 801), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  const int idOther{AddOtherFilm(URIUtils::GetBlurayPlaylistPath(shared, 800))};
  ASSERT_GT(idOther, 0);
  ASSERT_NE(idFilm, idOther);
  File(folder, "movie.nfo",
       "<movies><movie><title>New</title></movie><movie><title>New</title>" +
           StackOfPlaylists(805, 806) +
           "<videoassettitle>Interview</videoassettitle><videoassettype>2</videoassettype></movie>"
           "</movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo(version.GetPath(), listed));

  ASSERT_TRUE(Refresh(listed));

  const int idRefreshed{m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia};
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(stack, tag.m_strFileNameAndPath);
  const std::string extra{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 805) + " , " +
                          URIUtils::GetBlurayPlaylistPath(second, 806)};
  EXPECT_TRUE(IsExtraOf(extra, idRefreshed));
}
#endif

// Asked for by the file of another of its versions, as from the file view, the movie keeps its own.
// The folder stored for it goes by the settings of that file, which is in a folder of its own or in
// that of all movies.
TEST_F(TestVideoInfoScanner, ARefreshOfAVersionOnASharedDiscIsOfTheMoviesOwnFile)
{
  UseTestScraper();
  FilmFound();
  for (const bool ownFolder : {true, false})
  {
    SCOPED_TRACE(ownFolder);
    const std::string folder{ownFolder ? Folder(m_root, "Film (2010)") : m_root};
    const std::string film{File(folder, "Film.mkv")};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    const std::string disc{File(Folder(m_root, ownFolder ? "First" : "Second"), "FILM.iso")};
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
    EXPECT_EQ(ownFolder ? folder : film,
              m_db.GetSingleValue(m_db.PrepareSQL("SELECT c%02d FROM movie WHERE idMovie = %i",
                                                  VIDEODB_ID_BASEPATH, idRefreshed)));
    ASSERT_TRUE(m_db.DeleteMovie(idRefreshed)); // The next one has the same id
  }
}

// The first entry of the nfo is written before the second fails, so the list has to be read again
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

  TestRefreshingJob refresh{std::make_shared<CFileItem>(listed), true, false};
  EXPECT_FALSE(refresh.Work(m_db));

  EXPECT_TRUE(refresh.RemovedItem());
  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(playlist).m_idMedia);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(disc).m_idMedia);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
}

#ifdef HAVE_LIBBLURAY
// The other movie is on the disc's main playlist only by a version or an extra, its own file being
// elsewhere
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieOnADiscHoldingAVersionOrExtraOfAnother)
{
  UseTestScraper();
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
    EXPECT_TRUE(m_db.GetVideoVersionInfo(asset.GetPath()).IsAsset(type));
  }
}
#endif

// The movie refreshed is as it was listed, as by the information dialog, which a scan may have
// added extras to since. The database is asked which assets it has.
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheExtrasAddedSinceTheMovieWasListed)
{
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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
  UseTestScraper();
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

// The source is given the other scraper once the scan has begun on it, so its movie is looked up with that
TEST_F(TestVideoInfoScanner, AMovieIsLookedUpWithTheScraperItsSourceIsGivenAsItIsListed)
{
  UseTestScraper();
  InstallOtherScraper();
  Page("search-Film",
       "<results><entity><title>Film</title><url>details-Film</url></entity></results>",
       OTHER_SCRAPER_ID);
  Page("details-Film", "<details><title>Film from the other scraper</title></details>",
       OTHER_SCRAPER_ID);
  const std::string movie{File(m_root, "Film.mkv")};

  HookedScanner scanner{m_settings};
  scanner.beforeListing = [this](const std::string& path)
  {
    EXPECT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE path SET strScraper='%s' WHERE idPath=%i",
                                                  OTHER_SCRAPER_ID, m_db.GetPathId(m_root))));
    SScanSettings settings;
    const ADDON::ScraperPtr other{m_db.GetScraperForPath(m_root, settings)};
    EXPECT_TRUE(other);
    m_db.SetScraperForPath(m_root, other, settings);
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_EQ("Film from the other scraper", m_db.GetSingleValue("SELECT c00 FROM movie"));
}

// The folders are planned together, so the first are planned with the scraper the source had. What was
// looked up with it is looked up again with the one it is given meanwhile.
TEST_F(TestVideoInfoScanner, MoviesPlannedBeforeTheirSourceIsGivenAnotherScraperAreLookedUpWithIt)
{
  UseTestScraper();
  InstallOtherScraper();
  for (const std::string title : {"A Film", "B Film", "C Film"})
  {
    FoundFromTheScraper(title);
    Page("search-" + title,
         "<results><entity><title>" + title + "</title><url>details-" + title +
             "</url></entity></results>",
         OTHER_SCRAPER_ID);
    Page("details-" + title,
         "<details><title>" + title + " from the other scraper</title></details>",
         OTHER_SCRAPER_ID);
    File(Folder(m_root, title + " (2010)"), title + ".mkv");
  }
  SScanSettings settings;
  ASSERT_TRUE(m_db.GetScraperForPath(m_root, settings));
  ADDON::AddonPtr addon;
  ASSERT_TRUE(CServiceBroker::GetAddonMgr().GetAddon(OTHER_SCRAPER_ID, addon,
                                                     ADDON::OnlyEnabled::CHOICE_YES));
  const auto other{std::dynamic_pointer_cast<ADDON::CScraper>(addon)};
  ASSERT_TRUE(other);
  other->SetPathSettings(ADDON::ContentType::MOVIES, "");

  HookedScanner scanner{m_settings};
  int asked{0};
  int addedBefore{-1};
  scanner.beforeListing = [&](const std::string& path)
  {
    // Asked for twice as the source is listed, then as the folder is planned, and last as its movie
    // is, after those of the two before it
    if (path.find("C Film") != std::string::npos && ++asked == 4)
    {
      addedBefore = CountMovies();
      m_db.SetScraperForPath(m_root, other, settings);
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_EQ(0, addedBefore);
  ASSERT_EQ(5, asked) << "and once more, as its folder is planned again in its turn";
  EXPECT_EQ(3, CountMovies());
  EXPECT_EQ("3", m_db.GetSingleValue(
                     "SELECT COUNT(*) FROM movie WHERE c00 LIKE '%from the other scraper'"));
}

// The folders are planned together, as movies of any name with an extras folder of movies. Given folder
// names before the first is added, each is scanned with those: its extras are its movie's.
TEST_F(TestVideoInfoScanner, FoldersPlannedBeforeTheirSourceIsGivenFolderNamesAreScannedWithThem)
{
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);
  settings.parent_name = false;
  m_db.SetScraperForPath(m_root, scraper, settings);
  std::string lastExtras;
  for (const std::string title : {"A Film", "B Film", "C Film"})
  {
    const std::string folder{Folder(m_root, title + " (2010)")};
    Nfo(folder, title + ".nfo", title);
    File(folder, title + ".mkv");
    lastExtras = Folder(folder, "Extras");
    Nfo(lastExtras, title + " Trailer.nfo", title + " Trailer");
    File(lastExtras, title + " Trailer.mkv");
  }

  HookedScanner scanner{m_settings};
  int addedBefore{-1};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (addedBefore < 0 && path == lastExtras)
    {
      addedBefore = CountMovies();
      settings.parent_name = true;
      m_db.SetScraperForPath(m_root, scraper, settings);
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_EQ(0, addedBefore);
  EXPECT_EQ(3, CountMovies());
  EXPECT_EQ(3, CountExtras());
  // Planned twice, each was counted once
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());

  // What was planned with the old settings isn't recorded as scanned with the new
  Scan();
  EXPECT_EQ(3, CountMovies());
  EXPECT_EQ(3, CountExtras());
}

// As above for a folder of many movies inside one of the folders, which was planned with it but is
// looked up in its own turn
TEST_F(TestVideoInfoScanner, AFolderOfManyMoviesPlannedAheadIsScannedWithTheSettingsOfItsTurn)
{
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);
  settings.parent_name = false;
  m_db.SetScraperForPath(m_root, scraper, settings);
  const std::string many{Folder(Folder(m_root, "Collection"), "Many")};
  for (int film = 1; film <= 9; ++film)
  {
    const std::string title{"Film " + std::to_string(film)};
    Nfo(many, title + ".nfo", title);
    File(many, title + ".mkv");
  }
  const std::string extras{Folder(many, "Extras")};
  Nfo(extras, "Trailer.nfo", "Trailer");
  File(extras, "Trailer.mkv");

  HookedScanner scanner{m_settings};
  int addedBefore{-1};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (addedBefore < 0 && path == extras)
    {
      addedBefore = CountMovies();
      settings.parent_name = true;
      m_db.SetScraperForPath(m_root, scraper, settings);
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_EQ(0, addedBefore);
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());
  EXPECT_EQ(9, CountMovies());
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM movie WHERE c00='Trailer'"));
}

// Excluded from updates once its folders were planned, a source is left alone, not recorded either
TEST_F(TestVideoInfoScanner, FoldersPlannedBeforeTheirSourceIsLeftOutOfUpdatesAreLeftAlone)
{
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);
  std::vector<std::string> folders;
  for (const std::string title : {"A Film (2010)", "B Film (2010)", "C Film (2010)"})
  {
    folders.emplace_back(Folder(m_root, title));
    FolderMovie(folders.back(), title + ".mkv");
  }
  // Listed as the folder holding it, the last, is planned
  const std::string lastExtras{Folder(folders.back(), "Extras")};

  HookedScanner scanner{m_settings};
  int addedBefore{-1};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (addedBefore < 0 && path == lastExtras)
    {
      addedBefore = CountMovies();
      settings.noupdate = true;
      m_db.SetScraperForPath(m_root, scraper, settings);
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_EQ(0, addedBefore);
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());
  EXPECT_EQ(0, CountMovies());
  for (const std::string& folder : folders)
    EXPECT_FALSE(Record(folder)) << folder;
}

// Excluded from scans, or left out of updates, once its folders were planned, a source keeps the movies
// it has, those whose files are gone too: none of its folders is cleaned
TEST_F(TestVideoInfoScanner, FoldersPlannedBeforeTheirSourceIsExcludedAreNotCleaned)
{
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);
  std::vector<std::string> folders;
  std::vector<std::string> films;
  for (const std::string title : {"A Film (2010)", "B Film (2010)", "C Film (2010)"})
  {
    folders.emplace_back(Folder(m_root, title));
    films.emplace_back(FolderMovie(folders.back(), title + ".mkv"));
  }
  Scan();
  ASSERT_EQ(3, CountMovies());
  // The first can't be listed, and the second holds nothing new
  for (const size_t gone : {0, 1})
  {
    ASSERT_TRUE(XFILE::CFile::Delete(films[gone]));
    Touch(folders[gone]);
  }

  for (const bool exclude : {true, false})
  {
    // Listed as the folder holding it, the last, is planned
    const std::string added{Folder(folders.back(), exclude ? "First" : "Second")};
    Touch(folders.back());
    m_db.SetScraperForPath(m_root, scraper, settings);
    HookedScanner scanner{m_settings, false, true};
    bool done{false};
    scanner.beforeListing = [&](const std::string& path)
    {
      if (!done && path == added)
      {
        SScanSettings changed{settings};
        changed.exclude = exclude;
        changed.noupdate = !exclude;
        m_db.SetScraperForPath(m_root, exclude ? nullptr : scraper, changed);
        done = true;
      }
      return path != folders[0];
    };
    scanner.Scan(m_root);

    ASSERT_TRUE(done);
    EXPECT_EQ(3, CountMovies()) << (exclude ? "excluded" : "left out of updates");
  }
}

// A folder excluded as it was planned, with its source or with the folder holding it, and let back in
// before its turn, is scanned
TEST_F(TestVideoInfoScanner, AFolderExcludedAsItIsPlannedIsScannedOnceLetBackIn)
{
  const std::string collection{Folder(m_root, "Collection")};
  std::vector<std::string> excluded;
  std::vector<std::string> lastExtras;
  SScanSettings exclude;
  exclude.exclude = true;
  for (const std::string& parent : {m_root, collection})
  {
    for (const std::string title : {"D Film (2010)", "E Film (2010)", "F Film (2010)"})
    {
      const std::string folder{Folder(parent, title)};
      FolderMovie(folder, title + ".mkv");
      if (title.starts_with("E"))
      {
        excluded.push_back(folder);
        m_db.SetScraperForPath(folder, nullptr, exclude);
      }
      else if (title.starts_with("F"))
        lastExtras.push_back(Folder(folder, "Extras"));
    }
  }

  HookedScanner scanner{m_settings};
  size_t letBackIn{0};
  scanner.beforeListing = [&](const std::string& path)
  {
    for (size_t i = 0; i < excluded.size(); ++i)
    {
      if (path == lastExtras[i] && !excluded[i].empty())
      {
        m_db.SetScraperForPath(excluded[i], nullptr, {});
        excluded[i].clear();
        ++letBackIn;
      }
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_EQ(2u, letBackIn);
  EXPECT_EQ(6, CountMovies());
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());
}

// A folder the library knows is left alone as it is planned with the folder holding it. Planned again
// with that one, whose source was given other settings, it isn't counted as found.
TEST_F(TestVideoInfoScanner, AFolderLeftAloneIsCountedOnceWhereItsFolderIsPlannedAgain)
{
  SScanSettings settings;
  const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
  ASSERT_TRUE(scraper);
  settings.parent_name = false;
  m_db.SetScraperForPath(m_root, scraper, settings);
  const std::string collection{Folder(m_root, "Collection")};
  std::string lastExtras;
  for (const std::string title : {"A Film", "B Film", "C Film"})
  {
    const std::string folder{Folder(collection, title + " (2010)")};
    Nfo(folder, title + ".nfo", title);
    File(folder, title + ".mkv");
    // Its turn comes once the first is added
    if (title == "B Film")
    {
      SScanSettings exclude;
      exclude.exclude = true;
      m_db.SetScraperForPath(folder, nullptr, exclude);
    }
    lastExtras = Folder(folder, "Extras");
  }

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!done && path == lastExtras)
    {
      settings.parent_name = true;
      m_db.SetScraperForPath(m_root, scraper, settings);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ(2, CountMovies());
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());
}

// Shows planned for movies are left to the scan of the tv shows their source is given before their turn
TEST_F(TestVideoInfoScanner, ShowsPlannedForMoviesAreLeftAloneOnceTheirSourceIsGivenTvShows)
{
  std::string last;
  for (const std::string name : {"Alpha", "Bravo"})
  {
    last = Folder(m_root, name);
    File(last, "tvshow.nfo", "<tvshow><title>" + name + "</title></tvshow>");
    File(last, name + " S01E01.mkv");
  }
  // Listed as the last is planned, while the first waits to be added
  const std::string below{Folder(last, "Below")};

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!done && path == below)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM tvshow"));
  EXPECT_FALSE(Record(last));
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());
}

// A season holding a folder for each of more episodes than are planned with it was scanned for movies as
// its source was given tv shows. The episodes' folders left, and the season after it, planned for movies,
// aren't shows: they are left to the scan of the tv shows.
TEST_F(TestVideoInfoScanner, AnEpisodesFolderIsNotAShowOnceItsSourceIsGivenTvShows)
{
  const auto show{
      [](const std::string& folder)
      { File(folder, "tvshow.nfo", "<tvshow><title>" + folder + "</title></tvshow>"); }};
  const std::string season{Folder(Folder(m_root, "Alpha"), "Season 1")};
  for (int number = 1; number <= 9; ++number)
  {
    const std::string name{"Alpha S01E0" + std::to_string(number)};
    const std::string folder{Folder(season, name)};
    show(folder);
    File(folder, name + ".mkv");
  }
  const std::string next{Folder(URIUtils::AddFileToFolder(m_root, "Alpha/"), "Season 2")};
  show(next);
  File(next, "Alpha S02E01.mkv");
  // Listed as the first episode's folder is planned, once the season is being scanned
  const std::string below{Folder(URIUtils::AddFileToFolder(season, "Alpha S01E01/"), "Below")};

  HookedScanner scanner{m_settings};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!done && path == below)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM tvshow"));
  EXPECT_FALSE(Record(season));
  EXPECT_FALSE(Record(next));
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());
}

// The nfo gives the set no overview, so its movie's path is asked for a scraper to look it up with
TEST_F(TestVideoInfoScanner, ARefreshOfASetPassesOverAMovieWithAScraperKodiNoLongerHas)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  File(folder, "movie.nfo", "<movie><title>Film</title><set><name>Films</name></set></movie>");
  File(folder, "Film (2010).mkv");
  Scan();
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET strScraper='metadata.gone.videoinfoscanner' WHERE idPath=%i",
                      m_db.GetPathId(m_root))));
  const auto set{std::make_shared<CFileItem>()};
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetSetInfo(m_db.GetSingleValueInt("SELECT idSet FROM sets"), tag, set.get()));

  TestRefreshingJob refresh{set, true, false};
  EXPECT_TRUE(refresh.Work(m_db));
}

// Movie extras

TEST_F(TestVideoInfoScanner, AMovieFolderGetsItsExtras)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string trailer{File(Folder(folder, "Extras"), "Trailer.mkv")};

  Scan();

  const int idMovie{m_db.GetMovieId(movie)};
  ASSERT_GT(idMovie, 0);
  EXPECT_TRUE(IsExtraOf(trailer, idMovie));

  // An update with nothing changed adds and removes nothing
  Scan();
  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(1, CountExtras());
}

// The extras folder is recorded as added with the movie, so the next scan doesn't add it again
TEST_F(TestVideoInfoScanner, AnExtrasFolderAddedWithItsMovieIsHashed)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Trailer.mkv");

  Scan();

  EXPECT_TRUE(Record(extras));
}

TEST_F(TestVideoInfoScanner, AVideoAddedBesideTheExtrasOfABonusDiscIsAdded)
{
  VideoAddedBesideABonusDisc(false);
}

TEST_F(TestVideoInfoScanner, AVideoAddedBesideTheExtrasOfABonusDiscRipIsAdded)
{
  VideoAddedBesideABonusDisc(true);
}

// The extras folder belongs to no movie where its folder holds several
TEST_F(TestVideoInfoScanner, ExtrasBesideTwoMoviesGoToNeither)
{
  Nfo(m_root, "First.nfo", "First");
  const std::string first{File(m_root, "First.mkv")};
  Nfo(m_root, "Second.nfo", "Second");
  const std::string second{File(m_root, "Second.mkv")};
  const std::string trailer{File(Folder(m_root, "Extras"), "Trailer.mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(first), 0);
  EXPECT_GT(m_db.GetMovieId(second), 0);
  EXPECT_EQ(-1, m_db.GetVideoVersionInfo(trailer).m_assetTypeId);
  EXPECT_EQ(-1, m_db.GetMovieId(trailer));
  EXPECT_EQ(0, CountExtras());
}

TEST_F(TestVideoInfoScanner, TheExtrasOfAStackGoToItsMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010) cd1.mkv");
  File(folder, "Film (2010) cd2.mkv");
  const std::string trailer{File(Folder(folder, "Extras"), "Trailer.mkv")};

  Scan();

  ASSERT_EQ(1, CountMovies());
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_TRUE(IsExtraOf(trailer, idMovie));
}

// The movie is found once the folders beside the extras folder have been scanned
TEST_F(TestVideoInfoScanner, ExtrasBesideTheFolderOfTheirMovieGoToIt)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(Folder(folder, "Disc 1"), "Film (2010).mkv")};
  const std::string trailer{File(Folder(folder, "Extras"), "Trailer.mkv")};

  Scan();

  const int idMovie{m_db.GetMovieId(movie)};
  ASSERT_GT(idMovie, 0);
  EXPECT_TRUE(IsExtraOf(trailer, idMovie));
}

// A video in an extras folder is an extra, even with a full nfo of its own
TEST_F(TestVideoInfoScanner, AnExtrasFolderIsNotScannedForMovies)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string extras{Folder(folder, "Extras")};
  Nfo(extras, "Making Of.nfo", "Making Of");
  const std::string makingOf{File(extras, "Making Of.mkv")};

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_TRUE(IsExtraOf(makingOf, m_db.GetMovieId(movie)));
}

TEST_F(TestVideoInfoScanner, IgnoredExtrasAreNeitherExtrasNorMovies)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  Nfo(extras, "Making Of.nfo", "Making Of");
  File(extras, "Making Of.mkv");

  Scan(true);

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(0, CountExtras());
}

TEST_F(TestVideoInfoScanner, AVideoAddedToTheExtrasOfAnUnchangedFolderIsAdded)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Trailer.mkv");
  Scan();
  ASSERT_EQ(1, CountExtras());

  const std::string interview{File(extras, "Interview.mkv")};
  Touch(extras);
  Scan();

  EXPECT_TRUE(IsExtraOf(interview, m_db.GetMovieId(movie)));
  EXPECT_EQ(2, CountExtras());
}

TEST_F(TestVideoInfoScanner, AnExtraDeletedIsCleanedOnUpdate)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  const std::string trailer{File(extras, "Trailer.mkv")};
  const std::string interview{File(extras, "Interview.mkv")};
  Scan();
  ASSERT_EQ(2, CountExtras());

  ASSERT_TRUE(XFILE::CFile::Delete(interview));
  Touch(extras);
  Scan(false, true);

  EXPECT_EQ(1, CountExtras());
  EXPECT_EQ(-1, m_db.GetVideoVersionInfo(interview).m_assetTypeId);
}

// A scan of the movie's own folder takes its extras folder out of the scan, so queues it for the
// clean
TEST_F(TestVideoInfoScanner, AnExtraDeletedIsCleanedByAScanOfItsMovieFolder)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  File(extras, "Trailer.mkv");
  const std::string interview{File(extras, "Interview.mkv")};
  Scan();
  ASSERT_EQ(2, CountExtras());

  ASSERT_TRUE(XFILE::CFile::Delete(interview));
  Touch(extras);
  Scan(false, true, folder);

  EXPECT_EQ(1, CountExtras());
}

TEST_F(TestVideoInfoScanner, ExtrasAreAddedWithFastHashingOff)
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoLibraryUseFastHash = false;
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string extras{Folder(folder, "Extras")};
  const std::string trailer{File(extras, "Trailer.mkv")};

  Scan();
  const int idMovie{m_db.GetMovieId(movie)};
  ASSERT_GT(idMovie, 0);
  EXPECT_TRUE(IsExtraOf(trailer, idMovie));

  const std::string interview{File(extras, "Interview.mkv")};
  Touch(extras);
  Scan();
  EXPECT_TRUE(IsExtraOf(interview, idMovie));
  EXPECT_EQ(1, CountMovies());
}

TEST_F(TestVideoInfoScanner, AVideoAddedOrDeletedBelowTheExtrasOfAnUnchangedFolderIsSeen)
{
  ScanChangesBelowTheExtras();
}

TEST_F(TestVideoInfoScanner, AVideoAddedOrDeletedBelowTheExtrasIsSeenWithFastHashingOff)
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoLibraryUseFastHash = false;
  ScanChangesBelowTheExtras();
}

namespace
{
struct ExtrasFolder
{
  std::string name;
  //! What a scan for movies leaves out
  std::string exclude;
  //! The folder of the extras the video is added to, or empty for the extras folder itself
  std::string below;
};

class TestVideoInfoScannerExtrasFolder : public TestVideoInfoScanner,
                                         public ::testing::WithParamInterface<ExtrasFolder>
{
};
} // namespace

// An extras folder's extras are added from every folder below it, whatever a scan for movies leaves
// out, and whatever they are named
TEST_P(TestVideoInfoScannerExtrasFolder, AVideoAddedOrDeletedIsSeen)
{
  if (!GetParam().exclude.empty())
    AdvancedSettings()->m_moviesExcludeFromScanRegExps.emplace_back(GetParam().exclude);
  ScanChangesBelowTheExtras(false, GetParam().below);
}

INSTANTIATE_TEST_SUITE_P(
    TestVideoInfoScanner,
    TestVideoInfoScannerExtrasFolder,
    ::testing::Values(ExtrasFolder{"InAnExcludedFolderOfTheExtras", "[/\\\\]Featurettes[/\\\\]",
                                   "Featurettes"},
                      ExtrasFolder{"InAnExcludedExtrasFolder", "[/\\\\]Extras[/\\\\]", ""},
                      ExtrasFolder{"InABdmvFolderOfAnExtrasFolder", "", "BDMV"}),
    [](const ::testing::TestParamInfo<ExtrasFolder>& info) { return info.param.name; });

// A folder named as a disc's structure, in a folder holding no disc, is scanned as any folder is, so
// a movie added to it is found
TEST_F(TestVideoInfoScanner, AMovieAddedToAFolderNamedAsADiscsStructureIsFound)
{
  const std::string folder{Folder(m_root, "First")};
  const std::string aacs{Folder(folder, "AACS")};
  FolderMovie(folder, "First.mkv");
  Settle(folder);
  Scan();
  ASSERT_EQ(1, CountMovies());

  const std::string second{FolderMovie(aacs, "Second.mkv")};
  Touch(aacs);
  Scan();

  EXPECT_GT(m_db.GetMovieId(second), 0);
}

#ifdef HAVE_LIBBLURAY
TEST_F(TestVideoInfoScanner, AnExcludedExtrasFolderBesideADiscGoesToItsMovie)
{
  AdvancedSettings()->m_moviesExcludeFromScanRegExps.emplace_back("[/\\\\]Extras[/\\\\]");
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  BlurayRip(folder);
  const std::string trailer{File(Folder(folder, "Extras"), "Trailer.mkv")};

  Scan();

  EXPECT_TRUE(IsExtraOf(trailer, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
}

// A folder holding a disc structure is listed as the disc's file, so its extras folders are found
// beside the disc
TEST_F(TestVideoInfoScanner, ExtrasBesideADiscGoToItsMovie)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  Nfo(folder, "movie.nfo", "Film");
  BlurayRip(folder);
  const std::string extras{Folder(folder, "Extras")};
  const std::string trailer{File(extras, "Trailer.mkv")};

  Scan();

  ASSERT_EQ(1, CountMovies());
  const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_TRUE(IsExtraOf(trailer, idMovie));

  // Nor does adding one change the disc's folder
  const std::string interview{File(extras, "Interview.mkv")};
  Touch(extras);
  Scan();
  EXPECT_TRUE(IsExtraOf(interview, idMovie));
  EXPECT_EQ(1, CountMovies());
}

TEST_F(TestVideoInfoScanner, AVideoAddedOrDeletedBelowTheExtrasBesideADiscIsSeen)
{
  ScanChangesBelowTheExtras(true);
}

// Its playlists and streams are not extras of their own, nor is the disc a movie
TEST_F(TestVideoInfoScanner, ADiscInAnExtrasFolderIsOneExtra)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string movie{FolderMovie(folder, "Film (2010).mkv")};
  const std::string disc{BlurayRip(Folder(folder, "Extras"))};

  Scan();

  EXPECT_EQ(1, CountMovies());
  EXPECT_TRUE(IsExtraOf(disc, m_db.GetMovieId(movie)));
  EXPECT_EQ(1, CountExtras());
}
#endif

// A folder with content set on it is a source of its own, whatever its name
TEST_F(TestVideoInfoScanner, AnExtrasFolderThatIsASourceIsScannedForMovies)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  FolderMovie(folder, "Film (2010).mkv");
  const std::string extras{Folder(folder, "Extras")};
  Nfo(extras, "Other.nfo", "Other");
  const std::string other{File(extras, "Other.mkv")};
  ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
      "UPDATE path SET strContent='movies', strScraper='metadata.local', useFolderNames=0, "
      "scanRecursive=0, noUpdate=0 WHERE idPath=%i",
      m_db.AddPath(extras))));

  Scan();

  EXPECT_GT(m_db.GetMovieId(other), 0);
  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(0, CountExtras());
}

// A movie restored from its export has only the extras the export records. The others beside them
// were there before, so a later scan doesn't add them either.
TEST_F(TestVideoInfoScanner, AnExtraAnExportLeftOutIsNotAddedByTheNextScan)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  File(folder, "movie.nfo",
       "<movie><title>Film (2010)</title><videoassettype>1</videoassettype></movie>");
  const std::string movie{File(folder, "Film (2010).mkv")};
  const std::string extras{Folder(folder, "Extras")};
  const std::string trailer{File(extras, "Trailer.mkv")};
  File(extras, "Trailer.nfo",
       "<movie><title>Film (2010)</title><videoassettitle>Trailer</videoassettitle>"
       "<videoassettype>2</videoassettype></movie>");
  const std::string featurette{File(extras, "Featurette.mkv")};
  Scan();
  const int idMovie{m_db.GetMovieId(movie)};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(IsExtraOf(trailer, idMovie));
  ASSERT_FALSE(IsExtraOf(featurette, idMovie));

  Scan();

  EXPECT_FALSE(IsExtraOf(featurette, idMovie));
  EXPECT_EQ(1, CountExtras());
}

// An exported nfo names the movie's asset type. A scan restoring the movie from it takes only
// the extras its nfos record; a refresh reads the discs and extras folders as well
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieWithAnExportedNfoAddsItsExtras)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  File(folder, "movie.nfo",
       "<movie><title>Film (2010)</title><videoassettype>1</videoassettype></movie>");
  const std::string movie{File(folder, "Film (2010).mkv")};
  const std::string trailer{File(Folder(folder, "Extras"), "Trailer.mkv")};

  Scan();
  const int idMovie{m_db.GetMovieId(movie)};
  ASSERT_GT(idMovie, 0);
  EXPECT_EQ(0, CountExtras());

  // As the refresh job does: the movie is deleted, read again and then given its extras
  ASSERT_TRUE(m_db.DeleteMovie(idMovie, DeleteMovieCascadeAction::DEFAULT_VERSION));
  TestScanner refresh{m_settings};
  refresh.DeferMovieExtras();
  CFileItemList items;
  items.SetPath(folder);
  items.Add(std::make_shared<CFileItem>(movie, false));
  ASSERT_TRUE(refresh.RetrieveVideoInfo(items, true, ADDON::ContentType::MOVIES));
  const int idRefreshed{m_db.GetMovieId(movie)};
  ASSERT_GT(idRefreshed, 0);
  refresh.AddMovieExtras(idRefreshed, true);

  EXPECT_TRUE(IsExtraOf(trailer, idRefreshed));
}

// Not once as asked for and once as stored, each of which would have a bar of its own
TEST_F(TestVideoInfoScanner, ASourceAskedForWithoutItsSlashIsScannedOnce)
{
  using PathSet = std::set<std::string, std::less<>>;
  std::string source{m_root};
  URIUtils::RemoveSlashAtEnd(source);
  TestScanner scanner{m_settings};
  scanner.AddPathsToScan(source);
  EXPECT_EQ((PathSet{m_root}), scanner.m_pathsToScan);

  // One the library doesn't know is scanned as it was asked for
  scanner.m_pathsToScan.clear();
  scanner.AddPathsToScan("/elsewhere/films");
  EXPECT_EQ((PathSet{"/elsewhere/films"}), scanner.m_pathsToScan);

  // A folder holding the source has nothing to scan itself
  std::string above{URIUtils::GetParentPath(m_root)};
  URIUtils::RemoveSlashAtEnd(above);
  scanner.m_pathsToScan.clear();
  scanner.AddPathsToScan(above);
  EXPECT_EQ((PathSet{m_root}), scanner.m_pathsToScan);
}

// Nor one that is a whole server or add-on, whose path has no file name to add a slash to
TEST_F(TestVideoInfoScanner, AServerAskedForWithoutItsSlashIsScannedOnce)
{
  using PathSet = std::set<std::string, std::less<>>;
  for (const std::string path : {"smb://NAS/", "smb://NAS2/Films/", "plugin://plugin.video.x/"})
    ASSERT_GT(m_db.AddPath(path), 0);
  TestScanner scanner{m_settings};
  for (const std::string path : {"smb://NAS", "smb://NAS/"})
  {
    scanner.m_pathsToScan.clear();
    scanner.AddPathsToScan(path);
    EXPECT_EQ((PathSet{"smb://NAS/"}), scanner.m_pathsToScan) << path;
  }
  scanner.m_pathsToScan.clear();
  scanner.AddPathsToScan("plugin://plugin.video.x");
  EXPECT_EQ((PathSet{"plugin://plugin.video.x/"}), scanner.m_pathsToScan);
}

TEST_F(TestVideoInfoScanner, AFolderIsNamedAfterTheSourceHoldingIt)
{
  std::vector<CMediaSource>& sources{
      CMediaSourceSettings::GetInstance().GetSources(KODI::MEDIA::MediaSection::VIDEO)};
  const auto source{std::ranges::find(sources, m_root, &CMediaSource::strPath)};
  ASSERT_NE(sources.end(), source);
  source->strName = "Test Films";

  EXPECT_EQ("Test Films", TestScanner::SourceName(m_root));
  EXPECT_EQ("Test Films", TestScanner::SourceName(URIUtils::AddFileToFolder(m_root, "Film/")));
  // A folder of no source is named after itself
  EXPECT_EQ("Elsewhere", TestScanner::SourceName("smb://host/Elsewhere/"));
  EXPECT_EQ("My Movies", TestScanner::SourceName("davs://nas/My%20Movies/"));
  // as is a folder of the skin, matched as a second source the test doesn't have
  EXPECT_EQ("Skin Folder", TestScanner::SourceName("special://skin/Skin Folder/"));
  // A whole server or add-on is named by its host
  EXPECT_EQ("NAS", TestScanner::SourceName("smb://user:pass@NAS/"));
  EXPECT_EQ("plugin.video.x", TestScanner::SourceName("plugin://plugin.video.x/"));
  // An archive, whose host is the path of its file, by that file
  const auto archive{[](const std::string& path)
                     { return URIUtils::CreateArchivePath("zip", CURL{path}).Get(); }};
  EXPECT_EQ("film.zip", TestScanner::SourceName(archive("smb://user:pass@NAS/Movies/film.zip")));
  EXPECT_EQ("My film.zip",
            TestScanner::SourceName(archive("davs://user:pass@nas/Movies/My%20film.zip")));
}

#ifdef TARGET_WINDOWS
// A file that stops being hidden, its size and time unchanged, changes the listing of its folder,
// which an update without the fast hash then looks at again
TEST_F(TestVideoInfoScanner, AMovieThatStopsBeingHiddenIsAddedOnUpdate)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = false;
  Nfo(m_root, "First.nfo", "First");
  File(m_root, "First.mkv");
  Nfo(m_root, "Second.nfo", "Second");
  const std::string movie{File(m_root, "Second.mkv")};
  const std::filesystem::path path{FsPath(movie)};
  ASSERT_TRUE(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_HIDDEN));

  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_FILELISTS_SHOWHIDDEN, false);
  Scan();
  EXPECT_EQ(-1, m_db.GetMovieId(movie));
  EXPECT_TRUE(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL));
  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
}
#endif

// A folder whose folders, and those below them, make more than are looked up together has only
// as many planned ahead; the others are scanned in their turn
TEST_F(TestVideoInfoScanner, AllTheMoviesOfATreeOfMoreFoldersThanAreLookedUpTogetherAreAdded)
{
  const std::string collection{Folder(m_root, "Collection")};
  std::vector<std::string> movies;
  for (int series = 1; series <= 8; ++series)
  {
    const std::string folder{Folder(collection, StringUtils::Format("Series {}", series))};
    for (int film = 1; film <= 8; ++film)
    {
      const std::string title{StringUtils::Format("Film {} {} (2010)", series, film)};
      movies.push_back(FolderMovie(Folder(folder, title), title + ".mkv"));
    }
  }

  // 8 series and 56 of their movies
  EXPECT_EQ(1U + 64U, TestScanner{m_settings}.FoldersPlannedWith(collection, 64));

  Scan();

  EXPECT_EQ(64, CountMovies());
  for (const std::string& movie : movies)
    EXPECT_GT(m_db.GetMovieId(movie), 0) << movie;
}

// A folder that sets up its folders only in its turn, as a collection of many movies does, is added
// before the folder after it is set up, so that the discs read ahead for that one's movie aren't
// queued before those of the collection's, which the scan comes to first. Watched where the discs
// are queued rather than where folders are listed, as the folder holding both lists the folder
// after it before either is scanned.
TEST_F(TestVideoInfoScanner, ACollectionsDiscsAreQueuedBeforeThoseOfTheFolderAfterIt)
{
  const std::string collection{Folder(m_root, "A Collection")};
  for (int film = 1; film <= 9; ++film)
  {
    const std::string title{StringUtils::Format("Film {} (2010)", film)};
    FolderMovie(Folder(collection, title), title + ".mkv");
  }
  FolderMovie(Folder(m_root, "Zed (2011)"), "Zed (2011).mkv");

  HookedScanner scanner{m_settings};
  std::vector<std::string> queuing;
  scanner.beforeQueuingDiscs = [&queuing](const std::string& folder)
  { queuing.push_back(URIUtils::GetFileOrFolderName(folder)); };
  scanner.Scan(m_root);

  const auto lastFilm{std::ranges::find(queuing, "Film 9 (2010)")};
  const auto zed{std::ranges::find(queuing, "Zed (2011)")};
  ASSERT_NE(queuing.end(), lastFilm);
  ASSERT_NE(queuing.end(), zed);
  EXPECT_LT(lastFilm, zed) << StringUtils::Join(queuing, ", ");
  EXPECT_EQ(10, CountMovies());
}

// A folder that isn't scanned alongside those beside it, here one of music videos, is added once the
// movies of every batch of folders before it are, though the next batch is looked up before the one
// before it is added
TEST_F(TestVideoInfoScanner, AFolderScannedOnItsOwnWaitsForEveryBatchBeforeIt)
{
  for (const std::string name :
       {"A Film (2001)", "B Film (2002)", "C Film (2003)", "D Film (2004)", "E Film (2005)"})
    FolderMovie(Folder(m_root, name), name + ".mkv");
  const std::string videos{Folder(m_root, "F Videos")};
  File(videos, "Video.nfo", "<musicvideo><title>Video</title><artist>Artist</artist></musicvideo>");
  File(videos, "Video.mkv");
  ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
      "UPDATE path SET strContent='musicvideos', strScraper='metadata.local', useFolderNames=0, "
      "scanRecursive=0, noUpdate=0 WHERE idPath=%i",
      m_db.AddPath(videos))));
  FolderMovie(Folder(m_root, "G Film (2007)"), "G Film (2007).mkv");

  TestScanner scanner{m_settings};
  scanner.LimitFoldersLookedUpTogether(2);
  scanner.Scan(m_root);

  std::vector<std::string> added;
  for (const TestScanner::ScanSummary::Item& item : scanner.Summary().added)
    added.push_back(URIUtils::GetFileName(item.path));
  EXPECT_EQ((std::vector<std::string>{"A Film (2001).mkv", "B Film (2002).mkv", "C Film (2003).mkv",
                                      "D Film (2004).mkv", "E Film (2005).mkv", "Video.mkv",
                                      "G Film (2007).mkv"}),
            added);
}

// advancedsettings.xml's <videoscanner> sets the threads a scan looks videos up on, the shows it
// looks up ahead and the discs it reads at once. Their defaults are tested on settings of their
// own (TestAdvancedSettingsVideoScanner), as the advanced settings of a test run may set them.
TEST_F(TestVideoInfoScanner, TheLookUpThreadsShowsAheadAndDiscReadersAreTheSettings)
{
  const auto advanced{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const int threads{advanced->m_videoScannerLookUpThreads};
  const int ahead{advanced->m_videoScannerShowsAhead};
  const int readers{advanced->m_videoScannerDiscReaders};

  advanced->m_videoScannerLookUpThreads = 3;
  advanced->m_videoScannerShowsAhead = 0;
  advanced->m_videoScannerDiscReaders = 4;
  EXPECT_EQ(3u, TestScanner::LookUpThreads());
  EXPECT_EQ(0u, TestScanner::ShowsLookedUpAhead());
  EXPECT_EQ(4u, TestScanner::DiscReaders());
  advanced->m_videoScannerLookUpThreads = threads;
  advanced->m_videoScannerShowsAhead = ahead;
  advanced->m_videoScannerDiscReaders = readers;
}

#if defined(HAS_UDFREAD) && defined(HAVE_LIBBLURAY)
// A disc reader mounts a disc image's volume once, to find the disc's index and to list and read
// its playlists alike, whether the disc is a movie's, an episode's or among extras
TEST_F(TestVideoInfoScanner, ADiscImageIsMountedOnceToBeReadAhead)
{
  const std::string image{XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso")};
  const TestScanner scanner{m_settings};
  size_t before{XFILE::CUDFContext::Mounts()};
  scanner.ReadMovieDisc(CFileItem{image, false});
  EXPECT_EQ(before + 1, XFILE::CUDFContext::Mounts());

  // Not answered from what the movie's read left in the disc cache
  CServiceBroker::GetBlurayDiscCache()->Clear();
  before = XFILE::CUDFContext::Mounts();
  scanner.ReadEpisodeDisc(image);
  EXPECT_EQ(before + 1, XFILE::CUDFContext::Mounts());

  // The image's folder holds the movie's two discs
  CServiceBroker::GetBlurayDiscCache()->Clear();
  before = XFILE::CUDFContext::Mounts();
  scanner.ReadExtrasDiscs(URIUtils::GetDirectory(image));
  EXPECT_EQ(before + 2, XFILE::CUDFContext::Mounts());
}

// The extras beside several movies of the library go to none of them, so a disc among them isn't
// read, also where each of the movies has a folder of its own
TEST_F(TestVideoInfoScanner, AnExtrasDiscBesideMoviesInFoldersOfTheirOwnIsNotReadAhead)
{
  const std::string collection{Folder(m_root, "Alien Collection")};
  for (const std::string name : {"Alien (1979)", "Aliens (1986)"})
    FolderMovie(Folder(collection, name), name + ".mkv");
  Scan();
  ASSERT_EQ(2, CountMovies());

  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH(
          "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso"),
      URIUtils::AddFileToFolder(Folder(collection, "Extras"), "Bonus.iso")));
  FolderMovie(Folder(collection, "Alien 3 (1992)"), "Alien 3 (1992).mkv");
  const size_t before{XFILE::CUDFContext::Mounts()};
  Scan();

  EXPECT_EQ(3, CountMovies());
  EXPECT_EQ(0, CountExtras());
  EXPECT_EQ(before, XFILE::CUDFContext::Mounts());
}

// A scan stopped while a folder of extras is read ahead reads no more of its discs, as its end
// waits for the reader
TEST_F(TestVideoInfoScanner, AStoppedScanReadsNoMoreExtrasDiscsAhead)
{
  const std::string image{XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso")};
  TestScanner scanner{m_settings};
  scanner.Stop();
  CServiceBroker::GetBlurayDiscCache()->Clear();
  const size_t before{XFILE::CUDFContext::Mounts()};
  scanner.ReadExtrasDiscs(URIUtils::GetDirectory(image));
  EXPECT_EQ(before, XFILE::CUDFContext::Mounts());
}
#endif

// However many folders are looked up together, the library is written in the same order, so is the
// same. The source holds a disc, extras, a folder whose few folders are planned ahead, one of them
// with .nomedia, and one whose many are scanned in their turn.
TEST_F(TestVideoInfoScanner, TheLibraryIsTheSameHoweverManyFoldersAreLookedUpTogether)
{
  for (const std::string name : {"A Film (2001)", "B Film (2002)", "D Film (2004)", "F Film (2006)",
                                 "G Film (2007)", "H Film (2008)"})
    FolderMovie(Folder(m_root, name), name + ".mkv");
  File(Folder(URIUtils::AddFileToFolder(m_root, "B Film (2002)"), "Extras"), "Trailer.mkv");
  const std::string disc{Folder(m_root, "C Film (2003)")};
  Nfo(disc, "movie.nfo", "C Film");
  DvdRip(disc);
  const std::string few{Folder(m_root, "E Collection")};
  for (const std::string name : {"Part 1 (2001)", "Part 2 (2002)"})
    FolderMovie(Folder(few, name), name + ".mkv");
  File(Folder(few, "Hidden (2005)"), ".nomedia");
  const std::string many{Folder(m_root, "I Many")};
  for (int film = 1; film <= 9; ++film)
  {
    const std::string name{StringUtils::Format("Many {} (2010)", film)};
    FolderMovie(Folder(many, name), name + ".mkv");
  }
  Nfo(m_root, "Root Film (2009).nfo", "Root Film");
  File(m_root, "Root Film (2009).mkv");
  // Each folder with the time its parent lists it with from the start, as the scans compare the
  // records of the folders made just now
  const std::filesystem::path root{
      std::u8string{reinterpret_cast<const char8_t*>(m_root.data()), m_root.size()}};
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
  {
    if (entry.is_directory())
    {
      const std::u8string folder{entry.path().u8string()};
      Settle(std::string{reinterpret_cast<const char*>(folder.data()), folder.size()});
    }
  }
  Settle(m_root);

  // A database of its own for each scan, as SetUp() makes the test's
  const auto scanned{[this](size_t together)
                     {
                       DatabaseSettings settings{m_settings};
                       settings.name += "Together" + std::to_string(together);
                       TestDatabase db;
                       EXPECT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
                                 db.Connect(settings.name, settings, true));
                       EXPECT_TRUE(db.ExecuteQuery(db.PrepareSQL(
                           "UPDATE path SET strContent='movies', strScraper='metadata.local', "
                           "useFolderNames=1, scanRecursive=2147483647, noUpdate=0 WHERE idPath=%i",
                           db.AddPath(m_root))));
                       std::vector<std::string> library;
                       {
                         TestScanner scanner{settings};
                         scanner.LimitFoldersLookedUpTogether(together);
                         scanner.Scan(m_root);
                         for (const TestScanner::ScanSummary::Item& item : scanner.Summary().added)
                           library.push_back(item.path + "|" + item.title);
                       }
                       // The movies and extras in the order written, and the folders' records
                       library.push_back(db.GetSingleValue(
                           "SELECT GROUP_CONCAT(entry, char(10)) FROM (SELECT movie.c00 || '|' || "
                           "path.strPath || files.strFilename AS entry FROM movie JOIN files ON "
                           "files.idFile=movie.idFile JOIN path ON path.idPath=files.idPath ORDER "
                           "BY movie.idMovie)"));
                       library.push_back(db.GetSingleValue(
                           "SELECT GROUP_CONCAT(entry, char(10)) FROM (SELECT path.strPath || "
                           "files.strFilename || '|' || videoversion.idMedia || '|' || "
                           "videoversion.itemType AS entry FROM videoversion JOIN files ON "
                           "files.idFile=videoversion.idFile JOIN path ON "
                           "path.idPath=files.idPath ORDER BY videoversion.idFile)"));
                       library.push_back(db.GetSingleValue(
                           "SELECT GROUP_CONCAT(entry, char(10)) FROM (SELECT strPath || '|' || "
                           "IFNULL(strHash, '') AS entry FROM path ORDER BY strPath)"));
                       db.Close();
                       XFILE::CFile::Delete(settings.host + settings.name + ".db");
                       return library;
                     }};

  const std::vector<std::string> together{scanned(64)};
  // Every movie, and the extra
  ASSERT_GE(together.size(), 3U);
  EXPECT_EQ(19, std::ranges::count(together[together.size() - 3], '\n') + 1);
  const std::string& versions{together[together.size() - 2]};
  const size_t trailer{versions.find("Trailer.mkv|")};
  ASSERT_NE(std::string::npos, trailer);
  EXPECT_TRUE(versions.substr(trailer, versions.find('\n', trailer) - trailer)
                  .ends_with("|" + std::to_string(static_cast<int>(VideoAssetType::EXTRA))));
  EXPECT_EQ(together, scanned(2));
  EXPECT_EQ(together, scanned(1));
}

namespace
{
//! A gate for scraper calls as a scan makes it
class CScansGate : public ADDON::CScraperCalls
{
public:
  CScansGate() : CScraperCalls(&CScanLookups::Place, &TestScanner::ScraperCallMade) {}
};
} // unnamed namespace

// A scraper call made at a scan's gate counts to the scan's statistics, and one a stop let through
// doesn't
TEST(TestVideoInfoScannerScraperCalls, ACallMadeCountsToTheScansStatistics)
{
  CScanStats stats;
  stats.Start();
  const CScanStats::CScope scope{&stats};
  {
    CScansGate calls;
    const ADDON::CScraperCalls::CScope gate{calls};
    const ADDON::CScraperCalls::CTurn call;
  }
  {
    CScansGate calls;
    const ADDON::CScraperCalls::CScope gate{calls};
    calls.CancelAll();
    const ADDON::CScraperCalls::CTurn call;
  }
  EXPECT_NE(std::string::npos,
            stats.Report(std::chrono::seconds(1)).front().find("scraper calls: 1 taking"));
}

// Of the calls waiting at a scan's gate, the one for the video being added goes first, then those of
// the videos looked up ahead of it in the order the scan adds them
TEST(TestVideoInfoScannerScraperCalls, TheCallForTheVideoNeededSoonestGoesFirst)
{
  CScansGate calls;
  const ADDON::CScraperCalls::CScope gate{calls};
  std::optional<ADDON::CScraperCalls::CTurn> made{std::in_place};
  std::mutex lock;
  std::vector<std::string> turns;
  const auto call{[&calls, &lock, &turns](std::optional<size_t> place, std::string name)
                  {
                    return std::async(std::launch::async,
                                      [&calls, &lock, &turns, place, name]
                                      {
                                        std::optional<CScanLookups::CPlace> ahead;
                                        if (place)
                                          ahead.emplace(*place);
                                        const ADDON::CScraperCalls::CScope gate{calls};
                                        const ADDON::CScraperCalls::CTurn turn;
                                        std::unique_lock guard(lock);
                                        turns.push_back(name);
                                      });
                  }};
  std::vector<std::future<void>> waiting;
  waiting.push_back(call(5, "sixth"));
  waiting.push_back(call(std::nullopt, "added"));
  waiting.push_back(call(1, "second"));
  const auto deadline{std::chrono::steady_clock::now() + std::chrono::seconds(5)};
  while (calls.Waiting() < waiting.size() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));

  made.reset();
  bool through{true};
  for (std::future<void>& call : waiting)
    through = call.wait_for(std::chrono::seconds(5)) == std::future_status::ready && through;
  // Lets them through, should any still be waiting, and lets them finish before their turns are
  // read
  calls.CancelAll();
  for (std::future<void>& call : waiting)
    call.wait();

  EXPECT_TRUE(through);
  EXPECT_EQ((std::vector<std::string>{"added", "second", "sixth"}), turns);
}

// Music videos

TEST_F(TestVideoInfoScanner, AFolderOfAMusicVideoSourceIsNotReportedAsNotFound)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET strContent='musicvideos', useFolderNames=0 WHERE idPath=%i",
                      m_db.GetPathId(m_root))));
  const std::string folder{Folder(m_root, "Artist")};
  File(folder, "Video.nfo", "<musicvideo><title>Video</title><artist>Artist</artist></musicvideo>");
  File(folder, "Video.mkv");

  const auto summary{Scan()};

  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM musicvideo"));
  ASSERT_EQ(1u, summary.added.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::MUSIC_VIDEO, summary.added[0].type);
  EXPECT_TRUE(summary.notFound.empty());
}

// Only a scan for movies ignores extras: one for music videos scans a folder named like an extras
// folder as any other, so the folder holding it isn't passed over by its time while a video is added
// to it
TEST_F(TestVideoInfoScanner, AMusicVideoAddedToAFolderNamedLikeExtrasIsFoundWithExtrasIgnored)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET strContent='musicvideos', useFolderNames=0 WHERE idPath=%i",
                      m_db.GetPathId(m_root))));
  const auto musicVideo{
      [](const std::string& folder, const std::string& title)
      {
        File(folder, title + ".nfo",
             "<musicvideo><title>" + title + "</title><artist>Artist</artist></musicvideo>");
        return File(folder, title + ".mkv");
      }};
  const std::string artist{Folder(m_root, "Artist")};
  musicVideo(artist, "Video");
  const std::string bonus{Folder(artist, "Bonus Disc")};
  musicVideo(bonus, "Live");
  Settle(bonus);
  Settle(artist);
  Scan(true);
  ASSERT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM musicvideo"));

  musicVideo(bonus, "Encore");
  Scan(true);

  EXPECT_EQ(3, m_db.GetSingleValueInt("SELECT COUNT(*) FROM musicvideo"));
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
      // The streams left to read once the scans are done first, as they are read with the job
      // manager
      CStreamsAfterScan::GetInstance().Stop();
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

  //! A zip of an empty Show S01E02.mkv, compressed. Its nfo is beside the archive, where it is
  //! looked for.
  static std::string ZipOfAnEpisode()
  {
    constexpr unsigned char zip[]{
        0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x21, 0x5c, 0x00,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00,
        0x53, 0x68, 0x6f, 0x77, 0x20, 0x53, 0x30, 0x31, 0x45, 0x30, 0x32, 0x2e, 0x6d, 0x6b, 0x76,
        0x03, 0x00, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x00, 0x14, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00,
        0x00, 0x21, 0x5c, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00,
        0x00, 0x00, 0x00, 0x53, 0x68, 0x6f, 0x77, 0x20, 0x53, 0x30, 0x31, 0x45, 0x30, 0x32, 0x2e,
        0x6d, 0x6b, 0x76, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00,
        0x3d, 0x00, 0x00, 0x00, 0x2f, 0x00, 0x00, 0x00, 0x00, 0x00};
    return {reinterpret_cast<const char*>(zip), sizeof(zip)};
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

  //! A show of one file of two episodes that can be probed, each with an nfo of its own, and the
  //! file's subtitle
  //! \return the file
  std::string ShowOfAFileOfTwoEpisodes()
  {
    const std::string season{Folder(Show("Show"), "Season 1")};
    const std::string episodes{Video(season, "Show S01E01E02.mkv")};
    File(season, "Show S01E01E02-S01E01.nfo", "<episodedetails><title>1</title></episodedetails>");
    File(season, "Show S01E01E02-S01E02.nfo", "<episodedetails><title>2</title></episodedetails>");
    Subtitle(episodes);
    return episodes;
  }

  //! Holds every probe's turn for as long as it lives, or until released, so that a read waits for
  //! its turn to probe
  class CProbesHeld
  {
  public:
    CProbesHeld()
    {
      const std::shared_future<void> release{m_release.get_future().share()};
      for (size_t probe = 0; probe < CScanProbes::ProbesAtOnce(); ++probe)
        m_holders.emplace_back(
            [this, release]
            {
              CScanProbes::Run({},
                               [this, &release]
                               {
                                 ++m_held;
                                 release.wait();
                                 return true;
                               });
            });
      for (int i = 0; i < 500 && m_held < CScanProbes::ProbesAtOnce(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ~CProbesHeld()
    {
      Release();
      for (std::thread& holder : m_holders)
        holder.join();
    }
    CProbesHeld(const CProbesHeld&) = delete;
    CProbesHeld& operator=(const CProbesHeld&) = delete;

    bool Held() const { return m_held == CScanProbes::ProbesAtOnce(); }
    void Release()
    {
      if (!m_released.exchange(true))
        m_release.set_value();
    }

  private:
    std::promise<void> m_release;
    std::atomic<bool> m_released{false};
    std::atomic<size_t> m_held{0};
    std::vector<std::thread> m_holders;
  };

  //! Waits for a probe to wait for its turn
  static bool AProbeWaits()
  {
    for (int i = 0; i < 500 && CScanProbes::Waiting() == 0; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return CScanProbes::Waiting() == 1;
  }

  //! Waits for the reads' jobs to be done, those cancelled while running too
  static bool ReadsDone()
  {
    const auto jobManager{CServiceBroker::GetJobManager()};
    for (int i = 0; i < 1000 && jobManager->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return !jobManager->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE);
  }

  //! Waits for the streams left to read once the scans are done to be read
  static bool StreamsRead()
  {
    const CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
    for (int i = 0; i < 1000 && !reads.IsIdle(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return reads.IsIdle();
  }

  //! Has the library's files without streams read, the read of the one listed held back as pausable
  //! jobs are paused, and the library listed again once it is read, as a scan done meanwhile does
  //! \return whether the file was handed to the job manager before the library was asked for again
  static bool ListedAgainWhileTheFileWaits()
  {
    CServiceBroker::GetJobManager()->PauseJobs();
    CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
    reads.ReadLibrary();
    for (int i = 0; i < 500 && !reads.IsReading(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const bool waiting{reads.IsReading()};
    reads.ReadLibrary();
    return waiting;
  }

  //! A refresh of a show with all its episodes removes it before adding it again, so one whose
  //! details can't be read is kept. The show has no nfo, or one that overrides some of the
  //! details it is looked up for.
  void RefreshThatCantReadTheDetails(bool overrideNfo)
  {
    UseTestScraper();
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

// The source was given tv shows while a show in it was scanned for movies. The show's other seasons are
// left to the scan of the tv shows, rather than each looked up as a show called "Season 2".
TEST_F(TestVideoInfoScannerTvShows, ASeasonListedForMoviesIsNotAShowOnceItsSourceIsGivenTvShows)
{
  ASSERT_TRUE(
      m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE path SET strContent='movies', useFolderNames=1, "
                                        "scanRecursive=2147483647 WHERE idPath=%i",
                                        m_db.GetPathId(m_root))));
  const std::string show{Show("Alpha")};
  // More than are looked at together, so that the others are looked at after the change
  for (int number = 1; number <= 9; ++number)
  {
    const std::string season{Folder(show, "Season " + std::to_string(number))};
    File(season, "tvshow.nfo", "<tvshow><title>" + season + "</title></tvshow>");
    File(season, "Alpha S0" + std::to_string(number) + "E01.mkv");
  }
  // Listed as the first season is scanned, once the show itself was
  const std::string below{Folder(URIUtils::AddFileToFolder(show, "Season 1/"), "Below")};
  File(below, "tvshow.nfo", "<tvshow><title>" + below + "</title></tvshow>");
  File(below, "Alpha S01E02.mkv");
  // A folder of the source, which is one of shows then, is a show itself
  const std::string other{Show("Bravo")};
  File(other, "Bravo S01E01.nfo", "<episodedetails><title>First</title></episodedetails>");
  File(other, "Bravo S01E01.mkv");

  HookedScanner scanner{m_settings, true};
  bool done{false};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (!done && path == below)
    {
      GiveTvShows(m_root);
      done = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(done);
  EXPECT_EQ("0", m_db.GetSingleValue("SELECT COUNT(*) FROM tvshow WHERE c00 LIKE '%Season%'"));
  EXPECT_FALSE(Record(show));
  EXPECT_FALSE(Record(m_root));
  EXPECT_FLOAT_EQ(100.f, scanner.Progress());

  Scan();
  EXPECT_EQ("2", m_db.GetSingleValue("SELECT COUNT(*) FROM tvshow"));
}

// Whether extras are ignored changes only what a scan for movies adds, so switching it doesn't list
// every show again
TEST_F(TestVideoInfoScannerTvShows, WhetherExtrasAreIgnoredIsntAShowFoldersSetting)
{
  const std::string ignored{TestScanner{m_settings, true}.FolderSettings(m_root)};
  ASSERT_FALSE(ignored.empty());
  EXPECT_EQ(ignored, TestScanner{m_settings}.FolderSettings(m_root));
}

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

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeBookmarkAtZeroIsStoredWithItsPlayerState)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string state{
      R"(<libbluraystate version="1"><playlistId>800</playlistId></libbluraystate>)"};
  File(season, "Show S01E01.nfo",
       "<episodedetails><title>1</title><episodebookmark><position>0</position><playerstate>" +
           state + "</playerstate></episodebookmark></episodedetails>");
  const std::string episode{File(season, "Show S01E01.mkv")};

  Scan();

  CBookmark bookmark;
  ASSERT_TRUE(m_db.GetBookMarkForEpisode(m_db.GetEpisodeId(episode, 1, 1), bookmark));
  EXPECT_DOUBLE_EQ(0.0, bookmark.timeInSeconds);
  EXPECT_EQ(state, bookmark.playerState);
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

// As a file is added by another program: nothing but the file system moves the season's time, which
// on Windows only the season's own handle gives at once
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeCopiedToAScannedSeasonIsFoundByTheSeasonsOwnTime)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string show{Show("Show")};
  const std::string season{Folder(show, "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Settle(season);
  Settle(show);
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  Episode(season, "Show S01E02.mkv");
  Scan();

  EXPECT_EQ(2, CountEpisodes());
}

// Content removed from a source of shows while it is scanned: no show after the one being added is
TEST_F(TestVideoInfoScannerTvShows, AShowSourceWhoseContentIsRemovedWhileScannedIsAddedNoFurther)
{
  for (const std::string name : {"A Show", "B Show", "C Show", "D Show"})
    Episode(Show(name), name + " S01E01.mkv");
  const auto shows{[this] { return m_db.GetSingleValueInt("SELECT COUNT(*) FROM tvshow"); }};

  HookedScanner scanner{m_settings};
  int atTheChange{-1};
  scanner.beforeListing = [this, &atTheChange, &shows](const std::string& path)
  {
    if (atTheChange < 0 && path.find("B Show") != std::string::npos)
    {
      m_db.SetScraperForPath(m_root, nullptr, {});
      atTheChange = shows();
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_GE(atTheChange, 0);
  EXPECT_LE(shows(), atTheChange + 1);
}

// One whose source's content was removed while its episodes were looked up, which removed them too:
// recorded, it would be passed over once the content is set again
TEST_F(TestVideoInfoScannerTvShows, AShowRemovedBeforeItIsRecordedIsNotRecorded)
{
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  TestScanner scanner{m_settings};
  CFileItem item{show, true};
  EPISODELIST episodes;
  scanner.EnumerateSeriesFolder(&item, episodes);
  ASSERT_EQ(1u, episodes.size());

  m_db.RemoveContentForPath(m_root);
  scanner.StoreShowRecords(show);

  EXPECT_FALSE(Record(show));
}

// Neither the rest of the show being listed as the scan is stopped, nor the show after it
TEST_F(TestVideoInfoScannerTvShows, AStoppedScanListsNoMoreFoldersOfItsShows)
{
  for (const std::string name : {"A Show", "B Show"})
    Episode(Folder(Show(name), "Season 1"), name + " S01E01.mkv");

  HookedScanner scanner{m_settings};
  std::vector<std::string> listed;
  bool stopped{false};
  scanner.beforeListing = [this, &scanner, &listed, &stopped](const std::string& path)
  {
    if (stopped)
      listed.push_back(path);
    else if (path != m_root)
    {
      scanner.Stop();
      stopped = true;
    }
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_TRUE(stopped);
  EXPECT_TRUE(listed.empty()) << StringUtils::Join(listed, ", ");
  EXPECT_EQ(0, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeAddedToAScannedSeasonIsFound)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  const std::string second{Episode(season, "Show S01E02.mkv")};
  Touch(season);
  const auto summary{Scan()};

  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
  ASSERT_EQ(1u, summary.added.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::EPISODE, summary.added[0].type);
  ASSERT_EQ(1u, summary.existing.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::EPISODE, summary.existing[0].type);
}

// A show's episodes handed back one after another are written in one transaction, rather than one
// each
TEST_F(TestVideoInfoScannerTvShows, TheEpisodesOfAShowHandedBackTogetherAreWrittenInOneTransaction)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Episode(season, "Show S01E02.mkv");
  Episode(season, "Show S01E03.mkv");
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();

  scanner.Scan(m_root);

  EXPECT_EQ(3, CountEpisodes());
  EXPECT_EQ(1u, scanner.EpisodeTransactions());
  const auto summary{scanner.Summary()};
  EXPECT_EQ(3, std::ranges::count(summary.added, TestScanner::ScanSummary::Type::EPISODE,
                                  &TestScanner::ScanSummary::Item::type));
}

// UPnP refreshes its containers from an update's type and id: the episodes of a transaction are
// announced once it is committed, by them too
TEST_F(TestVideoInfoScannerTvShows, EpisodesWrittenInOneTransactionAreAnnouncedByTypeAndId)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string first{Episode(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  const auto announcements{std::make_shared<CQueuedAnnouncements>()};
  const CScopedAnnouncementManager registered{announcements};
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();

  scanner.Scan(m_root);

  ASSERT_EQ(1u, scanner.EpisodeTransactions());
  EXPECT_EQ(
      1, announcements->CountUpdated(KODI::MEDIA::TYPE::EPISODE, m_db.GetEpisodeId(first, 1, 1)));
  EXPECT_EQ(
      1, announcements->CountUpdated(KODI::MEDIA::TYPE::EPISODE, m_db.GetEpisodeId(second, 2, 1)));
}

TEST_F(TestVideoInfoScannerTvShows, AShowsEpisodesBeyondATransactionsLimitAreWrittenInAnother)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Episode(season, "Show S01E02.mkv");
  Episode(season, "Show S01E03.mkv");
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();
  scanner.LimitBatches(2);

  scanner.Scan(m_root);

  EXPECT_EQ(3, CountEpisodes());
  EXPECT_EQ(2u, scanner.EpisodeTransactions());
}

TEST_F(TestVideoInfoScannerTvShows, AShowsEpisodesWrittenPastATransactionsTimeAreWrittenInAnother)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Episode(season, "Show S01E02.mkv");
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();
  scanner.LimitBatchTime(std::chrono::milliseconds{0});

  scanner.Scan(m_root);

  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ(2u, scanner.EpisodeTransactions());
}

// A writer on another connection that waited for a batch's transaction, as playback saving a resume
// point does, is left the database for a while once the batch is committed, before the next is begun
TEST_F(TestVideoInfoScannerTvShows, ABatchLeavesTheDatabaseToAWriterThatWaitedForIt)
{
  TestScanner scanner{m_settings};
  CVideoDatabase other;
  ASSERT_EQ(CDatabase::ConnectionState::STATE_CONNECTED,
            other.Connect(m_settings.name, m_settings, false));
  std::thread writer;
  bool waited{false};
  const auto start{std::chrono::steady_clock::now()};
  const bool written{scanner.WritePathInABatch(
      "/batches/1/",
      [&]
      {
        writer = std::thread{[&other] { static_cast<void>(other.AddPath("/writer/")); }};
        const auto end{std::chrono::steady_clock::now() + std::chrono::seconds{5}};
        while (!(waited = scanner.Database().OthersWaitedSince(start)) &&
               std::chrono::steady_clock::now() < end)
          std::this_thread::sleep_for(std::chrono::milliseconds{10});
      })};
  const auto took{std::chrono::steady_clock::now() - start};
  if (writer.joinable())
    writer.join();

  ASSERT_TRUE(written);
  ASSERT_TRUE(waited);
  EXPECT_GE(took, std::chrono::milliseconds{250});
  EXPECT_GT(m_db.GetPathId("/writer/"), 0);
}

// An episode that can't be written is undone alone, those written before it in its transaction
// kept. Its show goes no further, as with a transaction for each episode, and the next scan looks at
// it again.
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeThatCantBeWrittenIsUndoneAlone)
{
  const std::string show{Show("Show")};
  const std::string season{Folder(show, "Season 1")};
  const std::string first{Episode(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  const std::string third{Episode(season, "Show S01E03.mkv")};
  // The second's details are refused, once its file and row are written
  ASSERT_TRUE(m_db.ExecuteQuery(
      "CREATE TRIGGER refused BEFORE UPDATE ON episode WHEN NEW.c00 = 'Show S01E02.mkv' "
      "BEGIN SELECT RAISE(ABORT, 'refused'); END"));
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();

  scanner.Scan(m_root);

  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_EQ(-1, m_db.GetEpisodeId(second, 2, 1));
  EXPECT_EQ(-1, m_db.GetEpisodeId(third, 3, 1));
  EXPECT_EQ(1, CountEpisodes());
  EXPECT_EQ(0, m_db.GetSingleValueInt(m_db.PrepareSQL(
                   "SELECT COUNT(*) FROM files WHERE strFilename='%s'", "Show S01E02.mkv")));
  EXPECT_EQ(1u, scanner.EpisodeTransactions());
  EXPECT_FALSE(Record(show));

  ASSERT_TRUE(m_db.ExecuteQuery("DROP TRIGGER refused"));
  Scan();
  EXPECT_EQ(3, CountEpisodes());
}

// Episodes whose transaction can't be committed aren't added, or counted as added, and the next scan
// looks at their show again
TEST_F(TestVideoInfoScannerTvShows, EpisodesWhoseTransactionCantBeCommittedAreLookedAtAgain)
{
  const std::string show{Show("Show")};
  const std::string season{Folder(show, "Season 1")};
  const std::string first{Episode(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  // The second's details leave a reference to nothing, which the commit then finds
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE parentless (id INTEGER PRIMARY KEY)"));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE orphan (idParent INTEGER REFERENCES parentless(id) "
                                "DEFERRABLE INITIALLY DEFERRED)"));
  ASSERT_TRUE(m_db.ExecuteQuery(
      "CREATE TRIGGER orphaned AFTER UPDATE ON episode WHEN NEW.c00 = 'Show S01E02.mkv' "
      "BEGIN INSERT INTO orphan (idParent) VALUES (7); END"));
  TestScanner scanner{m_settings};
  ASSERT_TRUE(scanner.CheckReferences());
  scanner.HoldEpisodesWhileWaiting();

  scanner.Scan(m_root);

  EXPECT_EQ(1, CountShows());
  EXPECT_EQ(0, CountEpisodes());
  const auto summary{scanner.Summary()};
  EXPECT_EQ(0, std::ranges::count(summary.added, TestScanner::ScanSummary::Type::EPISODE,
                                  &TestScanner::ScanSummary::Item::type));
  EXPECT_EQ(1u, summary.failed.size());
  EXPECT_FALSE(Record(show));

  ASSERT_TRUE(m_db.ExecuteQuery("DROP TRIGGER orphaned"));
  Scan();
  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
}

// An episode of a disc has its playlists chosen from those the library's episodes of the disc don't
// have, which are read through a connection of their own: the episodes written before it are
// committed first
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeOfADiscHasItsPlaylistsChosenWithThoseBeforeItCommitted)
{
  const std::string bdmv{Folder(Folder(Show("Show"), "Show.S01E01E02"), "BDMV")};
  File(bdmv, "index.bdmv");
  File(bdmv, "MovieObject.bdmv");
  File(Folder(bdmv, "PLAYLIST"), "00000.mpls");
  File(Folder(bdmv, "STREAM"), "00000.m2ts");
  for (const int episode : {1, 2})
    File(bdmv, StringUtils::Format("index-S01E{:02}.nfo", episode),
         StringUtils::Format("<episodedetails><title>Episode {0}</title><season>1</season>"
                             "<episode>{0}</episode></episodedetails>",
                             episode));
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();

  scanner.Scan(m_root);

  EXPECT_EQ(2, CountEpisodes());
  // The first committed alone, before the second's playlists were chosen
  EXPECT_EQ(2u, scanner.EpisodeTransactions());
}

TEST_F(TestVideoInfoScannerTvShows, AnUnchangedShowAddsNothingAgain)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Episode(season, "Show S01E02.mkv");
  Scan();

  const auto summary{Scan()};

  EXPECT_EQ(1, CountShows());
  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ(1u, summary.unchangedDirectories);
  EXPECT_TRUE(summary.existing.empty());
  EXPECT_TRUE(summary.added.empty());
}

// A season is decided by its own time, not the one its show's listing gives it, which Windows
// updates late after a file is added
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeIsFoundWhileItsShowListsTheSeasonsOldTime)
{
  const std::string show{Show("Show")};
  const std::string season{Folder(show, "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Settle(season);
  Scan();
  CFileItemList stale;
  ASSERT_TRUE(XFILE::CDirectory::GetDirectory(show, stale, "", XFILE::DIR_FLAG_GET_HIDDEN));

  Episode(season, "Show S01E02.mkv");
  Touch(season);
  g_directoryCache.SetDirectory(CURL{show}, stale, XFILE::CacheType::ALWAYS);
  Scan();
  g_directoryCache.ClearDirectory(CURL{show});

  EXPECT_EQ(2, CountEpisodes());
}

// Each folder of a show is recorded, as is the source holding the shows. A season, and a show folder
// without episodes, is decided by its own time rather than by listing it.
TEST_F(TestVideoInfoScannerTvShows, AFolderOfAShowWhoseTimeHasNotMovedIsNotListedAgain)
{
  // Passed over by its time, which only the fast hash does
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string show{Show("Show")};
  const std::string season{Folder(show, "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Settle(season);
  const std::string other{Show("Other")};
  File(other, "Interview.mkv");
  Settle(other);
  Scan();
  ASSERT_EQ(1, CountEpisodes());
  EXPECT_TRUE(Record(m_root));
  EXPECT_TRUE(Record(show));
  EXPECT_TRUE(Record(season));
  EXPECT_TRUE(Record(other));

  std::string second;
  KeepingItsTime(season, [&second, &season] { second = Episode(season, "Show S01E02.mkv"); });
  std::string first;
  KeepingItsTime(other, [&first, &other] { first = Episode(other, "Other S01E01.mkv"); });
  Scan();

  EXPECT_EQ(-1, m_db.GetEpisodeId(second, 2, 1));
  EXPECT_EQ(-1, m_db.GetEpisodeId(first, 1, 1));
  EXPECT_EQ(1, CountEpisodes());
}

// A show left with no file isn't recorded where an update cleans either, as one left with files
// holding no episode isn't
TEST_F(TestVideoInfoScannerTvShows, AnEmptiedShowIsCleanedByTheScanAfterOneStoppedBeforeItsClean)
{
  const std::string show{Show("Show")};
  const std::string episode{Episode(show, "Show S01E01.mkv")};
  const std::string other{Show("Other")};
  Episode(other, "Other S01E01.mkv");
  Scan();
  ASSERT_EQ(2, CountEpisodes());

  ASSERT_TRUE(XFILE::CFile::Delete(episode));
  Touch(show);
  CleanAfterAScanStoppedBeforeItsClean(other, [this] { return CountEpisodes(); });

  EXPECT_EQ(1, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeDeletedIsCleanedByTheScanAfterOneStoppedBeforeItsClean)
{
  const std::string show{Show("Show")};
  const std::string episode{Episode(show, "Show S01E01.mkv")};
  File(show, "Interview.mkv");
  const std::string other{Show("Other")};
  Episode(other, "Other S01E01.mkv");
  Scan();
  ASSERT_EQ(2, CountEpisodes());

  ASSERT_TRUE(XFILE::CFile::Delete(episode));
  Touch(show);
  CleanAfterAScanStoppedBeforeItsClean(other, [this] { return CountEpisodes(); });

  EXPECT_EQ(1, CountEpisodes());
}

// A source a scan stopped in keeps no record, so that the next scan looks at it again
TEST_F(TestVideoInfoScannerTvShows, ASourceAStoppedScanLeftIsLookedAtAgain)
{
  Episode(Show("Show"), "Show S01E01.mkv");
  TestScanner scanner{m_settings};
  scanner.Stop();

  scanner.Scan(m_root);

  EXPECT_FALSE(Record(m_root));
}

// As a Blu-ray rip's, an AVCHD rip's playlists, streams and backup copies are below its index, so
// aren't listed. Its episodes don't show it, as the rip is one episode on its index either way.
TEST_F(TestVideoInfoScannerTvShows, AnAvchdRipInAShowIsNotListedBelowItsIndex)
{
  const std::string show{Show("Show")};
  const std::string index{AvchdRip(Folder(show, "Show.S01E01"))};

  TestScanner scanner{m_settings};
  CFileItemList files;
  std::vector<std::pair<std::string, FolderRecord>> records;
  scanner.CollectShowFiles(show, files, records);

  ASSERT_FALSE(files.IsEmpty());
  for (const auto& file : files)
    EXPECT_EQ(URIUtils::GetDirectory(index), URIUtils::GetDirectory(file->GetPath()));
}

TEST_F(TestVideoInfoScannerTvShows, AFileOfTwoEpisodesIsTwoEpisodes)
{
  const std::string episodes{Episode(Folder(Show("Show"), "Season 1"), "Show S01E01E02.mkv")};

  Scan();

  EXPECT_GT(m_db.GetEpisodeId(episodes, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(episodes, 2, 1), 0);
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(DISTINCT idFile) FROM episode"));
}

// A file named with the same episode twice lists it twice, and it is added once
TEST_F(TestVideoInfoScannerTvShows, ARepeatedEpisodeNumberIsAddedOnlyOnce)
{
  const std::string episode{Episode(Folder(Show("Show"), "Season 1"), "Show S01E01E01.mkv")};

  Scan();

  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
  EXPECT_EQ(1, CountEpisodes());
}

// The file is probed for its first episode only; the second has the same streams, and its subtitles
// are still looked for
TEST_F(TestVideoInfoScannerTvShows, TheEpisodesOfAFileHaveItsStreamsAndSubtitles)
{
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string episodes{URIUtils::AddFileToFolder(season, "Show S01E01E02.mkv")};
  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv"), episodes));
  // Each episode of a file of several has an nfo of its own, named by its season and episode
  File(season, "Show S01E01E02-S01E01.nfo", "<episodedetails><title>1</title></episodedetails>");
  File(season, "Show S01E01E02-S01E02.nfo", "<episodedetails><title>2</title></episodedetails>");
  File(season, "Show S01E01E02.en.srt", "1\n00:00:00,000 --> 00:00:01,000\nHello\n");

  Scan();

  for (const int episode : {1, 2})
  {
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetEpisodeInfo(episodes, tag, m_db.GetEpisodeId(episodes, episode, 1)));
    EXPECT_EQ(std::to_string(episode), tag.m_strTitle);
    ASSERT_TRUE(m_db.GetStreamDetails(tag));
    EXPECT_EQ(320, tag.m_streamDetails.GetVideoWidth()) << episode;
    EXPECT_EQ(1, tag.m_streamDetails.GetSubtitleStreamCount()) << episode;
  }
}

// Only an index file stops a show's walk at a disc structure folder, not a folder named as one
TEST_F(TestVideoInfoScannerTvShows, AFolderNamedAsADiscsIndexDoesNotHideEpisodes)
{
  const std::string bdmv{Folder(Show("Show"), "BDMV")};
  Folder(bdmv, "index.bdmv");
  const std::string episode{Episode(Folder(bdmv, "Season 1"), "Show S01E01.mkv")};

  Scan();

  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

TEST_F(TestVideoInfoScannerTvShows, AShowRulesDefaultSeasonIsKeptApartFromItsPattern)
{
  auto& rules{AdvancedSettings()->m_tvshowEnumRegExps};
  rules = {TVShowRegexp{false, "2.*s([0-9]+)e([0-9]+)", 1}};
  const std::string first{TestScanner{m_settings}.FolderSettings(m_root)};
  rules = {TVShowRegexp{false, ".*s([0-9]+)e([0-9]+)", 12}};
  const std::string second{TestScanner{m_settings}.FolderSettings(m_root)};

  ASSERT_FALSE(first.empty());
  EXPECT_NE(first, second);
}

// A show holding an archive that couldn't be listed isn't recorded, though its other episodes were
// added, so that the next scan looks in the archive again
TEST_F(TestVideoInfoScannerTvShows, AShowHoldingAnArchiveThatCouldntBeListedIsNotRecorded)
{
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  File(show, "Episodes.zip", ZipOfAnEpisode());

  // As one not yet readable
  HookedScanner scanner{m_settings};
  scanner.beforeListing = [](const std::string& folder)
  { return !URIUtils::IsArchive(CURL(folder)); };
  scanner.Scan(m_root);

  ASSERT_EQ(1, CountEpisodes());
  EXPECT_FALSE(Record(show));
}

// A zip holding no video, as one of subtitles, isn't an archive that couldn't be read, so the show
// holding it is recorded
TEST_F(TestVideoInfoScannerTvShows, AShowHoldingAZipOfSubtitlesIsRecorded)
{
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  File(show, "Subtitles.zip", ZipOfSubtitles());
  Settle(show);
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  EXPECT_TRUE(Record(show));
}

// An archive that can't be read as its show is listed leaves the show unrecorded, though the
// episode beside it was added, so that the next scan looks in the archive again
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeInAnArchiveThatCouldntBeReadAtFirstIsFound)
{
  AdvancedSettings()->m_bVideoLibraryUseFastHash = false;
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  File(show, "Show S01E02.nfo", "<episodedetails><title>Show S01E02.mkv</title></episodedetails>");
  const std::string zip{ZipOfAnEpisode()};
  const std::string archive{File(show, "Episodes.zip", std::string(zip.size(), '\0'))};
  Settle(show);
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  KeepingItsTime(show, [&] { KeepingItsTime(archive, [&] { File(show, "Episodes.zip", zip); }); });
  Scan();

  EXPECT_EQ(2, CountEpisodes());
}

namespace
{
class TestVideoInfoScannerTvShowsFastHash : public TestVideoInfoScannerTvShows,
                                            public ::testing::WithParamInterface<bool>
{
protected:
  void SetUp() override
  {
    TestVideoInfoScannerTvShows::SetUp();
    AdvancedSettings()->m_bVideoLibraryUseFastHash = GetParam();
  }
};
} // namespace

// A show holding an episode in an archive, scanned again with nothing changed
TEST_P(TestVideoInfoScannerTvShowsFastHash, EpisodesInArchivesAreFound)
{
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  File(show, "Episodes.zip", ZipOfAnEpisode());
  File(show, "Show S01E02.nfo", "<episodedetails><title>Show S01E02.mkv</title></episodedetails>");
  Settle(show);
  Scan();
  ASSERT_EQ(2, CountEpisodes());

  EXPECT_GE(Scan().unchangedDirectories, 1u);
  EXPECT_EQ(2, CountEpisodes());
}

INSTANTIATE_TEST_SUITE_P(TestVideoInfoScannerTvShows,
                         TestVideoInfoScannerTvShowsFastHash,
                         ::testing::Bool(),
                         FastHashName);

// As a folder's, a show's archive read as the show is listed is one that could be read, though a
// zip of subtitles beside it was left out of the listing
TEST_F(TestVideoInfoScannerTvShows, AShowHoldingAnEpisodeZipBesideAZipOfSubtitlesIsRecorded)
{
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  File(show, "Episodes.zip", ZipOfAnEpisode());
  File(show, "Show S01E02.nfo", "<episodedetails><title>Show S01E02.mkv</title></episodedetails>");
  File(show, "Subtitles.zip", ZipOfSubtitles());
  Settle(show);
  Scan();
  ASSERT_EQ(2, CountEpisodes());

  EXPECT_TRUE(Record(show));
}

// A show's files are collected from every folder of it and each tested by its own path, so an
// episode added to a folder an exclusion matches by the folder's path alone, or by a name the folder
// doesn't hold, is found by the next update
TEST_F(TestVideoInfoScannerTvShows, AnEpisodeAddedToAFolderOnlyAnExclusionOfItsPathMatchesIsFound)
{
  auto& excludes{AdvancedSettings()->m_tvshowExcludeFromScanRegExps};
  excludes.emplace_back(R"(Season 2[/\\]$)");
  excludes.emplace_back(R"([/\\]file$)");
  // Passed over by its time, which only the fast hash does
  AdvancedSettings()->m_bVideoLibraryUseFastHash = true;
  const std::string season{Folder(Show("Show"), "Season 2")};
  Episode(season, "Show S02E01.mkv");
  Settle(season);
  Scan();
  ASSERT_EQ(1, CountEpisodes());

  Episode(season, "Show S02E02.mkv");
  Touch(season);
  Scan();

  EXPECT_EQ(2, CountEpisodes());
}

// Read once the scan is done, the file is read once, and its episodes have its streams and
// subtitles, as when it is probed as they are added
TEST_F(TestVideoInfoScannerTvShows, TheEpisodesOfAFileHaveItsStreamsAndSubtitlesOnceTheScanIsDone)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  ASSERT_GT(m_db.GetEpisodeId(episodes, 2, 1), 0);
  EXPECT_FALSE(Streams(episodes).HasItems());
  const std::vector<StreamsToRead> files{StreamsLeftToRead()};
  ASSERT_EQ(1U, files.size());
  EXPECT_EQ(episodes, files[0].file);
  // Its last episode, whose subtitles the scan probing it writes
  EXPECT_EQ(1, files[0].season);
  EXPECT_EQ(2, files[0].episode);

  scanner.ReadLeftStreams();
  ASSERT_TRUE(StreamsRead());

  for (const int episode : {1, 2})
  {
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetEpisodeInfo(episodes, tag, m_db.GetEpisodeId(episodes, episode, 1)));
    ASSERT_TRUE(m_db.GetStreamDetails(tag));
    EXPECT_EQ(320, tag.m_streamDetails.GetVideoWidth()) << episode;
    EXPECT_EQ(1, tag.m_streamDetails.GetSubtitleStreamCount()) << episode;
  }
}

// The streams are read alongside the images queued to the texture cache, those a scan queued as it
// finished among them, not after them: a read is handed to the job manager with an image still queued
TEST_F(TestVideoInfoScannerTvShows, StreamsAreReadAlongsideTheImagesQueued)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  ASSERT_EQ(1U, StreamsLeftToRead().size());

  // A thumb made from a frame of the file, as a scan queues it, held in the queue as pausable jobs
  // are paused, as the read is once handed to the job manager. An image in special://temp, where the
  // test's files are, isn't cached.
  const auto jobManager{CServiceBroker::GetJobManager()};
  const auto textureCache{CServiceBroker::GetTextureCache()};
  jobManager->PauseJobs();
  textureCache->BackgroundCacheImage(IMAGE_FILES::URLFromFile(episodes, "video"));
  ASSERT_TRUE(textureCache->IsCaching());

  scanner.ReadLeftStreams();
  const CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  for (int i = 0; i < 500 && !reads.IsReading(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_TRUE(reads.IsReading());
  EXPECT_EQ(0U, reads.Pending());
  EXPECT_TRUE(textureCache->IsCaching());

  jobManager->UnPauseJobs();
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
  // Done before the test's texture cache goes, which a job still running would use
  for (int i = 0; i < 1000 && textureCache->IsCaching(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_FALSE(textureCache->IsCaching());
}

// A read is a job of the priority playback pauses, so none starts while a video plays
TEST_F(TestVideoInfoScannerTvShows, StreamsAreNotReadWhilePlaybackPausesTheirJobs)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  const auto jobManager{CServiceBroker::GetJobManager()};
  jobManager->PauseJobs();
  scanner.ReadLeftStreams();
  const CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  for (int i = 0; i < 500 && !reads.IsReading(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  ASSERT_TRUE(reads.IsReading());
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  EXPECT_FALSE(Streams(episodes).HasItems());
  EXPECT_FALSE(reads.IsIdle());

  jobManager->UnPauseJobs();
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
}

// No file is read while a scan runs, nor is the library looked at for them, so that what the scan
// adds is among them
TEST_F(TestVideoInfoScannerTvShows, StreamsAreNotReadWhileAScanRuns)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  const CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  {
    const CScanProbes::CScanning scanning;
    scanner.ReadLeftStreams();
    std::this_thread::sleep_for(std::chrono::seconds(1));
    EXPECT_EQ(0U, reads.Pending());
    EXPECT_FALSE(reads.IsReading());
    EXPECT_FALSE(reads.IsIdle());
    EXPECT_FALSE(Streams(episodes).HasItems());
  }
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
}

// A stopped scan has no streams read once it is done, as Kodi may be exiting or logging off: what
// it left is read the next time
TEST_F(TestVideoInfoScannerTvShows, AStoppedScanReadsNoStreamsOnceItIsDone)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  ShowOfAFileOfTwoEpisodes();
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  scanner.Stop();
  scanner.ReadLeftStreams();

  EXPECT_TRUE(CStreamsAfterScan::GetInstance().IsIdle());
  EXPECT_EQ(1U, StreamsLeftToRead().size());
}

// The streams Kodi didn't get to before it exited are read the next time it starts, as the library
// says which files have none
TEST_F(TestVideoInfoScannerTvShows, StreamsLeftUnreadAreReadTheNextTimeKodiStarts)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  // Kodi exits while the read waits for its turn, as pausable jobs are paused
  const auto jobManager{CServiceBroker::GetJobManager()};
  jobManager->PauseJobs();
  scanner.ReadLeftStreams();
  CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  for (int i = 0; i < 500 && !reads.IsReading(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  ASSERT_TRUE(reads.IsReading());
  reads.Stop();
  jobManager->UnPauseJobs();
  EXPECT_FALSE(Streams(episodes).HasItems());
  ASSERT_EQ(1U, StreamsLeftToRead().size());

  // As Kodi starts again
  reads.ReadLibrary();
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
  EXPECT_TRUE(StreamsLeftToRead().empty());
}

// The files of a source that can't be reached are left to the next time, once the first of them
// finds it so
TEST_F(TestVideoInfoScannerTvShows, TheStreamsOfASourceThatCantBeReachedAreLeftUnread)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  const std::vector<StreamsToRead> files{StreamsLeftToRead()};
  ASSERT_EQ(1U, files.size());
  ASSERT_EQ(m_root, files[0].source);

  std::string root{m_root};
  URIUtils::RemoveSlashAtEnd(root);
  const std::string away{root + " away"};
  ASSERT_TRUE(XFILE::CFile::Rename(root, away));
  CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  reads.ReadLibrary();
  const bool read{StreamsRead()};
  ASSERT_TRUE(XFILE::CFile::Rename(away, root));
  ASSERT_TRUE(read);
  EXPECT_EQ(1U, reads.LeftUnreachable());
  EXPECT_FALSE(Streams(episodes).HasItems());

  reads.ReadLibrary();
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(0U, reads.LeftUnreachable());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
}

// A file whose source can't be reached is counted once, though the library is listed again while
// the file is read, as it is where a scan is done meanwhile
TEST_F(TestVideoInfoScannerTvShows, AFileLeftUnreadIsCountedOnceThoughTheLibraryIsListedAgain)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  ShowOfAFileOfTwoEpisodes();
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  std::string root{m_root};
  URIUtils::RemoveSlashAtEnd(root);
  const std::string away{root + " away"};
  ASSERT_TRUE(XFILE::CFile::Rename(root, away));
  const bool listedAgain{ListedAgainWhileTheFileWaits()};
  CServiceBroker::GetJobManager()->UnPauseJobs();
  const bool read{StreamsRead()};
  ASSERT_TRUE(XFILE::CFile::Rename(away, root));
  ASSERT_TRUE(listedAgain);
  ASSERT_TRUE(read);
  EXPECT_EQ(1U, CStreamsAfterScan::GetInstance().LeftUnreachable());
}

// A source that couldn't be reached is looked at again as the library is listed again, as it is
// where a scan is done meanwhile, by when the source may be back
TEST_F(TestVideoInfoScannerTvShows, ASourceThatCouldntBeReachedIsLookedAtAgainAsTheLibraryIsListed)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  std::string root{m_root};
  URIUtils::RemoveSlashAtEnd(root);
  const std::string away{root + " away"};
  ASSERT_TRUE(XFILE::CFile::Rename(root, away));
  const bool listedAgain{ListedAgainWhileTheFileWaits()};
  bool firstRead{false};
  bool back{false};
  {
    // Listed again once no scan runs, by when the source is back
    const CScanProbes::CScanning scanning;
    CServiceBroker::GetJobManager()->UnPauseJobs();
    const CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
    for (int i = 0; i < 500 && reads.IsReading(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    firstRead = !reads.IsReading();
    back = XFILE::CFile::Rename(away, root);
  }
  ASSERT_TRUE(back);
  ASSERT_TRUE(listedAgain);
  ASSERT_TRUE(firstRead);
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
  EXPECT_EQ(0U, CStreamsAfterScan::GetInstance().LeftUnreachable());
}

// A folder listed for a file's subtitles is listed again as the library is, as it is where a scan
// is done meanwhile, which may have added a video and its subtitle to the folder
TEST_F(TestVideoInfoScannerTvShows, AFolderIsListedForSubtitlesAgainAsTheLibraryIsListedAgain)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string season{URIUtils::GetDirectory(ShowOfAFileOfTwoEpisodes())};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  // The first file is listed and handed over, held back as pausable jobs are paused
  const auto jobManager{CServiceBroker::GetJobManager()};
  jobManager->PauseJobs();
  CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  reads.ReadLibrary();
  for (int i = 0; i < 500 && !reads.IsReading(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  const bool handedOver{reads.IsReading()};
  bool firstRead{false};
  std::string third;
  {
    // Read, with its folder listed, before a scan adds another video of the folder, with its
    // subtitle: the library is listed again once the scan is done
    const CScanProbes::CScanning scanning;
    jobManager->UnPauseJobs();
    for (int i = 0; i < 500 && reads.IsReading(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    firstRead = !reads.IsReading();
    third = Video(season, "Show S01E03.mkv");
    File(season, "Show S01E03.nfo", "<episodedetails><title>3</title></episodedetails>");
    Subtitle(third);
    Touch(season);
    TestScanner again{m_settings};
    again.Scan(m_root);
    again.ReadLeftStreams();
  }
  ASSERT_TRUE(handedOver);
  ASSERT_TRUE(firstRead);
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(third).GetVideoWidth());
  EXPECT_EQ(1, Streams(third).GetSubtitleStreamCount());
}

// A read probing a file as the reads are stopped, as Kodi logging off stops them, writes nothing,
// as the next profile's library may hold the same file: the file is read the next time
TEST_F(TestVideoInfoScannerTvShows, AReadProbingAsTheReadsAreStoppedWritesNothing)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};

  {
    CProbesHeld held;
    ASSERT_TRUE(held.Held());
    scanner.ReadLeftStreams();
    ASSERT_TRUE(AProbeWaits());
    reads.Stop();
    held.Release();
    ASSERT_TRUE(ReadsDone());
  }
  EXPECT_FALSE(Streams(episodes).HasItems());
  EXPECT_EQ(1U, StreamsLeftToRead().size());

  reads.ReadLibrary();
  ASSERT_TRUE(StreamsRead());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
}

// Stopping the reads, as Kodi logging off does, doesn't wait for a read's write that another
// connection's transaction holds up, as a clean's may for minutes: the write goes into the library
// the file was listed from once that transaction ends
TEST_F(TestVideoInfoScannerTvShows, StoppingTheReadsDoesntWaitForAWriteHeldUpByAnotherConnection)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};

  // The test's connection holds the write lock, as a clean's transaction does
  const auto start{std::chrono::steady_clock::now()};
  ASSERT_TRUE(m_db.BeginTransaction());
  scanner.ReadLeftStreams();
  bool waited{false};
  const auto end{start + std::chrono::seconds{5}};
  while (!(waited = m_db.OthersWaitedSince(start)) && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  auto stopped{std::async(std::launch::async, [&reads] { reads.Stop(); })};
  const bool stoppedWhileHeld{stopped.wait_for(std::chrono::seconds{2}) ==
                              std::future_status::ready};
  ASSERT_TRUE(m_db.CommitTransaction());
  stopped.get();

  ASSERT_TRUE(waited);
  EXPECT_TRUE(stoppedWhileHeld);
  ASSERT_TRUE(ReadsDone());
  EXPECT_EQ(320, Streams(episodes).GetVideoWidth());
}

// Streams another writer stores while the file is probed, as a refresh from an nfo giving them does,
// are kept rather than replaced by those probed
TEST_F(TestVideoInfoScannerTvShows, StreamsStoredWhileAFileIsProbedAreKept)
{
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  const std::vector<StreamsToRead> files{StreamsLeftToRead()};
  ASSERT_EQ(1U, files.size());

  std::future<bool> written;
  {
    CProbesHeld held;
    ASSERT_TRUE(held.Held());
    written =
        std::async(std::launch::async, [&files] { return CStreamsAfterScan::Read(files[0]); });
    ASSERT_TRUE(AProbeWaits());
    CStreamDetails nfo;
    auto* video{new CStreamDetailVideo()};
    video->m_iWidth = 1920;
    video->m_iHeight = 1080;
    nfo.AddStream(video);
    ASSERT_TRUE(m_db.SetStreamDetailsForFile(nfo, episodes));
  }
  EXPECT_FALSE(written.get());
  EXPECT_EQ(1920, Streams(episodes).GetVideoWidth());
}

// The library is read for streams only where the scans leave them to once they are done, and a
// video's file is to be probed at all
TEST_F(TestVideoInfoScannerTvShows, NoStreamsAreReadWithoutBothSettings)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  ASSERT_EQ(1U, StreamsLeftToRead().size());
  CStreamsAfterScan& reads{CStreamsAfterScan::GetInstance()};
  const auto advanced{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

  advanced->m_bVideoLibraryExtractStreamDetailsAfterScrape = false;
  reads.ReadLibrary();
  EXPECT_TRUE(reads.IsIdle());

  advanced->m_bVideoLibraryExtractStreamDetailsAfterScrape = true;
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, false);
  reads.ReadLibrary();
  EXPECT_TRUE(reads.IsIdle());
  EXPECT_FALSE(Streams(episodes).HasItems());
}

// The library is listed by the settings loaded as it is listed, as another profile loaded without
// logging off, which the last one's reads carry on into, has its own: one that doesn't leave the
// streams to once its scans are done has none read
TEST_F(TestVideoInfoScannerTvShows, NoStreamsAreListedWhereTheSettingsLoadedDontReadThem)
{
  UseTextureCache();
  Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  ReadStreamsAfterScrape();
  const std::string episodes{ShowOfAFileOfTwoEpisodes()};
  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  {
    // The reads are asked for, and listed once no scan runs, by when the setting is off
    const CScanProbes::CScanning scanning;
    scanner.ReadLeftStreams();
    CServiceBroker::GetSettingsComponent()
        ->GetAdvancedSettings()
        ->m_bVideoLibraryExtractStreamDetailsAfterScrape = false;
  }
  ASSERT_TRUE(StreamsRead());
  EXPECT_FALSE(Streams(episodes).HasItems());
  EXPECT_EQ(1U, StreamsLeftToRead().size());
}

// A thumb made from a frame of the video is held back until the scan is done where frames are
// extracted after the scrape
TEST_F(TestVideoInfoScannerTvShows, AThumbMadeFromAFrameIsCachedOnceTheScanIsDone)
{
  UseTextureCache();
  // What is queued stays queued while the texture cache's jobs are paused
  CServiceBroker::GetJobManager()->PauseJobs();
  const auto advanced{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const bool framesAfterScrape{advanced->m_bVideoLibraryExtractFramesAfterScrape};
  const int timing{Settings()->GetInt(CSettings::SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING)};
  // In the background, after the scrape
  Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING, 1);
  advanced->m_bVideoLibraryExtractFramesAfterScrape = true;
  const auto textureCache{CServiceBroker::GetTextureCache()};
  {
    const KODI::ART::Artwork thumb{
        {"thumb", CVideoThumbLoader::GetEmbeddedThumbURL(CFileItem{"/videos/frame.mkv", false})}};
    CVideoInfoScannerArt art;
    art.Cache(thumb);
    EXPECT_FALSE(textureCache->IsCaching());
    art.FlushDeferred();
    EXPECT_TRUE(textureCache->IsCaching());
  }
  advanced->m_bVideoLibraryExtractFramesAfterScrape = framesAfterScrape;
  Settings()->SetInt(CSettings::SETTING_VIDEOLIBRARY_ARTRETRIEVALTIMING, timing);
  // Done before the test's texture cache goes, which a job still running would use
  CServiceBroker::GetJobManager()->UnPauseJobs();
  for (int i = 0; i < 1000 && textureCache->IsCaching(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_FALSE(textureCache->IsCaching());
}

// Where a listing gives each folder its own time, as an NFS listing does, a season's time is the one
// its show's listing gave, read before the season is listed
TEST_F(TestVideoInfoScannerTvShows, ASeasonsTimeIsItsShowListingsOnlyWhereThatIsItsOwn)
{
  const std::string show{Show("Show")};
  const std::string season{Folder(show, "Season 1")};
  Episode(season, "Show S01E01.mkv");
  Settle(season);
  const std::optional<int64_t> listed{TestScanner::ReadModifiedTime(season)};
  ASSERT_TRUE(listed);

  HookedScanner scanner{m_settings};
  scanner.listedTimeIsOwn = [](const std::string&) { return true; };
  ASSERT_TRUE(scanner.Snapshot(show));
  // The season moves on once its show is listed
  Touch(season);
  ASSERT_NE(listed, TestScanner::ReadModifiedTime(season));

  EXPECT_EQ(listed, scanner.FolderTime(season));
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

// Below the rip's BDMV folder only its index and movie object are listed, and each was the episode
TEST_F(TestVideoInfoScannerTvShows, AnAvchdRipOfAnEpisodeIsOneEpisode)
{
  const std::string show{Show("Show")};
  const std::string index{AvchdRip(Folder(show, "Show.S01E01"))};

  TestScanner scanner{m_settings};
  CFileItem item{show, true};
  EPISODELIST episodes;
  EXPECT_EQ(TestScanner::EpisodeResult::FOUND_EPISODES,
            scanner.EnumerateSeriesFolder(&item, episodes));

  ASSERT_EQ(1U, episodes.size());
  EXPECT_EQ(1, episodes[0].iSeason);
  EXPECT_EQ(1, episodes[0].iEpisode);
  EXPECT_EQ(index, episodes[0].strPath);
}

// A disc put in a disc structure folder already there changes the time of that folder only
TEST_F(TestVideoInfoScannerTvShows, ADiscPutInADiscFolderOfAScannedShowIsFound)
{
  const std::string show{Show("Show")};
  Episode(show, "Show S01E01.mkv");
  const std::string rip{Folder(show, "Show.S01E02")};
  const std::string bdmv{Folder(rip, "BDMV")};
  Settle(rip);
  Scan();
  ASSERT_TRUE(Record(rip));

  const std::string index{BlurayRip(rip)};
  Touch(bdmv);
  TestScanner scanner{m_settings};
  CFileItem item{show, true};
  EPISODELIST episodes;
  ASSERT_EQ(TestScanner::EpisodeResult::FOUND_EPISODES,
            scanner.EnumerateSeriesFolder(&item, episodes));

  EXPECT_NE(episodes.end(), std::ranges::find(episodes, index, &EPISODE::strPath));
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

// Each show's actors folder is listed once for all its episodes, and kept apart from another show's
TEST_F(TestVideoInfoScannerTvShows, EachShowsCastAndGuestsHaveTheThumbsInItsActorsFolder)
{
  UseTextureCache();
  std::map<std::string, std::string> thumbs;
  for (const std::string name : {"A", "B"})
  {
    const std::string show{Folder(m_root, "Show " + name)};
    File(show, "tvshow.nfo",
         "<tvshow><title>Show " + name + "</title><actor><name>Star " + name +
             "</name></actor></tvshow>");
    const std::string actors{Folder(show, ".actors")};
    thumbs["Star " + name] = File(actors, "Star_" + name + ".jpg");
    thumbs["Guest " + name] = File(actors, "Guest_" + name + ".jpg");
    const std::string season{Folder(show, "Season 1")};
    for (int episode = 1; episode <= 2; ++episode)
    {
      const std::string file{"Show " + name + " S01E0" + std::to_string(episode) + ".mkv"};
      File(season, URIUtils::ReplaceExtension(file, ".nfo"),
           "<episodedetails><title>" + file + "</title><actor><name>Guest " + name +
               "</name></actor></episodedetails>");
      File(season, file);
    }
  }

  Scan();

  for (const auto& [actor, thumb] : thumbs)
  {
    EXPECT_EQ(thumb, m_db.GetSingleValue(m_db.PrepareSQL(
                         "SELECT url FROM art JOIN actor ON art.media_id = actor.actor_id WHERE "
                         "art.media_type = 'actor' AND art.type = 'thumb' AND actor.name = '%s'",
                         actor.c_str())))
        << actor;
  }
}

// TV shows looked up with a scraper

TEST_F(TestVideoInfoScannerTvShows, AShowWhoseDetailsFailedIsLookedUpAgain)
{
  UseTestScraper();
  DetailsFail("Show");
  const std::string episode{Episode(Folder(Folder(m_root, "Show"), "Season 1"), "Show S01E01.mkv")};
  CEventLog* eventLog{CServiceBroker::GetEventLog()};
  ASSERT_NE(nullptr, eventLog);
  const size_t warnings{eventLog->Get(EventLevel::Warning).size()};
  const auto summary{Scan()};
  ASSERT_EQ(0, CountShows());
  EXPECT_EQ(0, CountEpisodes());
  ASSERT_EQ(1u, summary.failed.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::TV_SHOW, summary.failed[0].type);
  EXPECT_TRUE(summary.notFound.empty());
  EXPECT_EQ(warnings + 1, eventLog->Get(EventLevel::Warning).size());

  Details("Show", "<details><title>Show</title></details>");
  Scan();

  EXPECT_EQ(1, CountShows());
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

// A show is looked up ahead of its turn, so a search that failed is reported as it is added
TEST_F(TestVideoInfoScannerTvShows, AShowWhoseSearchFailedIsLookedUpAgain)
{
  UseTestScraper();
  SearchFails("Show");
  const std::string episode{Episode(Folder(Folder(m_root, "Show"), "Season 1"), "Show S01E01.mkv")};
  const auto summary{Scan()};
  ASSERT_EQ(0, CountShows());
  ASSERT_EQ(1u, summary.failed.size());
  EXPECT_EQ(TestScanner::ScanSummary::Type::TV_SHOW, summary.failed[0].type);
  EXPECT_TRUE(summary.notFound.empty());

  Found("Show");
  Details("Show", "<details><title>Show</title></details>");
  Scan();

  EXPECT_EQ(1, CountShows());
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

TEST_F(TestVideoInfoScannerTvShows, TheShowsOfASourceAreEachAddedWithTheirDetails)
{
  UseTestScraper();
  const std::vector<std::string> names{"Alpha", "Bravo", "Charlie", "Delta", "Echo", "Foxtrot"};
  std::vector<std::string> episodes;
  for (const std::string& name : names)
  {
    Found(name);
    Details(name, "<details><title>Title of " + name + "</title></details>");
    episodes.push_back(Episode(Folder(Folder(m_root, name), "Season 1"), name + " S01E01.mkv"));
  }

  Scan();

  ASSERT_EQ(6, CountShows());
  int previous{0};
  for (const std::string& name : names)
  {
    const int idShow{m_db.GetTvShowId(URIUtils::AddFileToFolder(m_root, name + "/"))};
    EXPECT_GT(idShow, previous) << name;
    previous = idShow;
    CVideoInfoTag show;
    ASSERT_TRUE(m_db.GetTvShowInfo("", show, idShow)) << name;
    EXPECT_EQ("Title of " + name, show.m_strTitle);
  }
  for (const std::string& episode : episodes)
    EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0) << episode;
}

#ifdef HAVE_LIBBLURAY
// The discs of a show new to the scan are read ahead of its turn, in the order its episodes are
// found when it comes
TEST_F(TestVideoInfoScannerTvShows, TheDiscsOfAShowAreReadAheadInTheOrderItsEpisodesAreFound)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string second{File(Folder(show, "Season 2"), "B S02E01.iso")};
  const std::string first{File(Folder(show, "Season 1"), "A S01E01E02.iso")};
  File(Folder(show, "Season 1"), "Show S01E03.mkv");
  const std::string third{BlurayRip(Folder(show, "Show.S02E02"))};

  TestScanner scanner{m_settings};
  const std::vector<std::string> discs{scanner.ShowDiscs(show)};
  CFileItem item{show, true};
  EPISODELIST episodes;
  ASSERT_EQ(TestScanner::EpisodeResult::FOUND_EPISODES,
            scanner.EnumerateSeriesFolder(&item, episodes));

  // The discs among the files the episodes are found on
  std::vector<std::string> found;
  for (const EPISODE& episode : episodes)
  {
    if (!episode.strPath.ends_with(".mkv") && (found.empty() || found.back() != episode.strPath))
      found.push_back(episode.strPath);
  }
  ASSERT_EQ((std::vector<std::string>{first, second, third}), found);
  EXPECT_EQ(found, discs);
}
#endif

// A show looked up ahead has its discs read while it is added, and the next show's while its
// episodes are. Each disc's episodes are still added, whether or not it could be read.
TEST_F(TestVideoInfoScannerTvShows, TheEpisodesOnTheDiscsOfShowsLookedUpAheadAreEachAdded)
{
  UseTestScraper();
  const std::vector<std::string> names{"Alpha", "Bravo", "Charlie"};
  std::vector<std::string> discs;
  for (const std::string& name : names)
  {
    Found(name);
    Details(name, "<details><title>" + name + "</title></details>");
    const std::string season{Folder(Folder(m_root, name), "Season 1")};
    discs.push_back(Episode(season, name + " S01E01E02.iso"));
    discs.push_back(Episode(season, name + " S01E03.iso"));
  }

  Scan();

  ASSERT_EQ(3, CountShows());
  for (size_t i = 0; i < discs.size(); i += 2)
  {
    EXPECT_GT(m_db.GetEpisodeId(discs[i], 1, 1), 0) << discs[i];
    EXPECT_GT(m_db.GetEpisodeId(discs[i], 2, 1), 0) << discs[i];
    EXPECT_GT(m_db.GetEpisodeId(discs[i + 1], 3, 1), 0) << discs[i + 1];
  }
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
  UseTestScraper();
  Found("Show");
  Details("Show", "<details><title>Show</title></details>");
  const std::string show{Folder(m_root, "Show")};
  const std::string episode{Episode(Folder(show, "Season 1"), "Show S01E01.mkv")};
  Scan();
  const int idEpisode{m_db.GetEpisodeId(episode, 1, 1)};
  ASSERT_GT(idEpisode, 0);
  const std::optional<FolderRecord> record{Record(show)};
  ASSERT_TRUE(record);

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idEpisode));
  TestRefreshingJob refresh{std::make_shared<CFileItem>(tag), true, false};
  ASSERT_TRUE(refresh.Work(m_db));

  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
  const std::optional<FolderRecord> again{Record(show)};
  ASSERT_TRUE(again);
  EXPECT_EQ(record->Format(), again->Format());
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeWithAnNfoIsAddedWhenTheEpisodeGuideFails)
{
  UseTestScraper();
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide>guide</episodeguide></tvshow>");
  Page("guide", "<error/>");
  const std::string season{Folder(show, "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  Scan();
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  ASSERT_EQ(1, CountEpisodes());

  Page("guide", "<episodeguide><episode><title>First</title><url>first</url>"
                "<epnum>1</epnum><season>1</season></episode></episodeguide>");
  Page("first", "<details><title>First</title></details>");
  Scan();

  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}

TEST_F(TestVideoInfoScannerTvShows, AnEpisodeWhoseDetailsFailedIsLookedUpAgain)
{
  UseTestScraper();
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide>guide</episodeguide></tvshow>");
  Page("guide", "<episodeguide><episode><title>First</title><url>first</url>"
                "<epnum>1</epnum><season>1</season></episode></episodeguide>");
  Page("first", "<error/>");
  const std::string season{Folder(show, "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{Episode(season, "Show S01E02.mkv")};
  Scan();
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  ASSERT_EQ(1, CountEpisodes());

  Page("first", "<details><title>First</title></details>");
  Scan();

  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_EQ(2, CountEpisodes());
}

// The episodes of a show are looked up alongside each other, and each is added with its own details
TEST_F(TestVideoInfoScannerTvShows, TheEpisodesOfAShowAreEachAddedWithTheirDetails)
{
  UseTestScraper();
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide>guide</episodeguide></tvshow>");
  const std::string season{Folder(show, "Season 1")};
  std::string guide{"<episodeguide>"};
  std::vector<std::string> files;
  constexpr int episodes{8};
  for (int episode = 1; episode <= episodes; ++episode)
  {
    const std::string name{"episode" + std::to_string(episode)};
    guide += "<episode><title>" + name + "</title><url>" + name + "</url><epnum>" +
             std::to_string(episode) + "</epnum><season>1</season></episode>";
    Page(name, "<details><title>Title " + std::to_string(episode) + "</title></details>");
    files.emplace_back(File(season, "Show S01E0" + std::to_string(episode) + ".mkv"));
  }
  Page("guide", guide + "</episodeguide>");

  Scan();

  ASSERT_EQ(episodes, CountEpisodes());
  for (int episode = 1; episode <= episodes; ++episode)
  {
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetEpisodeInfo(files[episode - 1], tag,
                                    m_db.GetEpisodeId(files[episode - 1], episode, 1)));
    EXPECT_EQ("Title " + std::to_string(episode), tag.m_strTitle);
  }
}

// A show's episodes are looked up in the episode guide stored when it was added, which only the
// scraper that added it understands
TEST_F(TestVideoInfoScannerTvShows, AnExistingShowKeepsItsScraperWhenItsNfoNamesAnother)
{
  UseTestScraper();
  InstallOtherScraper();
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide>guide</episodeguide></tvshow>");
  Page("guide", "<episodeguide>"
                "<episode><title>First</title><url>first</url><epnum>1</epnum><season>1</season>"
                "</episode>"
                "<episode><title>Second</title><url>second</url><epnum>2</epnum><season>1</season>"
                "</episode>"
                "</episodeguide>");
  Page("first", "<details><title>First</title></details>");
  Page("second", "<details><title>Second</title></details>");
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

namespace
{
constexpr const char* PYTHON_SCRAPER_ID = "metadata.test.videoinfoscanner.python";

constexpr const char* PYTHON_SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.test.videoinfoscanner.python" name="Test python scraper" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies" library="scraper.py"/>
  <extension point="xbmc.addon.metadata">
    <reuselanguageinvoker>true</reuselanguageinvoker>
    <platform>all</platform>
  </extension>
</addon>)";

//! What the runs of the python scraper share: how many have started, the threads they ran on, and
//! whether they may end
struct SPythonRuns
{
  std::mutex lock;
  std::condition_variable changed;
  int started{0};
  std::vector<int> threads;
  bool end{false};
  //! The options each run was given, as "?action=find&title=..."
  std::vector<std::string> calls;
  //! How a run answers once it may end, with its handle and its call's options; else it finds
  //! nothing
  std::function<void(int, const CURL&)> answer;
};

/*!
 \brief Stands in for the python interpreter running a scraper whose every call waits on a server
 that doesn't answer, as a blocking socket read does: the call ends, finding nothing, only once the
 test lets it
 */
class CBlockingInvoker : public ILanguageInvoker
{
public:
  CBlockingInvoker(ILanguageInvocationHandler* handler, SPythonRuns& runs)
    : ILanguageInvoker(handler),
      m_runs(runs)
  {
  }

protected:
  bool execute(const std::string& script, const std::vector<std::string>& arguments) override
  {
    setState(InvokerStateRunning);
    // As a plugin is run: its url, handle and options
    const int handle{std::stoi(arguments[1])};
    const std::string url{arguments[0] + (arguments.size() > 2 ? arguments[2] : std::string{})};
    std::function<void(int, const CURL&)> answer;
    {
      std::unique_lock lock(m_runs.lock);
      ++m_runs.started;
      m_runs.calls.push_back(url);
      if (std::ranges::find(m_runs.threads, GetId()) == m_runs.threads.end())
        m_runs.threads.push_back(GetId());
      m_runs.changed.notify_all();
      m_runs.changed.wait_for(lock, std::chrono::seconds{30}, [this] { return m_runs.end; });
      answer = m_runs.answer;
    }
    if (answer)
      answer(handle, CURL{url});
    else
      XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
    setState(InvokerStateScriptDone);
    return true;
  }

  bool stop(bool abort) override { return true; }

private:
  SPythonRuns& m_runs;
};

class CBlockingHandler : public ILanguageInvocationHandler
{
public:
  std::shared_ptr<ILanguageInvoker> CreateInvoker() override
  {
    return std::make_shared<CBlockingInvoker>(this, m_runs);
  }

  SPythonRuns m_runs;
};

//! A movie source looked up with a python scraper, whose scripts a stand-in runs
class TestVideoInfoScannerPython : public TestVideoInfoScanner
{
protected:
  void SetUp() override
  {
    TestVideoInfoScanner::SetUp();
    // Python itself isn't run by the tests, so its scripts can be run by the stand-in
    if (Scripts().HasLanguageInvoker("scraper.py"))
      GTEST_SKIP() << "python scripts are run by python";
    Scripts().RegisterLanguageInvocationHandler(&m_handler, ".py");
    m_registered = true;

    const std::string addons{CSpecialProtocol::TranslatePath("special://home/addons/")};
    static_cast<void>(XFILE::CDirectory::Create(addons));
    m_pythonScraper = Folder(addons, PYTHON_SCRAPER_ID);
    File(m_pythonScraper, "addon.xml", PYTHON_SCRAPER_ADDON);
    File(m_pythonScraper, "scraper.py");
    ASSERT_TRUE(CServiceBroker::GetAddonMgr().FindAddon(PYTHON_SCRAPER_ID, ADDON::ORIGIN_SYSTEM,
                                                        ADDON::CAddonVersion{"1.0.0"}));
    ASSERT_TRUE(m_db.ExecuteQuery(
        m_db.PrepareSQL("UPDATE path SET strScraper='%s', strSettings='' WHERE idPath=%i",
                        PYTHON_SCRAPER_ID, m_db.GetPathId(m_root))));
  }

  void TearDown() override
  {
    if (m_registered)
    {
      LetRunsEnd();
      // The threads kept to run the scraper again go once another script is run
      static_cast<void>(Scripts().GetReusablePluginHandle("another.py"));
      std::vector<int> threads;
      {
        std::unique_lock lock(m_handler.m_runs.lock);
        threads = m_handler.m_runs.threads;
      }
      const auto end{std::chrono::steady_clock::now() + std::chrono::seconds{5}};
      for (const int id : threads)
      {
        while (Scripts().IsRunning(id) && std::chrono::steady_clock::now() < end)
          std::this_thread::sleep_for(std::chrono::milliseconds{1});
        EXPECT_FALSE(Scripts().IsRunning(id));
      }
      Scripts().UnregisterLanguageInvocationHandler(&m_handler);
      CServiceBroker::GetAddonMgr().UnloadAddon(PYTHON_SCRAPER_ID);
      XFILE::CDirectory::RemoveRecursive(m_pythonScraper);
    }
    TestVideoInfoScanner::TearDown();
  }

  static CScriptInvocationManager& Scripts() { return CScriptInvocationManager::GetInstance(); }

  bool RunsStarted(int count)
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    return m_handler.m_runs.changed.wait_for(lock, std::chrono::seconds{5}, [this, count]
                                             { return m_handler.m_runs.started >= count; });
  }

  void LetRunsEnd()
  {
    {
      std::unique_lock lock(m_handler.m_runs.lock);
      m_handler.m_runs.end = true;
    }
    m_handler.m_runs.changed.notify_all();
  }

  //! Has the scraper's runs answer with \p answer, and lets them end
  void AnswerWith(std::function<void(int, const CURL&)> answer)
  {
    {
      std::unique_lock lock(m_handler.m_runs.lock);
      m_handler.m_runs.answer = std::move(answer);
    }
    LetRunsEnd();
  }

  //! How many of the scraper's calls hold each of \p parts
  size_t Calls(const std::vector<std::string>& parts)
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    return std::ranges::count_if(m_handler.m_runs.calls,
                                 [&parts](const std::string& call)
                                 {
                                   return std::ranges::all_of(
                                       parts, [&call](const std::string& part)
                                       { return call.find(part) != std::string::npos; });
                                 });
  }

  //! The seasons each episode list was asked for, in the order asked: empty for all
  std::vector<std::string> ListedSeasons()
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    std::vector<std::string> seasons;
    for (const std::string& call : m_handler.m_runs.calls)
    {
      if (const CURL url{call}; url.GetOption("action") == "getepisodelist")
        seasons.push_back(url.GetOption("seasons"));
    }
    return seasons;
  }

  //! The actions of the scraper's calls, in the order made
  std::vector<std::string> Actions()
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    std::vector<std::string> actions;
    for (const std::string& call : m_handler.m_runs.calls)
      actions.push_back(CURL{call}.GetOption("action"));
    return actions;
  }

  /*!
   \brief Refreshes \p video, as the refresh job does: on its own, given \p url where it isn't null
   \return whether the scan found something
   */
  static bool Refresh(TestScanner& scanner,
                      const std::string& video,
                      ADDON::ContentType content,
                      CScraperUrl* url = nullptr)
  {
    CFileItemList items;
    const bool folder{URIUtils::HasSlashAtEnd(video)};
    items.SetPath(URIUtils::GetParentPath(video));
    items.Add(std::make_shared<CFileItem>(video, folder));
    return scanner.RetrieveVideoInfo(items, false, content, true, url);
  }

  //! Has a scan know identifiers of TMDb, as one in a video's name is, while it lives
  class CKnownIdentifiers
  {
  public:
    CKnownIdentifiers() { Sources() = {"tmdb", "imdb"}; }
    ~CKnownIdentifiers() { Sources() = m_previous; }
    CKnownIdentifiers(const CKnownIdentifiers&) = delete;
    CKnownIdentifiers& operator=(const CKnownIdentifiers&) = delete;

  private:
    static std::unordered_set<std::string>& Sources()
    {
      return CServiceBroker::GetSettingsComponent()
          ->GetAdvancedSettings()
          ->m_videoScannerMetadataSources;
    }
    const std::unordered_set<std::string> m_previous{Sources()};
  };

  CBlockingHandler m_handler;
  bool m_registered{false};
  std::string m_pythonScraper;
};

constexpr const char* PYTHON_SHOW_SCRAPER_ID = "metadata.test.videoinfoscanner.python.tvshows";

constexpr const char* PYTHON_SHOW_SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.test.videoinfoscanner.python.tvshows" name="Test python show scraper"
       version="1.0.0" provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.tvshows" library="scraper.py"/>
  <extension point="xbmc.addon.metadata">
    <reuselanguageinvoker>true</reuselanguageinvoker>
    <platform>all</platform>
  </extension>
</addon>)";

/*!
 \brief Answers as a tv show scraper: a search finds the show, whose guide lists episodes 1 and 2
 of season 1 and episode 1 of season 2. Asked for the episodes' details with the list, it gives the
 first's there, marked complete; the others' are given only when asked for on their own. It has no
 art to give.
 */
void AnswerAsAShowScraper(int handle, const CURL& call)
{
  const std::string action{call.GetOption("action")};
  if (action == "find")
  {
    CFileItem show{"show", false};
    show.SetLabel("Show");
    XFILE::CPluginDirectory::AddItem(handle, &show, 1);
    XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
  }
  else if (action == "getdetails")
  {
    CFileItem show{"show", false};
    show.GetVideoInfoTag()->SetTitle("Show");
    show.GetVideoInfoTag()->SetUniqueID("1", "tmdb", true);
    show.GetVideoInfoTag()->SetEpisodeGuide("guide");
    XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &show);
  }
  else if (action == "getepisodelist")
  {
    for (const auto& [path, season, number] :
         {std::tuple{"first", 1, 1}, std::tuple{"second", 1, 2}, std::tuple{"third", 2, 1}})
    {
      CFileItem episode{path, false};
      CVideoInfoTag& tag{*episode.GetVideoInfoTag()};
      tag.m_iSeason = season;
      tag.m_iEpisode = number;
      tag.SetTitle(path);
      if (episode.GetPath() == "first" && call.GetOption("complete") == "1")
      {
        tag.SetPlot("Listed with the episodes");
        episode.SetProperty("video.complete", true);
      }
      XFILE::CPluginDirectory::AddItem(handle, &episode, 3);
    }
    XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
  }
  else if (action == "getepisodedetails")
  {
    CFileItem episode{call.GetOption("url"), false};
    episode.GetVideoInfoTag()->SetTitle(call.GetOption("url"));
    episode.GetVideoInfoTag()->SetPlot("Asked for on its own");
    XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &episode);
  }
  else
    XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
}

//! A tv show source looked up with a python scraper, whose scripts a stand-in runs
class TestVideoInfoScannerPythonShows : public TestVideoInfoScannerPython
{
protected:
  void SetUp() override
  {
    TestVideoInfoScannerPython::SetUp();
    if (IsSkipped())
      return;

    const std::string addons{CSpecialProtocol::TranslatePath("special://home/addons/")};
    m_showScraper = Folder(addons, PYTHON_SHOW_SCRAPER_ID);
    File(m_showScraper, "addon.xml", PYTHON_SHOW_SCRAPER_ADDON);
    File(m_showScraper, "scraper.py");
    ASSERT_TRUE(CServiceBroker::GetAddonMgr().FindAddon(
        PYTHON_SHOW_SCRAPER_ID, ADDON::ORIGIN_SYSTEM, ADDON::CAddonVersion{"1.0.0"}));
    // Each of the source's folders holds a show
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='tvshows', strScraper='%s', strSettings='', useFolderNames=0, "
        "scanRecursive=0 WHERE idPath=%i",
        PYTHON_SHOW_SCRAPER_ID, m_db.GetPathId(m_root))));
    // An episode is given a thumbnail generated from the video, which a test has no use for
    Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, false);
    // A show's season art is cached as it is written
    m_previousJobManager = CServiceBroker::GetJobManager();
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
    CServiceBroker::RegisterTextureCache(std::make_shared<CTextureCache>());
    m_textureCache = true;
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
    if (!m_showScraper.empty())
    {
      Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, m_extractThumb);
      CServiceBroker::GetAddonMgr().UnloadAddon(PYTHON_SHOW_SCRAPER_ID);
      XFILE::CDirectory::RemoveRecursive(m_showScraper);
    }
    if (!m_otherShowScraper.empty())
    {
      CServiceBroker::GetAddonMgr().UnloadAddon(std::string{PYTHON_SHOW_SCRAPER_ID} + ".other");
      XFILE::CDirectory::RemoveRecursive(m_otherShowScraper);
    }
    TestVideoInfoScannerPython::TearDown();
  }

  static std::shared_ptr<CSettings> Settings()
  {
    return CServiceBroker::GetSettingsComponent()->GetSettings();
  }

  //! Waits, for a while, for a call of the scraper's that holds each of \p parts
  bool WaitForCall(const std::vector<std::string>& parts)
  {
    const auto end{std::chrono::steady_clock::now() + std::chrono::seconds{5}};
    while (Calls(parts) == 0)
    {
      if (std::chrono::steady_clock::now() >= end)
        return false;
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
  }

  //! A second scraper of shows, answered as the first is
  ADDON::ScraperPtr InstallOtherShowScraper()
  {
    const std::string id{std::string{PYTHON_SHOW_SCRAPER_ID} + ".other"};
    std::string addonXml{PYTHON_SHOW_SCRAPER_ADDON};
    StringUtils::Replace(addonXml, "\"" + std::string{PYTHON_SHOW_SCRAPER_ID} + "\"",
                         "\"" + id + "\"");
    m_otherShowScraper = Folder(CSpecialProtocol::TranslatePath("special://home/addons/"), id);
    File(m_otherShowScraper, "addon.xml", addonXml);
    File(m_otherShowScraper, "scraper.py");
    ADDON::AddonPtr addon;
    if (!CServiceBroker::GetAddonMgr().FindAddon(id, ADDON::ORIGIN_SYSTEM,
                                                 ADDON::CAddonVersion{"1.0.0"}) ||
        !CServiceBroker::GetAddonMgr().GetAddon(id, addon, ADDON::OnlyEnabled::CHOICE_YES))
      return nullptr;
    const auto scraper{std::dynamic_pointer_cast<ADDON::CScraper>(addon)};
    if (scraper)
      scraper->SetPathSettings(ADDON::ContentType::TVSHOWS, "");
    return scraper;
  }

  //! Three shows of an episode each, looked up with \p scraper
  template<typename Scraper>
  void AddThreeShows(Scraper& scraper)
  {
    for (const std::string name : {"Alpha", "Bravo", "Charlie"})
      File(Folder(Folder(m_root, name), "Season 1"), "Episode S01E01.mkv");
    {
      std::unique_lock lock(m_handler.m_runs.lock);
      m_handler.m_runs.answer = std::ref(scraper);
    }
    LetRunsEnd();
  }

  //! Has a scan of those shows call \p then as the first is listed to be added, once the two after it
  //! have been searched for and wait for it
  void OnceTwoShowsWait(HookedScanner& scanner, std::function<void()> then)
  {
    scanner.beforeListing = [this, scan = std::this_thread::get_id(), then = std::move(then),
                             done = false](const std::string& path) mutable
    {
      if (done || std::this_thread::get_id() != scan || path.find("Alpha") == std::string::npos ||
          Calls({"action=getdetails"}) == 0)
        return true;
      done = true;
      EXPECT_TRUE(WaitForCall({"action=find", "Charlie"}));
      // From its answer on to where it waits
      std::this_thread::sleep_for(std::chrono::milliseconds{100});
      then();
      return true;
    };
  }

  const bool m_extractThumb{Settings()->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB)};
  std::string m_showScraper;
  std::string m_otherShowScraper;
  bool m_textureCache{false};
  std::shared_ptr<CJobManager> m_previousJobManager;
};
} // namespace

// A python scraper's call can't be cancelled, and the stop of a scan can't interrupt a socket read
// the script waits in. The scan stops waiting for it instead.
TEST_F(TestVideoInfoScannerPython, AStoppedScanStopsWaitingForAScrapersCall)
{
  // Searched for one at a time: one is being searched for, and the other waits its turn
  File(m_root, "Alpha (2001).mkv");
  File(m_root, "Beta (2002).mkv");
  TestScanner scanner{m_settings};
  std::future<void> scan{
      std::async(std::launch::async, [this, &scanner] { scanner.Scan(m_root); })};
  const bool searching{RunsStarted(1)};

  scanner.Stop();
  const bool stopped{scan.wait_for(std::chrono::seconds{10}) == std::future_status::ready};
  LetRunsEnd();
  scan.wait();

  EXPECT_TRUE(searching);
  EXPECT_TRUE(stopped);
  EXPECT_EQ(0, CountMovies());
}

// A music video, looked up on the scan's own thread, whose details call ends in failure as the scan
// is stopped isn't a failed look-up
TEST_F(TestVideoInfoScannerPython, AVideoWhoseCallAStopEndsIsNoFailedLookUp)
{
  const std::string id{"metadata.test.videoinfoscanner.python.musicvideos"};
  struct SAddon
  {
    std::string id;
    std::string folder;
    ~SAddon()
    {
      CServiceBroker::GetAddonMgr().UnloadAddon(id);
      XFILE::CDirectory::RemoveRecursive(folder);
    }
  } const addon{id, Folder(CSpecialProtocol::TranslatePath("special://home/addons/"), id)};
  File(addon.folder, "addon.xml", R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.test.videoinfoscanner.python.musicvideos" name="Test" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.musicvideos" library="scraper.py"/>
  <extension point="xbmc.addon.metadata">
    <reuselanguageinvoker>true</reuselanguageinvoker>
    <platform>all</platform>
  </extension>
</addon>)");
  File(addon.folder, "scraper.py");
  ASSERT_TRUE(CServiceBroker::GetAddonMgr().FindAddon(id, ADDON::ORIGIN_SYSTEM,
                                                      ADDON::CAddonVersion{"1.0.0"}));
  ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
      "UPDATE path SET strContent='musicvideos', strScraper='%s', strSettings='' WHERE idPath=%i",
      id.c_str(), m_db.GetPathId(m_root))));
  File(m_root, "Artist - Song.mkv");
  // Shared, as the details call may end after the test
  struct SDetails
  {
    std::mutex lock;
    std::condition_variable changed;
    bool asked{false};
    bool answer{false};
  };
  const auto details{std::make_shared<SDetails>()};
  {
    std::unique_lock guard(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [details](int handle, const CURL& call)
    {
      if (call.GetOption("action") == "find")
      {
        CFileItem video{"song", false};
        video.SetLabel("Song");
        XFILE::CPluginDirectory::AddItem(handle, &video, 1);
        XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
        return;
      }
      std::unique_lock asking(details->lock);
      details->asked = true;
      details->changed.notify_all();
      details->changed.wait_for(asking, std::chrono::seconds{30},
                                [&details] { return details->answer; });
      XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
    };
  }
  LetRunsEnd();
  TestScanner scanner{m_settings};
  std::future<void> scan{
      std::async(std::launch::async, [this, &scanner] { scanner.Scan(m_root); })};
  bool detailsAsked{false};
  {
    std::unique_lock guard(details->lock);
    detailsAsked = details->changed.wait_for(guard, std::chrono::seconds{10},
                                             [&details] { return details->asked; });
  }

  scanner.Stop();
  // The call is given up as the scan stops, before it is answered
  const bool stopped{scan.wait_for(std::chrono::seconds{10}) == std::future_status::ready};
  {
    std::unique_lock guard(details->lock);
    details->answer = true;
  }
  details->changed.notify_all();
  scan.wait();

  ASSERT_TRUE(detailsAsked);
  EXPECT_TRUE(stopped);
  EXPECT_TRUE(scanner.Summary().failed.empty());
}

// A scan reads the settings of a folder's scraper as it lists the folder, while a look-up's call to
// the scraper runs: reading them doesn't wait for the call to end
TEST_F(TestVideoInfoScannerPython, AScrapersSettingsAreReadWhileItMakesACall)
{
  ADDON::AddonPtr addon;
  ASSERT_TRUE(CServiceBroker::GetAddonMgr().GetAddon(PYTHON_SCRAPER_ID, addon,
                                                     ADDON::OnlyEnabled::CHOICE_YES));
  const ADDON::ScraperPtr scraper{std::dynamic_pointer_cast<ADDON::CScraper>(addon)};
  ASSERT_TRUE(scraper);
  std::future<void> search{std::async(std::launch::async, [&scraper]
                                      { static_cast<void>(scraper->FindMovie("Alpha", 2001)); })};
  const bool searching{RunsStarted(1)};
  std::future<std::string> settings{
      std::async(std::launch::async, [&scraper] { return scraper->GetPathSettings(); })};

  // Long enough for the settings to be read, were they not waiting for the search
  const bool read{settings.wait_for(std::chrono::seconds{2}) == std::future_status::ready};
  LetRunsEnd();
  search.wait();
  settings.wait();

  EXPECT_TRUE(searching);
  EXPECT_TRUE(read);
}

// A scraper makes one call at a time: a second waits for the first to end
TEST_F(TestVideoInfoScannerPython, AScraperMakesOneCallAtATime)
{
  ADDON::AddonPtr addon;
  ASSERT_TRUE(CServiceBroker::GetAddonMgr().GetAddon(PYTHON_SCRAPER_ID, addon,
                                                     ADDON::OnlyEnabled::CHOICE_YES));
  const ADDON::ScraperPtr scraper{std::dynamic_pointer_cast<ADDON::CScraper>(addon)};
  ASSERT_TRUE(scraper);
  const auto search{[&scraper](const std::string& title)
                    {
                      return std::async(std::launch::async, [&scraper, title]
                                        { static_cast<void>(scraper->FindMovie(title, 2001)); });
                    }};
  std::future<void> first{search("Alpha")};
  const bool searching{RunsStarted(1)};
  std::future<void> second{search("Beta")};
  const bool overlapped{RunsStarted(2)};
  LetRunsEnd();
  first.get();
  second.get();

  EXPECT_TRUE(searching);
  EXPECT_FALSE(overlapped);
  // The second waited for the first to end, rather than being turned away. Told apart by their
  // titles, as a search that finds nothing is made again.
  std::unique_lock lock(m_handler.m_runs.lock);
  const std::vector<std::string>& calls{m_handler.m_runs.calls};
  const auto isBeta{[](const std::string& call)
                    { return call.find("title=Beta") != std::string::npos; }};
  const auto beta{std::ranges::find_if(calls, isBeta)};
  ASSERT_NE(calls.end(), beta);
  EXPECT_NE(std::string::npos, calls.front().find("title=Alpha"));
  EXPECT_TRUE(std::all_of(beta, calls.end(), isBeta));
}

// A movie's file name names its film more closely than its folder's name does, so the identifier in
// the file name is the one the movie is looked up by
TEST_F(TestVideoInfoScannerPython, AMovieIsLookedUpByTheIdentifierInItsFileNameBeforeItsFolders)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET useFolderNames=1 WHERE idPath=%i", m_db.GetPathId(m_root))));
  File(Folder(m_root, "Film (2010) {tmdb=603}"), "Film (2010) {imdb=tt0133093}.mkv");
  LetRunsEnd();
  // An identifier names one of the metadata sources the scan knows
  auto& sources{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoScannerMetadataSources};
  const auto previous{sources};
  sources = {"tmdb", "imdb"};

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  sources = previous;

  std::unique_lock lock(m_handler.m_runs.lock);
  const auto detailsBy{
      [this](const std::string& identifier)
      {
        return std::ranges::any_of(m_handler.m_runs.calls,
                                   [&identifier](const std::string& call)
                                   {
                                     return call.find("action=getdetails") != std::string::npos &&
                                            call.find(identifier) != std::string::npos;
                                   });
      }};
  EXPECT_TRUE(detailsBy("tt0133093"));
  EXPECT_FALSE(detailsBy("603"));
}

TEST_F(TestVideoInfoScannerPython, AMovieIsLookedUpByTheIdentifierInItsFolderName)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET useFolderNames=1 WHERE idPath=%i", m_db.GetPathId(m_root))));
  File(Folder(m_root, "Film (2010) {tmdb=603}"), "movie.mkv");
  LetRunsEnd();
  // An identifier names one of the metadata sources the scan knows
  auto& sources{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoScannerMetadataSources};
  const auto previous{sources};
  sources = {"tmdb", "imdb"};

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);
  sources = previous;

  std::unique_lock lock(m_handler.m_runs.lock);
  EXPECT_TRUE(std::ranges::any_of(m_handler.m_runs.calls,
                                  [](const std::string& call)
                                  {
                                    return call.find("action=getdetails") != std::string::npos &&
                                           call.find("603") != std::string::npos;
                                  }));
}

// A folder's movie is looked up as soon as the folder is planned, so that the scraper has its calls
// to make while the next folder is planned, as one holding an archive is slowly
TEST_F(TestVideoInfoScannerPython, AFoldersMovieIsLookedUpWhileTheNextFolderIsPlanned)
{
  File(Folder(m_root, "Alpha (2001)"), "Alpha (2001).mkv");
  const std::string beta{Folder(m_root, "Beta (2002)")};
  File(beta, "Beta (2002).mkv");
  // Listed as Beta is planned, as planning their parent lists Alpha and Beta only
  Folder(beta, "Sub");
  LetRunsEnd();
  const auto alphaSearched{
      [this]
      {
        std::unique_lock lock(m_handler.m_runs.lock);
        return std::ranges::any_of(m_handler.m_runs.calls, [](const std::string& call)
                                   { return call.find("title=Alpha") != std::string::npos; });
      }};

  HookedScanner scanner{m_settings};
  bool planning{false};
  bool searched{false};
  scanner.beforeListing = [&alphaSearched, &planning, &searched](const std::string& folder)
  {
    if (URIUtils::GetFileOrFolderName(folder) == "Sub" && !planning)
    {
      planning = true;
      for (int i = 0; i < 500 && !searched; ++i)
      {
        searched = alphaSearched();
        if (!searched)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    return true;
  };
  scanner.Scan(m_root);

  ASSERT_TRUE(planning);
  EXPECT_TRUE(searched);
}

namespace
{
//! Answers as a movie scraper: a search finds the title searched for, with details of that title.
//! Asked for anything else, such as the url in an nfo, it finds nothing.
void AnswerAsAMovieScraper(int handle, const CURL& call)
{
  const std::string action{call.GetOption("action")};
  if (action == "getdetails")
  {
    // Asked by its ids alone, the movie has no url to be titled after
    const std::string url{call.GetOption("url")};
    CFileItem movie{url, false};
    movie.GetVideoInfoTag()->SetTitle(url.empty() ? "By its ids" : url);
    XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &movie);
    return;
  }
  if (action == "find")
  {
    CFileItem movie{call.GetOption("title"), false};
    movie.SetLabel(call.GetOption("title"));
    XFILE::CPluginDirectory::AddItem(handle, &movie, 1);
  }
  XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
}

bool Eventually(const std::function<bool()>& condition)
{
  for (int i = 0; i < 500 && !condition(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return condition();
}

//! Probes of the video being added that take every turn to probe, and hold them until let go
class CHeldProbes
{
public:
  CHeldProbes()
  {
    const size_t count{CScanProbes::ProbesAtOnce()};
    for (size_t probe = 0; probe < count; ++probe)
      m_probes.emplace_back(
          [this]
          {
            CScanProbes::Run("/videos/held.mkv",
                             [this]
                             {
                               std::unique_lock guard(m_lock);
                               ++m_holding;
                               m_changed.notify_all();
                               m_changed.wait_for(guard, std::chrono::seconds(30),
                                                  [this] { return m_letGo; });
                               return true;
                             });
          });
    std::unique_lock guard(m_lock);
    m_held = m_changed.wait_for(guard, std::chrono::seconds(5),
                                [this, count] { return m_holding == count; });
  }
  ~CHeldProbes() { LetGo(); }
  CHeldProbes(const CHeldProbes&) = delete;
  CHeldProbes& operator=(const CHeldProbes&) = delete;

  //! Whether every turn is held
  bool Held() const { return m_held; }
  void LetGo()
  {
    {
      std::unique_lock guard(m_lock);
      m_letGo = true;
    }
    m_changed.notify_all();
    for (std::thread& probe : m_probes)
    {
      if (probe.joinable())
        probe.join();
    }
  }

private:
  std::mutex m_lock;
  std::condition_variable m_changed;
  size_t m_holding{0};
  bool m_letGo{false};
  bool m_held{false};
  std::vector<std::thread> m_probes;
};
} // namespace

// A refresh given the url of the movie's details, as where the user chose a search result, reads
// them from it without searching
TEST_F(TestVideoInfoScannerPython, ARefreshGivenAUrlReadsTheMovieFromItWithoutSearching)
{
  const std::string movie{File(Folder(m_root, "Film (2010)"), "Film (2010).mkv")};
  AnswerWith(AnswerAsAMovieScraper);
  CScraperUrl url;
  url.AppendUrl(CScraperUrl::SUrlEntry{"chosen"});

  TestScanner refresh{m_settings};
  ASSERT_TRUE(Refresh(refresh, movie, ADDON::ContentType::MOVIES, &url));

  EXPECT_EQ(std::vector<std::string>{"getdetails"}, Actions());
  EXPECT_EQ(1u, Calls({"action=getdetails", "url=chosen"}));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo(movie, tag));
  EXPECT_EQ("chosen", tag.GetTitle());
}

// A refresh reads a movie by the ids it has, rather than by an identifier in its name, which may
// name another film
TEST_F(TestVideoInfoScannerPython, ARefreshGivenIdsReadsTheMovieByThemRatherThanByItsName)
{
  const std::string movie{File(Folder(m_root, "Film (2010)"), "Film (2010) {tmdb=603}.mkv")};
  AnswerWith(AnswerAsAMovieScraper);
  const CKnownIdentifiers identifiers;

  TestScanner refresh{m_settings};
  refresh.LookUpBy({{"tmdb", "42"}});
  ASSERT_TRUE(Refresh(refresh, movie, ADDON::ContentType::MOVIES));

  EXPECT_EQ(std::vector<std::string>{"getdetails"}, Actions());
  EXPECT_EQ(1u, Calls({"action=getdetails", "42"}));
  EXPECT_EQ(0u, Calls({"603"}));
  EXPECT_GT(m_db.GetMovieId(movie), 0);
}

// Given a url too, a refresh reads the movie from the url, and neither by its ids nor by an
// identifier in its name
TEST_F(TestVideoInfoScannerPython, ARefreshGivenIdsAndAUrlReadsTheMovieFromTheUrl)
{
  const std::string movie{File(Folder(m_root, "Film (2010)"), "Film (2010) {tmdb=603}.mkv")};
  AnswerWith(AnswerAsAMovieScraper);
  const CKnownIdentifiers identifiers;
  CScraperUrl url;
  url.AppendUrl(CScraperUrl::SUrlEntry{"chosen"});

  TestScanner refresh{m_settings};
  refresh.LookUpBy({{"tmdb", "42"}});
  ASSERT_TRUE(Refresh(refresh, movie, ADDON::ContentType::MOVIES, &url));

  EXPECT_EQ(std::vector<std::string>{"getdetails"}, Actions());
  EXPECT_EQ(1u, Calls({"action=getdetails", "url=chosen"}));
  EXPECT_EQ(0u, Calls({"42"}));
  EXPECT_EQ(0u, Calls({"603"}));
}

// Where its ids find nothing, a refresh searches for the movie by its name
TEST_F(TestVideoInfoScannerPython, ARefreshWhoseIdsFindNothingSearchesForTheMovie)
{
  const std::string movie{File(Folder(m_root, "Film (2010)"), "Film (2010).mkv")};
  AnswerWith(
      [](int handle, const CURL& call)
      {
        if (call.GetOption("action") == "getdetails" && call.GetOption("url").empty())
        {
          const CFileItem nothing;
          XFILE::CPluginDirectory::SetResolvedUrl(handle, false, &nothing);
        }
        else
          AnswerAsAMovieScraper(handle, call);
      });

  TestScanner refresh{m_settings};
  refresh.LookUpBy({{"tmdb", "42"}});
  ASSERT_TRUE(Refresh(refresh, movie, ADDON::ContentType::MOVIES));

  EXPECT_EQ((std::vector<std::string>{"getdetails", "find", "getdetails"}), Actions());
  EXPECT_EQ(1u, Calls({"action=getdetails", "42"}));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo(movie, tag));
  EXPECT_EQ("Film", tag.GetTitle());
}

// While every turn to probe is taken, the look-up threads not waiting for one go on asking the
// scraper for the movies after those waiting
TEST_F(TestVideoInfoScannerPython, TheScraperIsAskedForMoreMoviesThanAreProbedAtOnce)
{
  constexpr int count{10};
  for (int movie = 1; movie <= count; ++movie)
    File(m_root, StringUtils::Format("Film{:02} (2001).mkv", movie));
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAMovieScraper;
  }
  LetRunsEnd();
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  const auto searches{
      [this]
      {
        std::unique_lock lock(m_handler.m_runs.lock);
        return std::ranges::count_if(m_handler.m_runs.calls, [](const std::string& call)
                                     { return call.find("action=find") != std::string::npos; });
      }};

  TestScanner scanner{m_settings};
  std::future<void> scan;
  CHeldProbes held;
  ASSERT_TRUE(held.Held());
  scan = std::async(std::launch::async, [this, &scanner] { scanner.Scan(m_root); });
  // Each found its movie before it waited to probe its file
  const bool waiting{
      Eventually([] { return CScanProbes::Waiting() > CScanProbes::ProbesAtOnce(); })};
  const auto searched{searches()};
  held.LetGo();
  scan.wait();

  EXPECT_TRUE(waiting);
  EXPECT_GT(searched, static_cast<std::ptrdiff_t>(CScanProbes::ProbesAtOnce()));
  EXPECT_EQ(count, CountMovies());
}

// The folders of the next batch are looked up while those of the batch before wait to be probed,
// so that the scraper has calls to make meanwhile
TEST_F(TestVideoInfoScannerPython, TheNextBatchIsLookedUpWhileTheOneBeforeWaitsToBeProbed)
{
  for (const std::string name : {"Alpha", "Beta", "Gamma", "Kappa"})
    File(Folder(m_root, name + " (2001)"), name + " (2001).mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAMovieScraper;
  }
  LetRunsEnd();
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);

  TestScanner scanner{m_settings};
  scanner.LimitFoldersLookedUpTogether(2);
  std::future<void> scan;
  CHeldProbes held;
  ASSERT_TRUE(held.Held());
  scan = std::async(std::launch::async, [this, &scanner] { scanner.Scan(m_root); });
  // Gamma is the first of the second batch
  const bool searched{Eventually(
      [this]
      {
        std::unique_lock lock(m_handler.m_runs.lock);
        return std::ranges::any_of(m_handler.m_runs.calls, [](const std::string& call)
                                   { return call.find("title=Gamma") != std::string::npos; });
      })};
  held.LetGo();
  scan.wait();

  EXPECT_TRUE(searched);
  EXPECT_EQ(4, CountMovies());
}

// A scan stopped while the next batch is looked up, the batch before it added, ends, keeping the
// movies added and the records of their folders, and recording none after them
TEST_F(TestVideoInfoScannerPython, AScanStoppedBetweenBatchesKeepsTheFoldersAddedBeforeIt)
{
  // Only Gamma, the first of the second batch, is searched for, as the others have full nfos. A
  // full nfo is still read with a call to the scraper, for the url it holds, which Gamma's held
  // search would hold up, as a scraper takes one call at a time. Gamma's folder holds one with
  // .nomedia, listed only as Gamma is planned, for the scan to wait there for those calls.
  std::vector<std::string> folders;
  for (const std::string name : {"Alpha", "Beta", "Gamma", "Kappa"})
  {
    folders.push_back(Folder(m_root, name + " (2001)"));
    if (name == "Gamma")
    {
      File(folders.back(), name + " (2001).mkv");
      File(Folder(folders.back(), "Hidden"), ".nomedia");
    }
    else
      FolderMovie(folders.back(), name + " (2001).mkv");
  }
  // Gamma isn't found until the test lets it. Shared, as its call may end after the test.
  struct SSearch
  {
    std::mutex lock;
    std::condition_variable changed;
    bool searching{false};
    bool answer{false};
  };
  const auto gamma{std::make_shared<SSearch>()};
  {
    std::unique_lock guard(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [gamma](int handle, const CURL& call)
    {
      if (call.GetOption("title") == "Gamma")
      {
        std::unique_lock search(gamma->lock);
        gamma->searching = true;
        gamma->changed.notify_all();
        gamma->changed.wait_for(search, std::chrono::seconds(30),
                                [&gamma] { return gamma->answer; });
      }
      AnswerAsAMovieScraper(handle, call);
    };
  }
  LetRunsEnd();

  HookedScanner scanner{m_settings};
  scanner.LimitFoldersLookedUpTogether(2);
  // Gamma is planned, and so searched for, once the stand-in has been asked for the urls of
  // Alpha's and Beta's nfos, their only calls. A call holds the scraper from before the stand-in is
  // asked until it is answered, so the search, made later, waits for them rather than they for it.
  const auto asked{[this](const std::string& movie)
                   {
                     std::unique_lock lock(m_handler.m_runs.lock);
                     return std::ranges::any_of(m_handler.m_runs.calls,
                                                [&movie](const std::string& call)
                                                { return call.find(movie) != std::string::npos; });
                   }};
  bool nfosAsked{false};
  scanner.beforeListing = [&asked, &nfosAsked](const std::string& folder)
  {
    if (URIUtils::GetFileOrFolderName(folder) == "Hidden")
      nfosAsked = Eventually([&asked] { return asked("Alpha") && asked("Beta"); });
    return true;
  };
  std::future<void> scan{
      std::async(std::launch::async, [this, &scanner] { scanner.Scan(m_root); })};
  bool between{false};
  {
    std::unique_lock guard(gamma->lock);
    between = gamma->changed.wait_for(guard, std::chrono::seconds(10),
                                      [&gamma] { return gamma->searching; });
  }
  between = between && Eventually([this, &folders] { return Record(folders[1]).has_value(); });

  scanner.Stop();
  const bool stopped{scan.wait_for(std::chrono::seconds(10)) == std::future_status::ready};
  {
    std::unique_lock guard(gamma->lock);
    gamma->answer = true;
  }
  gamma->changed.notify_all();
  scan.wait();

  EXPECT_TRUE(nfosAsked);
  EXPECT_TRUE(between);
  EXPECT_TRUE(stopped);
  EXPECT_EQ(2, CountMovies());
  EXPECT_TRUE(Record(folders[0]));
  EXPECT_TRUE(Record(folders[1]));
  EXPECT_FALSE(Record(folders[2]));
  EXPECT_FALSE(Record(folders[3]));
  EXPECT_FALSE(Record(m_root));
}

// A scraper that lists an episode with its details, marked complete, isn't asked for them again,
// and the episode is added with them. One listed without them is asked for them on its own.
TEST_F(TestVideoInfoScannerPythonShows, AnEpisodeListedCompleteIsAddedWithoutACallForItsDetails)
{
  const std::string season{Folder(Folder(m_root, "Show"), "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{File(season, "Show S01E02.mkv")};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  CVideoInfoTag episode;
  ASSERT_TRUE(m_db.GetEpisodeInfo(first, episode, m_db.GetEpisodeId(first, 1, 1)));
  EXPECT_EQ("Listed with the episodes", episode.m_strPlot);
  ASSERT_TRUE(m_db.GetEpisodeInfo(second, episode, m_db.GetEpisodeId(second, 2, 1)));
  EXPECT_EQ("Asked for on its own", episode.m_strPlot);
  EXPECT_EQ(1u, Calls({"action=getepisodelist", "complete=1"}));
  EXPECT_EQ(0u, Calls({"action=getepisodedetails", "url=first"}));
  EXPECT_EQ(1u, Calls({"action=getepisodedetails", "url=second"}));
}

// The episodes written are committed before the scan waits for the next, so that the database
// isn't held while it waits
TEST_F(TestVideoInfoScannerPythonShows, AnEpisodeWrittenIsCommittedBeforeTheScanWaitsForTheNext)
{
  const std::string season{Folder(Folder(m_root, "Show"), "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{File(season, "Show S01E02.mkv")};
  // The first is listed with its details, and the second's are asked for: the scan waits for them
  // while the test's own connection, which sees only what is committed, looks for the first
  bool committed{false};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [this, &first, &committed](int handle, const CURL& call)
    {
      if (call.GetOption("action") == "getepisodedetails")
      {
        const auto end{std::chrono::steady_clock::now() + std::chrono::seconds{5}};
        while (!(committed = m_db.GetEpisodeId(first, 1, 1) > 0) &&
               std::chrono::steady_clock::now() < end)
          std::this_thread::sleep_for(std::chrono::milliseconds{10});
      }
      AnswerAsAShowScraper(handle, call);
    };
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  EXPECT_TRUE(committed);
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
}

// A scan stopped during a show keeps the episodes written before the stop, and the next scan adds
// the rest
TEST_F(TestVideoInfoScannerPythonShows, AStopDuringAShowKeepsTheEpisodesWrittenBeforeIt)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string season{Folder(show, "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{File(season, "Show S01E02.mkv")};
  TestScanner scanner{m_settings};
  scanner.HoldEpisodesWhileWaiting();
  // The scan is stopped as it waits for the second's details, once the first is written in the
  // transaction it holds, which has its journal
  const std::string journal{m_settings.host + m_settings.name + ".db-journal"};
  bool writing{false};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [&scanner, &journal, &writing](int handle, const CURL& call)
    {
      if (call.GetOption("action") == "getepisodedetails")
      {
        const auto end{std::chrono::steady_clock::now() + std::chrono::seconds{5}};
        while (!(writing = XFILE::CFile::Exists(journal)) && std::chrono::steady_clock::now() < end)
          std::this_thread::sleep_for(std::chrono::milliseconds{10});
        scanner.Stop();
      }
      AnswerAsAShowScraper(handle, call);
    };
  }
  LetRunsEnd();

  scanner.Scan(m_root);

  EXPECT_TRUE(writing);
  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_EQ(-1, m_db.GetEpisodeId(second, 2, 1));
  EXPECT_FALSE(Record(show));

  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  TestScanner again{m_settings};
  again.Scan(m_root);
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
}

// A show just added keeps the season art it was added with: the scraper isn't asked for its art
// again, though a season of its episodes has none
TEST_F(TestVideoInfoScannerPythonShows, AShowJustAddedIsNotAskedForItsArtAgain)
{
  File(Folder(Folder(m_root, "Show"), "Season 1"), "Show S01E01.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  ASSERT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(0u, Calls({"action=getartwork"}));
}

// A known show given an episode is asked for art again only where a season it has episodes of has
// none, not for the row for all seasons, which scrapers seldom give any
TEST_F(TestVideoInfoScannerPythonShows, AKnownShowIsAskedForArtOnlyForASeasonOfItsEpisodesWithout)
{
  const std::string show{Folder(m_root, "Show")};
  // The first season has art of its own, in the show's folder
  File(show, "season01-poster.jpg");
  const std::string season{Folder(show, "Season 1")};
  File(season, "Show S01E01.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();
  TestScanner first{m_settings};
  first.Scan(m_root);
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  ASSERT_GT(idShow, 0);
  // The first season has its art, and the row for all seasons none
  const auto hasArt{[this, idShow](int season)
                    {
                      KODI::ART::Artwork art;
                      return m_db.GetArtForItem(m_db.GetSeasonId(idShow, season),
                                                KODI::MEDIA::TYPE::SEASON, art) &&
                             !art.empty();
                    }};
  ASSERT_TRUE(hasArt(1));
  ASSERT_FALSE(hasArt(-1));

  const std::string second{File(season, "Show S01E02.mkv")};
  Touch(season);
  TestScanner again{m_settings};
  again.Scan(m_root);
  ASSERT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  EXPECT_EQ(0u, Calls({"action=getartwork"}));

  const std::string third{File(Folder(show, "Season 2"), "Show S02E01.mkv")};
  Touch(show);
  TestScanner later{m_settings};
  later.Scan(m_root);
  ASSERT_GT(m_db.GetEpisodeId(third, 1, 2), 0);
  EXPECT_EQ(1u, Calls({"action=getartwork"}));
}

// A known show's new season art that can't be committed leaves the show unrecorded, so that the next
// scan writes it, with nothing in the show's folders changed
TEST_F(TestVideoInfoScannerPythonShows, SeasonArtThatCantBeCommittedIsWrittenByTheNextScan)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string season{Folder(show, "Season 1")};
  File(season, "Show S01E01.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();
  TestScanner first{m_settings};
  first.Scan(m_root);
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  ASSERT_GT(idShow, 0);
  const auto hasArt{[this, idShow]
                    {
                      KODI::ART::Artwork art;
                      return m_db.GetArtForItem(m_db.GetSeasonId(idShow, 1),
                                                KODI::MEDIA::TYPE::SEASON, art) &&
                             !art.empty();
                    }};
  ASSERT_FALSE(hasArt());

  // The art of a season refers to a row that isn't there, which only the commit looks for
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE needed(id INTEGER PRIMARY KEY)"));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TABLE needs(id INTEGER REFERENCES needed(id) "
                                "DEFERRABLE INITIALLY DEFERRED)"));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER refuse AFTER INSERT ON art WHEN "
                                "new.media_type='season' BEGIN INSERT INTO needs VALUES(1); END"));
  File(show, "season01-poster.jpg");
  const std::string second{File(season, "Show S01E02.mkv")};
  Touch(show);
  Touch(season);
  TestScanner refused{m_settings};
  ASSERT_TRUE(refused.CheckReferences());
  refused.Scan(m_root);
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  EXPECT_FALSE(hasArt());

  ASSERT_TRUE(m_db.ExecuteQuery("DROP TRIGGER refuse"));
  TestScanner again{m_settings};
  again.Scan(m_root);
  EXPECT_TRUE(hasArt());
}

// A known show's episode list is asked for the seasons of the episodes the scan looks up
TEST_F(TestVideoInfoScannerPythonShows, AKnownShowsListIsAskedForTheSeasonsOfItsNewEpisodes)
{
  const std::string show{Folder(m_root, "Show")};
  File(Folder(show, "Season 1"), "Show S01E01.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();
  TestScanner first{m_settings};
  first.Scan(m_root);
  ASSERT_EQ(1u, Calls({"action=getepisodelist"}));

  const std::string third{File(Folder(show, "Season 2"), "Show S02E01.mkv")};
  Touch(show);
  TestScanner again{m_settings};
  again.Scan(m_root);

  ASSERT_GT(m_db.GetEpisodeId(third, 1, 2), 0);
  EXPECT_EQ(1u, Calls({"action=getepisodelist", "seasons=2"}));

  // One named by its date may be of any season
  File(show, "Show 2021-05-04.mkv");
  Touch(show);
  TestScanner later{m_settings};
  later.Scan(m_root);

  EXPECT_EQ((std::vector<std::string>{"1", "2", ""}), ListedSeasons());
}

// A show looked up ahead of its episodes asks for the seasons its files are of, as they would, as
// a scraper listing complete episodes reads each of every season it lists
TEST_F(TestVideoInfoScannerPythonShows, AShowLookedUpAheadAsksForTheSeasonsOfItsFiles)
{
  const std::string episode{File(Folder(Folder(m_root, "Show"), "Season 2"), "Show S02E01.mkv")};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  EXPECT_EQ((std::vector<std::string>{"2"}), ListedSeasons());
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 2), 0);
}

// A show looked up ahead with an episode named by its date, which may be of any season, asks for
// every season
TEST_F(TestVideoInfoScannerPythonShows, AShowLookedUpAheadWithADatedEpisodeAsksForEverySeason)
{
  const std::string show{Folder(m_root, "Show")};
  File(Folder(show, "Season 1"), "Show S01E01.mkv");
  File(show, "Show 2021-05-04.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  EXPECT_EQ((std::vector<std::string>{""}), ListedSeasons());
}

// A guide fetched ahead for fewer seasons than the show's episodes are of, as a folder of them
// couldn't be listed then, is fetched again by the episodes, for theirs
TEST_F(TestVideoInfoScannerPythonShows, AGuideFetchedAheadForFewerSeasonsIsFetchedAgain)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string first{File(Folder(show, "Season 1"), "Show S01E01.mkv")};
  const std::string third{File(Folder(show, "Season 2"), "Show S02E01.mkv")};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();

  // The second season isn't listed the first time, as the show is looked up ahead
  HookedScanner scanner{m_settings};
  std::atomic<bool> failed{false};
  scanner.beforeListing = [&failed](const std::string& folder)
  { return URIUtils::GetFileOrFolderName(folder) != "Season 2" || failed.exchange(true); };
  scanner.Scan(m_root);

  ASSERT_TRUE(failed);
  EXPECT_EQ((std::vector<std::string>{"1", "1,2"}), ListedSeasons());
  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(third, 1, 2), 0);
}

// An episode of a season the scraper lists none of is not found, rather than its guide failing
TEST_F(TestVideoInfoScannerPythonShows, AnEpisodeOfASeasonTheScraperHasNoneOfIsNotFound)
{
  const std::string show{Folder(m_root, "Show")};
  File(Folder(show, "Season 1"), "Show S01E01.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [](int handle, const CURL& call)
    {
      if (call.GetOption("action") == "getepisodelist" && call.GetOption("seasons") == "3")
        XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
      else
        AnswerAsAShowScraper(handle, call);
    };
  }
  LetRunsEnd();
  TestScanner first{m_settings};
  first.Scan(m_root);
  File(Folder(show, "Season 3"), "Show S03E01.mkv");
  Touch(show);

  TestScanner again{m_settings};
  again.Scan(m_root);

  EXPECT_TRUE(again.Summary().failed.empty());
  EXPECT_EQ(1u, again.Summary().notFound.size());
}

// A show's folder holding no episode is recorded, and a later scan doesn't look the show up again
TEST_F(TestVideoInfoScannerPythonShows, AShowWithoutEpisodesIsNotLookedUpAgain)
{
  File(Folder(Folder(m_root, "Show"), "Season 1"), "Behind the scenes.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();
  TestScanner first{m_settings};
  first.Scan(m_root);
  const size_t calls{Calls({"action="})};
  // Looked up ahead, it asks for no episode list, as no file is an episode
  EXPECT_EQ(0u, Calls({"action=getepisodelist"}));

  TestScanner again{m_settings};
  again.Scan(m_root);

  EXPECT_EQ(calls, Calls({"action="}));
}

// A guide that couldn't be fetched as its show was looked up ahead is fetched by its episodes
TEST_F(TestVideoInfoScannerPythonShows, AGuideThatFailedAheadIsFetchedByTheEpisodes)
{
  const std::string episode{File(Folder(Folder(m_root, "Show"), "Season 1"), "Show S01E01.mkv")};
  int lists{0};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [&lists](int handle, const CURL& call)
    {
      if (call.GetOption("action") == "getepisodelist" && lists++ == 0)
        XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
      else
        AnswerAsAShowScraper(handle, call);
    };
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  EXPECT_EQ(2, lists);
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

/*!
 \brief Answers as the TMDb TV scraper: the episodes fetched with a show's guide are kept only until it
 is asked for the details of another show, after which each is fetched again. It finds no show called
 Delta.
 */
class CShowsKeptOneAtATime
{
public:
  void operator()(int handle, const CURL& call)
  {
    const std::string action{call.GetOption("action")};
    const std::string url{call.GetOption("url")};
    if (action == "find")
    {
      const std::string title{call.GetOption("title")};
      CFileItem show{title, false};
      show.SetLabel(title);
      if (!StringUtils::EqualsNoCase(title, "Delta"))
        XFILE::CPluginDirectory::AddItem(handle, &show, 1);
      XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
    }
    else if (action == "getdetails")
    {
      m_kept.clear();
      // The one its folder's name gives an id of isn't searched for
      const std::string title{url.empty() ? "Charlie" : url};
      CFileItem show{title, false};
      show.GetVideoInfoTag()->SetTitle(title);
      show.GetVideoInfoTag()->SetUniqueID(title, "tmdb", true);
      show.GetVideoInfoTag()->SetEpisodeGuide(title);
      XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &show);
    }
    else if (action == "getepisodelist")
    {
      m_kept = url;
      for (int number = 1; number <= 3; ++number)
      {
        CFileItem episode{url + "-" + std::to_string(number), false};
        episode.GetVideoInfoTag()->m_iSeason = 1;
        episode.GetVideoInfoTag()->m_iEpisode = number;
        if (m_listsComplete)
        {
          episode.GetVideoInfoTag()->SetTitle(url);
          episode.SetProperty("video.complete", true);
        }
        XFILE::CPluginDirectory::AddItem(handle, &episode, 3);
      }
      XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
    }
    else if (action == "getepisodedetails")
    {
      if (m_kept.empty() || !url.starts_with(m_kept))
        m_fetchedAgain.push_back(url);
      CFileItem episode{url, false};
      episode.GetVideoInfoTag()->SetTitle(url);
      XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &episode);
    }
    else
      XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
  }

  std::vector<std::string> m_fetchedAgain;
  //! Whether it lists a show's episodes with all their details
  bool m_listsComplete{false};

private:
  std::string m_kept;
};

// A show looked up ahead is searched for, but its details are read only once the scraper has been
// asked for the last episode of the show before it, whether it is searched for or its folder gives its
// id. One that isn't found keeps none waiting.
TEST_F(TestVideoInfoScannerPythonShows, AShowsDetailsAreReadAfterTheEpisodesOfTheShowBefore)
{
  for (const std::string name : {"Alpha", "Bravo", "Charlie {tmdb-3}", "Delta", "Echo"})
  {
    const std::string season{Folder(Folder(m_root, name), "Season 1")};
    for (const std::string number : {"1", "2", "3"})
      File(season, "Episode S01E0" + number + ".mkv");
  }
  CShowsKeptOneAtATime scraper;
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = std::ref(scraper);
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  EXPECT_EQ(4, m_db.GetSingleValueInt("SELECT COUNT(*) FROM tvshow"));
  EXPECT_EQ(12, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_TRUE(scraper.m_fetchedAgain.empty())
      << StringUtils::Join(scraper.m_fetchedAgain, ", ") << " fetched again";
}

// Nothing more is asked of the scraper for a show whose episodes were listed with their details, so the
// next show's are read while its episodes are added
TEST_F(TestVideoInfoScannerPythonShows, AShowListedCompleteKeepsTheNextFromWaiting)
{
  for (const std::string name : {"Alpha", "Bravo"})
    File(Folder(Folder(m_root, name), "Season 1"), "Episode S01E01.mkv");
  CShowsKeptOneAtATime scraper;
  scraper.m_listsComplete = true;
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = std::ref(scraper);
  }
  LetRunsEnd();

  // Once it is looked up, the first show's folders are listed for its episodes on this thread
  HookedScanner scanner{m_settings};
  bool readMeanwhile{false};
  scanner.beforeListing =
      [this, scan = std::this_thread::get_id(), &readMeanwhile](const std::string& path)
  {
    if (std::this_thread::get_id() != scan || readMeanwhile ||
        path.find("Alpha") == std::string::npos || Calls({"action=getepisodelist"}) == 0)
      return true;
    readMeanwhile = WaitForCall({"action=getdetails", "Bravo"});
    return true;
  };
  scanner.Scan(m_root);

  EXPECT_TRUE(readMeanwhile);
  EXPECT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(0u, Calls({"action=getepisodedetails"}));
}

// Two shows wait for the one being added. Neither is asked for once the scan has stopped, nor holds it up.
TEST_F(TestVideoInfoScannerPythonShows, AShowWaitingForTheOneBeforeItIsLeftAsTheScanStops)
{
  CShowsKeptOneAtATime scraper;
  AddThreeShows(scraper);
  HookedScanner scanner{m_settings};
  bool stopped{false};
  OnceTwoShowsWait(scanner,
                   [&scanner, &stopped]
                   {
                     stopped = true;
                     scanner.Stop();
                   });

  scanner.Scan(m_root);

  EXPECT_TRUE(stopped);
  EXPECT_EQ(1u, Calls({"action=getdetails"}));
}

// As above where the show can't be added, as an exception ends the scan
TEST_F(TestVideoInfoScannerPythonShows, AShowWaitingForOneThatThrowsAsItIsAddedIsLeft)
{
  CShowsKeptOneAtATime scraper;
  AddThreeShows(scraper);
  HookedScanner scanner{m_settings};
  OnceTwoShowsWait(scanner, [] { throw std::runtime_error("can't be listed"); });

  EXPECT_THROW(scanner.Scan(m_root), std::runtime_error);

  EXPECT_EQ(1u, Calls({"action=getdetails"}));
}

// A new show's look-up lists its folders for their seasons. Stopped as it begins to, it lists none of the
// folders left, each of which may wait on a share that no longer answers.
TEST_F(TestVideoInfoScannerPythonShows, AStoppedLookUpListsNoMoreFoldersOfItsShow)
{
  const std::string show{Folder(m_root, "Show")};
  for (const std::string number : {"1", "2", "3"})
    File(Folder(show, "Season " + number), "Show S0" + number + "E01.mkv");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();
  HookedScanner scanner{m_settings};
  std::atomic<bool> stopped{false};
  std::atomic<int> listedAfter{0};
  scanner.beforeListing = [&](const std::string& path)
  {
    if (stopped)
      ++listedAfter;
    else if (path == show && Calls({"action=getdetails"}) > 0)
    {
      scanner.Stop();
      stopped = true;
    }
    return true;
  };

  scanner.Scan(m_root);

  EXPECT_TRUE(stopped);
  EXPECT_EQ(0, listedAfter);
}

// A show in a folder of a movie source is looked up in its turn: the movies before it don't move the
// order the details of shows are read in on, for which it would wait without end. So is one in a folder
// planned with the folder holding it, or in one planned again as its source was given other settings.
TEST_F(TestVideoInfoScannerPythonShows, AShowAmongMoviesIsLookedUpInItsTurn)
{
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET strContent='movies', strScraper='%s', useFolderNames=1, "
                      "scanRecursive=2147483647 WHERE idPath=%i",
                      PYTHON_SCRAPER_ID, m_db.GetPathId(m_root))));
  std::vector<std::string> episodes;
  std::string last;
  for (const std::string& films :
       {Folder(m_root, "Films"), Folder(Folder(m_root, "Boxes"), "Films"), Folder(m_root, "Other")})
  {
    File(Folder(films, "Alien (1979)"), "Alien (1979).mkv");
    const std::string show{Folder(films, "Some Show")};
    last = Folder(show, "Season 1");
    episodes.push_back(File(last, "Episode S01E01.mkv"));
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='tvshows', strScraper='%s', useFolderNames=1 WHERE idPath=%i",
        PYTHON_SHOW_SCRAPER_ID, m_db.AddPath(show))));
  }
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = [](int handle, const CURL& call)
    {
      if (call.GetHostName() == PYTHON_SHOW_SCRAPER_ID)
        AnswerAsAShowScraper(handle, call);
      else
        AnswerAsAMovieScraper(handle, call);
    };
  }
  LetRunsEnd();

  HookedScanner scanner{m_settings};
  // As the last of the folders is listed, for the plans made before it
  scanner.beforeListing = [&, done = false](const std::string& path) mutable
  {
    if (!done && path.find("Other") != std::string::npos)
    {
      done = true;
      SScanSettings settings;
      const ADDON::ScraperPtr scraper{m_db.GetScraperForPath(m_root, settings)};
      settings.parent_name = false;
      m_db.SetScraperForPath(m_root, scraper, settings);
    }
    return true;
  };
  std::future<void> scan{
      std::async(std::launch::async, [this, &scanner] { scanner.Scan(m_root); })};
  const bool ended{scan.wait_for(std::chrono::seconds{30}) == std::future_status::ready};
  scanner.Stop();
  scan.wait();

  EXPECT_TRUE(ended);
  EXPECT_EQ(3, CountMovies());
  for (const std::string& episode : episodes)
    EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0) << episode;
}

// The source is given another scraper as the first of its shows is added. The others, searched for with
// the old one, are looked up again with the new one, and the old one isn't asked for the last's details.
TEST_F(TestVideoInfoScannerPythonShows,
       ShowsLookedUpAheadAreLookedUpWithTheScraperTheirSourceIsGiven)
{
  const ADDON::ScraperPtr other{InstallOtherShowScraper()};
  ASSERT_TRUE(other);
  CShowsKeptOneAtATime scraper;
  AddThreeShows(scraper);
  HookedScanner scanner{m_settings};
  bool given{false};
  OnceTwoShowsWait(scanner,
                   [this, &other, &given]
                   {
                     given = true;
                     m_db.SetScraperForPath(m_root, other, {});
                   });

  scanner.Scan(m_root);

  ASSERT_TRUE(given);
  EXPECT_EQ(3, m_db.GetSingleValueInt("SELECT COUNT(*) FROM tvshow"));
  EXPECT_EQ(3, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(1u, Calls({other->ID(), "action=getdetails", "Bravo"}));
  EXPECT_EQ(1u, Calls({other->ID(), "action=getdetails", "Charlie"}));
  EXPECT_EQ(0u, Calls({std::string{PYTHON_SHOW_SCRAPER_ID} + "/", "action=getdetails", "Charlie"}));
  EXPECT_TRUE(scanner.Summary().failed.empty());
}

// As above where only the second is given another. The third, whose look-up was given up for that, is
// looked up in its turn with its own, and isn't a failed look-up.
TEST_F(TestVideoInfoScannerPythonShows, AShowAfterOneGivenAnotherScraperIsLookedUpInItsTurn)
{
  const ADDON::ScraperPtr other{InstallOtherShowScraper()};
  ASSERT_TRUE(other);
  CShowsKeptOneAtATime scraper;
  AddThreeShows(scraper);
  HookedScanner scanner{m_settings};
  bool given{false};
  OnceTwoShowsWait(scanner,
                   [this, &other, &given]
                   {
                     given = true;
                     SScanSettings settings;
                     settings.parent_name = true;
                     settings.parent_name_root = true;
                     m_db.SetScraperForPath(Folder(m_root, "Bravo"), other, settings);
                   });

  scanner.Scan(m_root);

  ASSERT_TRUE(given);
  EXPECT_EQ(3, m_db.GetSingleValueInt("SELECT COUNT(*) FROM tvshow"));
  EXPECT_EQ(3, m_db.GetSingleValueInt("SELECT COUNT(*) FROM episode"));
  EXPECT_EQ(1u, Calls({other->ID(), "action=getdetails", "Bravo"}));
  EXPECT_EQ(1u, Calls({std::string{PYTHON_SHOW_SCRAPER_ID} + "/", "action=getdetails", "Charlie"}));
  EXPECT_TRUE(scanner.Summary().failed.empty());
}

// A scan's scraper calls keep to one interpreter, those that wait for no turn too: an episode's nfo,
// read once its show has been looked up, is asked for the url it holds on the show's interpreter
TEST_F(TestVideoInfoScannerPythonShows, AnEpisodesNfoIsAskedForItsUrlOnTheScansInterpreter)
{
  const std::string season{Folder(Folder(m_root, "Show"), "Season 1")};
  File(season, "Show S01E01.mkv");
  File(season, "Show S01E01.nfo", "<episodedetails><title>First</title></episodedetails>");
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    m_handler.m_runs.answer = AnswerAsAShowScraper;
  }
  LetRunsEnd();

  TestScanner scanner{m_settings};
  scanner.Scan(m_root);

  ASSERT_EQ(1u, Calls({"action=NfoUrl"}));
  std::unique_lock lock(m_handler.m_runs.lock);
  EXPECT_EQ(1u, m_handler.m_runs.threads.size());
}

// A plugin's show whose listing failed part way, a season of it unlisted, isn't recorded, though the
// plugin gave a hash of it and the files listed hold no episode: the next scan lists it again
TEST_F(TestVideoInfoScannerPythonShows, APluginShowListedInPartIsListedAgain)
{
  const std::string plugin{"plugin://" + std::string{PYTHON_SHOW_SCRAPER_ID} + "/"};
  {
    std::unique_lock lock(m_handler.m_runs.lock);
    // The show lists an interview and a season, whose own listing fails
    m_handler.m_runs.answer = [plugin](int handle, const CURL& call)
    {
      if (!call.HasOption("show"))
      {
        XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
        return;
      }
      CFileItem interview{plugin + "Interview.mkv", false};
      XFILE::CPluginDirectory::AddItem(handle, &interview, 2);
      CFileItem season{plugin + "?season=1", true};
      XFILE::CPluginDirectory::AddItem(handle, &season, 2);
      XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
    };
  }
  LetRunsEnd();
  CFileItem show{plugin + "?show=1", true};
  show.SetProperty("hash", "1");

  TestScanner first{m_settings};
  EPISODELIST episodes;
  ASSERT_EQ(TestScanner::EpisodeResult::NO_EPISODES, first.EnumerateSeriesFolder(&show, episodes));
  // As the scan records a new show whose files hold no episode
  first.StoreShowRecords(show.GetPath());

  TestScanner second{m_settings};
  EXPECT_EQ(TestScanner::EpisodeResult::NO_EPISODES, second.EnumerateSeriesFolder(&show, episodes));
  EXPECT_EQ(2u, Calls({"season=1"}));
}

// A refresh's scraper calls keep to one interpreter, as a scan's do: those for the show, made on the
// refresh's thread, and those for its episodes, made on the look-up threads
TEST_F(TestVideoInfoScannerPythonShows, ARefreshsScraperCallsKeepToOneInterpreter)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string season{Folder(show, "Season 1")};
  const std::string first{File(season, "Show S01E01.mkv")};
  const std::string second{File(season, "Show S01E02.mkv")};
  AnswerWith(AnswerAsAShowScraper);

  TestScanner refresh{m_settings};
  ASSERT_TRUE(Refresh(refresh, show, ADDON::ContentType::TVSHOWS));

  EXPECT_EQ(1u, Calls({"action=find"}));
  EXPECT_GT(m_db.GetEpisodeId(first, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
  std::unique_lock lock(m_handler.m_runs.lock);
  EXPECT_EQ(1u, m_handler.m_runs.threads.size());
}

// A refresh given the url of a show's details reads them from it without searching. The show is
// looked up in its turn, so its guide is fetched by its episodes, for the seasons they are of.
TEST_F(TestVideoInfoScannerPythonShows, ARefreshOfAShowGivenAUrlReadsItFromItWithoutSearching)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string episode{File(Folder(show, "Season 1"), "Show S01E01.mkv")};
  AnswerWith(AnswerAsAShowScraper);
  CScraperUrl url;
  url.AppendUrl(CScraperUrl::SUrlEntry{"chosen"});

  TestScanner refresh{m_settings};
  ASSERT_TRUE(Refresh(refresh, show, ADDON::ContentType::TVSHOWS, &url));

  EXPECT_EQ(1u, Calls({"action=getdetails", "url=chosen"}));
  EXPECT_EQ(0u, Calls({"action=find"}));
  EXPECT_EQ(1u, Calls({"action=getepisodelist", "seasons=1"}));
  EXPECT_EQ(1u, Calls({"action=getepisodelist"}));
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

// A refresh reads a show by the ids it has, without searching
TEST_F(TestVideoInfoScannerPythonShows, ARefreshOfAShowGivenIdsReadsItByThem)
{
  const std::string show{Folder(m_root, "Show {tmdb=603}")};
  const std::string episode{File(Folder(show, "Season 1"), "Show S01E01.mkv")};
  AnswerWith(AnswerAsAShowScraper);
  const CKnownIdentifiers identifiers;

  TestScanner refresh{m_settings};
  refresh.LookUpBy({{"tmdb", "42"}});
  ASSERT_TRUE(Refresh(refresh, show, ADDON::ContentType::TVSHOWS));

  EXPECT_EQ(1u, Calls({"action=getdetails", "42"}));
  EXPECT_EQ(0u, Calls({"603"}));
  EXPECT_EQ(0u, Calls({"action=find"}));
  EXPECT_GT(m_db.GetEpisodeId(episode, 1, 1), 0);
}

// Given a url as well as ids, a refresh of a show tries an identifier in its name first, as a
// movie's doesn't
TEST_F(TestVideoInfoScannerPythonShows, ARefreshOfAShowGivenIdsAndAUrlTriesTheIdentifierInItsName)
{
  const std::string show{Folder(m_root, "Show {tmdb=603}")};
  File(Folder(show, "Season 1"), "Show S01E01.mkv");
  AnswerWith(AnswerAsAShowScraper);
  const CKnownIdentifiers identifiers;
  CScraperUrl url;
  url.AppendUrl(CScraperUrl::SUrlEntry{"chosen"});

  TestScanner refresh{m_settings};
  refresh.LookUpBy({{"tmdb", "42"}});
  ASSERT_TRUE(Refresh(refresh, show, ADDON::ContentType::TVSHOWS, &url));

  EXPECT_EQ(1u, Calls({"action=getdetails", "603"}));
  EXPECT_EQ(0u, Calls({"42"}));
  EXPECT_EQ(0u, Calls({"url=chosen"}));
}
