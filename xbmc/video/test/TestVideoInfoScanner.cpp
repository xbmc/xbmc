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
#include "events/EventLog.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/Directory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/StackDirectory.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindow.h"
#include "guilib/WindowIDs.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/generic/ILanguageInvocationHandler.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "interfaces/generic/ScriptInvocationManager.h"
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
#include "utils/RecentlyAddedJob.h"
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
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/jobs/VideoLibraryRefreshingJob.h"
#include "video/jobs/VideoLibraryRefreshingSourceJob.h"
#include "video/jobs/VideoLibraryScanningJob.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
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

constexpr const char* SCRAPER_ADDON = R"(<?xml version="1.0" encoding="UTF-8"?>
<addon id="metadata.test.videoinfoscanner" name="Test scraper" version="1.0.0"
       provider-name="Team Kodi">
  <requires>
    <import addon="xbmc.metadata" version="2.1.0"/>
  </requires>
  <extension point="xbmc.metadata.scraper.movies" library="scraper.py"/>
  <extension point="xbmc.metadata.scraper.tvshows" library="scraper.py"/>
  <extension point="xbmc.metadata.scraper.musicvideos" library="scraper.py"/>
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
  using CVideoDatabase::GetMusicVideoId;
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
  using ScanSummary = CVideoInfoScanner::ScanSummary;

  const ScanSummary& Summary() const { return m_summary; }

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
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoLibraryUseFastHash =
        m_fastHash;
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

  //! A bluray folder rip whose only playlist, of an hour, the disc cache holds as if it was read,
  //! or also another one of 50 minutes
  //! \return the rip's index.bdmv
  static std::string BlurayRipOfPlaylist(const std::string& folder,
                                         unsigned int playlist,
                                         unsigned int other = 0)
  {
    const std::string index{BlurayRip(folder)};
    XFILE::PlaylistMap playlists;
    XFILE::ClipMap clips;
    CFileItemList titles;
    for (const auto& [number, duration] : {std::pair{playlist, std::chrono::minutes{60}},
                                           std::pair{other, std::chrono::minutes{50}}})
    {
      if (number == 0)
        continue;
      playlists[number].playlist = number;
      playlists[number].duration = duration;
      playlists[number].clips = {number};
      clips[number] = {.duration = duration, .playlists = {number}};
      titles.Add(std::make_shared<CFileItem>(
          URIUtils::GetBlurayPlaylistPath(index, static_cast<int>(number)), false));
    }

    const auto cache{CServiceBroker::GetBlurayDiscCache()};
    const std::string disc{CURL{titles[0]->GetPath()}.GetHostName()};
    cache->CheckDisc(disc, XFILE::CBlurayDiscCache::GetFingerprint(index));
    cache->SetMaps(disc, playlists, clips, titles);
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
    return index;
  }

  //! Moves a folder's modified time on, as adding or removing a file does, a second or more later.
  //! A day on, as an hour on in the hour before the clocks go back is the same local time, which
  //! the hash of the folder holding it uses.
  static void Touch(const std::string& folder)
  {
    const std::filesystem::path path{
        std::u8string{reinterpret_cast<const char8_t*>(folder.data()), folder.size()}};
    std::filesystem::last_write_time(path,
                                     std::filesystem::last_write_time(path) + std::chrono::days{1});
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
  bool Refresh(const CVideoInfoTag& listed, bool refreshAll = false)
  {
    TestRefreshingJob refresh{std::make_shared<CFileItem>(listed), true, refreshAll};
    return refresh.Work(m_db);
  }

  //! The sources that an id in a name can be of, which aren't known until the settings are loaded
  struct MetadataSources
  {
    MetadataSources() { sources.swap(known); }
    ~MetadataSources() { sources.swap(known); }

    std::unordered_set<std::string>& sources{CServiceBroker::GetSettingsComponent()
                                                 ->GetAdvancedSettings()
                                                 ->m_videoScannerMetadataSources};
    std::unordered_set<std::string> known{"tmdb"};
  };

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
  //! is a file in its folder, or a disc structure the folder holds.
  void ScanChangesBelowTheExtras(bool disc = false)
  {
    const std::string folder{Folder(m_root, "Film (2010)")};
    if (disc)
    {
      Nfo(folder, "movie.nfo", "Film");
      BlurayRip(folder);
    }
    else
      FolderMovie(folder, "Film (2010).mkv");
    const std::string featurettes{Folder(Folder(folder, "Extras"), "Featurettes")};
    File(featurettes, "Trailer.mkv");
    Scan();
    ASSERT_EQ(1, CountMovies());
    ASSERT_EQ(1, CountExtras());
    const int idMovie{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};

    const std::string interview{File(featurettes, "Interview.mkv")};
    Touch(featurettes);
    Scan();
    EXPECT_TRUE(IsExtraOf(interview, idMovie));
    EXPECT_EQ(2, CountExtras());

    ASSERT_TRUE(XFILE::CFile::Delete(interview));
    Touch(featurettes);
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

  //! A refresh keeps a movie whose details can't be read. The movie has no nfo, or one that
  //! overrides some of the details it is looked up for.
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
  const bool m_fastHash{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoLibraryUseFastHash};
  const bool m_extractFlags{CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS)};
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

// The backup copy of the index is matched too by the date in its path, so it is passed over as a
// Blu-ray's is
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

// An nfo can also be that of a disc in the same folder. Its entries for playlists of that aren't
// put on the file, which would take their name, or not be a movie any more.
TEST_F(TestVideoInfoScanner, ThePlaylistsInAnNfoAreNotPutOnAFileThatHasNone)
{
  for (const VideoAssetType type : {VideoAssetType::VERSION, VideoAssetType::EXTRA})
  {
    SCOPED_TRACE(static_cast<int>(type));
    const std::string folder{Folder(m_root, "Film " + std::to_string(static_cast<int>(type)))};
    const std::string film{File(folder, "Film.mkv")};
    File(folder, "movie.nfo",
         "<movies><movie><title>Film</title></movie><movie><title>Film</title><playlist>802"
         "</playlist><videoassettitle>Other</videoassettitle><videoassettype>" +
             std::to_string(static_cast<int>(type)) + "</videoassettype></movie></movies>");

    Scan();

    const int idMovie{m_db.GetMovieId(film)};
    ASSERT_GT(idMovie, 0);
    EXPECT_EQ("Film", m_db.GetMovieTitle(idMovie));
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(film)};
    EXPECT_TRUE(asset.IsAsset(VideoAssetType::VERSION));
    EXPECT_NE("Other", asset.m_assetTypeName);
  }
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
  UseTestScraper();
  Found("Film");
  Details("Film", "<details><title>Film from the scraper</title></details>");
  const std::string movie{File(m_root, "Film.mkv")};

  Scan();

  EXPECT_GT(m_db.GetMovieId(movie), 0);
  EXPECT_EQ("Film from the scraper", m_db.GetSingleValue("SELECT c00 FROM movie"));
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

// A movie without ids in the library is looked up by the one in the name of its folder or file,
// rather than taken for one that a scan has nothing to add for
TEST_F(TestVideoInfoScanner, ARefreshLooksAMovieUpByTheIdInItsName)
{
  const MetadataSources sources;
  UseTestScraper();
  FilmFound();
  // Movies are named by their files, or by their folders too, whichever the id is in the name of
  for (const auto& [folderNames, folder, file] : {std::tuple{false, "First", "Film {tmdb=100}.mkv"},
                                                  std::tuple{true, "Second {tmdb=100}", "Film.mkv"},
                                                  std::tuple{true, "Third", "Film {tmdb=100}.mkv"}})
  {
    SCOPED_TRACE(folder);
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET useFolderNames=%i WHERE idPath=%i", folderNames, m_db.GetPathId(m_root))));
    CVideoInfoTag listed;
    listed.m_strTitle = "Before";
    listed.m_strFileNameAndPath = File(Folder(m_root, folder), file);
    const int idMovie{m_db.SetDetailsForMovie(listed, KODI::ART::Artwork{})};
    ASSERT_GT(idMovie, 0);
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

    ASSERT_TRUE(Refresh(listed));

    EXPECT_EQ("Film", m_db.GetMovieTitle(m_db.GetMovieId(listed.m_strFileNameAndPath)));
  }
}

// A movie on a playlist of an image has the name of the image
TEST_F(TestVideoInfoScanner, ARefreshLooksAMovieUpByTheIdInTheNameOfItsImage)
{
  const MetadataSources sources;
  UseTestScraper();
  FilmFound();
  const std::string image{File(Folder(m_root, "Third"), "Disc {tmdb=100}.iso")};
  CVideoInfoTag listed;
  listed.m_strTitle = "Before";
  listed.m_strFileNameAndPath = URIUtils::GetBlurayPlaylistPath(image, 800);
  const int idMovie{m_db.SetDetailsForMovie(listed, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  // No playlist can be read from this image, so the movie is on the image itself now
  EXPECT_EQ("Film", m_db.GetMovieTitle(m_db.GetMovieId(image)));
}

// The name of a disc with two movies doesn't tell which of them the id is of, so it isn't used for
// either, whether both are stored on playlists or one of them as the disc. The movie is searched for
// instead, and the other one stays.
TEST_F(TestVideoInfoScanner, ARefreshDoesntLookAMovieUpByTheNameOfADiscWithTwo)
{
  static constexpr int DISC{-1};
  const MetadataSources sources;
  UseTestScraper();
  FilmFound();
  int number{0};
  for (const auto& [folderNames, idInFolder] :
       {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}})
  {
    for (const auto& [playlist, otherPlaylist] :
         {std::pair{801, 800}, std::pair{801, DISC}, std::pair{DISC, 800}})
    {
      SCOPED_TRACE(folderNames);
      SCOPED_TRACE(idInFolder);
      SCOPED_TRACE(playlist);
      SCOPED_TRACE(otherPlaylist);
      ASSERT_TRUE(
          m_db.ExecuteQuery(m_db.PrepareSQL("UPDATE path SET useFolderNames=%i WHERE idPath=%i",
                                            folderNames, m_db.GetPathId(m_root))));
      const std::string title{"Title" + std::to_string(++number)};
      const std::string folder{folderNames ? title : "Folder" + std::to_string(number)};
      const std::string name{folderNames ? "Disc" : title};
      const std::string image{File(Folder(m_root, idInFolder ? folder + " {tmdb=100}" : folder),
                                   idInFolder ? name + ".iso" : name + " {tmdb=100}.iso")};
      const auto add{[&](const std::string& movie, int moviePlaylist)
                     {
                       CVideoInfoTag tag;
                       tag.m_strTitle = movie;
                       tag.m_strFileNameAndPath =
                           moviePlaylist == DISC
                               ? image
                               : URIUtils::GetBlurayPlaylistPath(image, moviePlaylist);
                       return m_db.SetDetailsForMovie(tag, KODI::ART::Artwork{});
                     }};
      // The one stored as the disc comes first, as it would be taken for that on a playlist
      const int idFirst{otherPlaylist == DISC ? add("Other", DISC) : add("Before", playlist)};
      const int idSecond{otherPlaylist == DISC ? add("Before", playlist)
                                               : add("Other", otherPlaylist)};
      const int idMovie{otherPlaylist == DISC ? idSecond : idFirst};
      const int idOther{otherPlaylist == DISC ? idFirst : idSecond};
      ASSERT_GT(idMovie, 0);
      ASSERT_GT(idOther, 0);
      ASSERT_NE(idMovie, idOther);
      CVideoInfoTag listed;
      ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

      Refresh(listed);

      EXPECT_EQ("Before", m_db.GetMovieTitle(idMovie));

      Found(title);
      Details(title, "<details><title>Found " + title + "</title></details>");
      ASSERT_TRUE(Refresh(listed));

      const int idRefreshed{m_db.GetVideoVersionInfo(listed.m_strFileNameAndPath).m_idMedia};
      EXPECT_EQ("Found " + title, m_db.GetMovieTitle(idRefreshed));
      EXPECT_EQ("Other", m_db.GetMovieTitle(idOther));
      EXPECT_EQ(number * 2, CountMovies());
    }
  }
}

// The lookup by the ids in the library fails, and the film that the search finds is kept, not that
// of the id in the name
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheMovieFoundBySearching)
{
  const MetadataSources sources;
  UseTestScraper();
  Found("Film");
  Details("Film", "<details><title>Film</title></details>");
  Page("tmdb-200", "<details><title>Another film</title></details>");
  CVideoInfoTag listed;
  listed.m_strTitle = "Before";
  listed.SetUniqueID("300", "tmdb", true);
  listed.m_strFileNameAndPath = File(Folder(m_root, "Film (2010)"), "Film {tmdb=200}.mkv");
  const int idMovie{m_db.SetDetailsForMovie(listed, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ("Film", m_db.GetMovieTitle(m_db.GetMovieId(listed.m_strFileNameAndPath)));
}

// A film found so that has another id than the movie is only taken when the user has chosen it
TEST_F(TestVideoInfoScanner, ARefreshRefusesAMovieFoundBySearchingThatHasAnotherId)
{
  const MetadataSources sources;
  UseTestScraper();
  FilmFound();
  CVideoInfoTag listed;
  listed.m_strTitle = "Before";
  listed.SetUniqueID("300", "tmdb", true);
  listed.m_strFileNameAndPath = File(Folder(m_root, "Film (2010)"), "Film.mkv");
  const int idMovie{m_db.SetDetailsForMovie(listed, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  Refresh(listed);

  EXPECT_EQ(idMovie, m_db.GetMovieId(listed.m_strFileNameAndPath));
  EXPECT_EQ("Before", m_db.GetMovieTitle(idMovie));
}

// The scraper has nothing for the id, so the movie is searched for
TEST_F(TestVideoInfoScanner, ARefreshSearchesForAMovieWhoseIdInItsNameFindsNothing)
{
  const MetadataSources sources;
  UseTestScraper();
  FilmFound();
  CVideoInfoTag listed;
  listed.m_strTitle = "Before";
  listed.m_strFileNameAndPath = File(Folder(m_root, "Film (2010)"), "Film {tmdb=404}.mkv");
  const int idMovie{m_db.SetDetailsForMovie(listed, KODI::ART::Artwork{})};
  ASSERT_GT(idMovie, 0);
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ("Film", m_db.GetMovieTitle(m_db.GetMovieId(listed.m_strFileNameAndPath)));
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
  std::string root;
  ASSERT_TRUE(m_db.GetPathHash(m_root, root));
  ASSERT_FALSE(root.empty());

  ASSERT_TRUE(Refresh(tag));

  EXPECT_GT(m_db.GetMovieId(film), 0);
  std::string hash;
  EXPECT_TRUE(m_db.GetPathHash(m_root, hash));
  EXPECT_EQ(root, hash);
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
// A movie that an older version stored as a stack of whole discs moves to the stack of their
// playlists, and keeps what was watched of it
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

// A version that is a stack of discs isn't scanned again as its movie is refreshed. Its details are
// read from every disc, as they were by the scan.
TEST_F(TestVideoInfoScanner, ARefreshReadsEveryDiscOfAStackKeptAsAVersion)
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
      CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS, true);
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string film{File(folder, "Film.mkv")};
  const int idMovie{AddFilm(film)};
  ASSERT_GT(idMovie, 0);
  const auto playlistOf{[&folder](const std::string& part, std::chrono::hours duration)
                        {
                          const std::string playlist{URIUtils::GetBlurayPlaylistPath(
                              BlurayRipOfPlaylist(Folder(folder, part), 800), 800)};
                          XFILE::BlurayPlaylistInformation read;
                          read.playlist = 800;
                          read.duration = duration;
                          read.clipStreamsRead = true;
                          XFILE::PlayItemInformation& playItem{read.playItems.emplace_back()};
                          playItem.outTime = duration;
                          playItem.angleClips.emplace_back(1, "M2TS");
                          XFILE::StreamInformation video;
                          video.coding = XFILE::ENCODING_TYPE::VIDEO_H264;
                          video.packetIdentifier = 0x1011;
                          playItem.videoStreams.emplace_back(video);
                          const std::string disc{CURL{playlist}.GetHostName()};
                          const auto cache{CServiceBroker::GetBlurayDiscCache()};
                          cache->SetPlaylistInfo(disc, 800, read);
                          cache->SetClipStreamInfo(disc, XFILE::GetStreamClipFiles(read), {});
                          return playlist;
                        }};
  CFileItem stack{"stack://" + playlistOf("Part 1", std::chrono::hours{1}) + " , " +
                      playlistOf("Part 2", std::chrono::hours{2}),
                  false};
  File(URIUtils::AddFileToFolder(folder, "Part 1"), "Part 1.en.srt",
       "1\n00:00:00,000 --> 00:00:01,000\nHello\n");
  File(URIUtils::AddFileToFolder(folder, "Part 2"), "Part 2.de.srt",
       "1\n00:00:00,000 --> 00:00:01,000\nHallo\n");
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, stack));
  // Another, whose first part is a file in a folder with a comma, which the stack's path doubles
  const std::string mixed{Folder(folder, "Film, mixed")};
  const std::string cd1{URIUtils::AddFileToFolder(mixed, "Film cd1.mkv")};
  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv"), cd1));
  File(mixed, "Film cd1.en.srt", "1\n00:00:00,000 --> 00:00:01,000\nHello\n");
  std::string mixedPath;
  ASSERT_TRUE(XFILE::CStackDirectory::ConstructStackPath(
      {cd1, playlistOf("Part 3", std::chrono::hours{1})}, mixedPath));
  CFileItem mixedStack{mixedPath, false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, mixedStack));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo(film, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(m_db.GetMovieId(film), m_db.GetVideoVersionInfo(stack.GetPath()).m_idMedia);
  CVideoInfoTag tag;
  tag.m_iFileId = m_db.GetVideoVersionInfo(stack.GetPath()).m_idFile;
  ASSERT_TRUE(m_db.GetStreamDetails(tag));
  EXPECT_EQ("h264", tag.m_streamDetails.GetVideoCodec());
  EXPECT_EQ(3 * 60 * 60, tag.m_streamDetails.GetVideoDuration());
  ASSERT_EQ(1, tag.m_streamDetails.GetSubtitleStreamCount());
  EXPECT_EQ("eng", tag.m_streamDetails.GetSubtitleLanguage(1).AsIso6392B());
  CVideoInfoTag mixedTag;
  mixedTag.m_iFileId = m_db.GetVideoVersionInfo(mixedPath).m_idFile;
  ASSERT_TRUE(m_db.GetStreamDetails(mixedTag));
  EXPECT_LE(60 * 60, mixedTag.m_streamDetails.GetVideoDuration());
  ASSERT_EQ(1, mixedTag.m_streamDetails.GetSubtitleStreamCount());
  EXPECT_EQ("eng", mixedTag.m_streamDetails.GetSubtitleLanguage(1).AsIso6392B());
}

// The stack becomes a version of a movie beside it as it is refreshed. What was watched of the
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
// the one that is there.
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

// The stack is played while its refresh waits, on other playlists than a refresh of the discs would
// choose, with another movie on the same discs. It is refreshed on the playlists that were played.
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
  EXPECT_EQ(playlists(803), tag.m_strFileNameAndPath);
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

// Another version was made the default after that, so the movie is refreshed on that one, and the disc
// stays on the playlist it was played on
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
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
  EXPECT_EQ(cut.GetPath(), tag.m_strFileNameAndPath);
  const std::string played{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  EXPECT_EQ(tag.m_iDbId, m_db.GetVideoVersionInfo(played).m_idMedia);
  ASSERT_TRUE(m_db.GetFileInfo(played, tag));
  EXPECT_EQ(3, tag.GetPlayCount());
}
#endif

#ifdef HAVE_LIBBLURAY
// A movie on a disc that can't be written is left as it was
TEST_F(TestVideoInfoScanner, ARefreshThatCannotWriteAMovieOnADiscKeepsItsVersionsAndExtras)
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

  for (const auto& [failure, repair] :
       {std::pair<std::string, std::string>{"CREATE TRIGGER keep BEFORE UPDATE ON movie "
                                            "BEGIN SELECT RAISE(ABORT, 'kept'); END",
                                            "DROP TRIGGER keep"},
        {"ALTER TABLE rating RENAME TO away", "ALTER TABLE away RENAME TO rating"}})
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

// While the server of its disc is off, a movie gets its new details, and keeps the rest until the
// playlists of the disc can be chosen again
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieWhoseDiscIsNotThereLeavesItOnItsFile)
{
  UseTestScraper();
  FilmFound();
  const std::string disc{Folder(m_root, "Disc (2010)")};
  const std::string image{Folder(m_root, "Image (2010)")};
  const std::string stack{Folder(m_root, "Stack (2010)")};
  const std::string part1{BlurayRip(Folder(stack, "Part 1"))};
  const std::string part2{BlurayRip(Folder(stack, "Part 2"))};
  const std::string stored{Folder(m_root, "Stored (2010)")};
  const std::string mixed{Folder(m_root, "Mixed (2010)")};
  const std::string readable{URIUtils::AddFileToFolder(mixed, "Film.mkv")};
  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/h264_8bit_320x240.mkv"), readable));
  const std::string part3{BlurayRip(Folder(mixed, "Part 2"))};
  for (const auto& [file, gone] :
       {std::pair{URIUtils::GetBlurayPlaylistPath(BlurayRip(disc), 801), disc},
        std::pair{URIUtils::GetBlurayPlaylistPath(File(image, "FILM.iso"), 801), image},
        std::pair{"stack://" + URIUtils::GetBlurayPlaylistPath(part1, 801) + " , " +
                      URIUtils::GetBlurayPlaylistPath(part2, 802),
                  URIUtils::AddFileToFolder(stack, "Part 2/")},
        // Stored as the image itself, as older versions did
        std::pair{File(stored, "FILM.iso"), stored},
        // Its length isn't that of the part that is there
        std::pair{"stack://" + readable + " , " + URIUtils::GetBlurayPlaylistPath(part3, 802),
                  URIUtils::AddFileToFolder(mixed, "Part 2/")}})
  {
    SCOPED_TRACE(file);
    const int idFilm{AddFilm(file)};
    ASSERT_GT(idFilm, 0);
    m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
    ASSERT_TRUE(m_db.SetVideoUserRating(idFilm, 8, KODI::MEDIA::TYPE::MOVIE));
    SetVideoWidth(file, 1920);
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE files SET playCount=2, dateAdded='2001-02-03 04:05:06' WHERE idFile=%i",
        m_db.GetFileIdByMovie(idFilm))));
    CFileItem version{
        URIUtils::GetBlurayPlaylistPath(File(Folder(m_root, "Other disc"), "CUT.iso"), 800), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
    SetVideoWidth(version.GetPath(), 3840);
    CFileItem extra{URIUtils::AddFileToFolder(gone, "Interview.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::EXTRA, extra));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
    ASSERT_TRUE(XFILE::CDirectory::RemoveRecursive(gone));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(1, CountMovies());
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ("Film", tag.m_strTitle);
    EXPECT_EQ(8, tag.m_iUserRating);
    EXPECT_EQ(file, tag.m_strFileNameAndPath);
    EXPECT_EQ(2, tag.GetPlayCount());
    EXPECT_EQ("2001-02-03", tag.m_dateAdded.GetAsDBDate());
    EXPECT_EQ(1920, tag.m_streamDetails.GetVideoWidth());
    EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
    EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
    ASSERT_TRUE(m_db.DeleteMovie(idFilm)); // The next one has the same id
  }
}

// The play count in the nfo of a stack of discs is the movie's own while it can't be moved to the
// playlists that the nfo names
TEST_F(TestVideoInfoScanner, ARefreshOfAStackOfDiscsWithoutOneOfThemTakesThePlayCountOfItsNfo)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRip(Folder(folder, "Part 1"))};
  const std::string gone{Folder(folder, "Part 2")};
  const std::string stack{"stack://" + first + " , " + BlurayRip(gone)};
  const int idFilm{AddFilm(stack)};
  ASSERT_GT(idFilm, 0);
  File(folder, "movie.nfo",
       "<movie><title>New</title><playcount>2</playcount>" + StackOfPlaylists(801, 802) +
           "</movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(XFILE::CDirectory::RemoveRecursive(gone));
  const int files{m_db.GetSingleValueInt("SELECT COUNT(*) FROM files")};

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(stack, tag.m_strFileNameAndPath);
  EXPECT_EQ(2, tag.GetPlayCount());
  EXPECT_EQ(files, m_db.GetSingleValueInt("SELECT COUNT(*) FROM files"));

  // What has been watched of it since stays
  ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
      "UPDATE files SET playCount=3, lastPlayed='2021-02-03 04:05:06' WHERE idFile=%i",
      m_db.GetFileIdByMovie(idFilm))));
  CBookmark resumePoint;
  resumePoint.timeInSeconds = 600;
  resumePoint.totalTimeInSeconds = 6000;
  ASSERT_TRUE(m_db.AddBookMarkToFile(stack, resumePoint, CBookmark::RESUME));
  File(folder, "movie.nfo",
       "<movie><title>Newer</title><playcount>0</playcount><lastplayed>2020-01-01</lastplayed>"
       "<resume><position>60</position><total>6000</total></resume></movie>");
  CVideoInfoTag watched;
  ASSERT_TRUE(m_db.GetMovieInfo({}, watched, idFilm));

  ASSERT_TRUE(Refresh(watched));

  CVideoInfoTag kept;
  ASSERT_TRUE(m_db.GetMovieInfo({}, kept, idFilm));
  EXPECT_EQ("Newer", kept.m_strTitle);
  EXPECT_EQ(3, kept.GetPlayCount());
  EXPECT_EQ("2021-02-03", kept.m_lastPlayed.GetAsDBDate());
  EXPECT_EQ(600, kept.GetResumePoint().timeInSeconds);
}

// The index of an AVCHD disc isn't the one that a playlist's path is taken to be of
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieOnAnAvchdDiscThatIsThereDoesNotLeaveItOnItsFile)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{AvchdRip(folder)};
  const int idFilm{AddFilm(URIUtils::GetBlurayPlaylistPath(disc, 800))};
  ASSERT_GT(idFilm, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  File(folder, "movie.nfo", "<movie><title>Film</title><playlist>801</playlist></movie>");

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(idFilm, m_db.GetMovieId(URIUtils::GetBlurayPlaylistPath(disc, 801)));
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
        std::tuple{"File", "Film.mkv", trailer, "Theatrical", 3, ""},
        std::tuple{"Playlist", "", noPlaylist + cut + noPlaylist, "Theatrical", 3, "Cut"}})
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

// Another version was made the default in the information dialog, which was opened for the file of
// the first. The movie is refreshed on the new default, and keeps the first.
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheFileItsItemWasListedBy)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(folder, "Film.mkv")};
  const int idMovie{AddFilm(first)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{File(Folder(folder, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));
  const auto item{std::make_shared<CFileItem>(first, false)};
  ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));

  ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));

  ASSERT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ(idRefreshed, item->GetVideoInfoTag()->m_iDbId);
  EXPECT_EQ(version.GetPath(), item->GetVideoInfoTag()->m_strFileNameAndPath);
  EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(first).m_idMedia);
}

// The same while the refresh waits, so that the item still holds the first version. The movie is
// refreshed as it is now. The new default is in the folder of all movies, not in
// one of its own as the first version.
TEST_F(TestVideoInfoScanner, ARefreshIsOfTheVersionThatIsTheDefaultByThen)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(folder, "Film.mkv")};
  const int idMovie{AddFilm(first)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{File(m_root, "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  const auto item{std::make_shared<CFileItem>(first, false)};
  ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));
  ASSERT_EQ(first, item->GetVideoInfoTag()->m_strFileNameAndPath);
  TestRefreshingJob refresh{item, true, false};
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));

  ASSERT_TRUE(refresh.Work(m_db));

  ASSERT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ(idRefreshed, item->GetVideoInfoTag()->m_iDbId);
  EXPECT_EQ(version.GetPath(), item->GetVideoInfoTag()->m_strFileNameAndPath);
  EXPECT_EQ(version.GetPath(), item->GetDynPath());
  EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(first).m_idMedia);
  EXPECT_EQ(version.GetPath(),
            m_db.GetSingleValue(m_db.PrepareSQL("SELECT c%02d FROM movie WHERE idMovie = %i",
                                                VIDEODB_ID_BASEPATH, idRefreshed)));
}

// The new default has no nfo and only local information is used, or its folder is excluded or that of
// tv shows, or a scan passes over it. The movie can't be refreshed on it then, so it is left as it
// is, whatever is found for the first version. The item still holds that one, or is only that of its
// file.
TEST_F(TestVideoInfoScanner, ARefreshLeavesAMovieThatIsNotFoundOnItsNewDefault)
{
  int number{0};
  for (const std::string& settings :
       {std::string{}, std::string{"exclude = 1"},
        std::string{"strContent = 'tvshows', strScraper = 'metadata.local'"},
        std::string{"noUpdate = 0"}})
    for (const bool isListedAsFirst : {true, false})
    {
      SCOPED_TRACE(settings);
      SCOPED_TRACE(isListedAsFirst);
      const std::string folder{Folder(m_root, "Film " + std::to_string(++number))};
      const std::string first{File(folder, "Film.mkv")};
      File(folder, "Film.nfo", "<movie><title>New</title></movie>");
      const int idMovie{AddFilm(first)};
      ASSERT_GT(idMovie, 0);
      const std::string elsewhere{Folder(m_root, "Elsewhere " + std::to_string(number))};
      const std::string name{settings.starts_with("noUpdate") ? "Film-trailer" : "Film"};
      CFileItem version{File(elsewhere, name + ".mkv"), false};
      ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                     VideoAssetType::VERSION, version));
      if (!settings.empty())
      {
        ASSERT_TRUE(m_db.ExecuteQuery("UPDATE path SET " + settings + " WHERE idPath = " +
                                      std::to_string(m_db.GetPathId(elsewhere))));
        File(elsewhere, name + ".nfo", "<movie><title>New</title></movie>");
      }
      const auto item{std::make_shared<CFileItem>(first, false)};
      ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));
      ASSERT_TRUE(
          m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                      m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));
      if (!isListedAsFirst)
      {
        ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));
      }

      TestRefreshingJob refresh{item, true, false};
      refresh.Work(m_db);

      EXPECT_FALSE(refresh.RemovedItem());
      EXPECT_EQ("Film", m_db.GetMovieTitle(idMovie));
      EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(first).m_idMedia);
      EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
    }
}

// Nor is the first part of a stack the stack, whose nfo is found
TEST_F(TestVideoInfoScanner, ARefreshLeavesAMovieWhoseNewDefaultIsAPartOfItsStack)
{
  const std::string first{File(m_root, "Film cd1.mkv")};
  const std::string stack{"stack://" + first + " , " + File(m_root, "Film cd2.mkv")};
  File(m_root, "Film.nfo", "<movie><title>New</title></movie>");
  const int idMovie{AddFilm(stack)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{first, false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(first).m_idFile));
  const auto item{std::make_shared<CFileItem>(stack, false)};
  ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));

  TestRefreshingJob refresh{item, true, false};
  refresh.Work(m_db);

  EXPECT_FALSE(refresh.RemovedItem());
  EXPECT_EQ("Film", m_db.GetMovieTitle(idMovie));
  EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(first).m_idMedia);
  EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(stack).m_idMedia);
}

// The new default is a playlist file, which a scan passes over unless it is a .strm
TEST_F(TestVideoInfoScanner, ARefreshLeavesAMovieWhoseNewDefaultIsAPlaylistFile)
{
  for (const std::string& extension : {"m3u8", "pls", "strm"})
  {
    SCOPED_TRACE(extension);
    const std::string folder{Folder(m_root, "Film " + extension)};
    const std::string first{File(folder, "Film.mkv")};
    const int idMovie{AddFilm(first)};
    ASSERT_GT(idMovie, 0);
    const std::string elsewhere{Folder(m_root, "Cut " + extension)};
    CFileItem version{File(elsewhere, "Film." + extension), false};
    File(elsewhere, "Film.nfo", "<movie><title>New</title></movie>");
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
    ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                            m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));
    const auto item{std::make_shared<CFileItem>(first, false)};
    ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));
    item->SetArt("poster", "poster.jpg");

    TestRefreshingJob refresh{item, true, false};
    refresh.Work(m_db);

    const bool isAdded{extension == "strm"};
    EXPECT_FALSE(refresh.RemovedItem());
    const int idAfter{m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia};
    EXPECT_EQ(isAdded ? "New" : "Film", m_db.GetMovieTitle(idAfter));
    EXPECT_EQ(idAfter, m_db.GetVideoVersionInfo(first).m_idMedia);
    EXPECT_EQ(idMovie, idAfter);
    EXPECT_EQ(!isAdded, item->HasArt("poster"));
  }
}

// The new default is on a playlist of a disc that another movie is on too, so it is scanned from
// that, which the user excluded from scans. The disc isn't excluded, nor is a stack with it.
TEST_F(TestVideoInfoScanner, ARefreshLeavesAMovieOnAPlaylistThatAScanPassesOver)
{
  auto& excludes{CServiceBroker::GetSettingsComponent()
                     ->GetAdvancedSettings()
                     ->m_moviesExcludeFromScanRegExps};
  const auto before{excludes};
  for (const bool isStack : {false, true})
  {
    SCOPED_TRACE(isStack);
    const std::string folder{Folder(m_root, isStack ? "Stack (2010)" : "Film (2010)")};
    const std::string disc{BlurayRip(isStack ? Folder(folder, "Disc 1") : folder)};
    const std::string second{isStack ? BlurayRip(Folder(folder, "Disc 2")) : std::string{}};
    const auto file{[&](int playlist)
                    {
                      const std::string path{URIUtils::GetBlurayPlaylistPath(disc, playlist)};
                      return isStack ? "stack://" + path + " , " +
                                           URIUtils::GetBlurayPlaylistPath(second, playlist)
                                     : path;
                    }};
    File(folder, "movie.nfo", "<movie><title>New</title></movie>");
    const int idOther{AddFilm(file(801))};
    ASSERT_GT(idOther, 0);
    const int idMovie{AddFilm(file(800))};
    ASSERT_GT(idMovie, 0);
    ASSERT_NE(idOther, idMovie);
    const auto item{
        std::make_shared<CFileItem>(isStack ? "stack://" + disc + " , " + second : disc, false)};
    ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));

    excludes.emplace_back(R"([\\/]PLAYLIST[\\/])");
    TestRefreshingJob refresh{item, true, false};
    refresh.Work(m_db);
    excludes = before;

    EXPECT_FALSE(refresh.RemovedItem());
    EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(file(800)).m_idMedia);
    EXPECT_EQ("Film", m_db.GetMovieTitle(idMovie));
    EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(file(801)).m_idMedia);
  }
}

// The nfo of a disc gives a version that is the disc itself, and its default is on a playlist
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieWhoseOtherVersionIsTheDiscItself)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  File(folder, "movie.nfo",
       "<movies><movie><title>New</title><videoassettitle>Theatrical</videoassettitle></movie>"
       "<movie><title>New</title><isdefaultvideoversion>true</isdefaultvideoversion>"
       "<videoassettitle>Extended</videoassettitle><playlist>801</playlist></movie></movies>");
  const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const int idMovie{AddFilm(disc)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{playlist, false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CFileItem cut{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, cut));
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(playlist).m_idFile));
  const auto item{std::make_shared<CFileItem>(disc, false)};
  ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));

  TestRefreshingJob refresh{item, true, false};
  ASSERT_TRUE(refresh.Work(m_db));

  EXPECT_FALSE(refresh.RemovedItem());
  ASSERT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
  EXPECT_EQ("New", m_db.GetMovieTitle(idRefreshed));
  EXPECT_EQ(playlist, item->GetVideoInfoTag()->m_strFileNameAndPath);
  for (const std::string& file : {disc, playlist, cut.GetPath()})
  {
    EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(file).m_idMedia);
  }
  EXPECT_EQ("Theatrical", m_db.GetVideoVersionInfo(disc).m_assetTypeName);
  EXPECT_EQ("Extended", m_db.GetVideoVersionInfo(playlist).m_assetTypeName);
}

// The new default's own nfo is read, not that of the version it was listed as
TEST_F(TestVideoInfoScanner, ARefreshReadsTheNfoOfTheNewDefault)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(folder, "Film.mkv")};
  const int idMovie{AddFilm(first)};
  ASSERT_GT(idMovie, 0);
  const std::string elsewhere{Folder(m_root, "Cut")};
  CFileItem version{File(elsewhere, "Film.mkv"), false};
  File(elsewhere, "Film.nfo", "<movie><title>New</title></movie>");
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  const int idRefreshed{m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia};
  EXPECT_EQ("New", m_db.GetMovieTitle(idRefreshed));
  EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(first).m_idMedia);
}

// The nfo of the new default's disc puts the movie on a playlist that was an extra of it, or
// another version. That becomes the movie's own file.
TEST_F(TestVideoInfoScanner, ARefreshedMovieTakesTheFileOfItsOwnExtraByItsNfo)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{File(folder, "Film.mkv")};
  const std::string disc{BlurayRip(Folder(folder, "Disc"))};
  File(URIUtils::GetDirectory(disc), "index.nfo",
       "<movie><title>New</title><playlist>800</playlist></movie>");
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  const int idMovie{AddFilm(first)};
  ASSERT_GT(idMovie, 0);
  CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 801), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CFileItem extra{film, false};
  ASSERT_TRUE(
      m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie,
                         m_db.AddOrValidateVideoVersionType("Interview", VideoAssetType::EXTRA),
                         VideoAssetType::EXTRA, extra));
  ASSERT_TRUE(m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idMovie,
                                          m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(film, tag.m_strFileNameAndPath);
  EXPECT_TRUE(m_db.GetVideoVersionInfo(film).IsAsset(VideoAssetType::VERSION));
  EXPECT_EQ(tag.m_iDbId, m_db.GetVideoVersionInfo(first).m_idMedia);
}

#ifdef HAVE_LIBBLURAY
// A stack of discs is put on playlists that were an extra of the movie, or another version
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsTakesTheFileOfItsOwnVersionOrExtra)
{
  UseTestScraper();
  FilmFound();
  for (const VideoAssetType type : {VideoAssetType::VERSION, VideoAssetType::EXTRA})
  {
    SCOPED_TRACE(static_cast<int>(type));
    const std::string folder{
        Folder(Folder(m_root, std::to_string(static_cast<int>(type))), "Film (2010)")};
    const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
    const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
    const std::string discs{"stack://" + first + " , " + second};
    const int idMovie{AddFilm(discs)};
    ASSERT_GT(idMovie, 0);
    m_db.SetPlayCount(CFileItem{discs, false}, 3);
    CFileItem asset{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                        URIUtils::GetBlurayPlaylistPath(second, 801),
                    false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                   type, asset));
    CFileItem cut{File(folder, "Cut.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, cut));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idMovie));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(1, CountMovies());
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
    EXPECT_EQ(asset.GetPath(), tag.m_strFileNameAndPath);
    EXPECT_EQ(3, tag.GetPlayCount());
    EXPECT_EQ(tag.m_iDbId, m_db.GetVideoVersionInfo(asset.GetPath()).m_idMedia);
    EXPECT_EQ(tag.m_iDbId, m_db.GetVideoVersionInfo(cut.GetPath()).m_idMedia);
    ASSERT_TRUE(m_db.DeleteMovie(tag.m_iDbId));
  }
}

// Without grouping similar videos a disc offers its main playlist alone. Where that is an extra of
// the movie it stays one, and the movie stays where it was.
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieWhoseExtraIsOnTheMainPlaylist)
{
  UseTestScraper();
  FilmFound();
  for (const int playlist : {-1, 801})
  {
    SCOPED_TRACE(playlist);
    const std::string disc{
        BlurayRipOfPlaylist(Folder(m_root, "Film " + std::to_string(playlist)), 800)};
    const std::string film{playlist < 0 ? disc : URIUtils::GetBlurayPlaylistPath(disc, playlist)};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 800), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::EXTRA, extra));
    CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 802), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(1, CountMovies());
    const int idRefreshed{m_db.GetSingleValueInt("SELECT idMovie FROM movie")};
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
    EXPECT_EQ(film, tag.m_strFileNameAndPath);
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(extra.GetPath())};
    EXPECT_TRUE(asset.IsAsset(VideoAssetType::EXTRA));
    EXPECT_EQ(idRefreshed, asset.m_idMedia);
    EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
    ASSERT_TRUE(m_db.DeleteMovie(idRefreshed));
  }
}

// An nfo that adds to what the scraper finds can name a playlist for the movie: that of the extra,
// which becomes the movie's own file, or another
TEST_F(TestVideoInfoScanner, ARefreshedMovieIsOnThePlaylistOfItsOverrideNfoBesideAnExtra)
{
  UseTestScraper();
  FilmFound();
  for (const int playlist : {800, 802})
  {
    SCOPED_TRACE(playlist);
    const std::string disc{
        BlurayRipOfPlaylist(Folder(m_root, "Film " + std::to_string(playlist)), 800)};
    File(URIUtils::GetDirectory(disc), "index.nfo",
         "<movie override=\"true\"><title>New</title><playlist>" + std::to_string(playlist) +
             "</playlist></movie>");
    const int idFilm{AddFilm(URIUtils::GetBlurayPlaylistPath(disc, 801))};
    ASSERT_GT(idFilm, 0);
    CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 800), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::EXTRA, extra));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(1, CountMovies());
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
    EXPECT_EQ("New", tag.m_strTitle);
    EXPECT_EQ(URIUtils::GetBlurayPlaylistPath(disc, playlist), tag.m_strFileNameAndPath);
    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(extra.GetPath())};
    EXPECT_EQ(playlist == 800 ? VideoAssetType::VERSION : VideoAssetType::EXTRA, asset.m_assetType);
    EXPECT_EQ(tag.m_iDbId, asset.m_idMedia);
    ASSERT_TRUE(m_db.DeleteMovie(tag.m_iDbId));
  }
}

// Nor does the movie take the duration of that extra, which is an hour
TEST_F(TestVideoInfoScanner, ARefreshedMovieKeepsItsDurationBesideAnExtraOnTheMainPlaylist)
{
  static constexpr const char* DETAILS{
      R"(<details><title>Film</title><runtime>50</runtime></details>)"};
  UseTestScraper();
  Found("Film");
  Details("Film", DETAILS);
  Page("tmdb-100", DETAILS);
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 800), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, m_db.GetSingleValueInt("SELECT idMovie FROM movie")));
  EXPECT_EQ(disc, tag.m_strFileNameAndPath);
  EXPECT_EQ(50U * 60U, tag.GetDuration());
}

// The disc offers another playlist first, so that one is taken. The extra isn't made a version.
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheExtraThatAnOverrideNfoNamesButTheMovieIsNotOn)
{
  UseTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 801, 800)};
  File(URIUtils::GetDirectory(disc), "index.nfo",
       "<movie override=\"true\"><title>New</title><playlist>800</playlist></movie>");
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 800), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(idFilm, m_db.GetMovieId(URIUtils::GetBlurayPlaylistPath(disc, 801)));
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
  EXPECT_EQ(2, m_db.GetSingleValueInt("SELECT COUNT(*) FROM videoversion"));
}

// It is on the main playlist of one of the discs, which then stays the disc itself in the stack
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsDoesNotTakeAnExtraAsAPart)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idFilm{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idFilm, 0);
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(second, 801), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " + second,
            tag.m_strFileNameAndPath);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
}

// The disc offers another playlist beside that extra, which becomes a version of a similar movie
TEST_F(TestVideoInfoScanner, ARefreshedMovieWhoseOtherPlaylistJoinsAnotherKeepsItsExtra)
{
  UseTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800, 801)};
  const int idOther{AddFilm(File(Folder(m_root, "Film Extended (2010)"), "Film.mkv"))};
  ASSERT_GT(idOther, 0);
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  CFileItem extra{URIUtils::GetBlurayPlaylistPath(disc, 800), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  // The version added doesn't take the place of the other movie's own file
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const bool newIsDefault{settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT)};
  settings->SetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT, false);
  const bool refreshed{Refresh(listed)};
  settings->SetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT, newIsDefault);
  ASSERT_TRUE(refreshed);

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(idOther,
            m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, 801)).m_idMedia);
  const VideoAssetInfo asset{m_db.GetVideoVersionInfo(extra.GetPath())};
  EXPECT_TRUE(asset.IsAsset(VideoAssetType::EXTRA));
  EXPECT_EQ(idOther, asset.m_idMedia);
}
#endif

// The disc of the default version is no other file, so an item opened in the file view is still
// looked up by it
TEST_F(TestVideoInfoScanner, ARefreshOfADiscInTheFileViewIsStillOfTheDisc)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  File(folder, "movie.nfo", "<movie><title>New</title><playlist>800</playlist></movie>");
  const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  const int idMovie{AddFilm(playlist)};
  ASSERT_GT(idMovie, 0);
  const auto item{std::make_shared<CFileItem>(disc, false)};
  ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idMovie));

  ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ("New", item->GetVideoInfoTag()->m_strTitle);
  EXPECT_EQ(playlist, item->GetVideoInfoTag()->m_strFileNameAndPath);
}

// Nor is it lost when another movie is on its disc, whose nfo names the playlist of the old default
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieOnASharedDiscAfterItsDefaultChanged)
{
  UseTestScraper();
  FilmFound();
  for (const auto& [name, nfo] :
       {std::pair{"Full", "<movie><title>New</title><playlist>800</playlist></movie>"},
        std::pair{"Override",
                  "<movie override=\"true\"><title>New</title><playlist>800</playlist></movie>"},
        std::pair{
            "Later",
            "<movies><movie><title>New</title><playlist>800</playlist></movie><movie>"
            "<title>New</title><isdefaultvideoversion>true</isdefaultvideoversion>"
            "<videoassettitle>Cut</videoassettitle><playlist>801</playlist></movie></movies>"}})
  {
    // The default changed while the refresh waited, or in the dialog, which holds the new one then
    for (const bool isListedAsFirst : {true, false})
    {
      SCOPED_TRACE(name);
      SCOPED_TRACE(isListedAsFirst);
      const std::string folder{Folder(m_root, name + std::to_string(isListedAsFirst))};
      const std::string disc{BlurayRip(folder)};
      const std::string other{URIUtils::GetBlurayPlaylistPath(disc, 803)};
      const int idOther{AddOtherFilm(other)};
      ASSERT_GT(idOther, 0);
      const std::string first{URIUtils::GetBlurayPlaylistPath(disc, 800)};
      const int idFilm{AddFilm(first)};
      ASSERT_GT(idFilm, 0);
      ASSERT_NE(idFilm, idOther);
      CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 801), false};
      ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                     VideoAssetType::VERSION, version));
      File(folder, "movie.nfo", nfo);
      const auto item{std::make_shared<CFileItem>(first, false)};
      ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idFilm));
      ASSERT_TRUE(
          m_db.SetDefaultVideoVersion(VideoDbContentType::MOVIES, idFilm,
                                      m_db.GetVideoVersionInfo(version.GetPath()).m_idFile));
      if (!isListedAsFirst)
      {
        ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idFilm));
      }

      ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));

      CVideoInfoTag tag;
      const int idRefreshed{m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia};
      ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idRefreshed));
      EXPECT_EQ("New", tag.m_strTitle);
      EXPECT_EQ(version.GetPath(), tag.m_strFileNameAndPath);
      EXPECT_EQ(version.GetPath(), item->GetVideoInfoTag()->m_strFileNameAndPath);
      EXPECT_EQ(idRefreshed, m_db.GetVideoVersionInfo(first).m_idMedia);
      EXPECT_EQ("Other", m_db.GetMovieTitle(idOther));
      EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(other).m_idMedia);
    }
  }
}

// The refresh makes the movie a version of another. The item stays the file refreshed.
TEST_F(TestVideoInfoScanner, ARefreshedMovieThatJoinsAnotherIsStillItsOwnFile)
{
  UseTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string beside{File(Folder(m_root, "First"), "Film.mkv")};
  ASSERT_GT(AddFilm(beside), 0);
  const std::string film{File(Folder(m_root, "Second"), "Film.mkv")};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  const auto item{std::make_shared<CFileItem>(film, false)};
  ASSERT_TRUE(m_db.GetMovieInfo({}, *item->GetVideoInfoTag(), idFilm));

  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const bool newIsDefault{settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT)};
  settings->SetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT, false);
  const bool refreshed{TestRefreshingJob{item, true, false}.Work(m_db)};
  settings->SetBool(CSettings::SETTING_VIDEOLIBRARY_NEWVERSIONSAREDEFAULT, newIsDefault);
  ASSERT_TRUE(refreshed);

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(film, item->GetVideoInfoTag()->m_strFileNameAndPath);
  EXPECT_FALSE(item->GetVideoInfoTag()->IsDefaultVideoVersion());
}

// As by a scan, a movie with several versions isn't made a version of another without asking, but
// one with a single version is still made one of it
TEST_F(TestVideoInfoScanner, ARefreshedMovieWithVersionsJoinsNoOther)
{
  UseTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string beside{File(Folder(m_root, "First"), "Film.mkv")};
  const int idBeside{AddFilm(beside)};
  ASSERT_GT(idBeside, 0);
  const std::string film{File(Folder(m_root, "Second"), "Film.mkv")};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  CFileItem version{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(2, CountMovies());
  EXPECT_EQ(idBeside, m_db.GetVideoVersionInfo(beside).m_idMedia);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(film).m_idMedia);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);

  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idBeside));
  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(1, CountMovies());
  for (const std::string& path : {beside, film, version.GetPath()})
    EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(path).m_idMedia) << path;
}

namespace
{
class CTestHomeWindow : public CGUIWindow
{
public:
  CTestHomeWindow() : CGUIWindow(WINDOW_HOME, "") {}
  bool OnMessage(CGUIMessage& message) override
  {
    if (message.GetMessage() == GUI_MSG_NOTIFY_ALL &&
        message.GetParam1() == GUI_MSG_REFRESH_THUMBS && message.GetSenderId() == WINDOW_HOME)
      m_reloaded |= message.GetParam2();
    return true;
  }

  int m_reloaded{0};
};

//! Enough of a GUI to send messages to Home
class CTestHome
{
public:
  CTestHome()
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>(
        KODI::GUILIB::TEST::CTestGUIComponent::InfoManager::WITH);
    m_gui->GetWindowManager().Add(m_window);
  }
  ~CTestHome()
  {
    m_gui.reset();
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  //! \return what it was told to read again
  int GetReloaded()
  {
    m_gui->GetWindowManager().DispatchThreadMessages();
    return m_window->m_reloaded;
  }

private:
  CWinSystemBase* m_previousWinSystem{CServiceBroker::GetWinSystem()};
  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> m_gui;
  CTestHomeWindow* m_window{new CTestHomeWindow};
};
} // unnamed namespace

// It has the details of the items added last, and isn't told of a removal any more
TEST_F(TestVideoInfoScanner, ARefreshHasHomeReadItsItemsAgain)
{
  UseTestScraper();
  FilmFound();
  const int idFilm{AddFilm(File(Folder(m_root, "Film (2010)"), "Film.mkv"))};
  ASSERT_GT(idFilm, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  CTestHome home;

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(Video | Totals, home.GetReloaded());
}

// What the movie had from its old details goes. What the user gave it, or linked it to, stays.
TEST_F(TestVideoInfoScanner, ARefreshUpdatesAMovieInPlace)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string film{File(folder, "Film.mkv")};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
  m_db.AddTagToItem(idFilm, m_db.AddTag("Old"), KODI::MEDIA::TYPE::MOVIE);
  ASSERT_TRUE(m_db.SetVideoUserRating(idFilm, 8, KODI::MEDIA::TYPE::MOVIE));
  CVideoInfoTag show;
  show.m_strTitle = "Show";
  const int idShow{m_db.SetDetailsForTvShow({Folder(m_root, "Show")}, show, {}, {})};
  ASSERT_GT(idShow, 0);
  ASSERT_TRUE(m_db.LinkMovieToTvshow(idFilm, idShow, false));
  m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                       m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
  CFileItem version{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  {
    const auto announcements{std::make_shared<CQueuedAnnouncements>()};
    const CScopedAnnouncementManager registered{announcements};
    ASSERT_TRUE(Refresh(listed));
    EXPECT_EQ(0, announcements->CountRemoved(KODI::MEDIA::TYPE::MOVIE, idFilm));
    EXPECT_EQ(1, announcements->CountUpdated(KODI::MEDIA::TYPE::MOVIE, idFilm));
    EXPECT_EQ(0, announcements->CountAdded(KODI::MEDIA::TYPE::MOVIE, idFilm));
  }

  ASSERT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("Film", tag.m_strTitle);
  EXPECT_TRUE(tag.m_tags.empty());
  EXPECT_EQ(8, tag.m_iUserRating);
  std::vector<int> shows;
  ASSERT_TRUE(m_db.GetLinksToTvShow(idFilm, shows));
  EXPECT_EQ(std::vector<int>{idShow}, shows);
  EXPECT_EQ("Workprint", m_db.GetVideoVersionInfo(film).m_assetTypeName);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));

  // An nfo may give the rating, and name a show the movie is linked to already
  File(folder, "Film.nfo",
       "<movie><title>New</title><userrating>3</userrating><showlink>Show</showlink></movie>");
  ASSERT_TRUE(Refresh(tag));

  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(3, tag.m_iUserRating);
  shows.clear();
  ASSERT_TRUE(m_db.GetLinksToTvShow(idFilm, shows));
  EXPECT_EQ(std::vector<int>{idShow}, shows);
}

// Neither has playlists to choose from
TEST_F(TestVideoInfoScanner, ARefreshUpdatesADvdAndAStackOfFilesInPlace)
{
  UseTestScraper();
  FilmFound();
  for (const std::string& file :
       {DvdRip(Folder(m_root, "Film (2010)")),
        "stack://" + File(m_root, "Film cd1.mkv") + " , " + File(m_root, "Film cd2.mkv")})
  {
    SCOPED_TRACE(file);
    const int idFilm{AddFilm(file)};
    ASSERT_GT(idFilm, 0);
    m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    EXPECT_EQ(idFilm, m_db.GetMovieId(file));
    EXPECT_EQ("Film", m_db.GetMovieTitle(idFilm));
    ASSERT_TRUE(m_db.DeleteMovie(idFilm)); // The next one has the same id
  }
}

TEST_F(TestVideoInfoScanner, ARefreshThatCantWriteTheDetailsKeepsTheMovie)
{
  UseTestScraper();
  FilmFound();
  const std::string film{File(Folder(m_root, "Film (2010)"), "Film.mkv")};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
  m_db.AddTagToItem(idFilm, m_db.AddTag("Old"), KODI::MEDIA::TYPE::MOVIE);
  CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER no_update BEFORE UPDATE ON movie "
                                "BEGIN SELECT RAISE(ABORT, 'refused'); END"));

  EXPECT_FALSE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("Old", tag.m_strTitle);
  EXPECT_EQ(std::vector<std::string>{"Old"}, tag.m_tags);
  EXPECT_EQ(film, tag.m_strFileNameAndPath);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
}

// The refresh was asked for before the movie was removed. Nothing is written for its old id.
TEST_F(TestVideoInfoScanner, ARefreshOfAMovieThatIsGoneAddsItAgain)
{
  UseTestScraper();
  FilmFound();
  const std::string film{File(Folder(m_root, "Film (2010)"), "Film.mkv")};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(m_db.DeleteMovie(idFilm));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  EXPECT_GT(m_db.GetMovieId(film), idFilm);
  EXPECT_EQ(0, m_db.GetSingleValueInt(
                   m_db.PrepareSQL("SELECT COUNT(*) FROM uniqueid WHERE media_id = %i", idFilm)));
}

TEST_F(TestVideoInfoScanner, ARefreshTakesTheEditionInItsNameOfAMovieWithoutOne)
{
  UseTestScraper();
  FilmFound();
  for (const std::string chosen : {"", "Workprint"})
  {
    SCOPED_TRACE(chosen);
    const std::string film{
        File(Folder(m_root, "Film " + chosen), "Film {edition=Director's Cut}.mkv")};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    if (!chosen.empty())
      m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                           m_db.AddOrValidateVideoVersionType(chosen, VideoAssetType::VERSION));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    const VideoAssetInfo asset{m_db.GetVideoVersionInfo(film)};
    EXPECT_EQ(idFilm, asset.m_idMedia);
    EXPECT_EQ(chosen.empty() ? "Director's Cut" : chosen, asset.m_assetTypeName);
    ASSERT_TRUE(m_db.DeleteMovie(idFilm)); // The next one has the same id
  }
}

// As an export writes for each version of a movie. The movie it names is another one, or only the
// one refreshed.
TEST_F(TestVideoInfoScanner, ARefreshedFileThatItsNfoMakesAVersionJoinsAnotherMovie)
{
  // A version is given a frame of its file as art, for which a test has no texture cache
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSettings()};
  const bool extractThumb{settings->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB)};
  settings->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, false);

  for (const bool hasOther : {false, true})
  {
    SCOPED_TRACE(hasOther);
    const std::string root{Folder(m_root, hasOther ? "Two" : "One")};
    int idOther{-1};
    if (hasOther)
    {
      idOther = AddFilm(File(Folder(root, "Film Extended (2010)"), "Film.mkv"));
      ASSERT_GT(idOther, 0);
    }
    const std::string folder{Folder(root, "Film (2010)")};
    const std::string film{File(folder, "Film.mkv")};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
    CFileItem cut{File(Folder(root, "Cut"), "Film.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, cut));
    CFileItem extra{File(Folder(root, "Bonus"), "Interview.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::EXTRA, extra));
    File(folder, "Film.nfo",
         R"(<movie><title>Film</title><uniqueid type="tmdb" default="true">100</uniqueid>)"
         "<videoassettitle>Theatrical</videoassettitle><hasvideoversions>true</hasvideoversions>"
         "</movie>");
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    ASSERT_EQ(1, CountMovies());
    const int idMovie{hasOther ? idOther : idFilm};
    EXPECT_EQ("Film", m_db.GetMovieTitle(idMovie));
    EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(film).m_idMedia);
    EXPECT_EQ("Theatrical", m_db.GetVideoVersionInfo(film).m_assetTypeName);
    EXPECT_EQ(idMovie, m_db.GetVideoVersionInfo(cut.GetPath()).m_idMedia);
    EXPECT_TRUE(IsExtraOf(extra.GetPath(), idMovie));
    ASSERT_TRUE(m_db.DeleteMovie(idMovie));
  }

  settings->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, extractThumb);
}

#ifdef HAVE_LIBBLURAY
// Its nfo makes it a version of a movie elsewhere, which gets the versions it had too
TEST_F(TestVideoInfoScanner, ARefreshedMovieThatItsNfoMakesAVersionKeepsItsOwnVersions)
{
  const int idOther{AddFilm(File(Folder(m_root, "Film Extended (2010)"), "Film.mkv"))};
  ASSERT_GT(idOther, 0);
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  CFileItem cut{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, cut));
  File(URIUtils::GetDirectory(disc), "index.nfo",
       R"(<movie><title>Film</title><uniqueid type="tmdb" default="true">100</uniqueid>)"
       "<videoassettitle>Theatrical</videoassettitle><hasvideoversions>true</hasvideoversions>"
       "<playlist>800</playlist></movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  const auto announcements{std::make_shared<CQueuedAnnouncements>()};
  const CScopedAnnouncementManager registered{announcements};

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(1, announcements->CountRemoved(KODI::MEDIA::TYPE::MOVIE, idFilm));
  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(idOther,
            m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, 800)).m_idMedia);
  EXPECT_EQ(idOther, m_db.GetVideoVersionInfo(cut.GetPath()).m_idMedia);
}
#endif

// The playlists of its discs are chosen again, which may give it another file
TEST_F(TestVideoInfoScanner, ARefreshUpdatesAMovieOnADiscInPlace)
{
  UseTestScraper();
  FilmFound();
  CVideoInfoTag show;
  show.m_strTitle = "Show";
  const int idShow{m_db.SetDetailsForTvShow({Folder(m_root, "Show")}, show, {}, {})};
  ASSERT_GT(idShow, 0);
  const std::string stack{Folder(m_root, "Stack (2010)")};
  std::vector<std::string> files{BlurayRip(Folder(m_root, "Disc (2010)")),
                                 "stack://" + BlurayRip(Folder(stack, "Part 1")) + " , " +
                                     BlurayRip(Folder(stack, "Part 2"))};
#ifdef HAVE_LIBBLURAY
  // The disc has no such playlist now
  files.emplace_back(URIUtils::GetBlurayPlaylistPath(
      BlurayRipOfPlaylist(Folder(m_root, "Playlist (2010)"), 800), 801));
#endif
  for (const std::string& file : files)
  {
    SCOPED_TRACE(file);
    const int idFilm{AddFilm(file)};
    ASSERT_GT(idFilm, 0);
    m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
    ASSERT_TRUE(m_db.SetVideoUserRating(idFilm, 8, KODI::MEDIA::TYPE::MOVIE));
    ASSERT_TRUE(m_db.LinkMovieToTvshow(idFilm, idShow, false));
    CFileItem version{File(Folder(m_root, "Cut"), "Film.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
    CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::EXTRA, extra));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    {
      const auto announcements{std::make_shared<CQueuedAnnouncements>()};
      const CScopedAnnouncementManager registered{announcements};
      ASSERT_TRUE(Refresh(listed));
      EXPECT_EQ(0, announcements->CountRemoved(KODI::MEDIA::TYPE::MOVIE, idFilm));
      EXPECT_EQ(1, announcements->CountUpdated(KODI::MEDIA::TYPE::MOVIE, idFilm));
      EXPECT_EQ(0, announcements->CountAdded(KODI::MEDIA::TYPE::MOVIE, idFilm));
    }

    ASSERT_EQ(1, CountMovies());
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ("Film", tag.m_strTitle);
    EXPECT_EQ(8, tag.m_iUserRating);
    std::vector<int> shows;
    ASSERT_TRUE(m_db.GetLinksToTvShow(idFilm, shows));
    EXPECT_EQ(std::vector<int>{idShow}, shows);
    EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
    EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
    ASSERT_TRUE(m_db.DeleteMovie(idFilm)); // The next one has the same id
  }
}

// The first entry of the nfo has been written when the second one can't be
TEST_F(TestVideoInfoScanner, ARefreshThatFailsAfterWritingAMovieOnADiscKeepsIt)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const int idFilm{AddFilm(BlurayRip(folder))};
  ASSERT_GT(idFilm, 0);
  CFileItem version{File(Folder(m_root, "Cut"), "Film.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  File(folder, "movie.nfo",
       "<movies><movie><title>New</title></movie><movie><title>New</title><playlist>802</playlist>"
       "<videoassettitle>Extended</videoassettitle></movie></movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER no_file BEFORE INSERT ON files "
                                "WHEN NEW.strFileName = '00802.mpls' "
                                "BEGIN SELECT RAISE(ABORT, 'refused'); END"));

  EXPECT_FALSE(Refresh(listed));

  EXPECT_EQ("New", m_db.GetMovieTitle(idFilm));
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
  EXPECT_TRUE(IsExtraOf(extra.GetPath(), idFilm));
}

// The main one becomes the default version, those that are there keep their names, and a new one is
// added. The movie isn't named by one of its discs then.
TEST_F(TestVideoInfoScanner, ARefreshKeepsTheVersionsOnTheDiscOfAMovie)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  GroupSimilarVideosAutomatically();
  const std::string disc{File(Folder(Folder(m_root, "Film (2010)"), "Disc 1"), "FILM.iso")};
  const auto playlist{[&disc](int number)
                      { return URIUtils::GetBlurayPlaylistPath(disc, number); }};
  const auto named{[this](const std::string& name)
                   { return m_db.AddOrValidateVideoVersionType(name, VideoAssetType::VERSION); }};
  for (const bool isMainThere : {true, false})
  {
    SCOPED_TRACE(isMainThere);
    const int idFilm{AddFilm(playlist(801))};
    ASSERT_GT(idFilm, 0);
    m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm), named("Workprint"));
    if (isMainThere)
    {
      CFileItem version{playlist(800), false};
      ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, named("Rough cut"),
                                     VideoAssetType::VERSION, version));
    }
    CFileItemList playlists;
    for (const int number : isMainThere ? std::vector{800, 801} : std::vector{800, 801, 802})
    {
      playlists.Add(std::make_shared<CFileItem>(playlist(number), false));
      CVideoInfoTag& tag{*playlists[playlists.Size() - 1]->GetVideoInfoTag()};
      tag.SetTitle("Film");
      tag.SetUniqueID("100", "tmdb", true);
      tag.GetAssetInfo().SetTitle("Standard Edition"); // As choosing them names them
    }

    TestScanner scanner{m_settings};
    scanner.SetRefreshed(CVideoInfoScanner::ItemInPlace{.id = idFilm});
    ASSERT_EQ(isMainThere ? CInfoScanner::InfoRet::ADDED : CInfoScanner::InfoRet::HAVE_ALREADY,
              scanner.AddPlaylists(playlists));

    EXPECT_EQ(1, CountMovies());
    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ("Film", tag.m_strTitle);
    EXPECT_EQ(playlist(800), tag.m_strFileNameAndPath);
    for (const auto& item : playlists)
      EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(item->GetPath()).m_idMedia) << item->GetPath();
    EXPECT_EQ(isMainThere ? "Rough cut" : "Standard Edition",
              m_db.GetVideoVersionInfo(playlist(800)).m_assetTypeName);
    EXPECT_EQ("Workprint", m_db.GetVideoVersionInfo(playlist(801)).m_assetTypeName);
    ASSERT_TRUE(m_db.DeleteMovie(idFilm));
  }
}

// The name given to the disc itself is that of the playlist chosen for it, but that of a playlist
// isn't another one's
TEST_F(TestVideoInfoScanner, ARefreshedMovieTakesTheNameOfItsDiscToThePlaylist)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  const std::string disc{File(Folder(m_root, "Film (2010)"), "FILM.iso")};
  const std::string chosen{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  for (const auto& [file, name] :
       {std::pair{disc, "Workprint"},
        std::pair{URIUtils::GetBlurayPlaylistPath(disc, 801), "Standard Edition"}})
  {
    SCOPED_TRACE(file);
    const int idFilm{AddFilm(file)};
    ASSERT_GT(idFilm, 0);
    m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                         m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
    CFileItemList playlists;
    playlists.Add(std::make_shared<CFileItem>(chosen, false));
    playlists[0]->GetVideoInfoTag()->SetTitle("Film");
    playlists[0]->GetVideoInfoTag()->GetAssetInfo().SetTitle("Standard Edition");

    TestScanner scanner{m_settings};
    scanner.SetRefreshed(CVideoInfoScanner::ItemInPlace{.id = idFilm});
    ASSERT_EQ(CInfoScanner::InfoRet::ADDED, scanner.AddPlaylists(playlists));

    EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(chosen).m_idMedia);
    EXPECT_EQ(name, m_db.GetVideoVersionInfo(chosen).m_assetTypeName);
    EXPECT_FALSE(m_db.GetVideoVersionInfo(file).IsAsset());
    ASSERT_TRUE(m_db.DeleteMovie(idFilm));
  }
}

// None can be read from the disc, as when the user has had to choose one
TEST_F(TestVideoInfoScanner, ARefreshKeepsAMovieOnThePlaylistItHasWhenNoneIsChosen)
{
  UseTestScraper();
  FilmFound();
  const std::string disc{BlurayRip(Folder(m_root, "Film (2010)"))};
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
  CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 802), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ("Film", tag.m_strTitle);
  EXPECT_EQ(film, tag.m_strFileNameAndPath);
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(version.GetPath()).m_idMedia);
}

// The edition in the name of its disc doesn't replace the one that the user gave it there either,
// also if an nfo names that playlist for it
TEST_F(TestVideoInfoScanner, ARefreshedMovieThatStaysOnItsPlaylistKeepsItsName)
{
  UseTestScraper();
  FilmFound();
  const std::string image{File(Folder(m_root, "Film (2010)"), "Film {edition=Director's Cut}.iso")};
  const std::string rip{BlurayRip(Folder(m_root, "Film {edition=Director's Cut}"))};
  File(URIUtils::GetDirectory(rip), "index.nfo",
       "<movie><title>Film</title><playlist>800</playlist></movie>");
  const std::string other{BlurayRip(Folder(m_root, "Film (2010) {edition=Director's Cut}"))};
  File(URIUtils::GetDirectory(other), "index.nfo",
       "<movie override=\"true\"><title>Film</title><playlist>800</playlist></movie>");
  for (const std::string& disc : {image, rip, other})
  {
    SCOPED_TRACE(disc);
    const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 800)};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    m_db.UpdateMovieTitle(idFilm, "Old", VideoDbContentType::MOVIES);
    m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                         m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    EXPECT_EQ("Film", m_db.GetMovieTitle(idFilm));
    EXPECT_EQ(idFilm, m_db.GetMovieId(film));
    EXPECT_EQ("Workprint", m_db.GetVideoVersionInfo(film).m_assetTypeName);
    ASSERT_TRUE(m_db.DeleteMovie(idFilm));
  }
}

#ifdef HAVE_LIBBLURAY
// As on a plain file, though the nfo only adds to what the scraper finds
TEST_F(TestVideoInfoScanner, ARefreshedMovieOnADiscTakesTheNameInItsNfo)
{
  UseTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film (2010)"), 800)};
  File(URIUtils::GetDirectory(disc), "index.nfo",
       "<movie override=\"true\"><title>Film</title><videoassettitle>Extended</videoassettitle>"
       "</movie>");
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                       m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(idFilm, m_db.GetMovieId(film));
  EXPECT_EQ("Extended", m_db.GetVideoVersionInfo(film).m_assetTypeName);
}

// An nfo that only adds to what the scraper finds doesn't put it on the playlist it names, so the
// name of that one isn't kept
TEST_F(TestVideoInfoScanner, ARefreshedMovieTakesTheEditionInItsNameToAnotherPlaylist)
{
  UseTestScraper();
  FilmFound();
  const std::string disc{BlurayRipOfPlaylist(Folder(m_root, "Film {edition=Director's Cut}"), 800)};
  File(URIUtils::GetDirectory(disc), "index.nfo",
       "<movie override=\"true\"><title>Film</title><playlist>801</playlist></movie>");
  const int idFilm{AddFilm(URIUtils::GetBlurayPlaylistPath(disc, 801))};
  ASSERT_GT(idFilm, 0);
  m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                       m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  EXPECT_EQ(idFilm, m_db.GetMovieId(film));
  EXPECT_EQ("Director's Cut", m_db.GetVideoVersionInfo(film).m_assetTypeName);
}

// The user named the disc it was on, which is the name of the main playlist then. One that is added
// beside it takes the edition in the name of the disc.
TEST_F(TestVideoInfoScanner, ARefreshNamesAPlaylistItAddsByItsDisc)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  UseTestScraper();
  GroupSimilarVideosAutomatically();
  FilmFound();
  const std::string disc{
      BlurayRipOfPlaylist(Folder(m_root, "Film {edition=Director's Cut}"), 800, 801)};
  const int idFilm{AddFilm(disc)};
  ASSERT_GT(idFilm, 0);
  m_db.SetVideoVersion(m_db.GetFileIdByMovie(idFilm),
                       m_db.AddOrValidateVideoVersionType("Workprint", VideoAssetType::VERSION));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  ASSERT_EQ(1, CountMovies());
  for (const auto& [playlist, name] :
       {std::pair{800, "Workprint"}, std::pair{801, "Director's Cut"}})
  {
    const VideoAssetInfo asset{
        m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, playlist))};
    EXPECT_EQ(idFilm, asset.m_idMedia) << playlist;
    EXPECT_EQ(name, asset.m_assetTypeName) << playlist;
  }
}

// It moves from the disc itself, or from another playlist, to the main one
TEST_F(TestVideoInfoScanner, ARefreshKeepsWhatWasWatchedOfAMovieWithAVersionOnItsDisc)
{
  UseTestScraper();
  FilmFound();
  for (const int playlist : {-1, 801})
  {
    SCOPED_TRACE(playlist);
    const std::string disc{
        BlurayRipOfPlaylist(Folder(m_root, "Film " + std::to_string(playlist)), 800)};
    const std::string film{playlist < 0 ? disc : URIUtils::GetBlurayPlaylistPath(disc, playlist)};
    const int idFilm{AddFilm(film)};
    ASSERT_GT(idFilm, 0);
    m_db.SetPlayCount(CFileItem{film, false}, 3);
    CFileItem version{URIUtils::GetBlurayPlaylistPath(disc, 802), false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

    ASSERT_TRUE(Refresh(listed));

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
    EXPECT_EQ(URIUtils::GetBlurayPlaylistPath(disc, 800), tag.m_strFileNameAndPath);
    EXPECT_EQ(3, tag.GetPlayCount());
    CVideoInfoTag other;
    ASSERT_TRUE(m_db.GetFileInfo(version.GetPath(), other));
    EXPECT_EQ(0, other.GetPlayCount());
    ASSERT_TRUE(m_db.DeleteMovie(idFilm));
  }
}

// The disc has been replaced by one without the playlist of a version. An older version of Kodi has
// left the disc itself as another one.
TEST_F(TestVideoInfoScanner, ARefreshRemovesAVersionThatIsNoLongerOnTheDisc)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRipOfPlaylist(folder, 800)};
  const std::string film{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  XFILE::BlurayPlaylistInformation read;
  read.playlist = 800;
  XFILE::PlayItemInformation& playItem{read.playItems.emplace_back()};
  playItem.outTime = std::chrono::hours{1};
  playItem.angleClips.emplace_back(1, "M2TS");
  read.clipStreamsRead = true;
  const std::string cached{CURL{film}.GetHostName()};
  CServiceBroker::GetBlurayDiscCache()->SetPlaylistInfo(cached, 800, read);
  CServiceBroker::GetBlurayDiscCache()->SetClipStreamInfo(cached, XFILE::GetStreamClipFiles(read),
                                                          {});
  const int idFilm{AddFilm(film)};
  ASSERT_GT(idFilm, 0);
  const std::string gone{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const std::string cut{File(Folder(m_root, "Cut"), "Film.mkv")};
  for (const std::string& path : {gone, disc, cut})
  {
    CFileItem version{path, false};
    ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                   VideoAssetType::VERSION, version));
  }
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(idFilm, m_db.GetMovieId(film));
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(cut).m_idMedia);
  EXPECT_FALSE(m_db.GetVideoVersionInfo(gone).IsAsset());
  EXPECT_FALSE(m_db.GetVideoVersionInfo(disc).IsAsset());

  // Unless its nfo has it
  File(folder, "movie.nfo",
       "<movies><movie><title>Film</title><videoassettitle>Theatrical</videoassettitle>"
       "<playlist>800</playlist></movie><movie><title>Film</title>"
       "<videoassettitle>Extended</videoassettitle><playlist>801</playlist></movie></movies>");
  CFileItem version{gone, false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(idFilm, m_db.GetMovieId(film));
  EXPECT_EQ(idFilm, m_db.GetVideoVersionInfo(gone).m_idMedia);
}
#endif

// What the scan adds to the movie isn't a version it was left with, which names it for all its
// discs
TEST_F(TestVideoInfoScanner, ARefreshedDiscOfTwoVersionsKeepsItsNumber)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  const std::string folder{Folder(m_root, "Film (2010)")};
  const int idFilm{AddFilm(BlurayRip(folder))};
  ASSERT_GT(idFilm, 0);
  CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  File(folder, "movie.nfo",
       "<movies><movie><title>Film (Disc 2)</title></movie><movie><title>Film (Disc 2)</title>"
       "<playlist>802</playlist><videoassettitle>Extended</videoassettitle></movie></movies>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  // The second time it has the other version already
  for (int i = 0; i < 2; ++i)
  {
    ASSERT_TRUE(Refresh(listed));

    EXPECT_EQ("Film (Disc 2)", m_db.GetMovieTitle(idFilm));
    ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));
  }
}

// The disc it was on isn't a version elsewhere, which would name it for all its discs
TEST_F(TestVideoInfoScanner, ARefreshedMovieThatMovesToAPlaylistKeepsItsNumber)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  const std::string folder{Folder(m_root, "Film (2010)")};
  const int idFilm{AddFilm("stack://" + BlurayRip(Folder(folder, "Part 1")) + " , " +
                           BlurayRip(Folder(folder, "Part 2")))};
  ASSERT_GT(idFilm, 0);
  CFileItem extra{File(Folder(m_root, "Bonus"), "Interview.mkv"), false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::EXTRA, extra));
  File(folder, "movie.nfo",
       "<movie><title>Film (Disc 2)</title>" + StackOfPlaylists(800, 801) + "</movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_NE(listed.m_strFileNameAndPath, tag.m_strFileNameAndPath);
  EXPECT_EQ("Film (Disc 2)", tag.m_strTitle);
}

// It joins the other movie with the playlist that its nfo names, and not with the one it was on
TEST_F(TestVideoInfoScanner, ARefreshedDiscThatItsNfoMakesAVersionLeavesItsPlaylist)
{
  const Strings strings;
  ASSERT_TRUE(strings.loaded);
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  const std::string old{URIUtils::GetBlurayPlaylistPath(disc, 800)};
  const int idFilm{AddFilm(old)};
  const int idOther{AddFilm(File(Folder(m_root, "Cut"), "Film.mkv"))};
  ASSERT_GT(idFilm, 0);
  ASSERT_GT(idOther, 0);
  File(folder, "movie.nfo",
       R"(<movie><title>Film</title><uniqueid type="tmdb" default="true">100</uniqueid>)"
       "<videoassettitle>Theatrical</videoassettitle><hasvideoversions>true</hasvideoversions>"
       "<playlist>801</playlist></movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(1, CountMovies());
  EXPECT_EQ(idOther,
            m_db.GetVideoVersionInfo(URIUtils::GetBlurayPlaylistPath(disc, 801)).m_idMedia);
  EXPECT_FALSE(m_db.GetVideoVersionInfo(old).IsAsset());
}

#ifdef HAVE_LIBBLURAY
// Its other version has the playlists that are chosen for the stack
TEST_F(TestVideoInfoScanner, ARefreshedStackOfDiscsTakesTheFileOfItsOtherVersion)
{
  UseTestScraper();
  FilmFound();
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string first{BlurayRipOfPlaylist(Folder(folder, "Part 1"), 800)};
  const std::string second{BlurayRipOfPlaylist(Folder(folder, "Part 2"), 801)};
  const int idFilm{AddFilm("stack://" + first + " , " + second)};
  ASSERT_GT(idFilm, 0);
  CFileItem version{"stack://" + URIUtils::GetBlurayPlaylistPath(first, 800) + " , " +
                        URIUtils::GetBlurayPlaylistPath(second, 801),
                    false};
  ASSERT_TRUE(m_db.AddVideoAsset(VideoDbContentType::MOVIES, idFilm, VIDEO_VERSION_ID_DEFAULT,
                                 VideoAssetType::VERSION, version));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMovieInfo({}, listed, idFilm));

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(1, CountMovies());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetMovieInfo({}, tag, idFilm));
  EXPECT_EQ(version.GetPath(), tag.m_strFileNameAndPath);
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(*) FROM videoversion"));
}
#endif

// The nfo of a disc looked up for the first time makes its second entry the default
TEST_F(TestVideoInfoScanner, AFirstLookupGivesTheVersionThatTheNfoMakesTheDefault)
{
  const std::string folder{Folder(m_root, "Film (2010)")};
  const std::string disc{BlurayRip(folder)};
  File(folder, "movie.nfo",
       "<movies><movie><title>Film</title><videoassettitle>Theatrical</videoassettitle>"
       "<playlist>800</playlist></movie><movie><title>Film</title><isdefaultvideoversion>true"
       "</isdefaultvideoversion><videoassettitle>Extended</videoassettitle><playlist>801"
       "</playlist></movie></movies>");
  const auto item{std::make_shared<CFileItem>(disc, false)};

  ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));

  ASSERT_EQ(1, CountMovies());
  EXPECT_EQ(URIUtils::GetBlurayPlaylistPath(disc, 801),
            item->GetVideoInfoTag()->m_strFileNameAndPath);
  EXPECT_TRUE(item->GetVideoInfoTag()->IsDefaultVideoVersion());
}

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

  std::string hash;
  EXPECT_TRUE(m_db.GetPathHash(extras, hash));
  EXPECT_FALSE(hash.empty());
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

#ifdef HAVE_LIBBLURAY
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

// The file has an id in its name, by which a scan finds it unless the folder names the video. What
// it had from its old details goes, and what the user gave it stays.
TEST_F(TestVideoInfoScanner, ARefreshUpdatesAMusicVideoInPlace)
{
  const MetadataSources sources;
  UseTestScraper();
  const std::string video{File(Folder(m_root, "Video"), "Video {tmdb=100}.mkv")};
  Found("Video");
  static constexpr const char* OLD{"<details><title>Old</title><genre>Old</genre></details>"};
  Details("Video", OLD);
  for (const bool useFolderNames : {false, true})
  {
    SCOPED_TRACE(useFolderNames);
    ASSERT_TRUE(m_db.ExecuteQuery(m_db.PrepareSQL(
        "UPDATE path SET strContent='musicvideos', useFolderNames=%i WHERE idPath=%i",
        useFolderNames ? 1 : 0, m_db.GetPathId(m_root))));
    Page("tmdb-100", OLD);
    Scan();
    const int idVideo{m_db.GetMusicVideoId(video)};
    ASSERT_GT(idVideo, 0);
    ASSERT_TRUE(m_db.SetVideoUserRating(idVideo, 8, KODI::MEDIA::TYPE::MUSIC_VIDEO));
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetMusicVideoInfo({}, listed, idVideo));
    ASSERT_EQ("Old", listed.m_strTitle);
    Page("tmdb-100", "<details><title>New</title></details>");

    {
      const auto announcements{std::make_shared<CQueuedAnnouncements>()};
      const CScopedAnnouncementManager registered{announcements};
      ASSERT_TRUE(Refresh(listed));
      EXPECT_EQ(0, announcements->CountRemoved(KODI::MEDIA::TYPE::MUSIC_VIDEO, idVideo));
      EXPECT_EQ(1, announcements->CountUpdated(KODI::MEDIA::TYPE::MUSIC_VIDEO, idVideo));
      EXPECT_EQ(0, announcements->CountAdded(KODI::MEDIA::TYPE::MUSIC_VIDEO, idVideo));
    }

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetMusicVideoInfo(video, tag));
    EXPECT_EQ(idVideo, tag.m_iDbId);
    EXPECT_EQ("New", tag.m_strTitle);
    EXPECT_EQ(8, tag.m_iUserRating);
    EXPECT_EQ(0, m_db.GetSingleValueInt("SELECT COUNT(*) FROM genre_link"));
    m_db.DeleteMusicVideo(idVideo);
  }
}

TEST_F(TestVideoInfoScanner, ARefreshThatCantReadTheDetailsKeepsTheMusicVideo)
{
  UseTestScraper();
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("UPDATE path SET strContent='musicvideos', useFolderNames=0 WHERE idPath=%i",
                      m_db.GetPathId(m_root))));
  const std::string video{File(m_root, "Video.mkv")};
  Found("Video");
  Details("Video", "<details><title>Video</title></details>");
  Scan();
  const int idVideo{m_db.GetMusicVideoId(video)};
  ASSERT_GT(idVideo, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetMusicVideoInfo({}, listed, idVideo));
  DetailsFail("Video");

  EXPECT_FALSE(Refresh(listed));

  EXPECT_EQ(idVideo, m_db.GetMusicVideoId(video));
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

  //! A refresh of a show with all its episodes keeps one whose details can't be read. The show has
  //! no nfo, or one that overrides some of the details it is looked up for.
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

  //! A full nfo of an episode, or of one of the source's shows
  static void TitleNfo(const std::string& file, const std::string& title)
  {
    const std::string type{file.ends_with("tvshow.nfo") ? "tvshow" : "episodedetails"};
    File(URIUtils::GetDirectory(file), URIUtils::GetFileName(file),
         "<" + type + "><title>" + title + "</title></" + type + ">");
  }

  std::string EpisodeTitle(int idEpisode)
  {
    CVideoInfoTag tag;
    return m_db.GetEpisodeInfo({}, tag, idEpisode) ? tag.m_strTitle : std::string{};
  }

  bool RefreshSeason(int idShow, int season)
  {
    CVideoInfoTag tag;
    return m_db.GetSeasonInfo(m_db.GetSeasonId(idShow, season), tag) && Refresh(tag, true);
  }

  bool RefreshShow(int idShow, bool withEpisodes = true)
  {
    CVideoInfoTag tag;
    return m_db.GetTvShowInfo({}, tag, idShow) && Refresh(tag, withEpisodes);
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

TEST_F(TestVideoInfoScannerTvShows, AFileOfTwoEpisodesIsTwoEpisodes)
{
  const std::string episodes{Episode(Folder(Show("Show"), "Season 1"), "Show S01E01E02.mkv")};

  Scan();

  EXPECT_GT(m_db.GetEpisodeId(episodes, 1, 1), 0);
  EXPECT_GT(m_db.GetEpisodeId(episodes, 2, 1), 0);
  EXPECT_EQ(1, m_db.GetSingleValueInt("SELECT COUNT(DISTINCT idFile) FROM episode"));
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

// Read file by file, the rip's index and movie object were each the episode, and its playlists and
// stream were specials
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

// It is the second one of its file. What it had from its old details goes. What the user gave it
// stays, as does where it starts, and so does the first one.
TEST_F(TestVideoInfoScannerTvShows, ARefreshUpdatesAnEpisodeInPlace)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string file{File(season, "Show S01E01E02.mkv")};
  File(season, "Show S01E01E02.nfo",
       "<episodedetails><title>Old</title><director>Old</director></episodedetails>");
  Scan();
  const int idFirst{m_db.GetEpisodeId(file, 1, 1)};
  ASSERT_GT(idFirst, 0);
  const int idSecond{m_db.GetEpisodeId(file, 2, 1)};
  ASSERT_GT(idSecond, 0);
  ASSERT_TRUE(m_db.SetVideoUserRating(idSecond, 8, KODI::MEDIA::TYPE::EPISODE));
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idSecond));
  CBookmark start;
  start.timeInSeconds = 2520;
  m_db.AddBookMarkForEpisode(listed, start);
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idSecond));
  File(season, "Show S01E01E02.nfo", "<episodedetails><title>New</title></episodedetails>");

  const auto item{std::make_shared<CFileItem>(listed)};
  {
    const auto announcements{std::make_shared<CQueuedAnnouncements>()};
    const CScopedAnnouncementManager registered{announcements};
    ASSERT_TRUE((TestRefreshingJob{item, true, false}.Work(m_db)));
    EXPECT_EQ(0, announcements->CountRemoved(KODI::MEDIA::TYPE::EPISODE, idSecond));
    EXPECT_EQ(1, announcements->CountUpdated(KODI::MEDIA::TYPE::EPISODE, idSecond));
    EXPECT_EQ(0, announcements->CountAdded(KODI::MEDIA::TYPE::EPISODE, idSecond));
  }

  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ(idSecond, item->GetVideoInfoTag()->m_iDbId);
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idSecond));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(2, tag.m_iEpisode);
  EXPECT_EQ(8, tag.m_iUserRating);
  EXPECT_EQ(file, tag.m_strFileNameAndPath);
  EXPECT_EQ(0, m_db.GetSingleValueInt(m_db.PrepareSQL(
                   "SELECT COUNT(*) FROM director_link WHERE media_id = %i", idSecond)));
  start.timeInSeconds = 0;
  ASSERT_TRUE(m_db.GetBookMarkForEpisode(idSecond, start));
  EXPECT_DOUBLE_EQ(2520, start.timeInSeconds);
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idFirst));
  EXPECT_EQ("Old", tag.m_strTitle);
}

// Its details can't be read, or can't be written
TEST_F(TestVideoInfoScannerTvShows, ARefreshThatFailsKeepsTheEpisode)
{
  UseTestScraper();
  const std::string show{Folder(m_root, "Show")};
  File(show, "tvshow.nfo",
       "<tvshow><title>Show</title><episodeguide>guide</episodeguide></tvshow>");
  Page("guide", "<episodeguide><episode><title>First</title><url>first</url>"
                "<epnum>1</epnum><season>1</season></episode></episodeguide>");
  Page("first", "<details><title>Old</title><director>Old</director></details>");
  const std::string file{File(Folder(show, "Season 1"), "Show S01E01.mkv")};
  Scan();
  const int idEpisode{m_db.GetEpisodeId(file, 1, 1)};
  ASSERT_GT(idEpisode, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idEpisode));

  for (const bool isRead : {false, true})
  {
    SCOPED_TRACE(isRead);
    Page("first", isRead ? "<details><title>New</title></details>" : "<error/>");
    if (isRead)
    {
      ASSERT_TRUE(m_db.ExecuteQuery("CREATE TRIGGER no_update BEFORE UPDATE ON episode "
                                    "BEGIN SELECT RAISE(ABORT, 'refused'); END"));
    }

    EXPECT_FALSE(Refresh(listed));

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idEpisode));
    EXPECT_EQ("Old", tag.m_strTitle);
    EXPECT_EQ(std::vector<std::string>{"Old"}, tag.m_director);
  }
}

// The nfo now names the playlist that the episode is on the disc. What was watched of the disc is
// the episode's, unless another one is on the disc too.
TEST_F(TestVideoInfoScannerTvShows, ARefreshMovesAnEpisodeToItsPlaylist)
{
  const std::string show{Show("Show")};
  for (const bool isShared : {false, true})
  {
    SCOPED_TRACE(isShared);
    const std::string disc{BlurayRip(Folder(show, isShared ? "Show.S02E01" : "Show.S01E01"))};
    const std::string nfo{"<episodedetails><title>1</title>"};
    File(URIUtils::GetDirectory(disc), "index.nfo", nfo + "</episodedetails>");
    Scan();
    const int idEpisode{m_db.GetEpisodeId(disc, 1, isShared ? 2 : 1)};
    ASSERT_GT(idEpisode, 0);
    CVideoInfoTag listed;
    ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idEpisode));
    CBookmark start;
    start.timeInSeconds = 60;
    m_db.AddBookMarkForEpisode(listed, start);
    m_db.SetPlayCount(CFileItem{disc, false}, 3);
    CBookmark resumePoint;
    resumePoint.timeInSeconds = 120;
    resumePoint.totalTimeInSeconds = 3600;
    ASSERT_TRUE(m_db.AddBookMarkToFile(disc, resumePoint, CBookmark::RESUME));
    CBookmark bookmark;
    bookmark.timeInSeconds = 300;
    ASSERT_TRUE(m_db.AddBookMarkToFile(disc, bookmark));
    // The playlist may have been stopped as well, as when it was played from the disc's menu
    const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 800)};
    resumePoint.timeInSeconds = 90;
    ASSERT_TRUE(m_db.AddBookMarkToFile(playlist, resumePoint, CBookmark::RESUME));
    int idOther{-1};
    if (isShared)
    {
      CVideoInfoTag other;
      other.m_strTitle = "2";
      other.m_strFileNameAndPath = disc;
      other.m_iSeason = 2;
      other.m_iEpisode = 2;
      idOther = m_db.SetDetailsForEpisode(other, {}, listed.m_iIdShow,
                                          m_db.AddNewEpisode(listed.m_iIdShow, other));
      ASSERT_GT(idOther, 0);
      ASSERT_TRUE(m_db.GetEpisodeInfo({}, other, idOther));
      m_db.AddBookMarkForEpisode(other, start);
    }
    ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idEpisode));
    File(URIUtils::GetDirectory(disc), "index.nfo",
         nfo + "<playlist>800</playlist></episodedetails>");

    ASSERT_TRUE(Refresh(listed));

    CVideoInfoTag tag;
    ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idEpisode));
    EXPECT_EQ(playlist, tag.m_strFileNameAndPath);
    EXPECT_EQ(isShared ? 0 : 3, tag.GetPlayCount());
    EXPECT_EQ(isShared ? 90 : 120, tag.GetResumePoint().timeInSeconds);
    EXPECT_EQ(1,
              m_db.GetSingleValueInt(m_db.PrepareSQL(
                  "SELECT COUNT(*) FROM bookmark JOIN episode ON episode.idFile = bookmark.idFile "
                  "WHERE episode.idEpisode = %i AND bookmark.type = %i",
                  idEpisode, static_cast<int>(CBookmark::RESUME))));
    VECBOOKMARKS bookmarks;
    m_db.GetBookMarksForFile(playlist, bookmarks);
    EXPECT_EQ(isShared ? 0U : 1U, bookmarks.size());
    EXPECT_FALSE(m_db.GetBookMarkForEpisode(idEpisode, start));
    if (isShared)
    {
      ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, idOther));
      EXPECT_EQ(disc, tag.m_strFileNameAndPath);
      EXPECT_EQ(3, tag.GetPlayCount());
      EXPECT_TRUE(m_db.GetBookMarkForEpisode(idOther, start));
    }
  }
}

// They move to the playlists that their nfos name one by one, and back again. The last one to go
// isn't the only one on the disc, nor is the first one to come back.
TEST_F(TestVideoInfoScannerTvShows, ARefreshKeepsWhatWasWatchedOfTheEpisodesOfADiscApart)
{
  const std::string disc{BlurayRip(Folder(Show("Show"), "Show.S01E01E02"))};
  const auto writeNfos{
      [&disc](bool withPlaylists)
      {
        for (const char* number : {"1", "2"})
          File(URIUtils::GetDirectory(disc), "index-S01E0" + std::string{number} + ".nfo",
               "<episodedetails><title>" + std::string{number} + "</title>" +
                   (withPlaylists ? "<playlist>80" + std::string{number} + "</playlist>" : "") +
                   "</episodedetails>");
      }};
  writeNfos(false);
  Scan();
  ASSERT_EQ(2, CountEpisodes());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const std::array episodes{m_db.GetEpisodeId(disc, 1, 1), m_db.GetEpisodeId(disc, 2, 1)};
  const std::array playlists{URIUtils::GetBlurayPlaylistPath(disc, 801),
                             URIUtils::GetBlurayPlaylistPath(disc, 802)};
  const auto expectUnwatched{[this, &episodes](const std::array<std::string, 2>& files)
                             {
                               for (const size_t i : {0, 1})
                               {
                                 SCOPED_TRACE(i);
                                 CVideoInfoTag tag;
                                 ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, episodes[i]));
                                 EXPECT_EQ(files[i], tag.m_strFileNameAndPath);
                                 EXPECT_EQ(0, tag.GetPlayCount());
                               }
                             }};

  m_db.SetPlayCount(CFileItem{disc, false}, 3);
  writeNfos(true);
  ASSERT_TRUE(RefreshShow(idShow));
  expectUnwatched(playlists);

  m_db.SetPlayCount(CFileItem{disc, false}, 0);
  m_db.SetPlayCount(CFileItem{playlists[0], false}, 2);
  writeNfos(false);
  ASSERT_TRUE(RefreshShow(idShow));
  expectUnwatched({disc, disc});
}

// The library has only the first one so far, which goes back to the disc as the second one is added
TEST_F(TestVideoInfoScannerTvShows, ARefreshDoesNotGiveANewEpisodeOfADiscWhatWasWatchedOfAnother)
{
  const std::string disc{BlurayRip(Folder(Show("Show"), "Show.S01E01E02"))};
  const std::string folder{URIUtils::GetDirectory(disc)};
  File(folder, "index-S01E01.nfo",
       "<episodedetails><title>1</title><playlist>801</playlist></episodedetails>");
  Scan();
  ASSERT_EQ(1, CountEpisodes());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const std::string playlist{URIUtils::GetBlurayPlaylistPath(disc, 801)};
  const int idFirst{m_db.GetEpisodeId(playlist, 1, 1)};
  ASSERT_GT(idFirst, 0);
  m_db.SetPlayCount(CFileItem{playlist, false}, 2);
  File(folder, "index-S01E01.nfo", "<episodedetails><title>1</title></episodedetails>");
  File(folder, "index-S01E02.nfo", "<episodedetails><title>2</title></episodedetails>");

  ASSERT_TRUE(RefreshShow(idShow));

  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ(idFirst, m_db.GetEpisodeId(disc, 1, 1));
  CVideoInfoTag second;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, second, m_db.GetEpisodeId(disc, 2, 1)));
  EXPECT_EQ(disc, second.m_strFileNameAndPath);
  EXPECT_EQ(0, second.GetPlayCount());
}

// The show has two folders. What it had from its old details goes. What the user gave it and its
// seasons and episodes, or linked it to, stays.
TEST_F(TestVideoInfoScannerTvShows, ARefreshUpdatesAShowInPlace)
{
  const std::string show{Folder(m_root, "Show")};
  const std::string more{Folder(m_root, "Show more")};
  for (const std::string& folder : {show, more})
    TitleNfo(folder + "tvshow.nfo", "Old");
  const std::string first{File(show, "Show S01E01.mkv")};
  const std::string second{File(show, "Show S01E02.mkv")};
  const std::string third{File(more, "Show S02E01.mkv")};
  for (const std::string& file : {first, second, third})
    TitleNfo(URIUtils::ReplaceExtension(file, ".nfo"), "Old");
  Scan();
  ASSERT_EQ(1, CountShows());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const int idFirst{m_db.GetEpisodeId(first, 1, 1)};
  const int idSecond{m_db.GetEpisodeId(second, 2, 1)};
  const int idThird{m_db.GetEpisodeId(third, 1, 2)};
  ASSERT_GT(idFirst, 0);
  ASSERT_GT(idSecond, 0);
  ASSERT_GT(idThird, 0);
  const int idSeason{m_db.GetSeasonId(idShow, 2)};
  ASSERT_GT(idSeason, 0);
  using KODI::MEDIA::TYPE;
  ASSERT_TRUE(m_db.SetVideoUserRating(idShow, 8, TYPE::TV_SHOW));
  ASSERT_TRUE(m_db.SetVideoUserRating(idSeason, 7, TYPE::SEASON));
  ASSERT_TRUE(m_db.SetVideoUserRating(idThird, 6, TYPE::EPISODE));
  ASSERT_TRUE(
      m_db.ExecuteQuery("UPDATE seasons SET name = 'Name', plot = 'Plot' WHERE season = 2"));
  m_db.AddTagToItem(idShow, m_db.AddTag("Old"), TYPE::TV_SHOW);
  ASSERT_TRUE(m_db.SetArtForItem(idShow, KODI::MEDIA::NameOf(TYPE::TV_SHOW), "banner", "old.jpg"));
  const int idMovie{AddFilm(File(m_root, "Film.mkv"))};
  ASSERT_TRUE(m_db.LinkMovieToTvshow(idMovie, idShow, false));

  // Only the show is refreshed
  for (const std::string& folder : {show, more})
    TitleNfo(folder + "tvshow.nfo", "New");
  {
    const auto announcements{std::make_shared<CQueuedAnnouncements>()};
    const CScopedAnnouncementManager registered{announcements};
    ASSERT_TRUE(RefreshShow(idShow, false));
    EXPECT_EQ(1, announcements->CountUpdated(TYPE::TV_SHOW, idShow));
    EXPECT_EQ(0, announcements->CountAdded(TYPE::TV_SHOW, idShow));
  }
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetTvShowInfo({}, tag, idShow));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(8, tag.m_iUserRating);
  EXPECT_EQ(std::vector<std::string>{"Old"}, tag.m_tags);
  EXPECT_EQ("Old", EpisodeTitle(idFirst));

  // And with its episodes
  for (const std::string& folder : {show, more})
    TitleNfo(folder + "tvshow.nfo", "Newer");
  for (const std::string& file : {first, second, third})
    TitleNfo(URIUtils::ReplaceExtension(file, ".nfo"), "New");
  {
    const auto announcements{std::make_shared<CQueuedAnnouncements>()};
    const CScopedAnnouncementManager registered{announcements};
    ASSERT_TRUE(RefreshShow(idShow));
    EXPECT_EQ(0, announcements->CountRemoved(TYPE::TV_SHOW, idShow));
    EXPECT_EQ(1, announcements->CountUpdated(TYPE::TV_SHOW, idShow));
    EXPECT_EQ(0, announcements->CountAdded(TYPE::TV_SHOW, idShow));
    for (const int idEpisode : {idFirst, idSecond, idThird})
    {
      EXPECT_EQ(0, announcements->CountRemoved(TYPE::EPISODE, idEpisode));
      EXPECT_EQ(1, announcements->CountUpdated(TYPE::EPISODE, idEpisode));
      EXPECT_EQ(0, announcements->CountAdded(TYPE::EPISODE, idEpisode));
    }
  }

  EXPECT_EQ(1, CountShows());
  EXPECT_EQ(3, CountEpisodes());
  tag.Reset();
  ASSERT_TRUE(m_db.GetTvShowInfo({}, tag, idShow));
  EXPECT_EQ("Newer", tag.m_strTitle);
  EXPECT_EQ(8, tag.m_iUserRating);
  EXPECT_TRUE(tag.m_tags.empty());
  EXPECT_EQ("", m_db.GetArtForItem(idShow, KODI::MEDIA::NameOf(TYPE::TV_SHOW), "banner"));
  std::vector<int> shows;
  ASSERT_TRUE(m_db.GetLinksToTvShow(idMovie, shows));
  EXPECT_EQ(std::vector<int>{idShow}, shows);
  for (const int idEpisode : {idFirst, idSecond, idThird})
    EXPECT_EQ("New", EpisodeTitle(idEpisode)) << idEpisode;
  EXPECT_EQ(6, m_db.GetVideoUserRating(idThird, TYPE::EPISODE));
  EXPECT_EQ(idSeason, m_db.GetSeasonId(idShow, 2));
  EXPECT_EQ("Name7Plot", m_db.GetSingleValue("SELECT name || userrating || plot FROM seasons "
                                             "WHERE season = 2"));
}

// Its episodes are in both folders of the show. The other season is left as it is.
TEST_F(TestVideoInfoScannerTvShows, ARefreshUpdatesASeasonInPlace)
{
  UseTextureCache();
  const std::string show{Folder(m_root, "Show")};
  const std::string more{Folder(m_root, "Show more")};
  for (const std::string& folder : {show, more})
    TitleNfo(folder + "tvshow.nfo", "Show");
  const std::string first{File(show, "Show S01E01.mkv")};
  const std::string second{File(more, "Show S01E02.mkv")};
  const std::string other{File(show, "Show S02E01.mkv")};
  for (const std::string& file : {first, second, other})
    TitleNfo(URIUtils::ReplaceExtension(file, ".nfo"), "Old");
  const std::string oldPoster{File(show, "season01-poster.jpg")};
  // Art is looked for anyway where another season has none
  File(show, "season-specials-poster.jpg");
  File(show, "season02-poster.jpg");
  File(show, "season-all-poster.jpg");
  Scan();
  ASSERT_EQ(1, CountShows());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const int idFirst{m_db.GetEpisodeId(first, 1, 1)};
  const int idSecond{m_db.GetEpisodeId(second, 2, 1)};
  const int idOther{m_db.GetEpisodeId(other, 1, 2)};
  const int idSeason{m_db.GetSeasonId(idShow, 1)};
  using KODI::MEDIA::TYPE;
  const auto poster{
      [&] { return m_db.GetArtForItem(idSeason, KODI::MEDIA::NameOf(TYPE::SEASON), "poster"); }};
  ASSERT_EQ(oldPoster, poster());
  ASSERT_TRUE(m_db.SetVideoUserRating(idSeason, 7, TYPE::SEASON));
  ASSERT_TRUE(
      m_db.ExecuteQuery("UPDATE seasons SET name = 'Name', plot = 'Plot' WHERE season = 1"));
  for (const std::string& file : {first, second, other})
    TitleNfo(URIUtils::ReplaceExtension(file, ".nfo"), "New");
  ASSERT_TRUE(XFILE::CFile::Delete(oldPoster));
  const std::string newPoster{File(show, "season01-poster.png")};

  ASSERT_TRUE(RefreshSeason(idShow, 1));

  EXPECT_EQ(3, CountEpisodes());
  EXPECT_EQ("New", EpisodeTitle(idFirst));
  EXPECT_EQ("New", EpisodeTitle(idSecond));
  EXPECT_EQ("Old", EpisodeTitle(idOther));
  EXPECT_EQ(idSeason, m_db.GetSeasonId(idShow, 1));
  EXPECT_EQ("Name7Plot", m_db.GetSingleValue("SELECT name || userrating || plot FROM seasons "
                                             "WHERE season = 1"));
  EXPECT_EQ(newPoster, poster());

  // It stays if another one can't be written
  ASSERT_TRUE(XFILE::CFile::Delete(newPoster));
  File(show, "season01-poster.jpg");
  ASSERT_TRUE(m_db.ExecuteQuery(
      "CREATE TRIGGER no_art BEFORE INSERT ON art "
      "WHEN new.media_type = 'season' BEGIN SELECT RAISE(ABORT, 'refused'); END"));
  RefreshSeason(idShow, 1);
  EXPECT_EQ(newPoster, poster());
  ASSERT_TRUE(m_db.ExecuteQuery("DROP TRIGGER no_art"));
  ASSERT_TRUE(XFILE::CFile::Delete(oldPoster));
  File(show, "season01-poster.png");

  // Nor does it keep one that isn't there any more
  ASSERT_TRUE(XFILE::CFile::Delete(newPoster));
  ASSERT_TRUE(RefreshSeason(idShow, 1));
  EXPECT_EQ("", poster());
}

// Its files don't tell which season they are of
TEST_F(TestVideoInfoScannerTvShows, ARefreshOfASeasonNamedByDateReadsItsArtAgain)
{
  UseTextureCache();
  const std::string show{Show("Show")};
  File(show, "Show 2010-05-01.mkv");
  File(show, "Show 2010-05-01.nfo",
       "<episodedetails><title>1</title><season>1</season><episode>1</episode></episodedetails>");
  // Art is looked for anyway where another season has none
  File(show, "season-specials-poster.jpg");
  File(show, "season-all-poster.jpg");
  const std::string oldPoster{File(show, "season01-poster.jpg")};
  Scan();
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const auto poster{[&]
                    {
                      return m_db.GetArtForItem(m_db.GetSeasonId(idShow, 1),
                                                KODI::MEDIA::NameOf(KODI::MEDIA::TYPE::SEASON),
                                                "poster");
                    }};
  ASSERT_EQ(oldPoster, poster());
  ASSERT_TRUE(XFILE::CFile::Delete(oldPoster));
  const std::string newPoster{File(show, "season01-poster.png")};

  ASSERT_TRUE(RefreshSeason(idShow, 1));

  EXPECT_EQ(newPoster, poster());
}

// The nfo of the show now names another one, which it is added to with its episodes
TEST_F(TestVideoInfoScannerTvShows, ARefreshedShowThatIsAnotherOneJoinsIt)
{
  const std::string show{Folder(m_root, "Show")};
  TitleNfo(show + "tvshow.nfo", "Show");
  const std::string first{Episode(show, "Show S01E01.mkv")};
  const std::string wrong{Folder(m_root, "Wrong")};
  TitleNfo(wrong + "tvshow.nfo", "Wrong");
  const std::string second{Episode(wrong, "Show S01E02.mkv")};
  Scan();
  ASSERT_EQ(2, CountShows());
  const int idShow{m_db.GetTvShowId(show)};
  const int idWrong{m_db.GetTvShowId(wrong)};
  TitleNfo(wrong + "tvshow.nfo", "Show");
  const auto announcements{std::make_shared<CQueuedAnnouncements>()};
  const CScopedAnnouncementManager registered{announcements};

  ASSERT_TRUE(RefreshShow(idWrong));

  EXPECT_EQ(1, announcements->CountRemoved(KODI::MEDIA::TYPE::TV_SHOW, idWrong));
  EXPECT_EQ(1, CountShows());
  EXPECT_EQ(idShow, m_db.GetTvShowId(wrong));
  EXPECT_EQ(2, m_db.GetSingleValueInt(
                   m_db.PrepareSQL("SELECT COUNT(*) FROM episode WHERE idShow = %i", idShow)));
  EXPECT_GT(m_db.GetEpisodeId(second, 2, 1), 0);
}

// The library numbers the episodes of the file otherwise than the file is named
TEST_F(TestVideoInfoScannerTvShows, ARefreshedFileKeepsTheEpisodesItLists)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string file{Episode(season, "Show S01E01E02.mkv")};
  Scan();
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const int idFirst{m_db.GetEpisodeId(file, 1, 1)};
  const int idSecond{m_db.GetEpisodeId(file, 2, 1)};
  ASSERT_GT(idFirst, 0);
  ASSERT_GT(idSecond, 0);
  const auto renumber{[this](int idEpisode, int number)
                      {
                        ASSERT_TRUE(m_db.ExecuteQuery(
                            m_db.PrepareSQL("UPDATE episode SET c%02d = %i WHERE idEpisode = %i",
                                            VIDEODB_ID_EPISODE_EPISODE, number, idEpisode)));
                      }};

  // Renumbered as a whole
  renumber(idFirst, 11);
  renumber(idSecond, 12);
  ASSERT_TRUE(RefreshShow(idShow));
  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ(idFirst, m_db.GetEpisodeId(file, 1, 1));
  EXPECT_EQ(idSecond, m_db.GetEpisodeId(file, 2, 1));

  // The file holds the second still, and another one that isn't the first. As that can't be read
  // yet, the first one stays.
  renumber(idFirst, 3);
  ASSERT_TRUE(XFILE::CFile::Delete(URIUtils::ReplaceExtension(file, ".nfo")));
  ASSERT_TRUE(RefreshShow(idShow));
  EXPECT_EQ(2, CountEpisodes());
  EXPECT_NE("", EpisodeTitle(idFirst));

  // It goes once the other one is there
  for (const char* number : {"1", "2"})
    File(
        season, "Show S01E01E02-S01E0" + std::string{number} + ".nfo",
        "<episodedetails><title>" + std::string{number} +
            "</title><fileinfo><streamdetails><video><width>720</width><height>576</height></video>"
            "</streamdetails></fileinfo></episodedetails>");
  ASSERT_TRUE(RefreshShow(idShow));
  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ(idSecond, m_db.GetEpisodeId(file, 2, 1));
  EXPECT_GT(m_db.GetEpisodeId(file, 1, 1), idSecond);
  EXPECT_EQ("", EpisodeTitle(idFirst));
  CStreamDetails streams;
  ASSERT_TRUE(m_db.GetStreamDetails(file, streams));
  EXPECT_EQ(720, streams.GetVideoWidth());
}

// The file holds episodes of the other season, which the library has under other numbers
TEST_F(TestVideoInfoScannerTvShows, ARefreshedSeasonLeavesTheEpisodesOfAnother)
{
  const std::string show{Show("Show")};
  const std::string file{Episode(show, "Show S01E01E02.mkv")};
  Episode(show, "Show S01E09.mkv");
  Scan();
  ASSERT_EQ(3, CountEpisodes());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  ASSERT_GT(m_db.AddSeason(idShow, 2), 0);
  ASSERT_TRUE(m_db.ExecuteQuery("UPDATE episode SET c12 = 2, c13 = c13 + 10 WHERE c13 < 9"));

  ASSERT_TRUE(RefreshSeason(idShow, 1));

  EXPECT_EQ(3, CountEpisodes());
  EXPECT_GT(m_db.GetEpisodeId(file, 11, 2), 0);
  EXPECT_GT(m_db.GetEpisodeId(file, 12, 2), 0);
}

// It is named by its date, which doesn't tell which of the two it is, but its nfo can
TEST_F(TestVideoInfoScannerTvShows, ARefreshKeepsTheEpisodesOfAFileNamedByItsDate)
{
  const std::string show{Show("Show")};
  const std::string file{File(show, "Show 2010-05-01.mkv")};
  File(show, "Show 2010-05-01.nfo",
       "<episodedetails><title>1</title><season>1</season><episode>1</episode></episodedetails>");
  Scan();
  ASSERT_EQ(1, CountEpisodes());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  CVideoInfoTag second;
  second.m_strTitle = "2";
  second.m_strFileNameAndPath = file;
  second.m_iSeason = 1;
  second.m_iEpisode = 2;
  const int idSecond{
      m_db.SetDetailsForEpisode(second, {}, idShow, m_db.AddNewEpisode(idShow, second))};
  ASSERT_GT(idSecond, 0);
  const int idFirst{m_db.GetEpisodeId(file, 1, 1)};

  File(show, "Show 2010-05-01.nfo",
       "<episodedetails><title>New</title><season>1</season><episode>2</episode></episodedetails>");
  ASSERT_TRUE(RefreshShow(idShow));
  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ("1", EpisodeTitle(idFirst));
  EXPECT_EQ("New", EpisodeTitle(idSecond));

  File(show, "Show 2010-05-01.nfo", "<episodedetails><title>Newer</title></episodedetails>");
  RefreshShow(idShow);
  EXPECT_EQ(2, CountEpisodes());
  EXPECT_EQ("1", EpisodeTitle(idFirst));
  EXPECT_EQ("New", EpisodeTitle(idSecond));
}

// An episode can't be looked up, and the first of the show's folders is offline
TEST_F(TestVideoInfoScannerTvShows, ARefreshOfAShowKeepsTheEpisodesItCantRead)
{
  UseTestScraper();
  const std::string details{
      "<details><title>Old</title><episodeguide>guide</episodeguide></details>"};
  for (const char* title : {"Show", "Show more"})
  {
    Found(title);
    Details(title, details);
  }
  Page("guide",
       "<episodeguide><episode><title>1</title><url>1</url><epnum>1</epnum><season>1</season>"
       "</episode><episode><title>2</title><url>2</url><epnum>2</epnum><season>1</season>"
       "</episode><episode><title>3</title><url>3</url><epnum>3</epnum><season>1</season>"
       "</episode></episodeguide>");
  for (const char* page : {"1", "2", "3"})
    Page(page, "<details><title>Old</title></details>");
  const std::string offline{Folder(m_root, "Show")};
  const std::string show{Folder(m_root, "Show more")};
  const std::string first{File(offline, "Show S01E01.mkv")};
  const std::string second{File(show, "Show S01E02.mkv")};
  const std::string third{File(show, "Show S01E03.mkv")};
  Scan();
  ASSERT_EQ(1, CountShows());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const int idFirst{m_db.GetEpisodeId(first, 1, 1)};
  const int idSecond{m_db.GetEpisodeId(second, 2, 1)};
  const int idThird{m_db.GetEpisodeId(third, 3, 1)};
  ASSERT_GT(idFirst, 0);
  ASSERT_GT(idSecond, 0);
  ASSERT_GT(idThird, 0);
  std::string newDetails{details};
  StringUtils::Replace(newDetails, "Old", "New");
  // What is found by the name of the first folder is the show, also in the other one
  Details("Show", newDetails);
  SearchFails("Show more");
  Page("1", "<details><title>New</title></details>");
  Page("2", "<error/>");
  Page("3", "<details><title>New</title></details>");
  const std::string poster{File(show, "poster.jpg")};
  UseTextureCache();
  ASSERT_TRUE(XFILE::CDirectory::RemoveRecursive(offline));

  ASSERT_TRUE(RefreshShow(idShow));

  EXPECT_EQ(3, CountEpisodes());
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetTvShowInfo({}, tag, idShow));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ(poster, m_db.GetArtForItem(idShow, "tvshow", "poster"));
  EXPECT_EQ("Old", EpisodeTitle(idFirst));
  EXPECT_EQ("Old", EpisodeTitle(idSecond));
  EXPECT_EQ("New", EpisodeTitle(idThird));

  // The source has the folder that is left
  Found("Show more");
  Details("Show more", newDetails);
  Page("2", "<details><title>New</title></details>");
  Page("3", "<details><title>Newer</title></details>");
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("DELETE FROM tvshowlinkpath WHERE idPath = %i", m_db.GetPathId(offline))));
  TestRefreshingSourceJob refresh{m_root};
  ASSERT_TRUE(refresh.Work(m_db));
  EXPECT_EQ("Old", EpisodeTitle(idFirst));
  EXPECT_EQ("New", EpisodeTitle(idSecond));
  EXPECT_EQ("Newer", EpisodeTitle(idThird));
}

// Those before the one that can't be written are refreshed, and those after it are left
TEST_F(TestVideoInfoScannerTvShows, ARefreshOfAShowThatStopsHalfwayKeepsTheRest)
{
  const std::string show{Show("Show")};
  std::vector<std::string> files;
  for (const char* name : {"Show S01E01.mkv", "Show S01E02.mkv", "Show S01E03.mkv"})
  {
    files.emplace_back(File(show, name));
    TitleNfo(URIUtils::ReplaceExtension(files.back(), ".nfo"), "Old");
  }
  Scan();
  ASSERT_EQ(3, CountEpisodes());
  const int idShow{m_db.GetSingleValueInt("SELECT idShow FROM tvshow")};
  const int idFirst{m_db.GetEpisodeId(files[0], 1, 1)};
  const int idSecond{m_db.GetEpisodeId(files[1], 2, 1)};
  const int idThird{m_db.GetEpisodeId(files[2], 3, 1)};
  for (const std::string& file : files)
    TitleNfo(URIUtils::ReplaceExtension(file, ".nfo"), "New");
  ASSERT_TRUE(m_db.ExecuteQuery(
      m_db.PrepareSQL("CREATE TRIGGER no_update BEFORE UPDATE ON episode WHEN old.idEpisode = %i "
                      "BEGIN SELECT RAISE(ABORT, 'refused'); END",
                      idSecond)));

  RefreshShow(idShow);

  EXPECT_EQ("New", EpisodeTitle(idFirst));
  EXPECT_EQ("Old", EpisodeTitle(idSecond));
  EXPECT_EQ("Old", EpisodeTitle(idThird));
}

// By the id in the name of its folder, by which a scan finds it too
TEST_F(TestVideoInfoScannerTvShows, ARefreshLooksAShowUpByTheIdInItsName)
{
  const MetadataSources sources;
  UseTestScraper();
  const auto details{[](const std::string& title)
                     {
                       Page("tmdb-100", "<details><title>" + title +
                                            "</title><episodeguide>guide</episodeguide></details>");
                       Page("1", "<details><title>" + title + "</title></details>");
                     }};
  details("Old");
  Page("guide", "<episodeguide><episode><title>1</title><url>1</url><epnum>1</epnum>"
                "<season>1</season></episode></episodeguide>");
  const std::string show{Folder(m_root, "Show {tmdb=100}")};
  const std::string file{File(show, "Show S01E01.mkv")};
  Scan();
  const int idShow{m_db.GetTvShowId(show)};
  ASSERT_GT(idShow, 0);
  const int idEpisode{m_db.GetEpisodeId(file, 1, 1)};
  ASSERT_GT(idEpisode, 0);

  details("New");
  ASSERT_TRUE(RefreshShow(idShow));
  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetTvShowInfo({}, tag, idShow));
  EXPECT_EQ("New", tag.m_strTitle);
  EXPECT_EQ("New", EpisodeTitle(idEpisode));

  details("Newer");
  ASSERT_TRUE(RefreshSeason(idShow, 1));
  EXPECT_EQ("Newer", EpisodeTitle(idEpisode));
}

TEST_F(TestVideoInfoScannerTvShows, ARefreshKeepsAnEpisodeWhoseShowHasNoFolder)
{
  const std::string file{Episode(Folder(Show("Show"), "Season 1"), "Show S01E01.mkv")};
  Scan();
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, m_db.GetEpisodeId(file, 1, 1)));
  ASSERT_TRUE(m_db.ExecuteQuery("DELETE FROM tvshowlinkpath"));

  EXPECT_FALSE(Refresh(listed));

  CVideoInfoTag tag;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, tag, listed.m_iDbId));
  EXPECT_EQ(listed.m_iIdShow, tag.m_iIdShow);
  EXPECT_EQ(listed.m_iIdSeason, tag.m_iIdSeason);
}

// The refresh was asked for before the episode was removed
TEST_F(TestVideoInfoScannerTvShows, ARefreshOfAnEpisodeThatIsGoneAddsItAgain)
{
  const std::string file{Episode(Folder(Show("Show"), "Season 1"), "Show S01E01.mkv")};
  Scan();
  const int idEpisode{m_db.GetEpisodeId(file, 1, 1)};
  ASSERT_GT(idEpisode, 0);
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idEpisode));
  m_db.DeleteEpisode(idEpisode);

  ASSERT_TRUE(Refresh(listed));

  EXPECT_EQ(1, CountEpisodes());
  EXPECT_GT(m_db.GetEpisodeId(file, 1, 1), idEpisode);
}

// Its id is that of another movie, which isn't the one to get its details and file
TEST_F(TestVideoInfoScannerTvShows, ARefreshLeavesAnEpisodeWhoseSourceIsForMoviesNow)
{
  const std::string season{Folder(Show("Show"), "Season 1")};
  const std::string file{Episode(season, "Show S01E01.mkv")};
  Scan();
  const int idEpisode{m_db.GetEpisodeId(file, 1, 1)};
  ASSERT_GT(idEpisode, 0);
  const std::string film{File(Folder(m_root, "Film"), "Film.mkv")};
  CVideoInfoTag movie;
  movie.m_strTitle = "Film";
  movie.m_strFileNameAndPath = film;
  ASSERT_EQ(idEpisode, m_db.SetDetailsForMovie(movie, {}));
  ASSERT_TRUE(m_db.ExecuteQuery("UPDATE path SET strContent='movies' WHERE strContent='tvshows'"));
  File(season, "Show S01E01.nfo", "<movie><title>Show</title></movie>");
  CVideoInfoTag listed;
  ASSERT_TRUE(m_db.GetEpisodeInfo({}, listed, idEpisode));

  EXPECT_FALSE(Refresh(listed));

  EXPECT_EQ("Film", m_db.GetMovieTitle(idEpisode));
  EXPECT_EQ(idEpisode, m_db.GetMovieId(film));
  EXPECT_EQ(idEpisode, m_db.GetEpisodeId(file, 1, 1));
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

//! What the runs of the python scraper share: the threads they ran on, the options each was given,
//! as "?action=getepisodelist&url=...", and how they answer
struct SPythonRuns
{
  std::mutex lock;
  std::vector<int> threads;
  std::vector<std::string> calls;
  std::function<void(int, const CURL&)> answer;
};

//! Stands in for the python interpreter running the scraper, answering each call as the test says
class CPythonScraperInvoker : public ILanguageInvoker
{
public:
  CPythonScraperInvoker(ILanguageInvocationHandler* handler, SPythonRuns& runs)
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
    const std::string options{arguments.size() > 2 ? arguments[2] : std::string{}};
    std::function<void(int, const CURL&)> answer;
    {
      std::unique_lock lock(m_runs.lock);
      m_runs.calls.push_back(options);
      if (std::ranges::find(m_runs.threads, GetId()) == m_runs.threads.end())
        m_runs.threads.push_back(GetId());
      answer = m_runs.answer;
    }
    answer(handle, CURL{"plugin://" + std::string{PYTHON_SHOW_SCRAPER_ID} + "/" + options});
    setState(InvokerStateScriptDone);
    return true;
  }

  bool stop(bool abort) override { return true; }

private:
  SPythonRuns& m_runs;
};

class CPythonScraperHandler : public ILanguageInvocationHandler
{
public:
  std::shared_ptr<ILanguageInvoker> CreateInvoker() override
  {
    return std::make_shared<CPythonScraperInvoker>(this, m_runs);
  }

  SPythonRuns m_runs;
};

/*!
 \brief Answers as a tv show scraper: a search finds the show, whose guide lists episodes 1 and 2
 of season 1 and episode 1 of season 2, each of whose details it gives when asked. It has no art to
 give.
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
      episode.GetVideoInfoTag()->m_iSeason = season;
      episode.GetVideoInfoTag()->m_iEpisode = number;
      episode.GetVideoInfoTag()->SetTitle(path);
      XFILE::CPluginDirectory::AddItem(handle, &episode, 3);
    }
    XFILE::CPluginDirectory::EndOfDirectory(handle, true, false, false);
  }
  else if (action == "getepisodedetails")
  {
    CFileItem episode{call.GetOption("url"), false};
    episode.GetVideoInfoTag()->SetTitle(call.GetOption("url"));
    XFILE::CPluginDirectory::SetResolvedUrl(handle, true, &episode);
  }
  else
    XFILE::CPluginDirectory::EndOfDirectory(handle, false, false, false);
}

//! A tv show source looked up with a python scraper, whose scripts a stand-in runs
class TestVideoInfoScannerPythonShows : public TestVideoInfoScanner
{
protected:
  void SetUp() override
  {
    TestVideoInfoScanner::SetUp();
    // Python itself isn't run by the tests, so its scripts can be run by the stand-in
    if (Scripts().HasLanguageInvoker("scraper.py"))
      GTEST_SKIP() << "python scripts are run by python";
    {
      std::unique_lock lock(m_handler.m_runs.lock);
      m_handler.m_runs.answer = AnswerAsAShowScraper;
    }
    Scripts().RegisterLanguageInvocationHandler(&m_handler, ".py");
    m_registered = true;

    const std::string addons{CSpecialProtocol::TranslatePath("special://home/addons/")};
    static_cast<void>(XFILE::CDirectory::Create(addons));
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
    if (m_registered)
    {
      Settings()->SetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB, m_extractThumb);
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
      CServiceBroker::GetAddonMgr().UnloadAddon(PYTHON_SHOW_SCRAPER_ID);
      XFILE::CDirectory::RemoveRecursive(m_showScraper);
    }
    TestVideoInfoScanner::TearDown();
  }

  static CScriptInvocationManager& Scripts() { return CScriptInvocationManager::GetInstance(); }

  static std::shared_ptr<CSettings> Settings()
  {
    return CServiceBroker::GetSettingsComponent()->GetSettings();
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

  CPythonScraperHandler m_handler;
  bool m_registered{false};
  const bool m_extractThumb{Settings()->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB)};
  std::string m_showScraper;
  bool m_textureCache{false};
  std::shared_ptr<CJobManager> m_previousJobManager;
};
} // namespace

// A show just added keeps the season art it was added with: the scraper isn't asked for its art
// again, though a season of its episodes has none
TEST_F(TestVideoInfoScannerPythonShows, AShowJustAddedIsNotAskedForItsArtAgain)
{
  File(Folder(Folder(m_root, "Show"), "Season 1"), "Show S01E01.mkv");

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
