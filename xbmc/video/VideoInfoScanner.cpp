/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScanner.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "SetInfoTag.h"
#include "TextureCache.h"
#include "URL.h"
#include "Util.h"
#include "addons/Scraper.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "dialogs/GUIDialogExtendedProgressBar.h"
#include "dialogs/GUIDialogProgress.h"
#include "events/EventLog.h"
#include "events/MediaLibraryEvent.h"
#include "events/NotificationEvent.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryFactory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/IFileTypes.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/StackDirectory.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/generic/ScriptRunner.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "playlists/PlayListFileItemClassify.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "tags/VideoInfoTagLoaderFactory.h"
#include "tags/VideoTagLoaderNFO.h"
#include "utils/ArtTypes.h"
#include "utils/ArtUtils.h"
#include "utils/Digest.h"
#include "utils/DiscsUtils.h"
#include "utils/EpisodeUtils.h"
#include "utils/FileExtensionProvider.h"
#include "utils/ItemProperties.h"
#include "utils/RegExp.h"
#include "utils/ScopeGuard.h"
#include "utils/StreamDetails.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/FilenameAttributes.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoScannerLookups.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"
#include "video/VideoUtils.h"
#include "video/dialogs/GUIDialogVideoManagerVersions.h"
#include "video/geometry/ContentGeometryScanner.h"
#include "video/geometry/GeometrySettings.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

using namespace XFILE;
using namespace ADDON;
using namespace KODI::MESSAGING;
using namespace KODI;

using KODI::UTILITY::CDigest;

namespace
{
//! The most folders whose movies are looked up together, so that a first scan of a large source
//! doesn't list and hold every folder before its first movie is added
constexpr size_t FOLDERS_LOOKED_UP_TOGETHER{64};
//! Shows looked up ahead of the one being added, so that the scraper has calls to make while a
//! show's episodes are probed and added, unless advancedsettings.xml says otherwise
constexpr size_t SHOWS_LOOKED_UP_AHEAD{8};
//! The threads a scan looks videos up on, unless advancedsettings.xml says otherwise
constexpr size_t LOOK_UP_THREADS{8};
//! The discs a scan reads at once, unless advancedsettings.xml says otherwise
constexpr size_t DISC_READERS{2};
//! The savepoint a video of a batch is written after (CWriteBatch)
constexpr const char* SAVEPOINT{"video"};
//! How long a batch leaves the database to a writer that waited for its transaction, which tries
//! again every 100 ms: long enough for a sleep that runs late, as on macOS
constexpr std::chrono::milliseconds LETTING_OTHERS_IN{250};

/*!
 * \brief Get the video extras folder directly below \p directory that \p path belongs to.
 *        A disc (BDMV/VIDEO_TS) in such a folder is listed as a playable file below it, so the
 *        whole path has to be considered and not only the name of the listed item.
 * \param[in] directory The directory being scanned. Must end with a directory separator
 * \param[in] path Path of an item listed in \p directory
 * \return Path of the video extras folder (ending with a directory separator), or empty if
 *         \p path doesn't belong to one
 */
std::string GetExtrasFolder(std::string_view directory, const std::string& path)
{
  std::string current{path};
  URIUtils::RemoveSlashAtEnd(current);

  // Walk up until the direct child of the scanned directory is reached
  while (!current.empty())
  {
    std::string parent{URIUtils::GetParentPath(current)};
    if (parent.empty() || URIUtils::PathEquals(parent, current, true))
      break;

    if (URIUtils::PathEquals(parent, std::string{directory}, true))
    {
      if (!VIDEO::IsVideoExtrasFolderName(URIUtils::GetFileOrFolderName(current)))
        break;

      URIUtils::AddSlashAtEnd(current);
      return current;
    }

    current = std::move(parent);
    URIUtils::RemoveSlashAtEnd(current);
  }
  return {};
}

/*!
 * \brief The name of the folder a movie is named by when folder names are used, the folder
 *        CFileItem::GetMovieName(true) takes its title from. Unlike that title, the name is only
 *        decoded where the path is URL encoded, so that a '+' in it, as in an attribute's value,
 *        stays a '+'.
 */
std::string GetMovieFolderName(const CFileItem& item)
{
  std::string path{item.GetPath()};
  if (URIUtils::IsStack(path))
  {
    // A stack is named by the folder of its title
    path = CStackDirectory::GetStackTitlePath(path);
    if (path.empty() || URIUtils::IsStack(path))
      return {};
    path = CFileItem{URIUtils::GetDirectory(path), true}.GetBaseMoviePath(true);
  }
  else
    path = item.GetBaseMoviePath(true);

  URIUtils::RemoveSlashAtEnd(path);
  std::string name{URIUtils::GetFileName(path)};
  if (URIUtils::HasEncodedFilename(CURL{path}))
    name = CURL::Decode(name);
  return name;
}

//! \brief The grouping of similar videos setting, for logging
const char* SimilarVideoScanActionToStr(SimilarVideoScanAction action)
{
  switch (action)
  {
    using enum SimilarVideoScanAction;
    case NONE:
      return "off";
    case ASK:
      return "ask";
    case AUTO:
      return "automatic";
    default:
      return "unknown";
  }
}

/*! \brief Retrieve the art type for an image from the given size.
 \param width the width of the image.
 \param height the height of the image.
 \return "poster" if the aspect ratio is at most 4:5, "banner" if the aspect ratio
         is at least 1:4, "thumb" otherwise.
 */

void OnDirectoryScanned(const std::string& strDirectory)
{
  CGUIMessage msg(GUI_MSG_DIRECTORY_SCANNED, 0, 0, 0);
  msg.SetStringParam(strDirectory);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

//! \brief The seasons a show's guide is asked for, given those of its episodes: all (none named)
//! where an episode is matched by its date or title
std::set<int> GuideSeasons(std::set<int> seasons)
{
  if (!seasons.empty() && *seasons.begin() < 0)
    seasons.clear();
  return seasons;
}

} // namespace

namespace KODI::VIDEO
{

CVideoInfoScanner::CVideoInfoScanner()
  : m_foldersLookedUpTogether(FOLDERS_LOOKED_UP_TOGETHER),
    m_advancedSettings(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings())
{
  m_scanAll = false;
  // What a scan writes comes from NFO files, or the record an item had before
  m_database.SetAnnounceFileChanges(false);

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  m_similarVideoAction = static_cast<SimilarVideoScanAction>(
      settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION));
  m_ignoreVideoExtras = settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_IGNOREVIDEOEXTRAS);
  m_showHidden = settings->GetBool(CSettings::SETTING_FILELISTS_SHOWHIDDEN);
}

CVideoInfoScanner::~CVideoInfoScanner()
{
}

  void CVideoInfoScanner::Process()
  {
    // A scraper's call in flight is given up once the scan stops
    const CScriptRunner::CAbandonWhen abandonOnStop{m_bStop};
    const ADDON::CScraperCalls::CScope gate{m_scraperCalls};
    try
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

      if (m_showDialog && !settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_BACKGROUNDUPDATE))
      {
        CGUIDialogExtendedProgressBar* dialog =
          CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogExtendedProgressBar>(WINDOW_DIALOG_EXT_PROGRESS);
        if (dialog)
          m_handle = dialog->GetHandle(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(314));
      }

      // check if we only need to perform a cleaning
      if (m_bClean && m_pathsToScan.empty())
      {
        if (!m_bStop)
        {
          std::set<int> paths;
          m_database.CleanDatabase(m_handle, paths, false, &m_bStop);
        }

        if (m_handle)
          m_handle->MarkFinished();
        m_handle = NULL;

        m_bRunning = false;

        return;
      }

      auto start = std::chrono::steady_clock::now();
      const CScanProbe::CScanning scanning;
      // The art earlier scans deferred waits, rather than compete with this one for the cpu,
      // until this one hands its own on
      std::optional<CTextureCache::CHoldDeferredImages> holdArt{std::in_place,
                                                                CServiceBroker::GetTextureCache()};
      // A listing of a disc of episodes looks the library up, which would otherwise connect for
      // each. Not the scan's own connection, whose open transactions the listing mustn't see.
      const LIBRARY::CThreadConnection lookups;
      // The scan's look-up threads take it from this one
      m_stats.Start();
      const CScanStats::CScope stats{&m_stats};
      // Only a scan leaves the probes of its videos' files to once it is done, not a refresh
      m_streams.ReadAfterScan(m_advancedSettings->m_bVideoLibraryExtractStreamDetailsAfterScrape);

      m_database.Open();

      m_bCanInterrupt = true;

      CLog::Log(LOGINFO, "VideoInfoScanner: Starting scan .. (grouping of similar videos is {})",
                SimilarVideoScanActionToStr(m_similarVideoAction));
      CLog::Log(LOGINFO,
                "VideoInfoScanner: Looking videos up on {} threads, at most {} probing at once, {} "
                "shows looked up ahead, {} discs read at once",
                LookUpThreads(), CScanProbe::ProbesAtOnce(), ShowsLookedUpAhead(), DiscReaders());
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::ScanStarted{}});

      // Database operations should not be canceled
      // using Interrupt() while scanning as it could
      // result in unexpected behaviour.
      m_bCanInterrupt = false;

      bool bCancelled = false;
      while (!bCancelled && !m_pathsToScan.empty())
      {
        /*
         * A copy of the directory path is used because the path supplied is
         * immediately removed from the m_pathsToScan set in DoScan(). If the
         * reference points to the entry in the set a null reference error
         * occurs.
         */
        std::string directory = *m_pathsToScan.begin();
        m_progress.Start(m_pathsToScan, directory);
        if (m_bStop)
        {
          bCancelled = true;
        }
        else if (!CDirectory::Exists(directory))
        {
          /*
           * Note that this will skip clean (if m_bClean is enabled) for the directory and its
           * sub-directories if the directory really doesn't exist rather than a NAS being switched
           * off. A manual clean from settings will still pick up and remove it though.
           */
          CLog::LogF(LOGWARNING, "directory '{}' does not exist - skipping scan{}.",
                     CURL::GetRedacted(directory), m_bClean ? " and clean" : "");
          m_pathsToScan.erase(directory);
          m_progress.Finished();

          SkipRelatedDirectories(directory);
        }
        else
        {
          if ([[maybe_unused]] const auto [scanComplete, foundContent] = DoScan(directory);
              scanComplete == ScanComplete::Stopped)
          {
            bCancelled = true;
          }
          else
          {
            // Skip the individual scans of the sub directories still queued under the path to
            // scan. Not all of them are missing - disc folders are consumed by Stack() and
            // season folders are not recursed into.
            // Happens mostly for TV Shows that are in the library and were deleted from a sub
            // directory of a defined source.
            size_t missing{0};
            // Checking each folder is only worth its cost when the count is logged
            const bool countMissing{CServiceBroker::GetLogging().IsLogLevelLogged(LOGDEBUG)};
            auto f{[this, &missing, countMissing](const std::string& dir)
                   {
                     m_progress.Finished();
                     if (m_bClean)
                       m_pathsToClean.insert(m_database.GetPathId(dir));

                     // CPluginDirectory::Exists always says yes, so treat a plugin path as missing
                     if (!countMissing || (!URIUtils::IsPlugin(dir) && CDirectory::Exists(dir)))
                       return;

                     ++missing;
                   }};

            RemoveSubDirectories(m_pathsToScan, directory, f);
            // The folders the bar counted and the scan passed over are finished only now
            ReportProgress();
            if (missing)
              CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipped {} missing sub directories of {}.",
                        missing, directory);
          }
        }
      }

      m_discReadAhead.Stop();

      if (!bCancelled)
      {
        // An empty set cleans the whole library, which a scan of part of it must not do
        if (m_bClean && !(m_scanSubtree && m_pathsToClean.empty()))
          m_database.CleanDatabase(m_handle, m_pathsToClean, false, &m_bStop);
        else
        {
          if (m_handle)
            m_handle->SetTitle(
                CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(331));
          m_database.Compress(false);
        }
      }

      CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetLibraryInfoProvider().ResetLibraryBools();
      m_database.Close();

      auto end = std::chrono::steady_clock::now();
      auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

      // A scan stopped, by Stop() or the user's answer to a failed search, is no finished one
      if (m_bStop)
        CLog::Log(LOGINFO, "VideoInfoScanner: Stopped scan. Scanning for video info took {} ms",
                  duration.count());
      else
        CLog::Log(LOGINFO, "VideoInfoScanner: Finished scan. Scanning for video info took {} ms",
                  duration.count());
      ReportSummary(end - start);

      // Deliberately after the scan is timed and the library is browsable, so that fetching the
      // art doesn't hold either back
      m_art.FlushDeferred();
      holdArt.reset();
      // Once the art is queued, alongside which the streams are read
      ReadDeferredStreams();
    }
    catch (...)
    {
      CLog::Log(LOGERROR, "VideoInfoScanner: Exception while scanning.");
      // Before the scan is announced as finished, as where nothing throws
      m_discReadAhead.Stop();
    }

    m_bRunning = false;
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::ScanFinished{}});

    if (m_handle)
      m_handle->MarkFinished();
    m_handle = NULL;
  }

  void CVideoInfoScanner::ReadDeferredStreams()
  {
    // Not after a stopped scan, as Kodi may be exiting, or logging off to load another profile,
    // whose library the reads would write to: what it left is read the next time
    if (!m_bStop && m_streams.ReadsAfterScan())
      CStreamsAfterScan::GetInstance().ReadLibrary();
  }

  void CVideoInfoScanner::Start(const std::string& strDirectory, bool scanAll)
  {
    m_scanAll = scanAll;
    m_scanSubtree = !strDirectory.empty();
    m_pathsToScan.clear();
    m_pathsToClean.clear();

    m_database.Open();
    if (strDirectory.empty())
    { // scan all paths in the database.  We do this by scanning all paths in the db, and crossing them off the list as
      // we go.
      m_database.GetPaths(m_pathsToScan);
    }
    else
    { // scan all the paths of this subtree that is in the database
      std::vector<std::string> rootDirs;
      if (URIUtils::IsMultiPath(strDirectory))
        CMultiPathDirectory::GetPaths(strDirectory, rootDirs);
      else
        rootDirs.push_back(strDirectory);

      for (std::vector<std::string>::const_iterator it = rootDirs.begin(); it < rootDirs.end(); ++it)
      {
        AddPathsToScan(*it);
      }
    }
    m_database.Close();
    m_bClean = m_advancedSettings->m_bVideoLibraryCleanOnUpdate;

    m_bRunning = true;
    Process();
  }

  void CVideoInfoScanner::AddPathsToScan(const std::string& folder)
  {
    // As the library stores it, with a slash at its end, which AddSlashAtEnd() doesn't add to a path
    // naming only a server or an add-on
    std::string stored{folder};
    URIUtils::AddSlashAtEnd(stored);
    if (const CURL url{stored}; !URIUtils::HasSlashAtEnd(stored) && url.GetFileName().empty())
      stored = url.Get();

    std::vector<std::pair<int, std::string>> subpaths;
    m_database.GetSubPaths(stored, subpaths);
    for (const auto& [_, path] : subpaths)
      m_pathsToScan.insert(path);

    // One the library doesn't know is scanned as it was asked for. Outside any source it has
    // nothing to scan itself, so it is left out where folders below it are scanned.
    if (!m_pathsToScan.contains(stored) &&
        (subpaths.empty() || m_database.GetScraperForPath(folder)))
      m_pathsToScan.insert(folder);
  }

  void CVideoInfoScanner::Stop()
  {
    if (m_bCanInterrupt)
      m_database.Interrupt();

    if (!m_bStop)
      CLog::Log(LOGINFO, "VideoInfoScanner: Stopping the scan");
    m_bStop = true;
    m_scraperCalls.CancelAll();
    m_discReadAhead.Abandon();
  }

  void CVideoInfoScanner::ScraperCallMade(ADDON::CScraperCalls::Clock::duration call,
                                          ADDON::CScraperCalls::Clock::duration waited)
  {
    if (auto* stats{CScanStats::Current()})
      stats->AddScraperCall(call, waited);
    if (CScanStats::Slow(call))
      CLog::Log(LOGINFO, "VideoInfoScanner: A scraper call took {:.1f} s",
                std::chrono::duration<double>(call).count());
  }

  std::pair<CInfoScanner::ScanComplete, CInfoScanner::ContentFound> CVideoInfoScanner::DoScan(
      const std::string& strDirectory)
  {
    // What the scan read of this folder and of those below it is of no use once it has left them
    const KODI::UTILS::CScopeGuard<CVideoInfoScanner*, nullptr, void(CVideoInfoScanner*)> leaving(
        [&strDirectory](CVideoInfoScanner* scanner)
        {
          scanner->ForgetListings(strDirectory);
          scanner->ForgetLookUps(strDirectory);
        },
        this);

    const std::unique_ptr<DirectoryScan> scan{PlanDirectory(strDirectory, true)};
    if (scan->leftAlone)
    {
      FolderFinished();
      return std::make_pair(ScanComplete::Completed, ContentFound::None);
    }

    RetrieveDirectory(*scan);
    return FinishDirectory(*scan);
  }

  std::unique_ptr<CVideoInfoScanner::DirectoryScan> CVideoInfoScanner::PlanDirectory(
      const std::string& strDirectory, bool inTurn /* = false */)
  {
    if (m_handle)
    {
      m_handle->SetText(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20415));
    }

    /*
     * Remove this path from the list we're processing. This must be done prior to
     * the check for file or folder exclusion to prevent an infinite while loop
     * in Process().
     */
    const bool wasToScan{m_pathsToScan.erase(strDirectory) > 0};

    RefreshContent();
    m_pathTable.Load(strDirectory);

    // load subfolder
    auto scan{std::make_unique<DirectoryScan>()};
    scan->path = strDirectory;
    scan->wasToScan = wasToScan;
    // What is scanned here is scanned for the content it has now, so its records are of that content
    scan->contentChanges = m_pathTable.ContentChanges();
    CFileItemList& items{scan->items};
    bool& foundDirectly{scan->foundDirectly};
    bool& bSkip{scan->skip};

    SScanSettings& settings{scan->settings};
    ScraperPtr& info{scan->info};
    info = ScraperForPath(strDirectory, settings, foundDirectly);
    ContentType& content{scan->content};
    content = info ? info->Content() : ContentType::NONE;

    // exclude folders that match our exclude regexps
    const std::vector<std::string>& regexps =
        content == ContentType::TVSHOWS ? m_advancedSettings->m_tvshowExcludeFromScanRegExps
                                        : m_advancedSettings->m_moviesExcludeFromScanRegExps;

    const auto leaveAlone{[&scan]
                          {
                            scan->leftAlone = true;
                            scan->skip = true;
                            return std::move(scan);
                          }};
    if (CUtil::ExcludeFileOrFolder(strDirectory, regexps, &m_regexpCache))
      return leaveAlone();

    const bool isPlugin{scan->isPlugin = URIUtils::IsPlugin(strDirectory)};

    bool ignoreFolder = !m_scanAll && settings.noupdate;
    if (content == ContentType::NONE || ignoreFolder)
      return leaveAlone();

    // Before it is listed, which on a first scan of a network share can take a while
    if (inTurn)
      SetProgressTitle(*scan);

    // A video extras folder (eg. "Extras", "Bonus Disc") holds no movie of its own. Skip it and
    // anything below it when video extras are ignored.
    // A path with content set on it (a source root) is never skipped.
    if (m_ignoreVideoExtras && content == ContentType::MOVIES && !foundDirectly &&
        IsVideoExtrasFolderName(URIUtils::GetFileOrFolderName(strDirectory)))
    {
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping extras dir '{}'",
                CURL::GetRedacted(strDirectory));
      m_progress.Finished(RemoveSubDirectories(m_pathsToScan, strDirectory, {}));
      return leaveAlone();
    }

    if (isPlugin &&
        !CPluginDirectory::IsMediaLibraryScanningAllowed(TranslateContent(content), strDirectory))
    {
      CLog::Log(
          LOGINFO,
          "VideoInfoScanner: Plugin '{}' does not support media library scanning for '{}' content",
          CURL::GetRedacted(strDirectory), content);
      return leaveAlone();
    }

    // An archive (eg. rar://) has no record of its own: it is a file of the folder holding it,
    // which is listed again whenever the archive changes
    const bool isArchive{scan->isArchive = URIUtils::IsArchive(CURL(strDirectory))};
    const std::string cfg{FolderSettings(strDirectory)};
    const std::optional<FolderRecord> record{isArchive ? std::nullopt : StoredRecord(strDirectory)};
    std::optional<FolderRecord>& newRecord{scan->newRecord};
    bool& archiveLeftOut{scan->archiveLeftOut};

    if (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS)
    {
      bool unchanged{false};
      if (isPlugin)
        CDirectory::GetDirectory(strDirectory, items,
                                 CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                                 DIR_FLAG_DEFAULTS);
      else
      {
        const bool unchangedByTime{
            record && record->UnchangedUnlisted(cfg, FolderTime(strDirectory),
                                                m_advancedSettings->m_bVideoLibraryUseFastHash)};
        if (unchangedByTime)
        {
          // Nothing below it is looked at either, as it holds no folder to scan
          CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change (fasthash)",
                    CURL::GetRedacted(strDirectory));
          ++m_summary.unchangedDirectories;
          scan->countedUnchanged = true;
          return leaveAlone();
        }

        if (const auto snapshot{Snapshot(strDirectory)}; snapshot)
        {
          newRecord = RecordOf(strDirectory, *snapshot, regexps);
          if (snapshot->HasNoMedia())
          {
            if (!isArchive)
              m_pathTable.Store(strDirectory, *newRecord);
            return leaveAlone();
          }

          // A folder-stack member (label like "cd1") is stacked by its content, so a file added to
          // it changes the stack rather than this listing
          std::vector<CRegExp> stackRegExps{m_advancedSettings->m_folderStackRegExps};
          const auto stackMember{[&stackRegExps](std::string name)
                                 {
                                   StringUtils::ToLower(name);
                                   URIUtils::RemoveSlashAtEnd(name);
                                   return std::ranges::any_of(stackRegExps, [&name](CRegExp& re)
                                                              { return re.RegFind(name) != -1; });
                                 }};
          for (const DirectoryEntry& entry : snapshot->Entries())
          {
            if (!entry.isFolder || !stackMember(entry.label))
              continue;
            std::string folder{entry.path};
            URIUtils::AddSlashAtEnd(folder);
            // With its label, as the labels order the stack's parts, and a server naming folders by
            // ids (UPnP) can swap two parts' labels leaving the rest of the listing as it was
            if (const auto member{Snapshot(folder)}; member)
              newRecord->digest +=
                  CDigest::Calculate(CDigest::Type::MD5, entry.label) + member->Digest();
          }
          unchanged = record && record->UnchangedListing(cfg, newRecord->digest);

          // An archive is looked inside only once it, or another file beside it, has changed
          archiveLeftOut = !snapshot->GetItems(
              items, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(), !unchanged,
              &m_bStop);

          // mark subfolders whose record shows them unchanged;
          // the disc structure probes in Stack() and the recursion loop (which also drops them
          // from m_pathsToScan) skip marked items. A folder that has folders of its own to scan
          // is never marked, so is still visited. A marked folder-stack member stays a folder in
          // Stack() and its stack cannot form, so such folders are left unmarked.
          for (int i = items.Size() - 1; i >= 0; --i)
          {
            if (!items[i]->IsFolder())
              continue;
            const std::string& subfolder{items[i]->GetPath()};
            if (URIUtils::IsArchive(CURL(subfolder)))
              continue;
            if (!stackMember(items[i]->GetLabel()) && UnchangedRecord(subfolder))
              items[i]->SetProperty(PROPERTY_UNCHANGED, true);
            else if (CUtil::ExcludeFileOrFolder(subfolder, regexps, &m_regexpCache))
              items[i]->SetProperty(PROPERTY_DISC_PATH, "");
            // Listed now rather than probed by Stack(), as it is about to be scanned or stacked
            else if (FolderHasNoMedia(subfolder, true))
              items.Remove(i);
            else if (const auto listing{Snapshot(subfolder)}; listing)
              items[i]->SetProperty(PROPERTY_DISC_PATH, listing->GetDiscPath());
          }
        }
        else
          CLog::Log(LOGDEBUG, "VideoInfoScanner: Unable to list dir '{}'",
                    CURL::GetRedacted(strDirectory));
      }
      items.Stack();

      // force sorting consistency to avoid hash mismatch between platforms
      // sort by filename as always present for any files, but keep case sensitivity
      items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);

      if (isPlugin)
      {
        std::string hash;
        UTILS::GetPathHash(items, hash);
        if (!hash.empty())
        {
          newRecord = FolderRecord{.contentChanges = m_pathTable.ContentChanges(),
                                   .cfg = cfg,
                                   .mtime = std::nullopt,
                                   .digest = hash};
          unchanged = record && record->UnchangedListing(cfg, hash);
        }
      }

      if (!newRecord)
      { // directory empty or non-existent - add to clean list and skip
        CLog::Log(LOGDEBUG,
                  "VideoInfoScanner: Skipping dir '{}' as it's empty or doesn't exist - adding to "
                  "clean list",
                  CURL::GetRedacted(strDirectory));
        bSkip = true;
        // Its record would otherwise let a later scan pass it over by its time alone. An archive
        // has none, so the folder holding it isn't recorded either.
        if (record)
          m_pathTable.Clear(strDirectory);
        else if (isArchive)
          ++m_unlistedArchives;
      }
      else if (unchanged)
      { // listing matches - skipping
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change",
                  CURL::GetRedacted(strDirectory));
        bSkip = true;
        ++m_summary.unchangedDirectories;
        scan->countedUnchanged = true;
        // Only the time it was listed with has moved, or it was recorded by a scan adding extras,
        // for which its extras were its only folder to scan
        const std::optional<FolderRecord> stored{m_pathTable.Record(strDirectory)};
        const bool extrasDropped{stored && stored->cfg != cfg &&
                                 record->hasSubfolders != newRecord->hasSubfolders};
        if (record->mtime != newRecord->mtime || extrasDropped)
          m_pathTable.Store(strDirectory, *newRecord);
      }
      else if (!record)
      { // new folder - scan
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Scanning dir '{}' as not in the database",
                  CURL::GetRedacted(strDirectory));
      }
      else
      { // listing changed - rescan
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Rescanning dir '{}' due to change",
                  CURL::GetRedacted(strDirectory));
      }
    }
    else if (content == ContentType::TVSHOWS)
    {
      if (foundDirectly && !settings.parent_name_root)
      {
        // Each show is a folder of the source, which decides from its own record whether it has
        // changed, so the source's listing is always looked at
        if (isPlugin)
          CDirectory::GetDirectory(strDirectory, items,
                                   CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                                   DIR_FLAG_DEFAULTS);
        else if (const auto snapshot{Snapshot(strDirectory)}; snapshot)
        {
          if (snapshot->HasNoMedia())
            return leaveAlone();

          newRecord = RecordOf(strDirectory, *snapshot, regexps);
          snapshot->GetItems(items, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                             true);
        }
        items.SetPath(strDirectory);

        // force sorting consistency to avoid hash mismatch between platforms
        // sort by filename as always present for any files, but keep case sensitivity
        items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);
      }
      else
      {
        CFileItemPtr item(new CFileItem(strDirectory, URIUtils::GetFileName(strDirectory)));
        item->SetFolder(true);
        items.Add(item);
        items.SetPath(URIUtils::GetParentPath(item->GetPath()));
      }
    }

    // Drop everything belonging to a video extras folder (eg. "Extras", "Bonus Disc") when video
    // extras are ignored. Stack() has already turned such a folder into a playable file item when
    // it holds a disc structure (BDMV/VIDEO_TS), so the path of the item is matched and not only
    // its name. Done after the listing was recorded, so that the record still describes all of it.
    if (m_ignoreVideoExtras && content == ContentType::MOVIES)
    {
      for (int i = items.Size() - 1; i >= 0; --i)
      {
        const std::string extrasFolder{GetExtrasFolder(strDirectory, items[i]->GetPath())};
        if (extrasFolder.empty())
          continue;

        // Leave a folder with content set on it (a source root) alone
        if (IsContentRoot(extrasFolder))
          continue;

        CLog::Log(LOGDEBUG, "VideoInfoScanner: Ignoring extras item '{}'",
                  CURL::GetRedacted(items[i]->GetPath()));
        m_progress.Finished(RemoveSubDirectories(m_pathsToScan, extrasFolder, {}));
        items.Remove(i);
      }
    }

    // Video extras folders whose movie is found once this listing has been scanned. Stack() lists
    // an extras folder holding a disc structure as the disc's file, which is taken out here rather
    // than scraped as a movie.
    if (!m_ignoreVideoExtras && content == ContentType::MOVIES && settings.parent_name)
    {
      for (int i = items.Size() - 1; i >= 0; --i)
      {
        if (items[i]->IsFolder())
          continue;

        const std::string extrasFolder{GetExtrasFolder(strDirectory, items[i]->GetPath())};
        if (extrasFolder.empty())
          continue;

        if (IsContentRoot(extrasFolder))
          continue;

        RemoveExtrasFolder(extrasFolder);
        QueueExtrasFolder(*scan, extrasFolder);
        items.Remove(i);
      }
    }

    CountFoldersFound(*scan);
    return scan;
  }

  bool CVideoInfoScanner::IsOutOfDate(const DirectoryScan& scan)
  {
    RefreshContent();
    SScanSettings settings;
    bool foundDirectly{false};
    const ScraperPtr info{ScraperForPath(scan.path, settings, foundDirectly)};
    return info != scan.info || settings != scan.settings || foundDirectly != scan.foundDirectly;
  }

  bool CVideoInfoScanner::IsLeftToItsContent(const DirectoryScan& scan)
  {
    return (scan.info && ContentChanged(scan.path, scan.content)) || IsPartOfAShow(scan.path);
  }

  CInfoScanner::ScanComplete CVideoInfoScanner::ScanAgain(const DirectoryScan& scan)
  {
    TakeBackPlan(scan);
    if (!IsLeftToItsContent(scan))
      return DoScan(scan.path).first;

    ForgetListings(scan.path);
    FolderFinished();
    return ScanComplete::Completed;
  }

  void CVideoInfoScanner::TakeBackPlan(const DirectoryScan& scan)
  {
    if (scan.countedUnchanged)
      --m_summary.unchangedDirectories;
    m_progress.NotFound(scan.found);
    if (scan.leftOut)
      m_progress.Found();
    for (const auto& [path, planned] : scan.plannedAhead)
    {
      if (!planned)
        continue;
      // Counted when the bar started, so it is put back for its folder, planned again, not to count it
      // as found. Where its folder no longer scans it, Process() drops it with the rest of the source.
      if (planned->wasToScan)
        m_pathsToScan.insert(path);
      TakeBackPlan(*planned);
    }
  }

  void CVideoInfoScanner::CountFoldersFound(DirectoryScan& scan)
  {
    if (scan.content != ContentType::TVSHOWS && scan.settings.recurse <= 0)
      return;

    size_t listed{0};
    size_t counted{0};
    for (const auto& item : scan.items)
    {
      const std::string& path{item->GetPath()};
      if (!item->IsParentFolder())
        ++listed;
      if (!item->IsFolder() || item->IsParentFolder() || PLAYLIST::IsPlayList(*item) ||
          path == scan.path)
        continue;
      // An extras folder is added with its movie, rather than scanned
      if (scan.content == ContentType::MOVIES && scan.settings.parent_name &&
          !m_ignoreVideoExtras && IsVideoExtrasFolder(*item))
        continue;

      ++counted;
      if (!m_pathsToScan.contains(path))
      {
        m_progress.Found();
        ++scan.found;
      }
      if (scan.content == ContentType::TVSHOWS)
        m_progressShows.insert(path);
    }

    // A tv source's folders are shows, which it looks up itself
    if (scan.content != ContentType::TVSHOWS && counted > 0 && counted == listed)
    {
      scan.leftOut = true;
      m_progress.LeaveOut();
    }
  }

  void CVideoInfoScanner::FolderFinished()
  {
    // Once a folder, for the peak the scan's summary gives: here, as a show's folder is finished as
    // the show is added, not by FinishDirectory()
    if (auto* stats{CScanStats::Current()})
      stats->SampleMemory();
    m_progress.Finished();
    ReportProgress();
  }

  void CVideoInfoScanner::ReportProgress(float share /* = 0.f */)
  {
    const float percentage{m_progress.Percentage(share)};
    if (m_handle)
      m_handle->SetPercentage(percentage);
  }

  void CVideoInfoScanner::RetrieveDirectory(DirectoryScan& scan)
  {
    SetProgressTitle(scan);
    if (scan.skip)
      return;

    // parent_name_root, passed as bDirNames below, is false for a source's own root even when
    // folder names are used
    m_useFolderNames = scan.settings.parent_name;

    const unsigned int failedLookups{m_failedLookups};
    m_database.Open();
    ItemLookups batch;
    SetUpLookups(scan, batch);
    PlanLookups(batch);
    ReadDiscsAhead(batch);
    const size_t window{scan.content == ContentType::TVSHOWS ? ShowsLookedUpAhead() + 1 : 0};
    CVideoLookups::Run(
        static_cast<size_t>(scan.items.Size()), LookUpThreads(),
        [this, &batch](size_t i) { LookUpItem(batch, i, i); },
        [this, &batch](size_t i) { return HandBackInOrder(batch, i); }, m_bStop, window);
    EndLookups(batch);
    m_database.Close();
    EndRetrieve(scan, batch.foundSomeInfo, failedLookups);
  }

  void CVideoInfoScanner::SetUpLookups(const DirectoryScan& scan, ItemLookups& batch)
  {
    batch.items = &scan.items;
    batch.bDirNames = scan.settings.parent_name_root;
    batch.content = scan.content;
    batch.useFolderNames = scan.settings.parent_name;
  }

  void CVideoInfoScanner::SetProgressTitle(const DirectoryScan& scan) const
  {
    if (!m_handle)
      return;

    int str{20319};
    if (scan.content == ContentType::MOVIES)
      str = 20317;
    else if (scan.content == ContentType::MUSICVIDEOS)
      str = 20318;
    m_handle->SetTitle(
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(str),
                            scan.info->Name(), SourceName(scan.path)));
  }

  void CVideoInfoScanner::EndRetrieve(DirectoryScan& scan,
                                      bool foundSomething,
                                      unsigned int failedLookups)
  {
    const std::string& strDirectory{scan.path};
    const ContentType content{scan.content};
    scan.foundSomething = foundSomething;
    // The directory's record stands for its own items and the archives in it, so it isn't stored
    // where a lookup failed in either, and the next scan tries them again
    scan.lookupFailed = scan.archiveLeftOut || m_failedLookups != failedLookups;
    if (foundSomething)
    {
      if (!m_bStop && (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS))
      {
        if (m_bClean)
          AddPathToClean(strDirectory);
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Finished adding information from dir {}",
                  CURL::GetRedacted(strDirectory));
      }
    }
    else
    {
      if (m_bClean)
        AddPathToClean(strDirectory);
      CLog::Log(LOGDEBUG, "VideoInfoScanner: No (new) information was found in dir {}",
                CURL::GetRedacted(strDirectory));
    }
  }

  std::pair<CInfoScanner::ScanComplete, CInfoScanner::ContentFound> CVideoInfoScanner::
      FinishDirectory(DirectoryScan& scan)
  {
    const std::string& strDirectory{scan.path};
    CFileItemList& items{scan.items};
    const SScanSettings& settings{scan.settings};
    const ContentType content{scan.content};
    const bool isPlugin{scan.isPlugin};
    const bool isArchive{scan.isArchive};
    const bool bSkip{scan.skip};
    const std::optional<FolderRecord>& newRecord{scan.newRecord};
    std::vector<std::string>& extrasFolders{scan.extrasFolders};
    bool& extrasAddedAgain{scan.extrasAddedAgain};
    const bool foundSomething{scan.foundSomething};
    bool& lookupFailed{scan.lookupFailed};

    // Empty, or not listed. Cleaned only in its turn, as it may be left out of updates since it was
    // planned.
    if (bSkip && !newRecord && m_bClean)
      AddPathToClean(strDirectory);

    if (m_handle)
      OnDirectoryScanned(strDirectory);

    bool foundSomethingInArchive = false;
    // Folders beside each other, each looked up as soon as it is planned, after those before it,
    // so that the scraper has their calls to make while the next are listed, as one holding an
    // archive is slowly. A batch each, with the folders it planned ahead, in the order they are
    // added, and the run looking them up, made with the first. Declared after the batches, so that
    // its look-ups end first.
    std::deque<AlongsideBatch> batches;
    std::optional<CVideoLookups::CRun> run;
    // The last of the batches, those planned since the batches before them were added, and the
    // folders they stand for
    struct
    {
      size_t batches{0};
      size_t folders{0};
    } group;
    const auto lookUp{[this, &batches, &run, &group](std::unique_ptr<DirectoryScan> folder)
                      {
                        if (!run)
                          run.emplace(LookUpThreads(), m_bStop);
                        group.folders += CountPlanned(*folder);
                        ++group.batches;
                        AlongsideBatch& batch{batches.emplace_back()};
                        batch.folders.emplace_back(std::move(folder));
                        AddAlongside(*run, batch);
                      }};
    // The batches are added, but for the group's where \p keepGroup, which then makes way for the
    // next. A folder being added that holds folders scans them in a run of its own, as the folders
    // after it in this run are added only once it is done. This run's threads go on looking ahead
    // meanwhile, within its window, so the two runs' look-ups overlap; their scraper calls are
    // still made one at a time.
    const auto addLookedUp{[this, &batches, &run, &group](bool keepGroup)
                           {
                             const size_t keep{keepGroup ? group.batches : 0};
                             group = {};
                             while (batches.size() > keep)
                             {
                               if (!HandBackAlongside(*run, batches.front()))
                               {
                                 // The run looks up no more, so none of its batches is added
                                 run.reset();
                                 batches.clear();
                                 return;
                               }
                               batches.pop_front();
                             }
                           }};
    for (int i = 0; i < items.Size(); ++i)
    {
      CFileItemPtr pItem = items[i];

      if (m_bStop)
        break;

      // add video extras to library. An extras folder holds no movie of its own, so it is never
      // scanned for one.
      const bool addAsExtras{AddsAsExtras(scan, *pItem)};

      // A movie folder is scanned with the others beside it, its movie looked up alongside theirs.
      // Anything else waits for them, so that the library is written to in the same order.
      const bool recurse{content != ContentType::TVSHOWS && settings.recurse > 0 &&
                         pItem->IsFolder() && !pItem->IsParentFolder() &&
                         !PLAYLIST::IsPlayList(*pItem)};
      const bool unchangedFolder{recurse && pItem->GetProperty(PROPERTY_UNCHANGED).asBoolean()};
      const bool alongside{IsScannedAlongside(scan, *pItem, addAsExtras)};
      const bool plainFile{!pItem->IsFolder() && !URIUtils::IsOpticalMediaFile(pItem->GetPath())};
      if (!alongside && !unchangedFolder && !plainFile && !batches.empty())
      {
        addLookedUp(false);
        if (m_bStop)
          break;
      }

      if (addAsExtras)
      {
        RemoveExtrasFolder(pItem->GetPath());
        // Added once the folders beside it (eg. Disc 1, Disc 2) are scanned, to the one movie there
        QueueExtrasFolder(scan, pItem->GetPath());

        // no further processing required
        continue;
      }

      // Disc rips are anchored in files/path several ways: BD subfolder rips
      // under the raw BDMV/ row (older imports or failed playlist detection)
      // or under a bluray:// playlist row (current imports); DVD rips under
      // VIDEO_TS/; flat rips with the structure file directly in the movie
      // folder. In every form the movie folder itself, the item the scanner
      // lists, has no row of its own, so each parent rescan would re-import the
      // movie from NFO. Record the folder here; GetMovieId resolves all anchor
      // forms. ISOs are recorded as plain files of their folder and never reach this block.
      const bool discFile{content == ContentType::MOVIES && !isPlugin && !pItem->IsFolder() &&
                          !URIUtils::IsStack(pItem->GetPath()) &&
                          URIUtils::IsOpticalMediaFile(pItem->GetPath())};
      if (discFile)
      {
        std::string discFolder = URIUtils::RemoveDiscPath(pItem->GetPath());
        URIUtils::AddSlashAtEnd(discFolder);
        if (!URIUtils::PathEquals(discFolder, strDirectory, true))
        {
          std::shared_ptr<const CDirectorySnapshot> discListing;
          const bool unchanged{FolderUnchanged(discFolder, discListing)};

          // An extra deleted beside the disc changes its extras folder, or the disc's folder
          bool extrasAdded{false};
          if (settings.parent_name && !m_ignoreVideoExtras && discListing)
            extrasAdded = AddExtrasBesideDisc(*discListing, scan.contentChanges);
          if ((extrasAdded || !unchanged) && m_bClean)
            AddPathToClean(discFolder);

          // Recorded by a scan adding extras, for which its extras may be its only folder to scan.
          // Its settings are this scan's already where FolderUnchanged() stored a moved time.
          const std::optional<FolderRecord> stored{m_pathTable.Record(discFolder)};
          const bool mayDropExtras{unchanged && m_ignoreVideoExtras && stored &&
                                   stored->hasSubfolders};
          // A new or changed disc is recorded once its movie is in the library
          const bool added{!unchanged && m_database.HasMovieInfo(pItem->GetDynPath())};
          if (discListing && (added || mayDropExtras))
          {
            FolderRecord current{RecordOf(discFolder, *discListing,
                                          m_advancedSettings->m_moviesExcludeFromScanRegExps)};
            current.contentChanges = scan.contentChanges;
            if (added || !current.hasSubfolders)
              m_pathTable.Store(discFolder, current);
          }
        }
      }

      // if we have a directory item (non-playlist) we then recurse into that folder
      // do not recurse for tv shows - we have already looked recursively for episodes
      if (recurse)
      {
        if (unchangedFolder)
        {
          CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change (fasthash)",
                    CURL::GetRedacted(pItem->GetPath()));
          m_pathsToScan.erase(pItem->GetPath());
          // Nor is a folder below it scanned, such as its extras, which the bar counted
          m_progress.Finished(RemoveSubDirectories(m_pathsToScan, pItem->GetPath(),
                                                   [this](const std::string& dir)
                                                   {
                                                     if (m_bClean)
                                                       m_pathsToClean.insert(
                                                           m_database.GetPathId(dir));
                                                   }));
          ++m_summary.unchangedDirectories;
          FolderFinished();
          continue;
        }
        const auto planned{std::ranges::find_if(scan.plannedAhead, [&pItem](const auto& folder)
                                                { return folder.first == pItem->GetPath(); })};
        const bool plannedAhead{planned != scan.plannedAhead.end()};
        if (!plannedAhead && IsPartOfAShow(pItem->GetPath()))
        {
          m_pathsToScan.erase(pItem->GetPath());
          FolderFinished();
          continue;
        }
        if (alongside)
        {
          std::unique_ptr<DirectoryScan> subfolder{plannedAhead ? std::move(planned->second)
                                                                : PlanDirectory(pItem->GetPath())};
          // Before its movies are looked up, where they weren't with those of its folder
          bool leftAlone{false};
          if (IsOutOfDate(*subfolder))
          {
            TakeBackPlan(*subfolder);
            leftAlone = IsLeftToItsContent(*subfolder);
            if (!leftAlone)
              subfolder = PlanDirectory(pItem->GetPath());
          }
          // Its settings are looked at again in its turn, which is now where no folder before it waits
          if (leftAlone || (subfolder->leftAlone && batches.empty()))
          {
            ForgetListings(pItem->GetPath());
            FolderFinished();
            continue;
          }
          if (subfolder->leftAlone || CanScanAlongside(*subfolder))
          {
            // One planned ahead had the folders it holds planned with it
            if (subfolder->plannedAhead.empty())
            {
              size_t budget{m_foldersLookedUpTogether};
              PlanAhead(*subfolder, budget);
            }
            lookUp(std::move(subfolder));
            // One that sets folders up in its turn is added before the next is planned, so that
            // their discs are queued before those of the folders after it
            if (batches.back().setsUpFoldersInItsTurn)
            {
              addLookedUp(false);
              if (m_bStop)
                break;
              continue;
            }
            // Bounded, so that a first scan of a large source doesn't list and hold every folder
            // before its first movie is added
            if (group.folders >= m_foldersLookedUpTogether)
            {
              // Looked up while the batches before them are added, so that the scraper has their
              // calls to make meanwhile
              addLookedUp(true);
              if (m_bStop)
                break;
            }
            continue;
          }

          // Scanned as DoScan() does, once the folders before it are
          if (!batches.empty())
          {
            addLookedUp(false);
            if (m_bStop)
            {
              ForgetListings(pItem->GetPath());
              break;
            }
          }
          ScanComplete scanComplete{ScanComplete::Completed};
          if (IsOutOfDate(*subfolder))
            scanComplete = ScanAgain(*subfolder);
          else
          {
            RetrieveDirectory(*subfolder);
            scanComplete = FinishDirectory(*subfolder).first;
          }
          ForgetListings(pItem->GetPath());
          if (scanComplete == ScanComplete::Stopped)
            m_bStop = true;
          continue;
        }

        const unsigned int failedLookups{m_failedLookups};
        const unsigned int unlistedArchives{m_unlistedArchives};
        const size_t notFound{m_summary.notFound.size()};
        if (const auto [scanComplete, foundContentOnRecursion] = DoScan(pItem->GetPath());
            scanComplete == ScanComplete::Stopped)
        {
          m_bStop = true;
        }
        else if (!foundSomething && !m_bStop &&
                 foundContentOnRecursion == ContentFound::NewContentFound &&
                 (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS) &&
                 URIUtils::IsArchive(CURL(pItem->GetPath())))
        {
          foundSomethingInArchive = true;
        }
        // Not recorded, so that a later scan looks in the archive again: where a lookup in it failed,
        // or found nothing, as for a movie the scraper doesn't know yet
        const bool archiveIncomplete{m_failedLookups != failedLookups ||
                                     m_unlistedArchives != unlistedArchives ||
                                     m_summary.notFound.size() != notFound};
        if (URIUtils::IsArchive(CURL(pItem->GetPath())) && archiveIncomplete)
          lookupFailed = true;
      }
    }

    addLookedUp(false);
    run.reset();

    for (const std::string& extrasFolder : extrasFolders)
    {
      const CDiscReadAhead::CTaken discs{m_discReadAhead, extrasFolder};
      // After its discs, which may have been waited for
      if (m_bStop)
        break;
      AddExtrasFolder(strDirectory, extrasFolder, scan.contentChanges);
    }

    if (extrasAddedAgain && m_bClean)
      AddPathToClean(strDirectory);

    // Content found directly or in an archive subfolder is recorded by the physical directory,
    // rather than by the archive's (eg. rar://) virtual path, once every lookup of it has been
    // made. A listing of nothing but folders has nothing of its own to find, but is recorded only
    // where a later scan lists it: passed over by its time, an archive it holds would not be looked
    // in again for a movie not found there, or changed inside it. An empty one isn't recorded where
    // an update cleans, so that a scan stopped before its clean leaves the folder to the next.
    const bool recordable{!bSkip && !m_bStop && !lookupFailed && newRecord && !isArchive};
    const bool onlyFolders{
        recordable &&
        std::ranges::all_of(items, [](const auto& item) { return item->IsFolder(); }) &&
        (items.IsEmpty() ? !m_bClean : newRecord->hasSubfolders || !newRecord->mtime)};
    const bool foundAnything{foundSomething || foundSomethingInArchive || onlyFolders ||
                             content == ContentType::TVSHOWS};
    if (recordable && foundAnything)
    {
      m_pathTable.Store(strDirectory, *newRecord);
      if (foundSomethingInArchive)
        CLog::LogF(LOGDEBUG,
                   "Recorded physical dir '{}' after finding content in archive subfolder",
                   CURL::GetRedacted(strDirectory));
    }

    if (!scan.leftOut)
      FolderFinished();
    return std::make_pair(m_bStop ? ScanComplete::Stopped : ScanComplete::Completed,
                          foundSomething || foundSomethingInArchive ? ContentFound::NewContentFound
                                                                    : ContentFound::None);
  }

  bool CVideoInfoScanner::CanScanAlongside(const DirectoryScan& scan) const
  {
    // One holding folders to scan scans them as it finishes, in its turn
    return scan.content == ContentType::MOVIES && !scan.isPlugin && !scan.isArchive;
  }

  bool CVideoInfoScanner::AddsAsExtras(const DirectoryScan& scan, const CFileItem& item)
  {
    if (scan.content != ContentType::MOVIES || !scan.settings.parent_name || m_ignoreVideoExtras ||
        !IsVideoExtrasFolder(item))
      return false;
    // One that is a source of its own is scanned for movies
    return !IsContentRoot(item.GetPath());
  }

  bool CVideoInfoScanner::IsScannedAlongside(const DirectoryScan& scan,
                                             const CFileItem& item,
                                             bool addAsExtras) const
  {
    return scan.content == ContentType::MOVIES && scan.settings.recurse > 0 && item.IsFolder() &&
           !item.IsParentFolder() && !PLAYLIST::IsPlayList(item) && !addAsExtras &&
           !item.GetProperty(PROPERTY_UNCHANGED).asBoolean() &&
           !URIUtils::IsArchive(CURL(item.GetPath()));
  }

  void CVideoInfoScanner::PlanAhead(DirectoryScan& scan, size_t& budget)
  {
    std::vector<std::string> subfolders;
    for (const auto& item : scan.items)
    {
      if (IsScannedAlongside(scan, *item, AddsAsExtras(scan, *item)))
        subfolders.emplace_back(item->GetPath());
    }
    // One holding many, as a collection does, scans them in batches of its own, as does one
    // whose folders and those below them would make more than a batch
    if (subfolders.size() > 8 || subfolders.size() > budget)
      return;
    budget -= subfolders.size();

    for (std::string& path : subfolders)
    {
      // Those left are listed for nothing once the scan has stopped
      if (m_bStop)
        return;
      std::unique_ptr<DirectoryScan> subfolder{PlanDirectory(path)};
      if (CanScanAlongside(*subfolder))
        PlanAhead(*subfolder, budget);
      scan.plannedAhead.emplace_back(std::move(path), std::move(subfolder));
    }
  }

  size_t CVideoInfoScanner::CountPlanned(const DirectoryScan& scan)
  {
    size_t count{1};
    for (const auto& [path, planned] : scan.plannedAhead)
    {
      if (planned && !planned->leftAlone)
        count += CountPlanned(*planned);
    }
    return count;
  }

  void CVideoInfoScanner::AddAlongside(CVideoLookups::CRun& run, AlongsideBatch& batch)
  {
    using Entry = AlongsideBatch::Entry;
    std::vector<std::unique_ptr<DirectoryScan>>& folders{batch.folders};
    std::vector<Entry>& entries{batch.entries};
    const auto setUp{[this](DirectoryScan& scan)
                     {
                       scan.lookups = std::make_unique<ItemLookups>();
                       SetUpLookups(scan, *scan.lookups);
                       // A folder of movies may hold a show
                       scan.lookups->showsInTurn = true;
                       PlanLookups(*scan.lookups);
                       ReadDiscsAhead(*scan.lookups);
                     }};
    // Sets up, in order, the folders planned ahead below a folder, up to one that sets folders up
    // only in its turn, as one of many movies or one whose folders weren't planned does, and says
    // whether it got past each. Their discs are queued in its turn, and the scan, taking a disc,
    // lets go of those queued before it: the discs of the folders after it, and of the extras of
    // those above it, which the scan comes to later, are left to be queued later too.
    const std::function<bool(DirectoryScan&)> lookUpAhead{
        [this, &entries, &setUp, &lookUpAhead](DirectoryScan& scan)
        {
          if (scan.plannedAhead.empty() &&
              std::ranges::any_of(
                  scan.items, [this, &scan](const auto& item)
                  { return IsScannedAlongside(scan, *item, AddsAsExtras(scan, *item)); }))
            return false;
          for (auto& [path, planned] : scan.plannedAhead)
          {
            if (!planned || planned->leftAlone)
              continue;
            // A folder of many movies is looked up in its turn, so that they aren't all held till then
            if (!CanScanAlongside(*planned) || planned->items.Size() > 8)
              return false;
            if (!planned->skip && !planned->lookups)
            {
              setUp(*planned);
              for (size_t item = 0; item < static_cast<size_t>(planned->items.Size()); ++item)
                entries.push_back({planned.get(), std::nullopt, item});
            }
            if (!lookUpAhead(*planned))
              return false;
            ReadExtrasDiscsAhead(*planned);
          }
          return true;
        }};
    for (size_t folder = 0; folder < folders.size(); ++folder)
    {
      DirectoryScan& scan{*folders[folder]};
      if (!scan.skip)
      {
        if (!scan.lookups)
          setUp(scan);
        for (size_t item = 0; item < static_cast<size_t>(scan.items.Size()); ++item)
          entries.push_back({&scan, folder, item});
      }
      if (lookUpAhead(scan))
        ReadExtrasDiscsAhead(scan);
      else
        batch.setsUpFoldersInItsTurn = true;
      entries.push_back({&scan, folder, std::nullopt});
    }

    batch.failedLookups.resize(folders.size());
    // Looked up in the order of the run, the batches before first
    batch.first = run.Add(entries.size(),
                          [this, &entries](size_t e, size_t place)
                          {
                            const Entry& entry{entries[e]};
                            if (entry.item)
                              LookUpItem(*entry.scan->lookups, *entry.item, place);
                          });
  }

  bool CVideoInfoScanner::HandBackAlongside(CVideoLookups::CRun& run, AlongsideBatch& batch)
  {
    m_database.Open();
    const bool handedBack{
        run.HandBack(batch.first + batch.entries.size(),
                     [this, &batch](size_t index)
                     {
                       const AlongsideBatch::Entry& entry{batch.entries[index - batch.first]};
                       if (!entry.folder)
                         return true;

                       DirectoryScan& scan{*entry.scan};
                       const size_t folder{*entry.folder};
                       std::optional<unsigned int>& failedLookups{batch.failedLookups[folder]};
                       if (!failedLookups)
                       {
                         failedLookups = m_failedLookups;
                         scan.outOfDate = IsOutOfDate(scan);
                         if (!scan.outOfDate && !scan.leftAlone)
                           SetProgressTitle(scan);
                       }
                       // One out of date is planned again below, once the look-ups of its items and
                       // of the folders planned with it, which read the plan, have ended
                       if (entry.item)
                         return scan.outOfDate || HandBackItem(*scan.lookups, *entry.item);
                       if (scan.outOfDate)
                       {
                         if (ScanAgain(scan) != ScanComplete::Stopped)
                           return true;
                         m_bStop = true;
                         return false;
                       }
                       if (scan.leftAlone)
                       {
                         ForgetListings(scan.path);
                         FolderFinished();
                         return true;
                       }

                       if (!scan.skip)
                       {
                         EndLookups(*scan.lookups);
                         EndRetrieve(scan, scan.lookups->foundSomeInfo, *failedLookups);
                       }
                       const auto [scanComplete, foundContent] = FinishDirectory(scan);
                       ForgetListings(scan.path);
                       ForgetLookUps(scan.path);
                       if (scanComplete == ScanComplete::Stopped)
                       {
                         m_bStop = true;
                         return false;
                       }
                       return true;
                     })};
    m_folderMovies = nullptr;
    m_database.Close();
    return handedBack;
  }

  ScraperPtr CVideoInfoScanner::ScraperForPath(const std::string& path,
                                               SScanSettings& settings,
                                               bool& foundDirectly)
  {
    return m_pathTable.Resolve(path, settings, foundDirectly, &m_scraperCache);
  }

  void CVideoInfoScanner::RefreshContent()
  {
    // The digests of the folders' settings hold their content
    if (m_pathTable.Refresh())
      m_folderSettings.clear();
  }

  bool CVideoInfoScanner::IsContentRoot(const std::string& folder)
  {
    RefreshContent();
    SScanSettings settings;
    bool foundDirectly{false};
    ScraperForPath(folder, settings, foundDirectly);
    return foundDirectly;
  }

  bool CVideoInfoScanner::ContentChanged(const std::string& folder, ContentType content)
  {
    RefreshContent();
    const ScraperPtr scraper{ScraperForPath(folder)};
    return !scraper || scraper->Content() != content;
  }

  bool CVideoInfoScanner::IsPartOfAShow(const std::string& folder)
  {
    if (ContentChanged(folder, ContentType::TVSHOWS) || IsContentRoot(folder))
      return false;

    SScanSettings settings;
    bool foundDirectly{false};
    ScraperForPath(URIUtils::GetParentPath(folder), settings, foundDirectly);
    return !foundDirectly || settings.parent_name_root;
  }

  void CVideoInfoScanner::RemoveExtrasFolder(const std::string& folder)
  {
    // As Process() does for the folders a scan leaves
    RemoveSubDirectories(m_pathsToScan, folder,
                         [this](const std::string& dir)
                         {
                           m_progress.Finished();
                           if (m_bClean)
                             m_pathsToClean.insert(m_database.GetPathId(dir));
                         });
  }

  void CVideoInfoScanner::QueueExtrasFolder(DirectoryScan& scan, const std::string& folder)
  {
    // An extras folder of a listing that has changed is looked at again, as its movie may be new.
    // One of an unchanged listing is looked at only where something below it has changed. Its
    // extras are added from every folder below it, whatever a scan for movies excludes. One holding
    // .nomedia adds nothing, as its record says where it hasn't changed.
    if (FolderHasNoMedia(folder, true))
      return;
    if (!scan.skip)
      scan.extrasFolders.emplace_back(folder);
    else if (FolderChanged(folder))
    {
      scan.extrasFolders.emplace_back(folder);
      scan.extrasAddedAgain = true;
    }
  }

  const CVideoInfoScanner::FolderSettingsDigests& CVideoInfoScanner::FolderSettingsOf(
      const std::string& folder)
  {
    if (const auto known{m_folderSettings.find(folder)}; known != m_folderSettings.end())
      return known->second;

    SScanSettings settings;
    bool foundDirectly{false};
    const ScraperPtr scraper{ScraperForPath(folder, settings, foundDirectly)};
    FolderSettingsDigests digests;
    if (scraper)
    {
      // Only a scan for movies ignores extras
      digests.scan = FolderSettingsDigest(
          *scraper, settings, scraper->Content() == ContentType::MOVIES && m_ignoreVideoExtras);
      digests.addingExtras =
          m_ignoreVideoExtras ? FolderSettingsDigest(*scraper, settings, false) : digests.scan;
    }
    return m_folderSettings.try_emplace(folder, std::move(digests)).first->second;
  }

  std::string CVideoInfoScanner::FolderSettingsDigest(const CScraper& scraper,
                                                      const SScanSettings& settings,
                                                      bool extrasIgnored) const
  {
    const bool tvShows{scraper.Content() == ContentType::TVSHOWS};
    // Each value with its length, and each list with its size, so that no two settings give the
    // same text: a pattern may hold any character, and a list may be empty
    std::string text;
    const auto add{[&text](std::string_view value)
                   { text += StringUtils::Format("{}:{}|", value.size(), value); }};
    const auto addList{[&text, &add](const auto& values, const auto& valueOf)
                       {
                         text += StringUtils::Format("[{}]", values.size());
                         for (const auto& value : values)
                           add(valueOf(value));
                       }};
    const auto pattern{[](const CRegExp& regexp) { return regexp.GetPattern(); }};
    // Only what changes which of the folder's files a scan adds, or as what. Whether extras are
    // ignored is, as an ignored extras folder doesn't make the folder one holding folders to scan
    // (a scan ignoring them takes a record made adding them for its own: see StoredRecord()).
    // Not the scraper's version or settings, which change only what a look-up of a new video
    // gives; nor the recursion, as a folder holding folders is always listed and each is decided
    // by its own record; nor the fast hash, which is asked for as a folder is decided. Each would
    // only list every folder again.
    add(TranslateContent(scraper.Content()));
    add(scraper.ID());
    add(StringUtils::Format("{}{}{}", settings.parent_name, settings.parent_name_root,
                            extrasIgnored));
    add(CServiceBroker::GetFileExtensionProvider().GetVideoExtensions());
    // Whether hidden files are shown changes which are scanned, but not the listing they are in
    add(m_showHidden ? "1" : "0");
    addList(tvShows ? m_advancedSettings->m_tvshowExcludeFromScanRegExps
                    : m_advancedSettings->m_moviesExcludeFromScanRegExps,
            std::identity{});
    if (tvShows)
    {
      addList(m_advancedSettings->m_tvshowEnumRegExps,
              [](const TVShowRegexp& regexp)
              {
                return StringUtils::Format("{}{}{}|{}", regexp.byDate, regexp.byTitle,
                                           regexp.defaultSeason, regexp.regexp);
              });
      add(m_advancedSettings->m_tvshowMultiPartEnumRegExp);
    }
    else
    {
      addList(m_advancedSettings->m_videoStackRegExps, pattern);
      addList(m_advancedSettings->m_folderStackRegExps, pattern);
    }
    CDigest digest{CDigest::Type::MD5};
    digest.Update(text);
    return digest.Finalize();
  }

  std::shared_ptr<const CDirectorySnapshot> CVideoInfoScanner::Snapshot(const std::string& folder)
  {
    if (auto taken{TakenSnapshot(folder)}; taken)
      return taken;

    // Read before the folder is listed, so that its record never holds a later time than its
    // listing
    FolderTime(folder);
    auto snapshot{CDirectorySnapshot::Take(folder, m_showHidden)};
    // A folder that couldn't be listed is listed again when next asked for, as a listing taken
    // before the scan reaches the folder may have failed only for a moment
    if (!snapshot)
      return nullptr;
    // Its listing is now in the directory cache, where a video's subtitles are looked for
    std::unique_lock listedLock(m_listedFoldersLock);
    m_listedFolders.insert(folder);
    listedLock.unlock();
    // Kept for FolderTime(), which wants a subfolder's time read before the subfolder's own
    // listing, as this one, its parent's, is
    std::unique_lock timesLock(m_listedTimesLock);
    for (const DirectoryEntry& entry : snapshot->Entries())
    {
      if (!entry.isFolder || !entry.mtime)
        continue;
      std::string subfolder{entry.path};
      URIUtils::AddSlashAtEnd(subfolder);
      if (ListedTimeIsOwn(subfolder))
        m_listedTimes.try_emplace(subfolder, entry.mtime);
    }
    timesLock.unlock();

    // A folder listed before its parent is left is taken again where it has been let go of. A cold
    // scan of a large folder lists every folder in it before visiting them. Two batches of folders
    // looked up together, and the folders they hold, are listed at once.
    constexpr size_t MAX_SNAPSHOTS{1024};
    std::unique_lock lock(m_snapshotsLock);
    while (m_snapshots.size() >= MAX_SNAPSHOTS && !m_snapshotOrder.empty())
    {
      m_snapshots.erase(m_snapshotOrder.front());
      m_snapshotOrder.pop_front();
    }
    m_snapshotOrder.emplace_back(folder);
    return m_snapshots.try_emplace(folder, std::move(snapshot)).first->second;
  }

  std::optional<int64_t> CVideoInfoScanner::FolderTime(const std::string& folder)
  {
    // Once read, even where it couldn't be, as a time read later may be newer than the listing
    // taken in between. One read meanwhile on another thread is kept rather than this one, as
    // that thread may have listed the folder since.
    {
      std::unique_lock lock(m_listedTimesLock);
      if (const auto listed{m_listedTimes.find(folder)}; listed != m_listedTimes.end())
        return listed->second;
    }
    if (URIUtils::IsPlugin(folder))
      return std::nullopt;
    const std::optional<int64_t> time{ReadModifiedTime(folder)};
    std::unique_lock lock(m_listedTimesLock);
    return m_listedTimes.try_emplace(folder, time).first->second;
  }

  bool CVideoInfoScanner::ListedTimeIsOwn(const std::string& folder) const
  {
    // A folder with a <pathsubstitution> is listed through its substitute. Where one starts at this
    // folder, the listing of the folder holding it gave the time of another: the one of its name.
    const std::string listed{URIUtils::SubstitutePath(folder)};
    const std::string parent{URIUtils::GetParentPath(folder)};
    return URIUtils::IsNfs(listed) &&
           URIUtils::PathEquals(listed,
                                URIUtils::ChangeBasePath(parent,
                                                         URIUtils::GetFileOrFolderName(folder),
                                                         URIUtils::SubstitutePath(parent)),
                                true);
  }

  std::optional<int64_t> CVideoInfoScanner::ReadModifiedTime(const std::string& path)
  {
    struct __stat64 buffer;
    if (CFile::Stat(path, &buffer) != 0)
      return std::nullopt;
    const int64_t time{buffer.st_mtime ? buffer.st_mtime : buffer.st_ctime};
    return time == 0 ? std::nullopt : std::optional<int64_t>{time};
  }

  bool CVideoInfoScanner::IsDiscStructureFolder(std::string_view name)
  {
    static constexpr std::array<std::string_view, 5> names{"BDMV", "VIDEO_TS", "AUDIO_TS",
                                                           "CERTIFICATE", "AACS"};
    return std::ranges::any_of(names, [name](std::string_view discName)
                               { return StringUtils::EqualsNoCase(name, discName); });
  }

  bool CVideoInfoScanner::IsDiscIndex(std::string_view name)
  {
    return StringUtils::EqualsNoCase(name, "index.bdmv") ||
           StringUtils::EqualsNoCase(name, "index.bdm");
  }

  bool CVideoInfoScanner::HoldsDiscIndex(const CDirectorySnapshot& snapshot) const
  {
    if (!IsDiscStructureFolder(URIUtils::GetFileOrFolderName(snapshot.Path())))
      return false;
    // A file the listing of the show's files takes, not a folder of the name
    for (const DirectoryEntry& entry : snapshot.Entries())
    {
      if (!entry.isFolder && (!entry.hidden || m_showHidden) && IsDiscIndex(entry.name))
        return true;
    }
    return false;
  }

  std::vector<std::string> CVideoInfoScanner::ScannedSubfolders(
      const CDirectorySnapshot& snapshot, const std::vector<std::string>& excludes, bool tvShow)
  {
    std::vector<std::string> subfolders;
    if (snapshot.HasNoMedia() || (tvShow && HoldsDiscIndex(snapshot)))
      return subfolders;

    // An extras folder's extras are added from every folder below it, a BDMV folder among them
    const bool extras{!tvShow && IsInVideoExtrasFolder(snapshot.Path())};
    // Extras are ignored only by a scan for movies, as in DoScan(): one for music videos scans an
    // extras folder as any other
    bool extrasIgnored{false};
    if (!tvShow && m_ignoreVideoExtras)
    {
      const ScraperPtr scraper{ScraperForPath(snapshot.Path())};
      extrasIgnored = scraper && scraper->Content() == ContentType::MOVIES;
    }
    // A folder of a disc's structure is left to the disc only where this folder holds one: one of
    // the name in any other is scanned as any folder is
    std::optional<bool> holdsDisc;
    for (const DirectoryEntry& entry : snapshot.Entries())
    {
      if (!entry.isFolder || (entry.hidden && !m_showHidden))
        continue;
      if (!tvShow && !extras && IsDiscStructureFolder(entry.name))
      {
        if (!holdsDisc)
          holdsDisc = !snapshot.GetDiscPath().empty();
        if (*holdsDisc)
          continue;
      }
      // As the listing gave it, which a multipath's folder doesn't name below the multipath
      std::string subfolder{entry.path};
      URIUtils::AddSlashAtEnd(subfolder);
      if (extrasIgnored && IsVideoExtrasFolderName(entry.name) && !IsContentRoot(subfolder))
        continue;
      // Extras ignore movie exclusions. TV exclusions are applied to actual episode paths.
      const bool excluded{!tvShow && !IsVideoExtrasFolderName(entry.name) &&
                          CUtil::ExcludeFileOrFolder(subfolder, excludes, &m_regexpCache)};
      if (excluded)
        continue;
      subfolders.emplace_back(std::move(subfolder));
    }
    return subfolders;
  }

  bool CVideoInfoScanner::IsInVideoExtrasFolder(const std::string& folder)
  {
    std::string path{folder};
    std::string parent;
    while (!IsVideoExtrasFolderName(URIUtils::GetFileOrFolderName(path)))
    {
      if (!URIUtils::GetParentPath(path, parent) || parent == path)
        return false;
      path = parent;
    }
    return true;
  }

  FolderRecord CVideoInfoScanner::RecordOf(const std::string& folder,
                                           const CDirectorySnapshot& snapshot,
                                           const std::vector<std::string>& excludes,
                                           bool tvShow)
  {
    return {.contentChanges = m_pathTable.ContentChanges(),
            .cfg = FolderSettings(folder),
            .mtime = FolderTime(folder),
            .digest = snapshot.Digest(),
            .hasSubfolders = !ScannedSubfolders(snapshot, excludes, tvShow).empty(),
            .noMedia = snapshot.HasNoMedia()};
  }

  std::optional<FolderRecord> CVideoInfoScanner::StoredRecord(const std::string& folder)
  {
    std::optional<FolderRecord> record{m_pathTable.Record(folder)};
    // A scan ignoring extras adds a part of what one adding them does, and has no folder to scan
    // that such a scan hasn't, so it takes a record of one for its own: switching extras off lists
    // no folder again. Not the other way round, as a record made ignoring extras doesn't show where
    // an extras folder was.
    if (record && m_ignoreVideoExtras && record->cfg == FolderSettingsOf(folder).addingExtras)
      record->cfg = FolderSettings(folder);
    return record;
  }

  std::optional<FolderRecord> CVideoInfoScanner::UnchangedRecord(const std::string& folder)
  {
    const std::optional<FolderRecord> record{StoredRecord(folder)};
    const bool unchanged{record &&
                         record->UnchangedUnlisted(FolderSettings(folder), FolderTime(folder),
                                                   m_advancedSettings->m_bVideoLibraryUseFastHash)};
    return unchanged ? record : std::nullopt;
  }

  bool CVideoInfoScanner::FolderUnchanged(const std::string& folder,
                                          std::shared_ptr<const CDirectorySnapshot>& listing)
  {
    if (UnchangedRecord(folder))
      return true;

    std::optional<FolderRecord> record{StoredRecord(folder)};
    listing = Snapshot(folder);
    if (!record || !listing || !record->UnchangedListing(FolderSettings(folder), listing->Digest()))
      return false;

    // Only the time it was listed with has moved
    if (const std::optional<int64_t> time{FolderTime(folder)}; record->mtime != time)
    {
      record->mtime = time;
      m_pathTable.Store(folder, *record);
    }
    return true;
  }

  bool CVideoInfoScanner::FolderHasNoMedia(const std::string& folder, bool list)
  {
    if (URIUtils::IsPlugin(folder) || URIUtils::IsArchive(CURL(folder)))
      return HasNoMedia(folder);

    if (const std::optional<FolderRecord> record{UnchangedRecord(folder)}; record)
      return record->noMedia;

    // A folder the scan hasn't listed yet is looked into rather than listed, so that the listings
    // of a folder's subfolders aren't all held until each is visited
    if (!list && !TakenSnapshot(folder))
      return HasNoMedia(folder);

    const auto snapshot{Snapshot(folder)};
    if (!snapshot || !snapshot->HasNoMedia())
      return false;

    // So that the next scan knows without listing it again
    m_pathTable.Store(folder, RecordOf(folder, *snapshot, {}));
    return true;
  }

  bool CVideoInfoScanner::FolderChanged(const std::string& folder, bool tvShow)
  {
    std::shared_ptr<const CDirectorySnapshot> listing;
    if (!FolderUnchanged(folder, listing))
      return true;

    // One unchanged by its time alone holds no folder to look into
    return listing && std::ranges::any_of(ScannedSubfolders(*listing, {}, tvShow),
                                          [this, tvShow](const std::string& subfolder)
                                          { return FolderChanged(subfolder, tvShow); });
  }

  void CVideoInfoScanner::StoreRecords(const FolderRecords& records)
  {
    if (records.empty())
      return;

    // The table has them only once committed
    CScanPathTable::CStoring storing{m_pathTable};
    const bool ownTransaction{!m_database.InTransaction()};
    if (ownTransaction)
      m_database.BeginTransaction();
    m_pathTable.Store(records);
    if (!ownTransaction || m_database.CommitTransaction())
    {
      storing.Keep();
      return;
    }

    if (m_database.InTransaction())
      m_database.RollbackTransaction();
    CLog::Log(LOGERROR,
              "VideoInfoScanner: The records of {} and the folders below it couldn't be stored",
              CURL::GetRedacted(records.front().first));
  }

  FolderRecords CVideoInfoScanner::ListFolderRecords(const std::string& folder)
  {
    FolderRecords records;
    const auto snapshot{Snapshot(folder)};
    if (!snapshot)
      return records;

    records.emplace_back(folder, RecordOf(folder, *snapshot, {}));
    for (const std::string& subfolder : ScannedSubfolders(*snapshot, {}))
      std::ranges::move(ListFolderRecords(subfolder), std::back_inserter(records));
    return records;
  }

  bool CVideoInfoScanner::AddExtrasFolder(const std::string& parent,
                                          const std::string& folder,
                                          unsigned int contentChanges)
  {
    // One given content of its own since it was listed is a source now, scanned for that. The videos
    // of one whose source holds no movies any more are left to the scan of its content.
    if (IsContentRoot(folder) || ContentChanged(parent, ContentType::MOVIES))
      return false;

    const int dbId{m_database.GetMovieIdInFolder(parent, folder)};
    if (dbId < 0)
    {
      CLog::Log(LOGDEBUG, "VideoInfoScanner: No single movie found for video extras {}",
                CURL::GetRedacted(folder));
      return false;
    }
    FolderRecords records{ListFolderRecords(folder)};
    for (auto& [_, record] : records)
      record.contentChanges = contentChanges;
    if (m_extras.AddVideoExtras(dbId, folder))
      StoreRecords(records);
    CLog::Log(LOGDEBUG, "VideoInfoScanner: Finished adding video extras from dir {}",
              CURL::GetRedacted(folder));
    return true;
  }

  bool CVideoInfoScanner::AddExtrasBesideDisc(const CDirectorySnapshot& discFolder,
                                              unsigned int contentChanges)
  {
    // A new extras folder changes the disc's folder, and a file added below one changes the folder
    // holding it, each of which its record shows
    bool added{false};
    for (const std::string& folder : ScannedSubfolders(discFolder, {}))
    {
      if (!IsVideoExtrasFolderName(URIUtils::GetFileOrFolderName(folder)))
        continue;

      if (IsContentRoot(folder))
        continue;

      if (FolderHasNoMedia(folder, true) || !FolderChanged(folder))
        continue;

      if (AddExtrasFolder(discFolder.Path(), folder, contentChanges))
        added = true;
    }
    return added;
  }

  void CVideoInfoScanner::ForgetListings(const std::string& folder)
  {
    {
      std::unique_lock lock(m_snapshotsLock);
      std::erase_if(m_snapshots,
                    [&folder](const auto& snapshot) { return snapshot.first.starts_with(folder); });
      std::erase_if(m_snapshotOrder,
                    [&folder](const std::string& path) { return path.starts_with(folder); });
    }
    // The times of the folders below it, which sort together from it
    std::unique_lock lock(m_listedTimesLock);
    auto time{m_listedTimes.lower_bound(folder)};
    while (time != m_listedTimes.end() && time->first.starts_with(folder))
      time = m_listedTimes.erase(time);
  }

  void CVideoInfoScanner::ForgetLookUps(const std::string& folder)
  {
    m_art.ForgetFolder(folder);
    m_subtitleFolders.Forget(folder);
  }

  bool CVideoInfoScanner::CollectShowFiles(const std::string& folder,
                                           CFileItemList& files,
                                           FolderRecords& records,
                                           bool recorded /* = true */,
                                           bool ahead /* = false */)
  {
    if (ahead && m_bStop)
      return false;

    const auto snapshot{Snapshot(folder)};
    if (!snapshot)
      return false;

    if (recorded)
      records.emplace_back(folder, RecordOf(folder, *snapshot, {}, true));

    // As a recursive listing of the show, which leaves out what is below a .nomedia file
    if (snapshot->HasNoMedia())
      return true;

    CFileItemList listing;
    bool listed{snapshot->GetItems(listing,
                                   CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                                   true, ahead ? &m_bStop : nullptr)};
    for (const auto& item : listing)
    {
      if (!item->IsFolder())
        files.Add(item);
    }

    // A disc's playlists and streams are below its index, which is all that is kept of it
    if (HoldsDiscIndex(*snapshot))
      return listed;

    // What is inside an archive is never looked at on its own, so isn't recorded. A disc structure
    // folder is, as a file added to it changes only its own time.
    for (const auto& item : listing)
    {
      if (!item->IsFolder())
        continue;
      const bool recordFolder{recorded && !URIUtils::IsArchive(CURL(item->GetPath()))};
      if (!CollectShowFiles(item->GetPath(), files, records, recordFolder, ahead))
        listed = false;
    }
    return listed;
  }

  void CVideoInfoScanner::StoreShowRecords(const std::string& show)
  {
    const auto records{m_showRecords.find(show)};
    if (records == m_showRecords.end())
      return;
    StoreRecords(records->second);
    m_showRecords.erase(records);
  }

  bool CVideoInfoScanner::UpdateSetInTag(CVideoInfoTag& tag)
  {
    return tag.m_set.HasTitle() &&
           UpdateSetInTag(tag, CVideoInfoScannerArt::ReadMovieSetFolder(tag.m_set.GetTitle()));
  }

  bool CVideoInfoScanner::UpdateMovieSet(CVideoInfoTag& tag) const
  {
    return tag.m_set.HasTitle() &&
           UpdateSetInTag(tag, *m_art.GetMovieSetFolder(tag.m_set.GetTitle()));
  }

  bool CVideoInfoScanner::UpdateSetInTag(CVideoInfoTag& tag,
                                         const CVideoInfoScannerArt::MovieSetFolder& folder)
  {
    // Uses the set information in m_set from a tag of a movie
    // If there is a set, see if the details need to be updated from the
    // Movie Set Information Folder
    if (!tag.m_set.HasTitle())
      return false;

    bool setUpdated{false};
    ART::Artwork movieSetArt;
    ART::Artwork setNfoArt;

    // Wherever the set's art comes from, it follows the artwork level, as a movie's does
    const int artLevel{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
        CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL)};
    const bool addAll{artLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_ALL};
    const bool exactName{artLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_BASIC};
    const std::vector<std::string> movieSetArtTypes{
        CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::VIDEO_COLLECTION)};
    const auto isWanted = [addAll, exactName, &movieSetArtTypes](const std::string& artType)
    {
      return addAll ||
             CVideoThumbLoader::IsArtTypeInWhitelist(artType, movieSetArtTypes, exactName);
    };

    const std::string& movieSetInfoPath{folder.path};
    if (!movieSetInfoPath.empty())
    {
      // From set.nfo
      if (folder.nfo)
      {
        const CSetInfoTag& setTag{*folder.nfo};
        tag.m_set.SetOriginalTitle(tag.m_set.GetTitle());
        if (!setTag.GetTitle().empty())
          tag.m_set.SetTitle(setTag.GetTitle());
        if (setTag.HasSortTitle())
          tag.m_set.SetSortTitle(setTag.GetSortTitle());
        if (!setTag.GetOverview().empty())
          tag.m_set.SetOverview(setTag.GetOverview());
        setNfoArt = setTag.GetArt();
        setUpdated = true;
      }

      // Now look for art
      // Look for local art files first
      if (artLevel != CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE)
        ART::AddLocalItemArtwork(movieSetArt, movieSetArtTypes, movieSetInfoPath, addAll, exactName,
                                 true);

      // If art specified in set.nfo use that next
      if (movieSetArt.empty())
        for (const auto& art : setNfoArt)
          if (isWanted(art.first))
            movieSetArt.insert(art);
    }
    else
    {
      // No MSIF, so use the set art from the scraper (already in tag)
      tag.m_strPictureURL.Parse();
      for (const auto& url : tag.m_strPictureURL.GetUrls())
        if (StringUtils::StartsWith(url.m_aspect, "set.") && isWanted(url.m_aspect.substr(4)))
          movieSetArt.try_emplace(url.m_aspect.substr(4), url.m_url);
    }
    if (!movieSetArt.empty())
    {
      tag.m_set.SetArt(movieSetArt);
      setUpdated = true;
    }

    return setUpdated;
  }

  bool CVideoInfoScanner::RetrieveVideoInfo(const CFileItemList& items,
                                            bool bDirNames,
                                            ContentType content,
                                            bool useLocal,
                                            CScraperUrl* pURL,
                                            bool fetchEpisodes,
                                            CGUIDialogProgress* pDlgProgress)
  {
    // The calls to scrapers go through the scan's gate, those of a refresh too, which Process()
    // doesn't run
    const ADDON::CScraperCalls::CScope gate{m_scraperCalls};

    if (pDlgProgress)
    {
      if (items.Size() > 1 || (items[0]->IsFolder() && fetchEpisodes))
      {
        pDlgProgress->ShowProgressBar(true);
        pDlgProgress->SetPercentage(0);
      }
      else
        pDlgProgress->ShowProgressBar(false);

      pDlgProgress->Progress();
    }

    m_database.Open();

    ItemLookups batch;
    batch.items = &items;
    batch.bDirNames = bDirNames;
    batch.content = content;
    batch.useLocal = useLocal;
    batch.pURL = pURL;
    batch.fetchEpisodes = fetchEpisodes;
    batch.pDlgProgress = pDlgProgress;
    batch.useFolderNames = m_useFolderNames;
    PlanLookups(batch);

    // A dialog is updated from this thread, so each item is looked up in turn
    CVideoLookups::Run(
        static_cast<size_t>(items.Size()), pDlgProgress ? 1 : LookUpThreads(),
        [this, &batch](size_t i) { LookUpItem(batch, i, i); },
        [this, &batch](size_t i) { return HandBackInOrder(batch, i); }, m_bStop);

    EndLookups(batch);
    if (pDlgProgress)
      pDlgProgress->ShowProgressBar(false);

    m_database.Close();
    return batch.foundSomeInfo;
  }

  void CVideoInfoScanner::PlanLookups(ItemLookups& batch)
  {
    const CFileItemList& items{*batch.items};
    const ContentType content{batch.content};
    const CScraperUrl* const pURL{batch.pURL};
    const CGUIDialogProgress* const pDlgProgress{batch.pDlgProgress};

    if (content == ContentType::MOVIES)
    {
      batch.folderMovies = m_database.GetFolderMovies(items.GetPath());
      // Read before any movie is looked up, which then only reads them
      LoadVideoVersionTypes();
    }

    std::vector<std::optional<ItemLookups::Candidate>>& candidates{batch.candidates};
    candidates.resize(items.Size());
    batch.lookups.resize(items.Size());
    batch.shows.resize(items.Size());
    bool first{true};
    for (int i = 0; i < items.Size(); ++i)
    {
      // A scan that has stopped adds none of them
      if (m_bStop)
        return;
      const CFileItemPtr& pItem{items[i]};

      if (pItem->IsFolder() && pItem->GetProperty(PROPERTY_UNCHANGED).asBoolean())
        continue;

      // we do this since we may have a override per dir. As it is now, where content was set, or
      // removed, since the items were listed.
      RefreshContent();
      ScraperPtr info2 = ScraperForPath(pItem->IsFolder() ? pItem->GetPath() : items.GetPath());
      if (!info2) // skip
        continue;

      // A file listed before its folder was given tv shows is an episode, for a scan of the folder
      // as a show's, and a folder may hold some: it isn't a show itself
      if (content != ContentType::TVSHOWS && info2->Content() == ContentType::TVSHOWS &&
          (!pItem->IsFolder() || IsPartOfAShow(pItem->GetPath())))
        continue;

      // Discard all .nomedia folders
      if (pItem->IsFolder() && FolderHasNoMedia(pItem->GetPath()))
        continue;

      // Discard all exclude files defined by regExExclude
      if (CUtil::ExcludeFileOrFolder(pItem->GetPath(),
                                     (content == ContentType::TVSHOWS)
                                         ? m_advancedSettings->m_tvshowExcludeFromScanRegExps
                                         : m_advancedSettings->m_moviesExcludeFromScanRegExps,
                                     &m_regexpCache))
        continue;

      // A movie is looked up alongside others unless it is given a url, as the first item is by a
      // refresh, or a dialog shows each in turn
      ItemLookups::Candidate& candidate{candidates[i].emplace()};
      candidate.lookUpAlongside =
          info2->Content() == ContentType::MOVIES && !pDlgProgress && !(first && pURL) &&
          CanLookUpMovieAlongside(*pItem) &&
          m_database.GetMovieId(pItem->GetDynPath(), batch.folderMovies) <= 0;
      // Not a show folder recorded without episodes, which its record decides
      candidate.lookUpShow = !batch.showsInTurn && info2->Content() == ContentType::TVSHOWS &&
                             !pDlgProgress && !(first && pURL) && m_uniqueIDs.empty() &&
                             batch.fetchEpisodes && pItem->IsFolder() && !pItem->IsPlugin() &&
                             m_database.GetTvShowId(pItem->GetPath()) < 0 &&
                             !m_pathTable.Record(pItem->GetPath());
      candidate.info2 = std::move(info2);
      first = false;
    }
  }

  void CVideoInfoScanner::LookUpItem(ItemLookups& batch, size_t i, size_t place)
  {
    const std::optional<ItemLookups::Candidate>& candidate{batch.candidates[i]};
    if (!candidate || m_bStop)
      return;

    const ADDON::CScraperCalls::CScope gate{m_scraperCalls};
    const CVideoLookups::CPlace turn{place};
    if (candidate->lookUpAlongside && !batch.lookups[i].done)
    {

      LookUpMovie(*(*batch.items)[static_cast<int>(i)], batch.bDirNames, candidate->info2,
                  batch.useLocal, batch.useFolderNames, {}, batch.lookups[i]);
      batch.lookups[i].done = true;
    }
    else if (candidate->lookUpShow && !batch.shows[i].done)
    {
      // Left to its turn where a show before it was found with another scraper, before it is looked up
      // or while it waits to be
      if (batch.showOrder.HasEnded())
        return;
      bool leftToItsTurn{false};
      LookUpShow(*(*batch.items)[static_cast<int>(i)], batch.bDirNames, candidate->info2,
                 batch.useLocal,
                 {.waitForDetails =
                      [this, &batch, i, &leftToItsTurn]
                  {
                    leftToItsTurn = !batch.showOrder.WaitFor(i, m_bStop);
                    return !leftToItsTurn;
                  }},
                 batch.shows[i]);
      batch.shows[i].done = !leftToItsTurn;
      // Episodes listed with all their details need no more of the scraper, which can be asked for
      // the next show at once
      if (const auto& guide{batch.shows[i].guide};
          guide && std::ranges::all_of(guide->episodes, [](const EPISODE& episode)
                                       { return static_cast<bool>(episode.item); }))
        batch.showOrder.Done(i);
    }
  }

  bool CVideoInfoScanner::HandBackInOrder(ItemLookups& batch, size_t index)
  {
    ADDON::CShowOrder::CAdding adding{batch.showOrder, index};
    m_adding = &adding;
    const KODI::UTILS::CScopeGuard<CVideoInfoScanner*, nullptr, void(CVideoInfoScanner*)> leaving(
        [](CVideoInfoScanner* scanner) { scanner->m_adding = nullptr; }, this);
    return adding.Added(HandBackItem(batch, index));
  }

  bool CVideoInfoScanner::HandBackItem(ItemLookups& batch, size_t index)
  {
    if (!batch.candidates[index])
      return true;

    const CFileItemList& items{*batch.items};
    const int i{static_cast<int>(index)};
    m_useFolderNames = batch.useFolderNames;
    m_folderMovies = &batch.folderMovies;

    CFileItemPtr pItem = items[i];
    ScraperPtr info2{batch.candidates[index]->info2};
    const std::string folder{pItem->IsFolder() ? pItem->GetPath() : items.GetPath()};
    // One whose content has changed since it was planned is for a scan of the new content
    if (ContentChanged(folder, info2->Content()))
      return true;

    MovieLookup* lookup{batch.lookups[index].done ? &batch.lookups[index] : nullptr};
    ShowLookup* show{batch.shows[index].done ? &batch.shows[index] : nullptr};
    // Given another scraper since, or other settings, it is looked up again with those. The shows after
    // it are looked up in their turn, as their details would be read with the old ones.
    if (const ScraperPtr current{ScraperForPath(folder)}; current != info2)
    {
      info2 = current;
      lookup = nullptr;
      show = nullptr;
      batch.showOrder.End();
    }

    if (info2->Content() == ContentType::MOVIES || info2->Content() == ContentType::MUSICVIDEOS)
      ReportProgress(static_cast<float>(i) / static_cast<float>(items.Size()));

    // A movie already in the library had its discs read when added, or by a refresh
    bool knownMovie{false};
    const size_t added{m_summary.added.size()};
    const unsigned int unchangedDirectories{m_summary.unchangedDirectories};
    const unsigned int failedLookups{m_failedLookups};
    ScanSummary::Type type{ScanSummary::Type::MOVIE};
    if (info2->Content() == ContentType::TVSHOWS)
      type = ScanSummary::Type::TV_SHOW;
    else if (info2->Content() == ContentType::MUSICVIDEOS)
      type = ScanSummary::Type::MUSIC_VIDEO;
    // Its disc read ahead, held until its extras are added too
    std::optional<CDiscReadAhead::CTaken> disc;
    InfoRet ret = InfoRet::CANCELLED;
    if (info2->Content() == ContentType::TVSHOWS)
    {
      // A show looked up ahead has its discs read while it is added, and then those of the next
      // show looked up ahead, so that the readers keep ahead of the scan from show to show. A show
      // after another looked up ahead was listed already, as that one's next.
      if (show && !m_bStop)
      {
        if ((show->found || show->nfoResult == InfoType::FULL) &&
            !(index > 0 && batch.shows[index - 1].done))
          ReadEpisodeDiscsAhead(ShowDiscs(pItem->GetPath()));
        if (index + 1 < batch.candidates.size() && batch.candidates[index + 1] &&
            batch.candidates[index + 1]->lookUpShow)
          ReadEpisodeDiscsAhead(ShowDiscs(items[i + 1]->GetPath()));
      }
      ret = RetrieveInfoForTvShow(pItem.get(), batch.bDirNames, info2, batch.useLocal, batch.pURL,
                                  batch.fetchEpisodes, batch.pDlgProgress, show);
      ForgetLookUps(pItem->GetPath());
      // Its details, the item's now, aren't held for the rest of the batch
      if (show)
      {
        show->guide.reset();
        show->item = CFileItem{};
      }
      if (m_progressShows.erase(pItem->GetPath()))
      {
        // A plugin's show, as plugin://plugin.video.x/?show=1, has no folders below it to pass over
        if (URIUtils::HasSlashAtEnd(pItem->GetPath()))
          m_progress.Finished(RemoveSubDirectories(m_pathsToScan, pItem->GetPath(),
                                                   [this](const std::string& dir)
                                                   {
                                                     if (m_bClean)
                                                       m_pathsToClean.insert(
                                                           m_database.GetPathId(dir));
                                                   }));
        FolderFinished();
      }
    }
    else if (info2->Content() == ContentType::MOVIES)
    {
      disc.emplace(m_discReadAhead, pItem->GetPath());
      knownMovie = m_database.GetMovieId(pItem->GetDynPath(), batch.folderMovies) > 0;
      ret = RetrieveInfoForMovie(pItem.get(), batch.bDirNames, info2, batch.useLocal, batch.pURL,
                                 batch.pDlgProgress, lookup);
      if (lookup)
      {
        lookup->item = CFileItem{};
        lookup->prepared.reset();
      }
    }
    else if (info2->Content() == ContentType::MUSICVIDEOS)
      ret = RetrieveInfoForMusicVideo(pItem.get(), batch.bDirNames, info2, batch.useLocal,
                                      batch.pURL, batch.pDlgProgress);
    else
    {
      CLog::Log(LOGERROR, "VideoInfoScanner: Unknown content type {} ({})", info2->Content(),
                CURL::GetRedacted(pItem->GetPath()));
      batch.foundSomeInfo = false;
      return false;
    }
    if (ret == InfoRet::CANCELLED || ret == InfoRet::INFO_ERROR)
    {
      // A look-up given up, as the scan stopped, is no error
      CLog::Log(ret == InfoRet::CANCELLED ? LOGDEBUG : LOGWARNING,
                "VideoInfoScanner: Error {} occurred while retrieving"
                "information for {}.",
                static_cast<int>(ret), CURL::GetRedacted(pItem->GetPath()));
      if (ret == InfoRet::CANCELLED)
      {
        batch.foundSomeInfo = false;
        return false;
      }
      // The other items are still added, and the directory is tried again by the next scan
      ++m_failedLookups;
      NotAdded(type, pItem->GetPath(), true);
    }
    else if (ret == InfoRet::ADDED || ret == InfoRet::HAVE_ALREADY)
    {
      batch.foundSomeInfo = true;
      // A movie added as a version of one already in the library counts as added, and an
      // unchanged show as an unchanged folder
      if (ret == InfoRet::HAVE_ALREADY && m_summary.added.size() == added &&
          m_summary.unchangedDirectories == unchangedDirectories)
      {
        // A disc without a file of its own holds its movie's default version
        if (type == ScanSummary::Type::MOVIE)
        {
          const int idFile{m_database.GetVideoVersionInfo(pItem->GetDynPath()).m_idFile};
          if (idFile > -1 && !m_database.IsDefaultVideoVersion(idFile))
            type = ScanSummary::Type::VERSION;
        }
        m_summary.existing.push_back({type, pItem->GetPath(), {}});
      }
      if (info2->Content() == ContentType::MOVIES && !m_ignoreVideoExtras && !m_deferMovieExtras &&
          !knownMovie)
        m_extras.AddMovieDiscExtras(*pItem);
    }
    else if (ret == InfoRet::NOT_FOUND)
    {
      CLog::Log(LOGWARNING, "No information found for item '{}', it won't be added to the library.",
                CURL::GetRedacted(pItem->GetPath()));

      // Nothing found by a lookup that failed isn't the same as nothing to find
      NotAdded(type, pItem->GetPath(), m_failedLookups != failedLookups);
    }

    batch.pURL = nullptr;

    // Keep track of directories we've seen
    if (m_bClean && pItem->IsFolder())
    {
      // A show added by the scan is known to the database only
      const int idPath{m_pathTable.PathId(pItem->GetPath())};
      batch.seenPaths.push_back(idPath >= 0 ? idPath : m_database.GetPathId(pItem->GetPath()));
    }
    return true;
  }

  void CVideoInfoScanner::EndLookups(ItemLookups& batch)
  {
    m_folderMovies = nullptr;

    // A show left out, or not reached as the scan stopped, is finished too
    for (const auto& item : *batch.items)
    {
      if (m_progressShows.erase(item->GetPath()))
        FolderFinished();
    }

    if (batch.content == ContentType::TVSHOWS && !batch.seenPaths.empty())
    {
      std::vector<std::pair<int, std::string>> libPaths;
      m_database.GetSubPaths(batch.items->GetPath(), libPaths);
      for (const auto& [idPath, path] : libPaths)
      {
        if (std::ranges::find(batch.seenPaths, idPath) == batch.seenPaths.end())
          m_pathsToClean.insert(idPath);
      }
    }
  }

  void CVideoInfoScanner::AddMovieExtras(int dbId, bool useFolderNames)
  {
    if (m_ignoreVideoExtras)
      return;

    m_database.Open();
    m_extras.AddMovieExtras(dbId, useFolderNames);
    m_database.Close();
  }

  CInfoScanner::InfoRet CVideoInfoScanner::RetrieveInfoForTvShow(CFileItem* pItem,
                                                                 bool bDirNames,
                                                                 ScraperPtr& info2,
                                                                 bool useLocal,
                                                                 CScraperUrl* pURL,
                                                                 bool fetchEpisodes,
                                                                 CGUIDialogProgress* pDlgProgress,
                                                                 ShowLookup* lookup /* = nullptr */)
  {
    // Before its folders are listed, each of which may wait on a share that no longer answers
    if (m_bStop)
      return InfoRet::CANCELLED;

    const bool isSeason =
        pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::SEASON;

    // If we only want to refresh show details (and not the episodes), the
    // comparison of the show's folder records below is irrelevant: it exists purely to decide
    // whether episodes need to be re-scanned.
    const bool refreshShowInfoOnly{pItem->IsFolder() && !isSeason && !fetchEpisodes &&
                                   m_database.GetTvShowId(pItem->GetPath()) > -1};

    // Enumerate episodes here as this compares the records of folders containing episodes from
    // this show, and we want to do this before processing nfo files. A show whose episodes are
    // wanted is looked at before the library is asked about it, as nothing is needed from it where
    // its folders haven't changed.
    EPISODELIST files;
    if (!refreshShowInfoOnly)
    {
      const EpisodeResult epResult{EnumerateSeriesFolder(pItem, files)};
      if (epResult == EpisodeResult::NOT_CHANGED)
        return InfoRet::HAVE_ALREADY;
      // Its files hold no episode until a folder of it changes, or the settings that name
      // episodes do, either of which changes its records. A show in the library isn't recorded
      // where an update cleans, so that a scan stopped before its clean leaves the show to the next.
      const bool recordShow{epResult == EpisodeResult::NO_EPISODES &&
                            (!m_bClean || m_database.GetTvShowId(pItem->GetPath()) < 0)};
      if (recordShow)
        StoreShowRecords(pItem->GetPath());
      if (epResult == EpisodeResult::NO_MEDIA || epResult == EpisodeResult::NO_EPISODES)
        return InfoRet::NOT_NEEDED;
    }

    int idTvShow = -1;
    std::string strPath = pItem->GetPath();
    if (pItem->IsFolder())
    {
      idTvShow = m_database.GetTvShowId(strPath);
    }
    else if (pItem->IsPlugin() && pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->m_iIdShow >= 0)
    {
      // for plugin source we cannot get idTvShow from episode path with URIUtils::GetDirectory() in all cases
      // so use m_iIdShow from video info tag if possible
      idTvShow = pItem->GetVideoInfoTag()->m_iIdShow;
      CVideoInfoTag showInfo;
      if (m_database.GetTvShowInfo(std::string(), showInfo, idTvShow, nullptr, 0))
        strPath = showInfo.GetPath();
    }
    else
    {
      strPath = URIUtils::GetDirectory(strPath);
      idTvShow = m_database.GetTvShowId(strPath);
    }

    if (isSeason && idTvShow < 0)
      return InfoRet::NOT_NEEDED;

    // An episode whose lookup failed leaves the show's folders unrecorded, so the next scan tries
    // it again
    const auto setFolderHash = [this, pItem, failedLookups = m_failedLookups]
    {
      if (pItem->IsFolder() && m_failedLookups == failedLookups)
        StoreShowRecords(pItem->GetPath());
    };

    if (ProgressCancelled(pDlgProgress, pItem->IsFolder() ? 20353 : 20361,
                          pItem->IsFolder() ? pItem->GetVideoInfoTag()->m_strShowTitle
                                            : pItem->GetVideoInfoTag()->m_strTitle))
      return InfoRet::CANCELLED;

    if (m_handle)
      m_handle->SetText(pItem->GetMovieName(bDirNames));

    // A show already in the library only gets its new episodes. The show is taken from the library,
    // so its nfo isn't read.
    if (idTvShow > -1 && (fetchEpisodes || !pItem->IsFolder()))
    {
      const InfoRet ret = files.empty() ? InfoRet::NOT_NEEDED
                                        : RetrieveInfoForEpisodes(pItem, idTvShow, files, info2,
                                                                  useLocal, pDlgProgress);
      // As one whose files hold no episode, one with no file left isn't recorded where an update
      // cleans, so that a scan stopped before its clean leaves the show to the next
      const bool recordShow{ret == InfoRet::ADDED ||
                            (ret == InfoRet::NOT_NEEDED && !(files.empty() && m_bClean))};
      if (recordShow)
        setFolderHash();
      return ret;
    }

    // A show not looked up ahead is looked up now, on the scan thread: one a dialog shows the
    // progress of, or a refresh gives a url or ids for, or a plugin's, one beside movies, or one
    // whose source, or a show before it, was given another scraper as it was scanned. Its episodes
    // fetch its guide, for the seasons they are of. A known show whose season is refreshed, which
    // isn't refreshed itself, is looked up again past a full nfo.
    std::optional<ShowLookup> inTurn;
    if (!lookup)
    {
      lookup = &inTurn.emplace();
      LookUpShow(*pItem, bDirNames, info2, useLocal,
                 {.url = pURL,
                  .fetchGuide = false,
                  .fullNfoIsTheShow = idTvShow < 0 || refreshShowInfoOnly},
                 *lookup);
    }
    ShowFound(*lookup, pDlgProgress);

    // handle .nfo files
    const InfoType result{lookup->nfoResult};
    if (result == InfoType::FULL && (idTvShow < 0 || refreshShowInfoOnly))
    {
      *pItem = std::move(lookup->item);
      const long lResult = AddVideo(pItem, info2, bDirNames, useLocal);
      if (lResult < 0)
        return InfoRet::INFO_ERROR;
      if (fetchEpisodes && !files.empty())
      {
        const InfoRet ret =
            RetrieveInfoForEpisodes(pItem, lResult, files, info2, useLocal, pDlgProgress);
        if (ret == InfoRet::ADDED)
          setFolderHash();
        return ret;
      }
      if (files.empty())
        setFolderHash();
      return InfoRet::ADDED;
    }

    // Without the show's details there is nothing to add its episodes to. The folder isn't hashed,
    // so that the next scan tries again.
    if (!lookup->found)
      return LookupNotFound(*lookup, pDlgProgress);

    *pItem = std::move(lookup->item);
    const long showId{AddVideo(pItem, info2, false, useLocal)};
    if (showId < 0)
      return InfoRet::INFO_ERROR;
    if (fetchEpisodes && !files.empty())
    {
      const InfoRet ret{RetrieveInfoForEpisodes(pItem, showId, files, info2, useLocal, pDlgProgress,
                                                true, lookup->guide ? &*lookup->guide : nullptr)};
      if (ret == InfoRet::ADDED)
        setFolderHash();
    }
    else if (files.empty())
    {
      setFolderHash();
    }
    return InfoRet::ADDED;
  }

  namespace
  {
  void ResolveBlurayPlaylist(CFileItem* item, CFileItemList& items); // Forward declaration

  // A bluray needing playlist resolution, ie. a disc image holding a BDMV or a BDMV folder itself
  bool IsBluray(const std::string& path)
  {
    return ::UTILS::DISCS::IsBlurayDiscImage(path) || URIUtils::IsBDFile(path);
  }

  void ReadExtrasPlaylists(const std::string& path)
  {
    CFileItem disc{path, false};
    disc.GetVideoInfoTag()->GetAssetInfo().SetType(VideoAssetType::EXTRA);
    CFileItemList named;
    CDiscDirectoryHelper::GetOrShowPlaylistSelection(disc, named, MenuDecision::SILENT);
  }

  // A part without a playlist has one chosen for it, unless choosePlaylists is false
  bool ResolveBlurayStack(CFileItem* item, bool choosePlaylists = true)
  {
    const std::string originalPath{item->GetDynPath()};

    std::vector<std::string> paths;
    if (!CStackDirectory::GetPaths(originalPath, paths) || paths.empty())
      return false;

    std::vector<std::string> playlistPaths;
    playlistPaths.reserve(paths.size());
    std::vector<size_t> fileParts; // Indices of the non-bluray members, durations retrieved below
    std::vector<std::chrono::milliseconds> partDurations(paths.size(),
                                                         std::chrono::milliseconds{0});
    CStreamDetails streamDetails;
    int totalDuration{0};
    size_t blurays{0};

    for (size_t partIndex{0}; const std::string& path : paths)
    {
      const size_t part{partIndex++};

      // Only resolve blurays
      const bool playlistChosen{URIUtils::GetBlurayPlaylistFromPath(path) > -1};
      if (!IsBluray(path) && !playlistChosen)
      {
        fileParts.emplace_back(part);
        playlistPaths.emplace_back(path);
        continue;
      }
      if (!playlistChosen && !choosePlaylists)
      {
        playlistPaths.emplace_back(path);
        continue;
      }

      CFileItem partItem{*item, path};
      partItem.SetDynPath(path);

      partItem.GetVideoInfoTag()->m_streamDetails.Reset();
      bool resolved;
      if (playlistChosen)
        resolved = CDiscDirectoryHelper::ReadResolvedPlaylist(partItem); // Refresh
      else
      {
        CFileItemList partItems;
        ResolveBlurayPlaylist(&partItem, partItems);
        resolved = !partItems.IsEmpty();
      }

      if (!resolved)
      {
        CLog::LogF(LOGERROR, "Unable to resolve a bluray playlist for {} of {}",
                   CURL::GetRedacted(path), CURL::GetRedacted(originalPath));
        playlistPaths.emplace_back(path);
        continue;
      }

      const CStreamDetails& partDetails{partItem.GetVideoInfoTag()->m_streamDetails};

      // Take the first streamdetails but update the duration
      if (blurays == 0)
        streamDetails = partDetails;
      const int partDuration{partDetails.GetVideoDuration()}; // seconds
      totalDuration += partDuration;
      partDurations[part] = std::chrono::seconds{partDuration};

      ++blurays;
      playlistPaths.emplace_back(partItem.GetDynPath());
    }

    // Not a stack of blurays at all, so there is nothing to do
    if (blurays == 0)
      return false;

    // Durations of any plain file members
    for (const size_t part : fileParts)
    {
      int duration{0}; // milliseconds
      if (CScanProbe::GetFileDuration(paths[part], duration) && duration > 0)
      {
        totalDuration += duration / 1000;
        partDurations[part] = std::chrono::milliseconds{duration};
      }
      else
        CLog::LogF(LOGDEBUG, "Unable to get the duration of {} of {}",
                   CURL::GetRedacted(paths[part]), CURL::GetRedacted(originalPath));
    }

    const size_t knownDurations{static_cast<size_t>(
        std::ranges::count_if(partDurations, [](const std::chrono::milliseconds duration)
                              { return duration > std::chrono::milliseconds{0}; }))};

    std::string stackPath;
    if (!CStackDirectory::ConstructStackPath(playlistPaths, stackPath))
      return false;

    item->SetDynPath(stackPath);
    CVideoInfoTag* tag{item->GetVideoInfoTag()};
    tag->SetFileNameAndPath(stackPath);

    // Where each part ends, ie. the stack times. Logged per part as the order matters and a wrong
    // boundary is otherwise only visible as mis-seeking during playback
    std::vector<std::chrono::milliseconds> times;
    times.reserve(partDurations.size());
    std::chrono::milliseconds endTime{0};
    for (size_t part{0}; part < partDurations.size(); ++part)
    {
      endTime += partDurations[part];
      times.emplace_back(endTime);
      CLog::LogF(LOGDEBUG, "Part {} of {} ({}) lasts {}ms and ends at {}ms", part + 1, paths.size(),
                 CURL::GetRedacted(paths[part]), partDurations[part].count(), endTime.count());
    }

    // Only describe the stack when every part contributed a duration
    if (knownDurations == paths.size())
    {
      if (totalDuration > 0)
        streamDetails.SetAllVideoDurations(totalDuration);

      // Nfo streamdetails describe the stack as a whole, so they are what it keeps
      if (!tag->HasNFOStreamDetails())
        tag->m_streamDetails = streamDetails;

      // Record where each part ends, so that playback does not have to derive the durations again
      // (a resolved bluray:// playlist cannot be demuxed for its duration)
      LIBRARY::SetStackTimes(stackPath, times);
    }
    else
      CLog::LogF(LOGDEBUG,
                 "Only {} of {} parts of {} have a duration, so neither the streamdetails nor the "
                 "stack times can be recorded",
                 knownDurations, paths.size(), CURL::GetRedacted(originalPath));

    CLog::LogF(LOGDEBUG, "Resolved {} of {} parts of {} to {} ({}s total)", blurays, paths.size(),
               CURL::GetRedacted(originalPath), CURL::GetRedacted(stackPath), totalDuration);

    item->SetProperty(ITEM::PROPERTY::UNRESOLVED_PATH, originalPath);
    return true;
  }

  // Rebuilds a stack from the playlists an nfo recorded for its parts, matching on the part paths
  // rather than their order so that a part that has been added, removed or renamed cannot end up
  // with another part's playlist. Returns whether any playlist was applied
  bool ApplyStackParts(CFileItem* item, const std::vector<XFILE::StackPartPlaylist>& stackParts)
  {
    if (stackParts.empty())
      return false;

    const std::string originalPath{item->GetDynPath()};

    std::vector<std::string> paths;
    if (!CStackDirectory::GetPaths(originalPath, paths))
      return false;

    std::vector<std::string> playlistPaths;
    playlistPaths.reserve(paths.size());
    size_t applied{0};

    for (const std::string& path : paths)
    {
      const auto part{std::ranges::find_if(stackParts,
                                           [&path](const XFILE::StackPartPlaylist& stackPart)
                                           { return URIUtils::PathEquals(stackPart.file, path); })};
      if (part == stackParts.end() || !IsBluray(path))
      {
        CLog::LogF(LOGDEBUG, "No playlist to apply to {} of {}", CURL::GetRedacted(path),
                   CURL::GetRedacted(originalPath));
        playlistPaths.emplace_back(path);
        continue;
      }

      playlistPaths.emplace_back(URIUtils::GetBlurayPlaylistPath(path, part->playlist));
      ++applied;
    }

    std::string stackPath;
    if (applied == 0 || !CStackDirectory::ConstructStackPath(playlistPaths, stackPath))
      return false;

    item->SetDynPath(stackPath);
    item->GetVideoInfoTag()->SetFileNameAndPath(stackPath);

    CLog::LogF(LOGDEBUG, "Applied {} of {} recorded playlists to {}", applied, paths.size(),
               CURL::GetRedacted(originalPath));
    return true;
  }

  // Gives an nfo entry after the first of a stacked movie a file of its own: the stack with the
  // playlists the entry records for its parts, or the one playlist it records of the stack's only
  // bluray, as an extra or a version on that disc. Returns false where the entry records neither,
  // or the playlist could be on more than one disc, as it would then take the stack's own file.
  bool PlaceStackEntry(CFileItem* item,
                       const std::string& stackPath,
                       const std::vector<XFILE::StackPartPlaylist>& stackParts,
                       int playlist)
  {
    item->SetDynPath(stackPath);
    item->GetVideoInfoTag()->SetFileNameAndPath(stackPath);
    if (!stackParts.empty())
    {
      if (!ApplyStackParts(item, stackParts))
        return false;
      ResolveBlurayStack(item, false);
      return true;
    }
    if (playlist < 0)
      return false;

    std::vector<std::string> paths;
    if (!CStackDirectory::GetPaths(stackPath, paths) || std::ranges::count_if(paths, IsBluray) != 1)
      return false;

    const std::string path{
        URIUtils::GetBlurayPlaylistPath(*std::ranges::find_if(paths, IsBluray), playlist)};
    item->SetDynPath(path);
    item->GetVideoInfoTag()->SetFileNameAndPath(path);
    return true;
  }

  // Populates CFileItemList items with every candidate (version) bluray playlist found for item (if any).
  // item is updated in place to the first (main) playlist; any further items are additional playlists presumed to
  // be other versions of the same movie (only populated when returned by CDiscDirectoryHelper when
  // not SimilarVideoScanAction::NONE).
  void ResolveBlurayPlaylist(CFileItem* item, CFileItemList& items)
  {
    // Resolve each part of stack individually
    if (URIUtils::IsStack(item->GetDynPath()))
    {
      ResolveBlurayStack(item);
      return;
    }

    if (IsBluray(item->GetPath()))
    {
      if (CDiscDirectoryHelper::GetOrShowPlaylistSelection(*item, items, MenuDecision::SILENT) &&
          !items.IsEmpty())
        *item = *items[0];
    }
  }

  // An edition extracted from the filename is applied only when an asset title hasn't been set yet (NFO wins).
  void ApplyEdition(CFileItem* item, const std::string& editionFromFilename)
  {
    if (editionFromFilename.empty())
      return;

    // Creation of a tag if one doesn't exist yet is on purpose
    CVideoInfoTag* tag{item->GetVideoInfoTag()};
    if (tag && tag->GetAssetInfo().GetTitle().empty())
      tag->GetAssetInfo().SetTitle(editionFromFilename);
  }

  // A movie refreshed in place stays on its file. What an nfo holds of another playlist of the disc
  // isn't that file's. Nor is what it holds without a playlist, where that is the disc's own file
  // and the library has something else on that.
  void StayOnFile(CFileItem& item, bool isDiscStored)
  {
    if (const int playlist{item.GetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(-1)};
        (playlist > -1 || isDiscStored) &&
        playlist != URIUtils::GetBlurayPlaylistFromPath(item.GetDynPath()))
    {
      CVideoInfoTag& tag{*item.GetVideoInfoTag()};
      tag.m_streamDetails.Reset();
      tag.m_contentGeometry.Set({});
      tag.ResetPlayCount();
      tag.m_lastPlayed.Reset();
      tag.m_dateAdded.Reset();
      tag.SetResumePoint(CBookmark());
      tag.GetAssetInfo().SetTitle({});
    }
    item.ClearProperty(ITEM::PROPERTY::BLURAY_PLAYLIST);
  }

  // Puts an entry of the nfo of a movie refreshed in place on the file it is about: a playlist of
  // the disc that the movie's file is on, or without one that file, unless it is a playlist, as the
  // entry is the disc's then.
  // Returns false if it is about neither.
  bool PlaceDiscEntry(CFileItem& item, const std::string& file, int playlist)
  {
    const bool isPlaylist{URIUtils::IsBlurayPath(file)};
    if (playlist < 0 ? isPlaylist
                     : !isPlaylist && !URIUtils::IsDiscImage(file) && !URIUtils::IsBDFile(file))
      return false;
    item.SetDynPath(playlist < 0 ? file : URIUtils::GetBlurayPlaylistPath(file, playlist));
    return true;
  }

  // Whether a path points at a disc in any of the forms one takes - an image, a BDMV/VIDEO_TS
  // structure or a bluray:// playlist.
  bool IsDisc(const std::string& path)
  {
    return URIUtils::IsDiscImage(path) || URIUtils::IsOpticalMediaFile(path) ||
           URIUtils::IsBlurayPath(path);
  }

  // Whether a movie is a disc, or a stack holding one, whose playlists are chosen with those the
  // library already has
  bool IsDiscMovie(const std::string& path)
  {
    return IsDisc(path) || (URIUtils::IsStack(path) && CStackDirectory::HasDiscPart(path));
  }

  } // unnamed namespace

  void CVideoInfoScanner::LoadVideoVersionTypes()
  {
    // Editions known to the library (both the built-in ones and any the user has added) are the
    // only ones worth looking for, and they don't change during a scan, so the list is cached.
    if (m_videoVersionTypesCached)
      return;
    m_videoVersionTypesCached = true;

    CFileItemList types;
    if (m_database.GetVideoVersionTypes(VideoDbContentType::MOVIES, VideoAssetType::VERSION, types))
    {
      const std::string standardEdition{
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
              VIDEO_VERSION_ID_DEFAULT)};

      for (const auto& type : types)
      {
        const std::string& name{type->GetLabel()};
        // The default edition is what an unrecognised movie gets anyway
        if (!name.empty() && name != standardEdition)
          m_videoVersionTypes.emplace_back(name);
      }
    }
  }

  std::string CVideoInfoScanner::FindEditionInFolderName(const std::string& folderName) const
  {
    if (folderName.empty())
      return {};

    const std::string edition{UTILS::FindEditionInName(folderName, m_videoVersionTypes)};
    if (edition.empty())
      CLog::LogF(LOGDEBUG, "No edition recognised in folder '{}' (of the {} known)", folderName,
                 m_videoVersionTypes.size());
    else
      CLog::LogF(LOGDEBUG, "Derived edition '{}' from folder '{}'", edition, folderName);

    return edition;
  }

  bool CVideoInfoScanner::GetMovieIdentifier(const CFileItem& item,
                                             bool dirNames,
                                             const CFilenameAttributes& filenameAttributes,
                                             std::string& identifierType,
                                             std::string& identifier) const
  {
    return filenameAttributes.GetIdentifier(identifierType, identifier) ||
           CFilenameAttributes(item.GetMovieName(dirNames), &m_regexpCache)
               .GetIdentifier(identifierType, identifier);
  }

  CInfoScanner::InfoRet CVideoInfoScanner::RetrieveInfoForMovie(CFileItem* pItem,
                                                                bool bDirNames,
                                                                ScraperPtr& info2,
                                                                bool useLocal,
                                                                CScraperUrl* pURL,
                                                                CGUIDialogProgress* pDlgProgress,
                                                                MovieLookup* lookup /* = nullptr */)
  {
    if (pItem->IsFolder() || !IsVideo(*pItem) || pItem->IsNFO() ||
        (PLAYLIST::IsPlayList(*pItem) && !URIUtils::HasExtension(pItem->GetPath(), ".strm")))
      return InfoRet::NOT_NEEDED;

    if (ProgressCancelled(pDlgProgress, 198, pItem->GetLabel()))
      return InfoRet::CANCELLED;

    // A movie already in the library keeps its details.
    // This means adding a version to an existing nfo is not processed but
    // this doesn't cause a hash change anyway. A refresh will re-read.
    if (m_movieInPlace < 0 &&
        (m_folderMovies ? m_database.GetMovieId(pItem->GetDynPath(), *m_folderMovies)
                        : m_database.GetMovieId(pItem->GetDynPath())) > 0)
      return InfoRet::HAVE_ALREADY;

    // For a movie refreshed in place on a playlist: whether the library has the disc itself too
    const bool isDiscStored{
        m_movieInPlace > 0 && URIUtils::IsBlurayPath(pItem->GetDynPath()) &&
        m_database.GetVideoVersionInfo(URIUtils::GetDiscFile(pItem->GetDynPath())).IsAsset()};

    if (m_handle)
      m_handle->SetText(pItem->GetMovieName(bDirNames));

    LoadVideoVersionTypes();

    // A movie not looked up ahead is looked up now, on the scan thread: one a dialog shows the
    // progress of, or a refresh gives a url or ids for, or a plugin's
    std::optional<MovieLookup> inTurn;
    if (!lookup)
    {
      lookup = &inTurn.emplace();
      LookUpMovie(*pItem, bDirNames, info2, useLocal, m_useFolderNames, {.url = pURL}, *lookup);
    }
    ShowFound(*lookup, pDlgProgress);
    const std::string& editionFromFilename{lookup->edition};

    // Handle sets, filename-derived edition, bluray playlist(s) (if any) and add to the library
    const auto HandleMovieSetAndVersions = [this, pItem, &info2, bDirNames, useLocal, isDiscStored,
                                            &editionFromFilename, lookup]() -> InfoRet
    {
      // A look-up has read the set and the movie's art and streams already, but for a disc's
      const bool prepared{lookup->prepared.has_value()};
      if ((prepared ? lookup->setUpdated : UpdateMovieSet(*pItem->GetVideoInfoTag())) &&
          !AddSet(pItem->GetVideoInfoTag()->m_set))
        return InfoRet::INFO_ERROR;

      // Determine bluray playlist(s) (if possible)
      // Also populates streamdetails if playlist(s) found
      CFileItemList blurayItems;
      if (m_movieInPlace < 0)
      {
        ApplyEdition(pItem, editionFromFilename);
        if (!prepared)
          ResolveBlurayPlaylist(pItem, blurayItems);
      }
      else
        StayOnFile(*pItem, isDiscStored);
      if (!blurayItems.IsEmpty())
        return AddBlurayPlaylistVersions(blurayItems, info2, bDirNames, useLocal);

      const int movieDbId{static_cast<int>(
          prepared ? WriteVideo(pItem, *lookup->prepared, bDirNames, nullptr, false)
                   : AddVideo(pItem, info2, bDirNames, useLocal))};
      if (movieDbId < 0)
        return InfoRet::INFO_ERROR;

      if ((m_similarVideoAction == SimilarVideoScanAction::ASK ||
           m_similarVideoAction == SimilarVideoScanAction::AUTO))
      {
        [[maybe_unused]] const auto [result, targetMovieDbId] =
            ProcessVideoVersion(VideoDbContentType::MOVIES, movieDbId);
        switch (result)
        {
          case VersionConversionResult::SUCCESS:
            RemovePartNumberFromTitle(targetMovieDbId, VideoDbContentType::MOVIES, m_database);
            // Added as a movie, it is now a version of another
            m_summary.added.back().type = ScanSummary::Type::VERSION;
            return InfoRet::HAVE_ALREADY;
          case VersionConversionResult::NOT_NEEDED:
          case VersionConversionResult::CANCELLED:
          case VersionConversionResult::NOT_ALLOWED:
            return InfoRet::ADDED;
          case VersionConversionResult::FAILED:
            return InfoRet::INFO_ERROR;
        }
      }

      // No version processing
      return InfoRet::ADDED;
    };

    // handle .nfo files
    const InfoType result{lookup->nfoResult};
    const std::unique_ptr<IVideoInfoTagLoader> loader{std::move(lookup->loader)};
    if (result == InfoType::FULL)
    {
      CFileItem item{std::move(lookup->item)};
      // Add the movie entry
      int movieId{-1};
      bool mergedIntoExistingMovie{false};
      item.SetProperty("from_nfo", true);
      if (m_movieInPlace > 0)
        StayOnFile(item, isDiscStored);

      // Only an export's nfo adding the movie is the record of its extras; a refresh reads it again
      const bool restoring{!m_deferMovieExtras &&
                           item.GetVideoInfoTag()->GetAssetInfo().GetType() !=
                               VideoAssetType::UNKNOWN};

      // The entries after the first are placed from the stack the scan found
      const std::string stackPath{URIUtils::IsStack(item.GetDynPath()) ? item.GetDynPath()
                                                                       : std::string{}};

      // Refreshing the recorded playlists gives the durations, and so the stack times, that the
      // nfo does not hold. A part the nfo records no playlist for stays the disc.
      if (URIUtils::IsStack(item.GetDynPath()) && ApplyStackParts(&item, loader->GetStackParts()))
        ResolveBlurayStack(&item, false);

      CVideoInfoTag* tag{item.GetVideoInfoTag()};
      if (m_movieInPlace < 0 && tag->HasVideoVersions())
      {
        // See if movie already in library
        CFileItemList items;
        using enum CVideoDatabase::MatchingMask;
        m_database.GetSameVideoItems(item, items, UniqueId | (bDirNames ? Path : None));
        erase_if(items, [tag](const std::shared_ptr<CFileItem>& current)
                 { return tag->HasConflictingUniqueID(*current->GetVideoInfoTag()); });
        if (!items.IsEmpty())
        {
          // Movie already exists
          movieId = items[0]->GetVideoInfoTag()->m_iDbId;
          mergedIntoExistingMovie = true;
          CLog::LogF(LOGDEBUG,
                     "Movie '{}' already exists in the library as id {} - adding as version",
                     tag->GetTitle(), movieId);

          // Add as version
          tag->m_iDbId = movieId;
          if (AddVideo(&item, nullptr, bDirNames, true, nullptr, false,
                       ContentType::MOVIE_VERSIONS) < 0)
            return InfoRet::INFO_ERROR;
        }
      }

      // Existing movie cannot be found or is not version - add it
      if (movieId < 0)
      {
        if (m_movieInPlace < 0)
          ApplyEdition(&item, editionFromFilename);

        movieId = static_cast<int>(
            lookup->prepared ? WriteVideo(&item, *lookup->prepared, bDirNames, nullptr, false)
                             : AddVideo(&item, info2, bDirNames, true));
        if (movieId < 0)
          return InfoRet::INFO_ERROR;

        // Deal with set
        if (UpdateMovieSet(*item.GetVideoInfoTag()) && !AddSet(item.GetVideoInfoTag()->m_set))
          return InfoRet::INFO_ERROR;
      }

      // Look for default version
      int defaultVersionFileId{-1};
      if (tag->IsDefaultVideoVersion())
        defaultVersionFileId = tag->m_iFileId; // Updated in AddMovie()

      // The item is on the file of the last entry below
      const std::string movieFile{item.GetDynPath()};

      // The files of the movie and of the entries placed on its stack
      std::set<std::string> stackEntryFiles{movieFile};

      // Look for versions and extras (ie. subsequent <movie> entries in the .nfo file), each
      // marked by its <videoassettype>. Reuse the loader.
      int index{1};
      while (true)
      {
        // The item is reused for every entry, so must not keep the art found for the one before
        tag->Reset();
        item.ClearArt();
        const InfoType versionResult{loader->LoadVersion(++index, *tag)};
        if (versionResult == InfoType::NONE)
          break; // No further <movie> entries
        if (versionResult != InfoType::FULL)
          continue; // Entry cannot stand alone as a version - skip it, but keep looking

        // An entry holds the movie's art, which an extra shows none of. Its own is beside it.
        if (tag->GetAssetInfo().GetType() == VideoAssetType::EXTRA)
        {
          tag->m_strPictureURL.Clear();
          tag->m_fanart.Clear();
        }

        // A <playlist> nfo element identifies the disc playlist the info belongs to.
        // The item is reused for every entry, so a version without one must not inherit the
        // playlist of the entry before it
        if (const int playlist{loader->GetBlurayPlaylist()}; playlist > -1)
          item.SetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);
        else
          item.ClearProperty(ITEM::PROPERTY::BLURAY_PLAYLIST);

        // A file holds one version or extra, so an entry of a stack is skipped where it would be
        // left with the stack's file, or placed on the file of the movie or of an entry before it,
        // as where the only part its playlists differ on has left the stack
        if (!stackPath.empty() && (!PlaceStackEntry(&item, stackPath, loader->GetStackParts(),
                                                    loader->GetBlurayPlaylist()) ||
                                   !stackEntryFiles.emplace(item.GetDynPath()).second))
        {
          CLog::LogF(LOGDEBUG, "Entry {} of the nfo of {} records no file of its own - skipped",
                     index, CURL::GetRedacted(stackPath));
          continue;
        }

        // While a movie is refreshed in place, each movie on the disc keeps its files: another's
        // aren't taken as a version, and this one's own isn't made an extra, or it would have no
        // version
        if (m_movieInPlace > 0)
        {
          if (stackPath.empty() && !PlaceDiscEntry(item, movieFile, loader->GetBlurayPlaylist()))
            continue;
          if (const VideoAssetInfo asset{m_database.GetVideoVersionInfo(item.GetDynPath())};
              asset.IsAsset())
          {
            // The entry of a stack is never on the movie's own file, though a stack of the discs
            // themselves is found by it
            if (asset.m_idMedia != movieId ||
                (stackPath.empty() && tag->GetAssetInfo().GetType() == VideoAssetType::EXTRA &&
                 m_database.IsDefaultVideoVersion(asset.m_idFile)))
              continue;
            // Without a title it would lose the name it has
            if (tag->GetAssetInfo().GetTitle().empty())
              tag->GetAssetInfo().SetTitle(asset.m_assetTypeName);
          }
        }

        // Keep properties only if advancedsettings.xml says so
        if (!m_advancedSettings->m_bVideoLibraryImportWatchedState)
          tag->ResetPlayCount();
        if (!m_advancedSettings->m_bVideoLibraryImportResumePoint)
          tag->SetResumePoint(CBookmark());

        // Add the version entry
        tag->m_iDbId = movieId;
        const int versionId{static_cast<int>(AddVideo(&item, nullptr, bDirNames, true, nullptr,
                                                      false, ContentType::MOVIE_VERSIONS))};
        if (versionId < 0)
          return InfoRet::INFO_ERROR;

        // Look for default version
        if (tag->IsDefaultVideoVersion())
          defaultVersionFileId = tag->m_iFileId; // Updated in AddVideoAsset()
      }

      // Set default version, which a movie refreshed in place keeps
      if (defaultVersionFileId > -1 && m_movieInPlace < 0)
        m_database.SetDefaultVideoVersion(VideoDbContentType::MOVIES, movieId,
                                          defaultVersionFileId);

      // For the rest of the scan the movie's extras are those its nfos record
      if (restoring)
        m_extras.SetRestoredFromNfo(movieId);

      return mergedIntoExistingMovie ? InfoRet::HAVE_ALREADY : InfoRet::ADDED;
    }

    if (lookup->found)
    {
      *pItem = std::move(lookup->item);
      return HandleMovieSetAndVersions();
    }
    return LookupNotFound(*lookup, pDlgProgress);
  }

  void CVideoInfoScanner::ReadDiscsAhead(const ItemLookups& batch)
  {
    if (batch.content != ContentType::MOVIES)
      return;

    // A disc already in the library is not read, nor one a refresh looks up in turn
    for (size_t i = 0; i < batch.candidates.size(); ++i)
    {
      if (const auto& candidate{batch.candidates[i]}; candidate && candidate->lookUpAlongside)
      {
        const CFileItem& item{*(*batch.items)[static_cast<int>(i)]};
        // Held until its look-up has read the movie's nfo, which may give all the scan needs
        if (IsDiscByName(item.GetPath()))
          m_discReadAhead.Queue(item.GetPath(), [this, item] { ReadMovieDisc(item); }, true);
      }
    }
  }

  void CVideoInfoScanner::ReadExtrasDiscsAhead(DirectoryScan& scan)
  {
    // Once, as the folder holding it queues them before its turn, and not for an unchanged
    // listing, whose extras are added only where something below them has changed
    if (std::exchange(scan.extrasReadAhead, true) || scan.skip ||
        !m_advancedSettings->m_parseBlurayProjectFile)
      return;

    // In the order the scan adds them. Those holding a disc, which Stack() made the disc's file,
    // were taken out of the listing as it was planned. One holding .nomedia adds nothing.
    std::vector<std::string> folders{scan.extrasFolders};
    for (const auto& item : scan.items)
    {
      // Nor is a folder listed for a scan that was stopped
      if (m_bStop)
        return;
      if (AddsAsExtras(scan, *item) && !FolderHasNoMedia(item->GetPath(), true))
        folders.emplace_back(item->GetPath());
    }

    for (const std::string& folder : folders)
    {
      // Not those beside a movie in the library, in a folder of its own or not: the scan reads none
      // of the discs that are its extras already, and reads a new one itself. Those beside several
      // go to none of them.
      if (m_database.GetMovieIdsInFolder(scan.path, folder).empty())
        m_discReadAhead.Queue(folder, [this, folder] { ReadExtrasDiscs(folder); });
    }
  }

  void CVideoInfoScanner::ReadMovieDisc(const CFileItem& movie) const
  {
#if defined(HAS_UDFREAD)
    // Each of the disc's playlists read is a listing or an open of its own, so they share the one
    // mount the first makes
    const XFILE::CUDFKeep keep{movie.GetPath()};
#endif
    if (!IsBluray(movie.GetPath()))
      return;

    // As RetrieveInfoForMovie() and AddMovieDiscExtras() do
    CFileItemList playlists;
    if (!CDiscDirectoryHelper::GetOrShowPlaylistSelection(movie, playlists, MenuDecision::SILENT))
      return;

    for (const auto& playlist : playlists)
    {
      CFileItem chosen{*playlist};
      CDiscDirectoryHelper::ReadResolvedPlaylist(chosen);
    }
    if (!m_ignoreVideoExtras && !m_deferMovieExtras && !playlists.IsEmpty() &&
        m_advancedSettings->m_parseBlurayProjectFile)
    {
      ReadExtrasPlaylists(playlists[0]->GetDynPath());
    }
  }

  void CVideoInfoScanner::ReadExtrasDiscs(const std::string& folder) const
  {
    UTILS::EnumerateVideoExtras(
        folder,
        [this](const std::shared_ptr<CFileItem>& item)
        {
          // The end of a stopped scan waits for this reader
          if (m_bStop)
            return;
#if defined(HAS_UDFREAD)
          const XFILE::CUDFKeep keep{item->GetPath()};
#endif
          if (IsBluray(item->GetPath()))
            ReadExtrasPlaylists(item->GetPath());
        },
        &m_bStop);
  }

  void CVideoInfoScanner::ReadEpisodeDiscsAhead(const std::vector<std::string>& discs)
  {
    for (const std::string& disc : discs)
      m_discReadAhead.Queue(disc, [this, disc] { ReadEpisodeDisc(disc); });
  }

  std::vector<std::string> CVideoInfoScanner::ShowDiscs(const std::string& show)
  {
    // A show scanned before may be unchanged, so isn't listed until its turn
    if (m_pathTable.Record(show))
      return {};

    CFileItemList items;
    std::vector<std::pair<std::string, FolderRecord>> records;
    CollectShowFiles(show, items, records, false, true);
    if (m_bStop)
      return {};
    // Most shows have no disc, so their files aren't parsed for episodes here
    if (std::ranges::none_of(items, [](const auto& item) { return IsDiscByName(item->GetPath()); }))
      return {};

    EPISODELIST files;
    EnumerateShowFiles(items, files);
    std::vector<const EPISODE*> episodes;
    std::ranges::transform(files, std::back_inserter(episodes),
                           [](const EPISODE& file) { return &file; });
    return EpisodeDiscs(episodes);
  }

  void CVideoInfoScanner::ReadEpisodeDisc(const std::string& disc) const
  {
#if defined(HAS_UDFREAD)
    // Finding the disc's index and listing its episodes share the one mount the first makes
    const XFILE::CUDFKeep keep{disc};
#endif
    if (!IsBluray(disc))
      return;

    // Listed without CDirectory, as a disc on which no episode is found is no error
    const CURL episodes{URIUtils::GetBlurayAllEpisodesPath(disc)};
    if (const std::unique_ptr<IDirectory> directory{CDirectoryFactory::Create(episodes)}; directory)
    {
      CFileItemList playlists;
      directory->GetDirectory(episodes, playlists);
    }
  }

  std::string CVideoInfoScanner::MovieEdition(const CFileItem& item,
                                              bool bDirNames,
                                              bool useFolderNames,
                                              KODI::REGEXP::RegExpCache& regexps) const
  {
    //! @todo: do something about edition values slightly different from db due to
    //! available filesystem characters. ex. "directors cut" in file name vs "Director's Cut"
    std::string edition{
        CFilenameAttributes(URIUtils::GetFileName(item.GetPath()), &regexps).GetEdition()};

    // When each movie is in its own folder an edition the filename doesn't give is taken from the
    // folder name instead, as an attribute pair (ex. "[edition=Director's Cut]"). Neither a disc
    // nor a stack may have a filename that says anything about the movie, so for those an edition
    // name spelt out in the folder's title is also looked for.
    if (const bool discOrStack{URIUtils::IsStack(item.GetPath()) || IsDisc(item.GetPath())};
        edition.empty() && (bDirNames || (useFolderNames && discOrStack)))
    {
      edition = CFilenameAttributes(GetMovieFolderName(item), &regexps).GetEdition();
      if (edition.empty() && discOrStack)
        edition = FindEditionInFolderName(item.GetMovieName(true));
    }
    return edition;
  }

  bool CVideoInfoScanner::CanLookUpMovieAlongside(const CFileItem& item) const
  {
    // A refresh's ids are looked up by in turn
    return !item.IsFolder() && IsVideo(item) && !item.IsNFO() && !PLAYLIST::IsPlayList(item) &&
           !item.IsPlugin() && m_uniqueIDs.empty();
  }

  void CVideoInfoScanner::LookUpMovie(const CFileItem& source,
                                      bool bDirNames,
                                      const ScraperPtr& info2,
                                      bool useLocal,
                                      bool useFolderNames,
                                      const LookupRequest& request,
                                      MovieLookup& lookup) const
  {
    KODI::REGEXP::RegExpCache regexps;
    std::optional<std::pair<std::string, CStreamDetails>> lastProbed;
    lookup.edition = MovieEdition(source, bDirNames, useFolderNames, regexps);

    CFileItem item{source};
    if (useLocal)
      std::tie(lookup.nfoResult, lookup.loader) = ReadInfoTag(item, info2, bDirNames, true);

    if (lookup.nfoResult == InfoType::FULL)
      m_discReadAhead.Drop(source.GetPath());
    else
      m_discReadAhead.Allow(source.GetPath());

    if (lookup.nfoResult == InfoType::FULL)
    {
      item.SetProperty("from_nfo", true);
      // A movie the nfo records versions of may join one already in the library
      if (!item.GetVideoInfoTag()->HasVideoVersions() && !URIUtils::IsStack(item.GetDynPath()) &&
          !IsDiscMovie(source.GetDynPath()))
      {
        ApplyEdition(&item, lookup.edition);
        lookup.prepared = PrepareVideo(&item, info2, bDirNames, true, nullptr, false,
                                       ContentType::NONE, regexps, lastProbed);
      }
      lookup.item = std::move(item);
      return;
    }

    CFileItem movie{source};
    if (!FindVideo(source, item, LookupKind::MOVIE, bDirNames, info2, request, lookup, movie,
                   regexps))
      return;

    lookup.found = true;
    if (IsDiscMovie(source.GetDynPath()))
    {
      lookup.item = std::move(movie);
      return;
    }
    lookup.setUpdated = UpdateMovieSet(*movie.GetVideoInfoTag());
    ApplyEdition(&movie, lookup.edition);
    lookup.prepared = PrepareVideo(&movie, info2, bDirNames, useLocal, nullptr, false,
                                   ContentType::NONE, regexps, lastProbed);
    lookup.item = std::move(movie);
  }

  bool CVideoInfoScanner::FindVideo(const CFileItem& source,
                                    const CFileItem& item,
                                    LookupKind kind,
                                    bool bDirNames,
                                    const ScraperPtr& info2,
                                    const LookupRequest& request,
                                    VideoLookup& lookup,
                                    CFileItem& found,
                                    KODI::REGEXP::RegExpCache& regexps) const
  {
    // The url an nfo gives replaces the one a refresh gives
    CScraperUrl nfoUrl;
    const CScraperUrl* pURL{request.url};
    if (lookup.nfoResult == InfoType::URL || lookup.nfoResult == InfoType::COMBINED)
    {
      nfoUrl = lookup.loader->ScraperUrl();
      pURL = &nfoUrl;
    }
    const bool hasUrl{pURL && pURL->HasUrls()};
    IVideoInfoTagLoader* const overlay{lookup.nfoResult == InfoType::COMBINED ||
                                               lookup.nfoResult == InfoType::OVERRIDE
                                           ? lookup.loader.get()
                                           : nullptr};

    std::string title{source.GetMovieName(bDirNames)};
    int year{-1};
    if (lookup.nfoResult == InfoType::TITLE && item.HasVideoInfoTag())
    {
      title = item.GetVideoInfoTag()->GetTitle();
      year = item.GetVideoInfoTag()->GetYear();
    }

    // The ids a refresh gives are those the video's details were read by, which an identifier in
    // its name may contradict, so they come first, but not before a url the refresh gives too: a
    // movie is then read from the url alone, while a show still tries the identifier
    const bool byRefreshIds{kind != LookupKind::MUSIC_VIDEO && !m_uniqueIDs.empty() && !hasUrl};
    const bool byIdentifier{kind == LookupKind::MOVIE ? m_uniqueIDs.empty() : !byRefreshIds};
    ADDON::CScraper::UniqueIDs uniqueIDs;
    std::string identifierType;
    std::string identifier;
    if (byRefreshIds)
      uniqueIDs = m_uniqueIDs;
    else if (byIdentifier &&
             (CFilenameAttributes(
                  kind == LookupKind::MOVIE ? URIUtils::GetFileName(source.GetPath()) : title,
                  &regexps)
                  .GetIdentifier(identifierType, identifier) ||
              (kind == LookupKind::MOVIE &&
               CFilenameAttributes(source.GetMovieName(bDirNames), &regexps)
                   .GetIdentifier(identifierType, identifier))))
      uniqueIDs = {{identifierType, identifier}};

    const auto mayReadDetails{[&request]
                              { return !request.waitForDetails || request.waitForDetails(); }};
    CScraperUrl detailsUrl;
    if (!uniqueIDs.empty() && mayReadDetails() &&
        LookUpDetails(found, uniqueIDs, detailsUrl, info2, overlay))
      return true;

    if (hasUrl)
      detailsUrl = *pURL;
    else
    {
      std::vector<CScraperUrl> results;
      try
      {
        results = info2->FindMovie(title, year);
        lookup.searchResult = 1;
      }
      catch (const CScraperError&)
      {
        lookup.searchResult = -1; // failed, rather than finding nothing
      }
      lookup.searchFound = !results.empty();
      if (!lookup.searchFound)
        return false;
      detailsUrl = results[0];
    }
    lookup.urlTitle = detailsUrl.GetTitle();

    CLog::Log(LOGDEBUG, "VideoInfoScanner: Fetching url '{}' using {} scraper (content: '{}')",
              detailsUrl.GetFirstThumbUrl(), info2->Name(), info2->Content());
    return mayReadDetails() && LookUpDetails(found, {}, detailsUrl, info2, overlay);
  }

  CInfoScanner::InfoRet CVideoInfoScanner::LookupNotFound(const VideoLookup& lookup,
                                                          CGUIDialogProgress* pDlgProgress)
  {
    if (const std::optional<int> searched{lookup.searchResult}; searched)
    {
      if (*searched <= 0)
      {
        if (m_bStop || !DownloadFailed(pDlgProgress))
        {
          m_bStop = true;
          return InfoRet::CANCELLED;
        }
        ++m_failedLookups;
        return InfoRet::NOT_FOUND;
      }
      if (!lookup.searchFound)
        return InfoRet::NOT_FOUND;
    }

    // Found, but its details couldn't be read. A call a stop gave up isn't a failed look-up.
    if (m_bStop)
      return InfoRet::CANCELLED;
    ++m_failedLookups;
    return InfoRet::NOT_FOUND;
  }

  void CVideoInfoScanner::ShowFound(const VideoLookup& lookup, CGUIDialogProgress* pDlgProgress)
  {
    if (!lookup.found)
      return;

    const std::string& title{lookup.item.GetVideoInfoTag()->m_strTitle};
    if (m_handle)
      m_handle->SetText(lookup.urlTitle.empty() ? title : lookup.urlTitle);
    if (pDlgProgress)
    {
      if (!pDlgProgress->HasText())
        pDlgProgress->SetLine(0, CVariant{title});
      pDlgProgress->Progress();
    }
  }

  void CVideoInfoScanner::LookUpShow(const CFileItem& source,
                                     bool bDirNames,
                                     const ScraperPtr& info2,
                                     bool useLocal,
                                     const LookupRequest& request,
                                     ShowLookup& lookup)
  {
    KODI::REGEXP::RegExpCache regexps;

    CFileItem item{source};
    if (useLocal)
      std::tie(lookup.nfoResult, lookup.loader) = ReadInfoTag(item, info2, bDirNames, true);
    if (lookup.nfoResult == InfoType::FULL && request.fullNfoIsTheShow)
    {
      lookup.item = std::move(item);
      return;
    }

    CFileItem show{source};
    if (!FindVideo(source, item, LookupKind::TV_SHOW, bDirNames, info2, request, lookup, show,
                   regexps))
      return;

    lookup.found = true;
    const std::string& episodeGuide{show.GetVideoInfoTag()->m_strEpisodeGuide};
    // A guide that can't be fetched now is fetched by the show's episodes, which report it. Asked
    // for the seasons of the show's files, as its episodes would ask, as a scraper listing complete
    // episodes reads each of every season it lists. A show without episodes needs none.
    if (request.fetchGuide && !episodeGuide.empty() && !info2->IsLocalInformationOnly() && !m_bStop)
    {
      std::optional<std::set<int>> seasons{SeasonsOnDisk(source.GetPath(), regexps)};
      if (seasons && !m_bStop)
      {
        CScraperUrl guideUrl;
        guideUrl.ParseAndAppendUrlsFromEpisodeGuide(episodeGuide);
        // One that lists none of the seasons is left to the episodes, which ask again for all
        if (EPISODELIST episodes{info2->GetEpisodeList(guideUrl, *seasons)}; !episodes.empty())
          lookup.guide =
              FetchedGuide{.episodes = std::move(episodes), .seasons = std::move(*seasons)};
      }
    }
    lookup.item = std::move(show);
  }

  std::optional<std::set<int>> CVideoInfoScanner::SeasonsOnDisk(const std::string& show,
                                                                KODI::REGEXP::RegExpCache& regexps)
  {
    // Listed as the show's episodes list it once it is added, which then take these listings. Its
    // records are made then too. Not the rest of it once the scan has stopped, which asks for no guide.
    CFileItemList items;
    FolderRecords records;
    static_cast<void>(CollectShowFiles(show, items, records, false, true));
    EPISODELIST files;
    EnumerateShowFiles(items, files, regexps);
    if (files.empty())
      return std::nullopt;
    std::set<int> seasons;
    for (const EPISODE& file : files)
      seasons.insert(file.iSeason);
    return GuideSeasons(std::move(seasons));
  }

  void CVideoInfoScanner::LookUpMusicVideo(const CFileItem& source,
                                           bool bDirNames,
                                           const ScraperPtr& info2,
                                           bool useLocal,
                                           const LookupRequest& request,
                                           VideoLookup& lookup) const
  {
    KODI::REGEXP::RegExpCache regexps;

    CFileItem item{source};
    if (useLocal)
      std::tie(lookup.nfoResult, lookup.loader) = ReadInfoTag(item, info2, bDirNames, true);
    if (lookup.nfoResult == InfoType::FULL)
    {
      item.SetProperty("from_nfo", true);
      lookup.item = std::move(item);
      return;
    }

    CFileItem video{source};
    if (!FindVideo(source, item, LookupKind::MUSIC_VIDEO, bDirNames, info2, request, lookup, video,
                   regexps))
      return;

    lookup.found = true;
    lookup.item = std::move(video);
  }

  CInfoScanner::InfoRet CVideoInfoScanner::RetrieveInfoForMusicVideo(
      CFileItem* pItem,
      bool bDirNames,
      ScraperPtr& info2,
      bool useLocal,
      CScraperUrl* pURL,
      CGUIDialogProgress* pDlgProgress)
  {
    if (pItem->IsFolder() || !IsVideo(*pItem) || pItem->IsNFO() ||
        (PLAYLIST::IsPlayList(*pItem) && !URIUtils::HasExtension(pItem->GetPath(), ".strm")))
      return InfoRet::NOT_NEEDED;

    if (ProgressCancelled(pDlgProgress, 20394, pItem->GetLabel()))
      return InfoRet::CANCELLED;

    if (m_database.HasMusicVideoInfo(pItem->GetPath()))
      return InfoRet::HAVE_ALREADY;

    if (m_handle)
      m_handle->SetText(pItem->GetMovieName(bDirNames));

    VideoLookup lookup;
    LookUpMusicVideo(*pItem, bDirNames, info2, useLocal, {.url = pURL}, lookup);
    if (lookup.nfoResult == InfoType::FULL)
    {
      *pItem = std::move(lookup.item);
      if (AddVideo(pItem, info2, bDirNames, true) < 0)
        return InfoRet::INFO_ERROR;
      return InfoRet::ADDED;
    }
    if (!lookup.found)
      return LookupNotFound(lookup, pDlgProgress);

    ShowFound(lookup, pDlgProgress);
    *pItem = std::move(lookup.item);
    if (AddVideo(pItem, info2, bDirNames, useLocal) < 0)
      return InfoRet::INFO_ERROR;
    return InfoRet::ADDED;
  }

  CInfoScanner::InfoRet CVideoInfoScanner::RetrieveInfoForEpisodes(
      CFileItem* item,
      long showID,
      EPISODELIST& files,
      const ADDON::ScraperPtr& scraper,
      bool useLocal,
      CGUIDialogProgress* progress,
      bool alreadyHasArt /* = false */,
      const FetchedGuide* guide /* = nullptr */)
  {
    if (m_bStop || (progress && progress->IsCanceled()))
      return InfoRet::CANCELLED;

    CVideoInfoTag showInfo;
    m_database.GetTvShowInfo("", showInfo, showID);

    // A show can have several folders, and the database returns only one of them. Local
    // season art and actor thumbs belong to the folder being scanned.
    std::vector<std::string> showPaths;
    if (item->IsFolder() && m_database.GetPathsLinkedToTvShow(static_cast<int>(showID), showPaths))
    {
      const auto showPath =
          std::ranges::find_if(showPaths, [item](const std::string& path)
                               { return URIUtils::PathEquals(path, item->GetPath(), true); });
      if (showPath != showPaths.end())
        showInfo.m_strPath = *showPath;
    }

    InfoRet ret{OnProcessSeriesFolder(files, scraper, useLocal, showInfo, progress, guide)};

    // A show just added was written with its season art
    if (ret == InfoRet::ADDED && !alreadyHasArt)
    {
      KODI::ART::SeasonsArtwork seasonArt;
      m_database.GetTvShowSeasonArt(showID, seasonArt);

      // Only a season of the show's episodes asks the scraper for art again: the row for all
      // seasons, and a season without episodes, often have none to be had
      EpisodeFileMap episodes;
      m_database.GetEpisodeMap(static_cast<int>(showID), episodes);
      std::set<int> seasonsOfEpisodes;
      for (const auto& [_, episode] : episodes)
        seasonsOfEpisodes.insert(episode.season);
      if (std::ranges::any_of(seasonArt, [](const auto& i) { return i.second.empty(); }))
      {
        const bool seasonOfEpisodesWithoutArt{std::ranges::any_of(
            seasonArt, [&seasonsOfEpisodes](const auto& i)
            { return i.second.empty() && seasonsOfEpisodes.contains(i.first); })};
        if (!item->IsPlugin() && seasonOfEpisodesWithoutArt)
        {
          CVideoInfoTag tag{showInfo};
          scraper->GetArtwork(tag); // Can alter other fields in the tag
          showInfo.m_strPictureURL = tag.m_strPictureURL; // We only want artwork
        }
        const CVideoInfoScannerArt::UseRemoteArtWithLocalScraper useRemoteArt{
            scraper->IsLocalInformationOnly() && m_advancedSettings->m_bNoRemoteArtWithLocalScraper
                ? CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::NO
                : CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::YES};
        CVideoInfoScannerArt::GetSeasonThumbs(
            showInfo, seasonArt, CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::SEASON),
            useLocal && !item->IsPlugin(), useRemoteArt, &m_regexpCache);
        for (const auto& art : seasonArt | std::views::values)
          m_art.Cache(art);
        // Committed once rather than statement by statement, as each commit waits for the disk
        const bool ownTransaction{!m_database.InTransaction()};
        if (ownTransaction)
          m_database.BeginTransaction();
        for (const auto& [season, art] : seasonArt)
        {
          const int seasonID{m_database.AddSeason(static_cast<int>(showID), season)};
          m_database.SetArtForItem(seasonID, MEDIA::TYPE::SEASON, art);
        }
        if (ownTransaction && !m_database.CommitTransaction())
        {
          if (m_database.InTransaction())
            m_database.RollbackTransaction();
          CLog::Log(LOGERROR, "VideoInfoScanner: The season art of {} couldn't be stored",
                    CURL::GetRedacted(item->GetPath()));
          // As a look-up that failed, it leaves the show's folders unrecorded, so that the next scan
          // looks at the show, and its seasons without art, again
          ++m_failedLookups;
        }
      }
    }
    return ret;
  }

  CVideoInfoScanner::EpisodeResult CVideoInfoScanner::EnumerateSeriesFolder(
      CFileItem* item, EPISODELIST& episodeList)
  {
    CFileItemList items;

    if (item->IsFolder())
    {
      const std::string& path{item->GetPath()};

      /*
       * Note: DoScan() will not remove this path as it's not recursing for tvshows.
       * Remove this path from the list we're processing in order to avoid hitting
       * it twice in the main loop.
       */
      m_pathsToScan.erase(item->GetPath());

      const std::string cfg{FolderSettings(path)};
      const std::optional<FolderRecord> record{StoredRecord(path)};
      bool unchanged{false};
      if (item->IsPlugin())
      {
        // if plugin has already calculated a hash for directory contents - use it
        // in this case we don't need to get directory listing from plugin for hash checking. A
        // digest of it, as it may hold the '|' a record's fields are separated by.
        std::string hash;
        if (const std::string given{item->GetProperty("hash").asString()}; !given.empty())
          hash = CDigest::Calculate(CDigest::Type::MD5, given);
        unchanged = record && record->UnchangedListing(cfg, hash);
        bool listed{true};
        if (!unchanged)
        {
          listed = CDirectory::EnumerateDirectory(
              path, [&items](const std::shared_ptr<CFileItem>& item) { items.Add(item); },
              [](const std::shared_ptr<CFileItem>& folder)
              { return !HasNoMedia(folder->GetPath()); }, true,
              CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
              hash.empty() ? DIR_FLAG_DEFAULTS : DIR_FLAG_NO_FILE_INFO);

          if (hash.empty())
          {
            // force sorting consistency to avoid hash mismatch between platforms
            // sort by filename as always present for any files, but keep case sensitivity
            items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);
            UTILS::GetPathHash(items, hash);
            unchanged = record && record->UnchangedListing(cfg, hash);
          }
        }
        // A listing that failed, even part way, leaves the show without a record, as for a show
        // with a folder that couldn't be listed, so that the next scan lists it again rather than
        // passing it over
        if (listed)
        {
          const FolderRecord showRecord{.contentChanges = m_pathTable.ContentChanges(),
                                        .cfg = cfg,
                                        .mtime = std::nullopt,
                                        .digest = hash};
          m_showRecords.insert_or_assign(path, FolderRecords{{path, showRecord}});
        }
        else
        {
          m_showRecords.erase(path);
          m_pathTable.Clear(path);
        }
      }
      else
      {
        if (FolderHasNoMedia(path, true))
        {
          ForgetListings(path);
          return EpisodeResult::NO_MEDIA;
        }
        unchanged = !FolderChanged(path, true);
      }

      if (unchanged)
      {
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change",
                  CURL::GetRedacted(item->GetPath()));
        ForgetListings(path);
        ++m_summary.unchangedDirectories;
        // update our dialog with our progress
        if (m_handle)
          OnDirectoryScanned(item->GetPath());
        return EpisodeResult::NOT_CHANGED;
      }

      if (!record)
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Scanning dir '{}' as not in the database",
                  CURL::GetRedacted(item->GetPath()));
      else
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Rescanning dir '{}' due to change",
                  CURL::GetRedacted(path));

      if (m_bClean)
      {
        m_pathsToClean.insert(m_database.GetPathId(item->GetPath()));
        m_database.GetPathsForTvShow(m_database.GetTvShowId(item->GetPath()), m_pathsToClean);
      }

      if (!item->IsPlugin())
      {
        // Every file of the show, from a listing of each of its folders, which are recorded once
        // its episodes are added
        FolderRecords records;
        // A folder of it that couldn't be listed, an archive among them, leaves the show without a
        // record, so that the next scan lists it again rather than passing it over
        if (CollectShowFiles(path, items, records))
          m_showRecords.insert_or_assign(path, std::move(records));
        else
        {
          m_showRecords.erase(path);
          m_pathTable.Clear(path);
        }
        ForgetListings(path);
      }
    }
    else
    {
      CFileItemPtr newItem(new CFileItem(*item));
      items.Add(newItem);
    }

    if (!EnumerateShowFiles(items, episodeList))
      return EpisodeResult::NO_FILES;
    return episodeList.empty() ? EpisodeResult::NO_EPISODES : EpisodeResult::FOUND_EPISODES;
  }

  bool CVideoInfoScanner::EnumerateShowFiles(CFileItemList& items,
                                             EPISODELIST& episodeList,
                                             KODI::REGEXP::RegExpCache& regexpCache)
  {
    const std::vector<std::string>& regexps = m_advancedSettings->m_tvshowExcludeFromScanRegExps;

    /*
    stack down any dvd folders
    need to sort using the full path since this is a collapsed recursive listing of all subdirs
    video_ts.ifo files should sort at the top of a dvd folder in ascending order

    /foo/bar/video_ts.ifo
    /foo/bar/vts_x_y.ifo
    /foo/bar/vts_x_y.vob
    */

    // since we're doing this now anyway, should other items be stacked?
    items.Sort(SortBy::PATH, SortOrder::ASCENDING);

    // If found VIDEO_TS.IFO, INDEX.BDMV or INDEX.BDM then we are dealing with DVD, Blu-ray or
    // AVCHD files on disc somewhere in the directory tree. Assume that all other files/folders in
    // the same folder with VIDEO_TS or BDMV can be ignored.
    // THere can be a BACKUP/INDEX.BDMV which needs to be ignored (and broke the old while loop here)

    // A local Windows path is separated by backslashes. INDEX.BDM is a prefix of both indexes.
    const auto isBackupIndex = [](const std::string& upperPath)
    {
      return upperPath.find("BACKUP/INDEX.BDM") != std::string::npos ||
             upperPath.find("BACKUP\\INDEX.BDM") != std::string::npos;
    };

    // Get folders to remove
    std::vector<std::string> foldersToRemove;
    for (const auto& item : items)
    {
      const std::string file = StringUtils::ToUpper(item->GetPath());
      if (file.find("VIDEO_TS.IFO") != std::string::npos)
        foldersToRemove.emplace_back(StringUtils::ToUpper(URIUtils::GetDirectory(file)));
      if (IsDiscIndex(URIUtils::GetFileName(file)) && !isBackupIndex(file))
        foldersToRemove.emplace_back(
            StringUtils::ToUpper(URIUtils::GetParentPath(URIUtils::GetDirectory(file))));
    }

    // Remove folders
    erase_if(items,
             [&](const std::shared_ptr<CFileItem>& i)
             {
               const std::string fileAndPath(StringUtils::ToUpper(i->GetPath()));
               std::string file;
               std::string path;
               URIUtils::Split(fileAndPath, path, file);
               return (std::count_if(foldersToRemove.begin(), foldersToRemove.end(),
                                     [&](const std::string& removePath)
                                     { return path.rfind(removePath, 0) == 0; }) > 0) &&
                      file != "VIDEO_TS.IFO" && (!IsDiscIndex(file) || isBackupIndex(fileAndPath));
             });

    bool hasEpisodeCandidates = false;

    // enumerate
    for (int i=0;i<items.Size();++i)
    {
      if (items[i]->IsFolder())
        continue;
      std::string strPath = URIUtils::GetDirectory(items[i]->GetPath());
      URIUtils::RemoveSlashAtEnd(strPath); // want no slash for the test that follows

      if (StringUtils::EqualsNoCase(URIUtils::GetFileName(strPath), "sample"))
        continue;

      // Discard all exclude files defined by regExExcludes
      if (CUtil::ExcludeFileOrFolder(items[i]->GetPath(), regexps, &regexpCache))
        continue;

      hasEpisodeCandidates = true;

      /*
       * Check if the media source has already set the season and episode or original air date in
       * the VideoInfoTag. If it has, do not try to parse any of them from the file path to avoid
       * any false positive matches.
       */
      if (ProcessItemByVideoInfoTag(items[i].get(), episodeList))
        continue;

      if (!CEpisodeUtils::EnumerateEpisodeItem(items[i].get(), episodeList, &regexpCache))
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Could not enumerate file {}",
                  CURL::GetRedacted(items[i]->GetPath()));
    }
    return hasEpisodeCandidates;
  }

  bool CVideoInfoScanner::ProcessItemByVideoInfoTag(const CFileItem *item, EPISODELIST &episodeList)
  {
    if (!item->HasVideoInfoTag())
      return false;

    const CVideoInfoTag* tag = item->GetVideoInfoTag();
    bool isValid = false;
    /*
     * First check the season and episode number. This takes precedence over the original air
     * date and episode title. Must be a valid season and episode number combination.
     */
    if (tag->m_iSeason > -1 && tag->m_iEpisode > 0)
      isValid = true;

    // episode 0 with non-zero season is valid! (e.g. prequel episode)
    if (item->IsPlugin() && tag->m_iSeason > 0 && tag->m_iEpisode >= 0)
      isValid = true;

    if (isValid)
    {
      EPISODE episode;
      episode.strPath = item->GetPath();
      episode.iSeason = tag->m_iSeason;
      episode.iEpisode = tag->m_iEpisode;
      episode.isFolder = false;
      // save full item for plugin source
      if (item->IsPlugin())
        episode.item = std::make_shared<CFileItem>(*item);
      episodeList.push_back(episode);
      CLog::Log(LOGDEBUG, "{} - found match for: {}. Season {}, Episode {}", __FUNCTION__,
                CURL::GetRedacted(episode.strPath), episode.iSeason, episode.iEpisode);
      return true;
    }

    /*
     * Next preference is the first aired date. If it exists use that for matching the TV Show
     * information. Also set the title in case there are multiple matches for the first aired date.
     */
    if (tag->m_firstAired.IsValid())
    {
      EPISODE episode;
      episode.strPath = item->GetPath();
      episode.strTitle = tag->m_strTitle;
      episode.isFolder = false;
      /*
       * Set season and episode to -1 to indicate to use the aired date.
       */
      episode.iSeason = -1;
      episode.iEpisode = -1;
      /*
       * The first aired date string must be parseable.
       */
      episode.cDate = item->GetVideoInfoTag()->m_firstAired;
      episodeList.push_back(episode);
      CLog::Log(LOGDEBUG, "{} - found match for: '{}', firstAired: '{}' = '{}', title: '{}'",
                __FUNCTION__, CURL::GetRedacted(episode.strPath),
                tag->m_firstAired.GetAsDBDateTime(), episode.cDate.GetAsLocalizedDate(),
                episode.strTitle);
      return true;
    }

    /*
     * Next preference is the episode title. If it exists use that for matching the TV Show
     * information.
     */
    if (!tag->m_strTitle.empty())
    {
      EPISODE episode;
      episode.strPath = item->GetPath();
      episode.strTitle = tag->m_strTitle;
      episode.isFolder = false;
      /*
       * Set season and episode to -1 to indicate to use the title.
       */
      episode.iSeason = -1;
      episode.iEpisode = -1;
      episodeList.push_back(episode);
      CLog::Log(LOGDEBUG, "{} - found match for: '{}', title: '{}'", __FUNCTION__,
                CURL::GetRedacted(episode.strPath), episode.strTitle);
      return true;
    }

    /*
     * There is no further episode information available if both the season and episode number have
     * been set to 0. Return the match as true so no further matching is attempted, but don't add it
     * to the episode list.
     */
    if (tag->m_iSeason == 0 && tag->m_iEpisode == 0)
    {
      CLog::Log(LOGDEBUG,
                "{} - found exclusion match for: {}. Both Season and Episode are 0. Item will be "
                "ignored for scanning.",
                __FUNCTION__, CURL::GetRedacted(item->GetPath()));
      return true;
    }

    return false;
  }

  size_t CVideoInfoScanner::LookUpThreads()
  {
    const auto settings{CServiceBroker::GetSettingsComponent()};
    const auto advanced{settings ? settings->GetAdvancedSettings() : nullptr};
    return advanced ? static_cast<size_t>(advanced->m_videoScannerLookUpThreads) : LOOK_UP_THREADS;
  }

  size_t CVideoInfoScanner::ShowsLookedUpAhead()
  {
    const auto settings{CServiceBroker::GetSettingsComponent()};
    const auto advanced{settings ? settings->GetAdvancedSettings() : nullptr};
    return advanced ? static_cast<size_t>(advanced->m_videoScannerShowsAhead)
                    : SHOWS_LOOKED_UP_AHEAD;
  }

  size_t CVideoInfoScanner::DiscReaders()
  {
    const auto settings{CServiceBroker::GetSettingsComponent()};
    const auto advanced{settings ? settings->GetAdvancedSettings() : nullptr};
    return advanced ? static_cast<size_t>(advanced->m_videoScannerDiscReaders) : DISC_READERS;
  }

  bool CVideoInfoScanner::AddSet(const CSetInfoTag& set)
  {
    // ensure our database is open (this can get called via other classes)
    if (!m_database.Open())
      return false;

    CLog::LogF(LOGDEBUG, "Adding new set {}", set.GetTitle());

    // Create set
    const int idSet{m_database.AddSet(set.GetTitle(), set.GetOverview(), set.GetOriginalTitle(),
                                      set.GetSortTitle())};

    // Assume art in set
    const bool added{idSet > 0 &&
                     m_database.SetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, set.GetArt())};

    m_database.Close();
    return added;
  }

  long CVideoInfoScanner::AddVideo(CFileItem* pItem,
                                   const ScraperPtr& scraper,
                                   bool videoFolder,
                                   bool useLocal,
                                   const CVideoInfoTag* showInfo,
                                   bool libraryImport,
                                   ContentType contentOverride)
  {
    const PreparedVideo video{PrepareVideo(pItem, scraper, videoFolder, useLocal, showInfo,
                                           libraryImport, contentOverride, m_regexpCache,
                                           m_lastProbed)};
    return WriteVideo(pItem, video, videoFolder, showInfo, libraryImport);
  }

  CVideoInfoScanner::PreparedVideo CVideoInfoScanner::PrepareVideo(
      CFileItem* pItem,
      const ScraperPtr& scraper,
      bool videoFolder,
      bool useLocal,
      const CVideoInfoTag* showInfo,
      bool libraryImport,
      ContentType contentOverride,
      KODI::REGEXP::RegExpCache& regexps,
      std::optional<std::pair<std::string, CStreamDetails>>& lastProbed) const
  {
    PreparedVideo video;
    video.content =
        !scraper || contentOverride != ContentType::NONE ? contentOverride : scraper->Content();
    const ContentType content{video.content};
    const bool usingLocalScraper{!scraper || scraper->IsLocalInformationOnly()};
    video.useRemoteArt = usingLocalScraper && m_advancedSettings->m_bNoRemoteArtWithLocalScraper
                             ? CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::NO
                             : CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::YES;
    const CVideoInfoScannerArt::UseRemoteArtWithLocalScraper useRemoteArt{video.useRemoteArt};

    std::string path{pItem->GetDynPath()};
    const int playlist{pItem->GetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(-1)};

    // The versions loop in RetrieveInfoForMovie() reuses one item for every <movie> in the nfo, so
    // the dynpath may still hold the previous version's playlist.
    if (playlist > -1 &&
        (::UTILS::DISCS::IsBlurayDiscImage(path) || URIUtils::IsBDFile(path) ||
         (URIUtils::IsBlurayPath(path) && URIUtils::GetBlurayPlaylistFromPath(path) != playlist)))
    {
      path = URIUtils::GetBlurayPlaylistPath(path, playlist);
      pItem->SetDynPath(path);
    }

    // Reading the playlist below calls one without it the standard edition
    if (m_movieInPlace > 0)
      video.editionInPlace = pItem->GetVideoInfoTag()->GetAssetInfo().GetTitle();

    // A bluray:// path means a playlist has been chosen, so get details here (if not present)
    // An episode is matched against the disc, as its playlist may hold other episodes too
    if (!libraryImport && URIUtils::IsBlurayPath(path) &&
        !pItem->GetVideoInfoTag()->HasStreamDetails())
    {
      const bool read{content == ContentType::TVSHOWS && pItem->GetVideoInfoTag()->m_iEpisode > -1
                          ? CDiscDirectoryHelper::ReadEpisodePlaylist(*pItem)
                          : CDiscDirectoryHelper::ReadResolvedPlaylist(*pItem)};
      if (read)
        path = pItem->GetDynPath();
    }

    if (!libraryImport)
      m_art.GetArtwork(pItem, content, videoFolder, useLocal && !pItem->IsPlugin(),
                       showInfo ? URIUtils::AddFileToFolder(showInfo->m_strPath, ".actors") : "",
                       useRemoteArt);

    // ensure the art map isn't completely empty by specifying an empty thumb
    video.art = pItem->GetArt();
    if (video.art.empty())
      video.art[ART::TYPE::THUMB] = "";

    CVideoInfoTag &movieDetails = *pItem->GetVideoInfoTag();
    if (movieDetails.m_basePath.empty())
      movieDetails.m_basePath = pItem->GetBaseMoviePath(videoFolder);

    movieDetails.m_strFileNameAndPath = path;

    if (pItem->IsFolder())
      movieDetails.m_strPath = path;

    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS))
    {
      // At this stage potential sources of stream details are:
      // NFO - Local NFO (CVideoTagLoaderNFO)
      // NFO - NFO embedded in MKV (CVideoTagLoaderFFmpeg::LoadMKV() → CNfoFile::GetDetails())
      // NFO - Library import (ImportFromXML)
      // MEDIA - Bluray (ResolveBlurayPlaylist())
      // EXTERNAL - Plugin content (CVideoTagLoaderPlugin)

      // The folder the subtitles are looked for in is read from the cache where the scan has
      // listed it itself, but not that of a video it is given, as a refresh is
      std::string subtitleFolder;
      std::string videoName;
      CUtil::GetVideoBasePathAndFileName(pItem->GetSubtitleAnchorPath(), subtitleFolder, videoName);
      const int listingFlags{ListedFolder(subtitleFolder) ? DIR_FLAG_READ_CACHE
                                                          : DIR_FLAG_DEFAULTS};
      if (!movieDetails.HasStreamDetails())
      {
        // Probed once the scan is done, where it reads the streams then: the file once for all of
        // its videos, their external subtitles looked for then too
        if (m_streams.ReadsAfterScan())
        {
          if (CDVDFileInfo::CanExtract(*pItem))
            CLog::LogF(LOGDEBUG,
                       "Filestream details of video file {} to be extracted once the scan is done",
                       CURL::GetRedacted(path));
        }
        // The episodes of a file are added one after the other, and the file is probed for the
        // first of them only: each still has its own external subtitles.
        else if (lastProbed && lastProbed->first == path)
        {
          CDVDFileInfo::AddExternalSubtitles(*pItem, lastProbed->second, listingFlags,
                                             &m_subtitleFolders);
          CLog::LogF(LOGDEBUG, "Filestream details of video file {} already extracted",
                     CURL::GetRedacted(path));
        }
        else if (CStreamDetails probed;
                 CScanProbe::GetFileStreamDetails(pItem, listingFlags, &probed, &m_subtitleFolders))
        {
          lastProbed.emplace(path, std::move(probed));
          CLog::LogF(LOGDEBUG, "Extracted filestream details from video file {}",
                     CURL::GetRedacted(path));
        }
        else
          CLog::LogF(LOGDEBUG, "No filestream details extracted from video file {}",
                     CURL::GetRedacted(path));
      }
      else if (movieDetails.HasNFOStreamDetails())
        CLog::LogF(LOGDEBUG, "Filestream details from NFO file for {}", CURL::GetRedacted(path));
      else if (URIUtils::IsBlurayPath(path) || URIUtils::IsBDFile(path))
      {
        // A bluray's streams are read from its playlist, so it isn't probed, but the player loads
        // its external subtitles too. A dvd's aren't looked for, as the player loads none.
        CDVDFileInfo::AddExternalSubtitles(*pItem, movieDetails.m_streamDetails, listingFlags,
                                           &m_subtitleFolders);
        CLog::LogF(LOGDEBUG, "Filestream details from the playlist of bluray {}",
                   CURL::GetRedacted(path));
      }
      else if (const std::string firstPart{URIUtils::IsStack(path)
                                               ? CStackDirectory::GetFirstStackedFile(path)
                                               : std::string{}};
               URIUtils::IsBlurayPath(firstPart) || URIUtils::IsBDFile(firstPart))
      {
        // A stack of blurays has the streams of its first disc's playlist, and the subtitles the
        // player loads as it plays that disc
        CFileItem firstDisc{*pItem};
        firstDisc.SetDynPath(firstPart);
        CUtil::GetVideoBasePathAndFileName(firstDisc.GetSubtitleAnchorPath(), subtitleFolder,
                                           videoName);
        CDVDFileInfo::AddExternalSubtitles(firstDisc, movieDetails.m_streamDetails,
                                           ListedFolder(subtitleFolder) ? DIR_FLAG_READ_CACHE
                                                                        : DIR_FLAG_DEFAULTS,
                                           &m_subtitleFolders);
        movieDetails.m_streamDetails = firstDisc.GetVideoInfoTag()->m_streamDetails;
        CLog::LogF(LOGDEBUG, "Filestream details from the playlists of bluray stack {}",
                   CURL::GetRedacted(path));
      }
      else
        CLog::LogF(LOGDEBUG, "Filestream details already present for {}", CURL::GetRedacted(path));
    }

    // A measurement that found nothing is stored too, once the file is added, so the sweep
    // does not measure the file again.
    if (GEOMETRY::ContentGeometryNonLiveFromSettings() && !movieDetails.HasContentGeometry())
    {
      if (const std::optional<GEOMETRY::FileIdentity> identity{
              GEOMETRY::MeasurableIdentity(*pItem)})
      {
        // It reads frames from across the file, so takes its turn with the scan's probes
        std::optional<GEOMETRY::ContentGeometryRecord> geometry;
        CScanProbe::Run(pItem->GetDynPath(),
                        [&]
                        {
                          geometry = GEOMETRY::MeasureContentGeometry(
                              *pItem, *identity, GEOMETRY::SamplingDepth::Normal,
                              [this]() { return m_bStop.load(); }, XFILE::READ_NO_CACHE);
                          return geometry.has_value();
                        });

        if (geometry && geometry->HasReading())
          movieDetails.m_contentGeometry.Set(*geometry);
        else if (geometry)
          video.unreadGeometry = *geometry;
      }
    }

    if (content == ContentType::MOVIES)
    {
      // find local trailer first
      std::string strTrailer = UTILS::FindTrailer(*pItem, videoFolder, &regexps);
      if (!strTrailer.empty())
        movieDetails.m_strTrailer = strTrailer;
    }

    if (content == ContentType::TVSHOWS && pItem->IsFolder() && !libraryImport)
    {
      CVideoInfoScannerArt::GetSeasonThumbs(movieDetails, video.seasonArt,
                                            CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::SEASON),
                                            useLocal && !pItem->IsPlugin(), useRemoteArt, &regexps);
      for (const auto& seasonArtwork : video.seasonArt | std::views::values)
        m_art.Cache(seasonArtwork);
    }

    // A file's date added may be read from the file itself, and a show's from its folders, where
    // nothing gives one
    if (!movieDetails.m_dateAdded.IsValid())
    {
      if (!pItem->IsFolder())
        video.datesAdded.emplace_back(path, CVideoDatabase::ReadDateAdded(path));
      else if (content == ContentType::TVSHOWS)
      {
        std::vector<std::string> showPaths;
        if (!URIUtils::IsMultiPath(path) || !CMultiPathDirectory::GetPaths(path, showPaths))
          showPaths.push_back(path);
        for (const std::string& showPath : showPaths)
          video.datesAdded.emplace_back(showPath, CVideoDatabase::ReadDateAdded(showPath));
      }
    }

    video.path = std::move(path);
    return video;
  }

  long CVideoInfoScanner::WriteVideo(CFileItem* pItem,
                                     const PreparedVideo& video,
                                     bool videoFolder,
                                     const CVideoInfoTag* showInfo,
                                     bool libraryImport,
                                     CWriteBatch* batch /* = nullptr */)
  {
    // ensure our database is open (this can get called via other classes)
    if (!m_database.Open())
      return -1;

    // A batch's after a savepoint of its own, which a video that can't be written is undone to
    if (batch && !batch->BeginVideo())
    {
      m_database.Close();
      return -1;
    }

    const ContentType content{video.content};
    const CVideoInfoScannerArt::UseRemoteArtWithLocalScraper useRemoteArt{video.useRemoteArt};
    const std::string& path{video.path};
    KODI::ART::Artwork art{video.art};
    const KODI::ART::SeasonsArtwork& seasonArt{video.seasonArt};
    CVideoInfoTag& movieDetails = *pItem->GetVideoInfoTag();
    for (const auto& [datedPath, dateAdded] : video.datesAdded)
      m_database.PrepareDateAdded(datedPath, dateAdded);

    std::string strTitle(movieDetails.m_strTitle);
    if (showInfo && content == ContentType::TVSHOWS)
    {
      strTitle = StringUtils::Format("{} - {}x{} - {}", showInfo->m_strTitle,
                                     movieDetails.m_iSeason, movieDetails.m_iEpisode, strTitle);
    }

    CLog::Log(LOGDEBUG, "VideoInfoScanner: Adding new item to {}:{}", content,
              CURL::GetRedacted(path));
    long lResult = -1;

    // Written in one transaction, with nothing left to wait on but the database. A caller writing
    // more with it has its own open.
    const bool ownTransaction{!batch && !m_database.InTransaction()};
    if (ownTransaction)
      m_database.BeginTransaction();

    movieDetails.m_parentPathID =
        m_database.AddPath(URIUtils::GetParentPath(movieDetails.m_basePath));

    if (content == ContentType::MOVIES)
    {
      // Remove remote set art (if need)
      if (useRemoteArt == CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::NO)
        std::erase_if(art,
                      [](const auto& artItem)
                      {
                        const auto& [type, url] = artItem;
                        return StringUtils::StartsWith(type, "set.") && URIUtils::IsRemote(url);
                      });

      // Art in SetInfoTag trumps set.* art in VideoInfoTag
      std::erase_if(art,
                    [&pItem](const auto& artItem)
                    {
                      const auto& [type, url] = artItem;
                      if (StringUtils::StartsWith(type, "set."))
                        // Remove set art from VideoInfoTag if same type art in SetInfoTag
                        return pItem->GetVideoInfoTag()->m_set.GetArt().contains(type.substr(4));
                      return false;
                    });

      // Deal with 'Disc n' subdirectories
      // Unless dealing with a full nfo or a library import, in which case the title and set are
      // taken from there already. Only occurs on first addition of the movie.
      const bool newMovie{m_movieInPlace > 0 || m_database.GetMovieId(path) < 0};
      if (newMovie && !libraryImport && !pItem->GetProperty("from_nfo").asBoolean(false) &&
          !pItem->IsStack())
      {
        const std::string discNum{CUtil::GetPartNumberFromPath(movieDetails.m_strFileNameAndPath)};
        if (!discNum.empty())
        {
          if (!movieDetails.m_set.HasTitle())
          {
            const std::string setName{m_database.GetSetByNameLike(movieDetails.m_strTitle)};
            if (!setName.empty())
            {
              // Add movie to existing set
              movieDetails.SetSet(setName);
            }
            else
            {
              // Create set, then add movie to the set
              const int idSet{m_database.AddSet(movieDetails.m_strTitle)};
              m_database.SetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, art);
              movieDetails.SetSet(movieDetails.m_strTitle);
            }
          }

          // Add '(Disc n)' to title (in local language)
          movieDetails.m_strTitle = StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(29995),
              movieDetails.m_strTitle, discNum);
        }
      }

      if (m_movieInPlace < 0 || m_database.DeleteDetailsForMovie(m_movieInPlace))
        lResult = m_database.SetDetailsForMovie(movieDetails, art, m_movieInPlace);
      // Its edition is stored along with a movie only when that is added
      if (const int idEdition{lResult > 0 ? m_database.AddOrValidateVideoVersionType(
                                                video.editionInPlace, VideoAssetType::VERSION)
                                          : -1};
          idEdition > 0)
        m_database.SetVideoVersion(m_database.GetFileIdByMovie(m_movieInPlace), idEdition);
      movieDetails.m_iDbId = lResult;
      movieDetails.SetMediaType(MEDIA::TYPE::MOVIE);

      // setup links to shows if the linked shows are in the db
      for (unsigned int i=0; i < movieDetails.m_showLink.size(); ++i)
      {
        CFileItemList items;
        m_database.GetTvShowsByName(movieDetails.m_showLink[i], items);
        if (items.Size())
          m_database.LinkMovieToTvshow(lResult, items[0]->GetVideoInfoTag()->m_iDbId, false);
        else
          CLog::Log(LOGDEBUG, "VideoInfoScanner: Failed to link movie {} to show {}",
                    movieDetails.m_strTitle, movieDetails.m_showLink[i]);
      }
    }
    else if (content == ContentType::MOVIE_VERSIONS)
    {
      if (pItem->HasVideoInfoTag())
      {
        const CVideoInfoTag* tag{pItem->GetVideoInfoTag()};
        const int idMovie{
            tag->m_iDbId}; // Set in AddVideo() for movies and RetrieveInfoForMovie() for versions
        if (idMovie != -1)
        {
          pItem->SetArt(art); // May have been filtered above

          // An nfo or an export records whether the asset is an extra of the movie
          const VideoAssetType assetType{tag->GetAssetInfo().GetType() == VideoAssetType::EXTRA
                                             ? VideoAssetType::EXTRA
                                             : VideoAssetType::VERSION};

          // Need to look up asset title in current table as, if importing, it may have a different id (primary key)
          const std::string assetTitle{tag->GetAssetInfo().GetTitle()};
          const int assetId{m_database.AddOrValidateVideoVersionType(assetTitle, assetType)};

          lResult = m_database.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, assetId,
                                             assetType, *pItem)
                        ? tag->m_iFileId
                        : -1;
        }
      }
    }
    else if (content == ContentType::TVSHOWS)
    {
      if (pItem->IsFolder())
      {
        /*
         multipaths are not stored in the database, so in the case we have one,
         we split the paths, and compute the parent paths in each case.
         */
        std::vector<std::string> multipath;
        if (!URIUtils::IsMultiPath(path) || !CMultiPathDirectory::GetPaths(path, multipath))
          multipath.push_back(path);

        lResult = m_database.SetDetailsForTvShow(multipath, movieDetails, art, seasonArt);
        movieDetails.m_iDbId = lResult;
        movieDetails.SetMediaType(MEDIA::TYPE::TV_SHOW);
      }
      else
      {
        // we add episode then set details, as otherwise set details will delete the
        // episode then add, which breaks multi-episode files.
        int idShow = showInfo ? showInfo->m_iDbId : -1;
        int idEpisode = m_database.AddNewEpisode(idShow, movieDetails);
        lResult = m_database.SetDetailsForEpisode(movieDetails, art, idShow, idEpisode);
        movieDetails.m_iDbId = lResult;
        movieDetails.SetMediaType(MEDIA::TYPE::EPISODE);
        movieDetails.m_strShowTitle = showInfo ? showInfo->m_strTitle : "";
        if (movieDetails.HasEpisodeBookmark())
        {
          movieDetails.m_strFileNameAndPath = path;
          movieDetails.m_EpBookmark.seasonNumber = movieDetails.m_iSeason;
          movieDetails.m_EpBookmark.episodeNumber = movieDetails.m_iEpisode;
          m_database.AddBookMarkForEpisode(movieDetails, movieDetails.m_EpBookmark);
        }
      }
    }
    else if (content == ContentType::MUSICVIDEOS)
    {
      lResult = m_database.SetDetailsForMusicVideo(movieDetails, art);
      movieDetails.m_iDbId = lResult;
      movieDetails.SetMediaType(MEDIA::TYPE::MUSIC_VIDEO);
    }

    if (!pItem->IsFolder())
    {
      if ((libraryImport || m_advancedSettings->m_bVideoLibraryImportWatchedState) &&
          (movieDetails.IsPlayCountSet() || movieDetails.m_lastPlayed.IsValid()))
        m_database.SetPlayCount(*pItem, movieDetails.GetPlayCount(), movieDetails.m_lastPlayed);

      if ((libraryImport || m_advancedSettings->m_bVideoLibraryImportResumePoint) &&
          movieDetails.GetResumePoint().IsSet())
        m_database.AddBookMarkToFile(path, movieDetails.GetResumePoint(), CBookmark::RESUME);
    }

    if (video.unreadGeometry && lResult > -1)
      m_database.SetContentGeometry(m_database.GetFileId(*pItem), *video.unreadGeometry);

    ScanSummary::Type type{ScanSummary::Type::MOVIE};
    if (content == ContentType::MOVIE_VERSIONS)
      type = ScanSummary::Type::VERSION;
    else if (content == ContentType::TVSHOWS)
      type = showInfo ? ScanSummary::Type::EPISODE : ScanSummary::Type::TV_SHOW;
    else if (content == ContentType::MUSICVIDEOS)
      type = ScanSummary::Type::MUSIC_VIDEO;

    // An episode added without its details leaves no episode behind, and a video whose transaction
    // couldn't be committed isn't added. A batch's is counted and announced once committed.
    if (ownTransaction)
    {
      if (lResult < 0)
        m_database.RollbackTransaction();
      else if (!m_database.CommitTransaction())
      {
        if (m_database.InTransaction())
          m_database.RollbackTransaction();
        lResult = -1;
        movieDetails.m_iDbId = -1;
      }
    }
    else if (batch && !batch->EndVideo(lResult > -1, {type, path, strTitle}, *pItem))
    {
      lResult = -1;
      movieDetails.m_iDbId = -1;
    }
    m_database.ForgetPreparedDatesAdded();

    m_database.Close();

    if (lResult > -1 && !batch)
      Added({type, path, strTitle}, *pItem);
    return lResult;
  }

  void CVideoInfoScanner::Added(ScanSummary::Item item, const CFileItem& video)
  {
    m_summary.added.push_back(std::move(item));

    // Announce() copies the item before it returns, so it is lent here rather than copied twice
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::Update{
            .type = video.GetVideoInfoTag()->GetMediaType(),
            .id = video.GetVideoInfoTag()->m_iDbId,
            .item = std::shared_ptr<const CFileItem>(&video, [](const CFileItem*) {}),
            .transaction = m_bRunning,
            .added = true}});
  }

  CVideoInfoScanner::CWriteBatch::CWriteBatch(CVideoInfoScanner& scanner) : m_scanner(scanner)
  {
    // Held open, as a connection closed rolls back its transaction
    m_scanner.m_database.Open();
  }

  CVideoInfoScanner::CWriteBatch::~CWriteBatch()
  {
    Commit();
    if (m_transactions > 0)
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Wrote {} videos in {} transactions", m_committed,
                m_transactions);
    m_scanner.m_database.Close();
  }

  bool CVideoInfoScanner::CWriteBatch::BeginVideo()
  {
    if (m_failed)
      return false;

    CVideoDatabase& database{m_scanner.m_database};
    if (!m_open)
    {
      if (!database.BeginTransaction())
      {
        if (database.InTransaction())
          database.RollbackTransaction();
        m_failed = true;
        return false;
      }
      m_open = true;
      m_begun = std::chrono::steady_clock::now();
    }

    if (!database.BeginSavepoint(SAVEPOINT))
    {
      Abandon();
      return false;
    }
    return true;
  }

  bool CVideoInfoScanner::CWriteBatch::EndVideo(bool written,
                                                ScanSummary::Item item,
                                                const CFileItem& video)
  {
    CVideoDatabase& database{m_scanner.m_database};
    if (!written)
    {
      // Those written before it are kept
      if (!database.RollbackToSavepoint(SAVEPOINT))
        Abandon();
      return false;
    }
    if (!database.ReleaseSavepoint(SAVEPOINT))
    {
      Abandon();
      return false;
    }

    m_written.emplace_back(std::move(item), std::make_shared<const CFileItem>(video));
    // Alone where another connection could add what this one doesn't see, such as the file of the next
    // episode as its playback ends, which the library would then have twice
    if (database.OthersWriteMeanwhile() || m_written.size() >= m_scanner.m_batchLimit.videos ||
        std::chrono::steady_clock::now() - m_begun >= m_scanner.m_batchLimit.time)
      return Commit();
    return true;
  }

  bool CVideoInfoScanner::CWriteBatch::Commit()
  {
    if (!m_open)
      return !m_failed;

    m_open = false;
    ++m_transactions;
    ++m_scanner.m_batchTransactions;
    std::vector<std::pair<ScanSummary::Item, std::shared_ptr<const CFileItem>>> written;
    written.swap(m_written);
    CVideoDatabase& database{m_scanner.m_database};
    if (!database.CommitTransaction())
    {
      if (database.InTransaction())
        database.RollbackTransaction();
      CLog::Log(LOGERROR, "VideoInfoScanner: The {} videos written last couldn't be committed",
                written.size());
      m_failed = true;
      return false;
    }

    m_committed += written.size();
    for (auto& [item, video] : written)
      m_scanner.Added(std::move(item), *video);

    // A writer that waited for the transaction to end gets in before the next is begun. It tries
    // again every 100 ms, later where its sleep runs long.
    if (database.OthersWaitedSince(m_begun))
      std::this_thread::sleep_for(LETTING_OTHERS_IN);
    return true;
  }

  void CVideoInfoScanner::CWriteBatch::Abandon()
  {
    CVideoDatabase& database{m_scanner.m_database};
    if (database.InTransaction())
      database.RollbackTransaction();
    CLog::Log(LOGERROR,
              "VideoInfoScanner: The {} videos written last were lost with their "
              "transaction",
              m_written.size());
    m_written.clear();
    m_open = false;
    m_failed = true;
  }

  VideoDbContentType ContentToVideoDbType(ContentType content)
  {
    switch (content)
    {
      using enum ContentType;
      case MOVIES:
        return VideoDbContentType::MOVIES;
      case MUSICVIDEOS:
        return VideoDbContentType::MUSICVIDEOS;
      case TVSHOWS:
        return VideoDbContentType::EPISODES;
      default:
        return VideoDbContentType::UNKNOWN;
    }
  }

  std::pair<CVideoInfoScanner::InfoType, std::unique_ptr<IVideoInfoTagLoader>> CVideoInfoScanner::
      ReadInfoTag(CFileItem& item,
                  const ADDON::ScraperPtr& scraper,
                  bool lookInFolder,
                  bool resetTag) const
  {
    // A folder the scan listed itself isn't listed again to look for an nfo in it
    std::unique_ptr<IVideoInfoTagLoader> loader{CVideoInfoTagLoaderFactory::CreateLoader(
        item, scraper, lookInFolder, false,
        [this](const std::string& folder) { return TakenSnapshot(folder); })};
    if (loader)
    {
      CVideoInfoTag& infoTag = *item.GetVideoInfoTag();
      if (resetTag)
        infoTag.Reset();
      auto result = loader->Load(infoTag, false);

      // A <playlist> nfo element identifies the disc playlist the info belongs to
      if (const int playlist{loader->GetBlurayPlaylist()}; playlist > -1)
        item.SetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);

      // keep some properties only if advancedsettings.xml says so
      if (!m_advancedSettings->m_bVideoLibraryImportWatchedState)
        infoTag.ResetPlayCount();
      if (!m_advancedSettings->m_bVideoLibraryImportResumePoint)
        infoTag.SetResumePoint(CBookmark());

      return {result, std::move(loader)};
    }
    return {InfoType::NONE, nullptr};
  }

  std::string CVideoInfoScanner::SourceName(const std::string& folder)
  {
    std::string name{CMediaSourceSettings::GetInstance().GetMatchingSourceName(
        MEDIA::MediaSection::VIDEO, folder)};
    if (!name.empty())
      return name;

    const auto fileName{[](const std::string& path)
                        {
                          return URIUtils::IsURL(path) ? URIUtils::GetDecodedFileName(path)
                                                       : URIUtils::GetFileName(path);
                        }};
    name = folder;
    URIUtils::RemoveSlashAtEnd(name);
    name = fileName(name);
    // A whole server or add-on is named by its host. An archive's host is the path of its file, which may
    // hold a user name and password, so only the file is named.
    if (const CURL url{folder}; name.empty())
      name = url.HasParentInHostname() ? fileName(url.GetHostName()) : url.GetHostName();
    return name.empty() ? CURL::GetRedacted(folder) : name;
  }

  std::string CVideoInfoScanner::GetMovieSetInfoFolder(const std::string& setTitle)
  {
    if (setTitle.empty())
      return "";
    std::string path = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
        CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER);
    if (path.empty())
      return "";
    path = URIUtils::AddFileToFolderMatchingEncoding(
        path, CUtil::MakeLegalFileName(setTitle, LegalPath::WIN32_COMPAT));
    URIUtils::AddSlashAtEnd(path);
    CLog::Log(LOGDEBUG,
        "VideoInfoScanner: Looking for local artwork for movie set '{}' in folder '{}'",
        setTitle,
        CURL::GetRedacted(path));
    return CDirectory::Exists(path) ? path : "";
  }

  CInfoScanner::InfoRet CVideoInfoScanner::OnProcessSeriesFolder(
      EPISODELIST& files,
      const ADDON::ScraperPtr& scraper,
      bool useLocal,
      const CVideoInfoTag& showInfo,
      CGUIDialogProgress* pDlgProgress /* = NULL */,
      const FetchedGuide* fetchedGuide /* = nullptr */)
  {
    if (pDlgProgress)
    {
      pDlgProgress->SetLine(1, CVariant{20361}); // Loading episode details
      pDlgProgress->SetPercentage(0);
      pDlgProgress->ShowProgressBar(true);
      pDlgProgress->Progress();
    }

    EpisodeFileMap knownEpisodes;
    if (showInfo.m_iDbId > 0)
      m_database.GetEpisodeMap(showInfo.m_iDbId, knownEpisodes);
    const auto isKnownEpisode{
        [&knownEpisodes](const EPISODE& file)
        {
          const auto [first, last]{knownEpisodes.equal_range(file.strPath)};
          return std::any_of(first, last,
                             [&file](const EpisodeFileMapEntry& known)
                             {
                               return (file.iEpisode == -1 ||
                                       known.second.episode == file.iEpisode) &&
                                      (file.iSeason == -1 || known.second.season == file.iSeason);
                             });
        }};

    std::unordered_map<std::string, int> episodeMap;
    for (const auto& file : files)
      episodeMap[file.strPath]++;

    // The episodes to look up, those of a file together, as the file's streams are read once for
    // all of them
    std::vector<std::vector<EPISODELIST::const_iterator>> lookups;
    for (EPISODELIST::const_iterator file = files.begin(); file != files.end(); ++file)
    {
      if ((pDlgProgress && pDlgProgress->IsCanceled()) || m_bStop)
        return InfoRet::CANCELLED;

      const bool known{isKnownEpisode(*file) ||
                       m_database.GetEpisodeId(file->strPath, file->iEpisode, file->iSeason) > -1};
      if (known)
      {
        if (m_handle)
          m_handle->SetText(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20415));
        m_summary.existing.push_back({ScanSummary::Type::EPISODE, file->strPath, {}});
        continue;
      }

      if (!lookups.empty() && lookups.back().front()->strPath == file->strPath)
        lookups.back().emplace_back(file);
      else
        lookups.push_back({file});
    }

    if (!pDlgProgress)
    {
      std::vector<const EPISODE*> toAdd;
      for (const auto& lookup : lookups)
        std::ranges::transform(lookup, std::back_inserter(toAdd),
                               [](const EPISODELIST::const_iterator& file) { return &*file; });
      ReadEpisodeDiscsAhead(EpisodeDiscs(toAdd));
    }

    std::set<int> seasonsOfFiles;
    for (const auto& lookup : lookups)
      for (const auto& file : lookup)
        seasonsOfFiles.insert(file->iSeason);
    const std::set<int> seasons{GuideSeasons(std::move(seasonsOfFiles))};

    // The show's episode guide, fetched by the first episode that needs it, unless it was with the
    // show for every season the episodes are of. A file listed only now, as one that couldn't be
    // listed then, may be of another.
    EpisodeGuide guide;
    if (fetchedGuide &&
        (fetchedGuide->seasons.empty() ||
         (!seasons.empty() && std::ranges::includes(fetchedGuide->seasons, seasons))))
    {
      guide.fetched = true;
      guide.episodes = fetchedGuide->episodes;
    }

    std::vector<EpisodeLookup> results(lookups.size());
    const EpisodeLookups shared{.scraper = scraper,
                                .useLocal = useLocal,
                                .showInfo = showInfo,
                                .episodesOfFile = episodeMap,
                                .seasons = seasons,
                                .guide = guide,
                                .pDlgProgress = pDlgProgress};

    std::atomic<size_t> toLookUp{lookups.size()};
    const auto lookUp{
        [&](size_t index)
        {
          const ADDON::CScraperCalls::CScope gate{m_scraperCalls};
          // With a dialog each is looked up in its turn, on this thread, so the dialog names it
          // while its details are fetched
          if (pDlgProgress)
          {
            const EPISODE& first{*lookups[index].front()};
            pDlgProgress->SetLine(1, CVariant{20361}); // Loading episode details
            pDlgProgress->SetLine(
                2, StringUtils::Format(
                       "{} {}",
                       CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20373),
                       first.iSeason)); // Season x
            pDlgProgress->SetLine(
                3, StringUtils::Format(
                       "{} {}",
                       CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20359),
                       first.iEpisode)); // Episode y
            pDlgProgress->SetPercentage(static_cast<int>(100.f * (index + 1) / lookups.size()));
            pDlgProgress->Progress();
            // Not looked up once cancelled, as the hand-back that follows ends the run
            if (pDlgProgress->IsCanceled())
              return;
          }
          try
          {
            LookUpEpisodes(shared, lookups[index], results[index]);
          }
          catch (...)
          {
            // The episodes not reached are looked up again by the next scan
            CLog::LogF(LOGERROR, "Looking up the episodes of {} failed",
                       CURL::GetRedacted(lookups[index].front()->strPath));
            ++results[index].failedLookups;
          }
          // The next show's details can be read while the last of these are added
          if (--toLookUp == 0 && m_adding)
            m_adding->Done();
        }};

    bool cancelled{false};
    bool failed{false};
    std::set<std::pair<int, int>> episodesHandedBack;
    // The episodes handed back one after another are written in one transaction, but on MySQL and
    // MariaDB, where each is committed alone (EndVideo()), where a dialog is up, which the database
    // isn't held for, or where a caller writes them in a transaction of its own
    std::optional<CWriteBatch> batch;
    if (!pDlgProgress && !m_database.InTransaction())
      batch.emplace(*this);
    const auto commit{[&]
                      {
                        if (batch && !batch->Commit())
                          failed = true;
                        return !failed;
                      }};

    const auto handBack{
        [&](size_t index)
        {
          ReportProgress(static_cast<float>(index + 1) / static_cast<float>(lookups.size()));

          if ((pDlgProgress && pDlgProgress->IsCanceled()) || m_bStop)
          {
            cancelled = true;
            return false;
          }

          // Taken, so that its details, once written, aren't held for the rest of the show
          EpisodeLookup lookup{std::move(results[index])};
          m_failedLookups += lookup.failedLookups;
          for (const auto& [path, lookupFailed] : lookup.notAdded)
            NotAdded(ScanSummary::Type::EPISODE, path, lookupFailed);
          const EPISODE& first{*lookups[index].front()};
          // A disc is waited for here, with the database not held for it
          if (IsDisc(first.strPath) && !commit())
            return false;
          // Its disc, where read ahead, is held until its episodes are added
          const CDiscReadAhead::CTaken disc{m_discReadAhead, lookups[index].front()->strPath};
          for (FoundEpisode& episode : lookup.found)
          {
            // Before each of its episodes too: a disc's are each read and probed here
            if ((pDlgProgress && pDlgProgress->IsCanceled()) || m_bStop)
            {
              cancelled = true;
              return false;
            }

            // The library was looked at for each episode before any was looked up, so one whose
            // season and episode were handed back already is looked for again as it is written: a
            // file may list it twice, as Show S01E01E01.mkv does, or a database that ignores case,
            // as MySQL's does, take Show S01E01.mkv and show S01E01.mkv for one file
            const EPISODE& source{episode.source};
            if (!episodesHandedBack.emplace(source.iSeason, source.iEpisode).second &&
                m_database.GetEpisodeId(source.strPath, source.iEpisode, source.iSeason) > -1)
            {
              m_summary.existing.push_back({ScanSummary::Type::EPISODE, source.strPath, {}});
              continue;
            }
            if (!episode.prepared)
            {
              // An episode of a disc has its playlists chosen from those the library's episodes of
              // the disc don't have, read through a connection of its own, which sees only what is
              // committed: the episodes written before it are, and the database isn't held while
              // the disc is read. Choosing a stack's writes through a connection of its own.
              if (!commit())
                return false;

              // Determine bluray playlist(s) (if possible)
              // Also populates streamdetails if playlist(s) found
              if (episode.resolvePlaylist)
              {
                CFileItemList blurayItems;
                ResolveBlurayPlaylist(&episode.item, blurayItems);
              }
              episode.prepared =
                  PrepareVideo(&episode.item, scraper, episode.isFolder, episode.useLocal,
                               &showInfo, false, ContentType::TVSHOWS, m_regexpCache, m_lastProbed);
            }
            if (WriteVideo(&episode.item, *episode.prepared, episode.isFolder, &showInfo, false,
                           batch ? &*batch : nullptr) < 0)
            {
              failed = true;
              return false;
            }
          }
          return true;
        }};

    // The database isn't held while the scan waits for an episode
    const auto beforeWaiting{[&] { return !m_commitBeforeWaiting || commit(); }};

    CVideoLookups::Run(lookups.size(), pDlgProgress ? 1 : LookUpThreads(), lookUp, handBack,
                       m_bStop, 0, beforeWaiting);

    // The episodes written are kept, those written before a stop too
    commit();

    if (failed)
      return InfoRet::INFO_ERROR;
    if (cancelled || m_bStop)
      return InfoRet::CANCELLED;
    return InfoRet::ADDED;
  }

  void CVideoInfoScanner::LookUpEpisodes(const EpisodeLookups& shared,
                                         const std::vector<EPISODELIST::const_iterator>& files,
                                         EpisodeLookup& lookup) const
  {
    KODI::REGEXP::RegExpCache regexps;
    std::optional<std::pair<std::string, CStreamDetails>> lastProbed;
    for (const EPISODELIST::const_iterator& file : files)
    {
      if (m_bStop || (shared.pDlgProgress && shared.pDlgProgress->IsCanceled()))
        return;

      CFileItem item{file->item ? *file->item : CFileItem{file->strPath, ""}};
      if (!file->item)
      {
        item.GetVideoInfoTag()->m_iSeason = file->iSeason;
        item.GetVideoInfoTag()->m_iEpisode = file->iEpisode;
      }

      // handle .nfo files
      InfoType result = InfoType::NONE;
      std::unique_ptr<IVideoInfoTagLoader> loader;
      if (shared.useLocal)
        std::tie(result, loader) = ReadInfoTag(item, shared.scraper, false, false);
      if (result == InfoType::FULL)
      {
        item.SetProperty("from_nfo", true);

        // override with episode and season number from file if available
        if (file->iEpisode > -1)
        {
          item.GetVideoInfoTag()->m_iEpisode = file->iEpisode;
          item.GetVideoInfoTag()->m_iSeason = file->iSeason;

          // Add flag if multi-episode file
          // <archive>-SxxEyy.nfo is only exported for an archive holding several episodes
          const auto* nfoLoader{dynamic_cast<const CVideoTagLoaderNFO*>(loader.get())};
          if (shared.episodesOfFile.at(file->strPath) > 1 ||
              (URIUtils::IsInArchive(file->strPath) && nfoLoader &&
               URIUtils::PathEquals(
                   nfoLoader->GetNFOPath(),
                   URIUtils::ReplaceExtension(ART::GetTBNFile(item, file->iSeason, file->iEpisode),
                                              ".nfo"))))
            item.SetProperty(MULTIPLE_EPISODES, true);
        }
        lookup.found.push_back(FoundEpisode{.source = *file,
                                            .item = std::move(item),
                                            .isFolder = file->isFolder,
                                            .useLocal = true});
        continue;
      }

      std::unique_lock guideLock(shared.guide.lock);
      if (!shared.guide.fetched)
      {
        // fetch episode guide
        if (!shared.showInfo.m_strEpisodeGuide.empty() && !shared.scraper->IsLocalInformationOnly())
        {
          CScraperUrl url;
          url.ParseAndAppendUrlsFromEpisodeGuide(shared.showInfo.m_strEpisodeGuide);

          if (shared.pDlgProgress)
          {
            shared.pDlgProgress->SetLine(1, CVariant{20354}); // Fetching episode guide
            shared.pDlgProgress->Progress();
          }

          shared.guide.episodes = shared.scraper->GetEpisodeList(url, shared.seasons);
          // A scraper may list none of the seasons named, which isn't a failure
          if (shared.guide.episodes.empty() && !shared.seasons.empty())
            shared.guide.episodes = shared.scraper->GetEpisodeList(url);
          // A call a stop gave up isn't a failed look-up
          if (shared.guide.episodes.empty() && !m_bStop)
          {
            CLog::Log(LOGWARNING, "VideoInfoScanner: Unable to fetch the episode guide of '{}'",
                      shared.showInfo.m_strTitle);
            ++lookup.failedLookups;
            shared.guide.failed = true;
          }

          shared.guide.fetched = true;
        }
      }
      const bool hasEpisodeGuide{shared.guide.fetched};
      const bool guideFailed{shared.guide.failed};
      guideLock.unlock();
      const EPISODELIST& episodes{shared.guide.episodes};

      if (episodes.empty())
      {
        lookup.notAdded.emplace_back(file->strPath, guideFailed);

        // An episode guide that couldn't be fetched has been reported already
        if (!hasEpisodeGuide)
          CLog::Log(LOGERROR,
                    "VideoInfoScanner: Asked to lookup episode {}"
                    " online, but we have either no episode guide or"
                    " we are using the local scraper. Check your tvshow.nfo and make"
                    " sure the <episodeguide> tag is in place and/or use an online"
                    " scraper.",
                    CURL::GetRedacted(file->strPath));
        continue;
      }

      EPISODE key(file->iSeason, file->iEpisode, file->iSubepisode);
      EPISODE backupkey(file->iSeason, file->iEpisode, 0);
      bool bFound = false;
      EPISODELIST::const_iterator guideEntry = episodes.begin();
      EPISODELIST matches;

      for (; guideEntry != episodes.end(); ++guideEntry)
      {
        if ((file->iEpisode != -1) && (file->iSeason != -1))
        {
          if (key == *guideEntry)
          {
            bFound = true;
            break;
          }
          else if ((file->iSubepisode != 0) && (backupkey == *guideEntry))
          {
            matches.push_back(*guideEntry);
            continue;
          }
        }
        if (file->cDate.IsValid() && guideEntry->cDate.IsValid() &&
            file->cDate == guideEntry->cDate)
        {
          matches.push_back(*guideEntry);
          continue;
        }
        if (!guideEntry->strTitle.empty() &&
            StringUtils::EqualsNoCase(guideEntry->strTitle, file->strTitle))
        {
          bFound = true;
          break;
        }
      }

      if (!bFound)
      {
        /*
     * If there is only one match or there are matches but no title to compare with to help
     * identify the best match, then pick the first match as the best possible candidate.
     *
     * Otherwise, use the title to further refine the best match.
     */
        if (matches.size() == 1 || (file->strTitle.empty() && matches.size() > 1))
        {
          guideEntry = matches.begin();
          bFound = true;
        }
        else if (!file->strTitle.empty())
        {
          CLog::Log(LOGDEBUG, "VideoInfoScanner: analyzing parsed title '{}'", file->strTitle);
          double minscore = 0; // Default minimum score is 0 to find whatever is the best match.

          const EPISODELIST* candidates;
          if (matches
                  .empty()) // No matches found using earlier criteria. Use fuzzy match on titles across all episodes.
          {
            minscore = 0.8; // 80% should ensure a good match.
            candidates = &episodes;
          }
          else // Multiple matches found. Use fuzzy match on the title with already matched episodes to pick the best.
            candidates = &matches;

          std::vector<std::string> titles;
          for (auto candidate = candidates->begin(); candidate != candidates->end(); ++candidate)
          {
            std::string title{candidate->strTitle};
            StringUtils::ToLower(title);
            titles.push_back(title);
          }

          double matchscore;
          std::string loweredTitle(file->strTitle);
          StringUtils::ToLower(loweredTitle);
          int index = StringUtils::FindBestMatch(loweredTitle, titles, matchscore);
          if (index >= 0 && matchscore >= minscore)
          {
            guideEntry = candidates->begin() + index;
            bFound = true;
            CLog::Log(LOGDEBUG,
                      "{} fuzzy title match for show: '{}', title: '{}', match: '{}', score: "
                      "{:f} >= {:f}",
                      __FUNCTION__, shared.showInfo.m_strTitle, file->strTitle, titles[index],
                      matchscore, minscore);
          }
        }
      }

      if (!bFound)
      {
        CLog::Log(LOGDEBUG,
                  "{} - no match for show: '{}', season: {}, episode: {}.{}, airdate: '{}', "
                  "title: '{}'",
                  __FUNCTION__, shared.showInfo.m_strTitle, file->iSeason, file->iEpisode,
                  file->iSubepisode, file->cDate.GetAsLocalizedDate(), file->strTitle);
        lookup.notAdded.emplace_back(file->strPath, false);
        continue;
      }

      CFileItem scraperItem{file->strPath, ""};
      bool fetched{false};
      if (guideEntry->item && guideEntry->item->HasVideoInfoTag())
      {
        *scraperItem.GetVideoInfoTag() = *guideEntry->item->GetVideoInfoTag();
        scraperItem.GetVideoInfoTag()->m_streamDetails.Reset();
        fetched = true;
      }
      else
        fetched = shared.scraper->GetVideoDetails({}, guideEntry->cScraperUrl, false /*fMovie*/,
                                                  *scraperItem.GetVideoInfoTag());
      if (!fetched)
      {
        // A call a stop gave up isn't a failed look-up
        if (m_bStop)
          return;
        CLog::Log(LOGWARNING, "VideoInfoScanner: Unable to fetch the details of episode {}",
                  CURL::GetRedacted(file->strPath));
        ++lookup.failedLookups;
        lookup.notAdded.emplace_back(file->strPath, true);
        continue;
      }

      if (result == InfoType::COMBINED || result == InfoType::OVERRIDE)
        scraperItem.GetVideoInfoTag()->Merge(*item.GetVideoInfoTag());

      // Only set season/epnum from filename when it is not already set by a scraper
      if (scraperItem.GetVideoInfoTag()->m_iSeason == -1)
        scraperItem.GetVideoInfoTag()->m_iSeason = guideEntry->iSeason;
      if (scraperItem.GetVideoInfoTag()->m_iEpisode == -1)
        scraperItem.GetVideoInfoTag()->m_iEpisode = guideEntry->iEpisode;

      // Resolved as an episode whether or not the scraper gave the media type
      scraperItem.GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::EPISODE);
      lookup.found.push_back(FoundEpisode{.source = *file,
                                          .item = std::move(scraperItem),
                                          .isFolder = file->isFolder,
                                          .useLocal = shared.useLocal,
                                          .resolvePlaylist = true});
    }

    // A disc's playlists are chosen as its episodes are added, each taking one those before it
    // haven't, so a disc is prepared then
    for (FoundEpisode& episode : lookup.found)
    {
      // Each is read and probed. The hand-back ends the run before it uses one left unprepared.
      if (m_bStop || (shared.pDlgProgress && shared.pDlgProgress->IsCanceled()))
        return;

      if (!IsDisc(episode.item.GetDynPath()))
        episode.prepared =
            PrepareVideo(&episode.item, shared.scraper, episode.isFolder, episode.useLocal,
                         &shared.showInfo, false, ContentType::TVSHOWS, regexps, lastProbed);
    }
  }

  bool CVideoInfoScanner::LookUpDetails(CFileItem& item,
                                        const ADDON::CScraper::UniqueIDs& uniqueIDs,
                                        CScraperUrl& url,
                                        const ScraperPtr& scraper,
                                        IVideoInfoTagLoader* loader) const
  {
    CVideoInfoTag movieDetails;
    if (!scraper->GetVideoDetails(uniqueIDs, url, true /*fMovie*/, movieDetails))
      return false;

    if (loader)
      loader->Load(movieDetails, true);

    *item.GetVideoInfoTag() = movieDetails;

    // A <playlist> nfo element identifies the disc playlist the info belongs to
    if (const int playlist{loader ? loader->GetBlurayPlaylist() : -1}; playlist > -1)
      item.SetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);

    return true;
  }

  void CVideoInfoScanner::AddPathToClean(const std::string& directory)
  {
    m_pathsToClean.insert(m_database.GetPathId(directory));

    // Pick up the base paths of directory's disc rips and archives, and its video extras folders
    std::vector<std::pair<int, std::string>> subPaths;
    m_database.GetSubPaths(directory, subPaths, false);
    for (const auto& [idPath, path] : subPaths)
    {
      if (!URIUtils::PathHasParent(path, directory) || URIUtils::IsDiscPath(path) ||
          !GetExtrasFolder(directory, path).empty())
        m_pathsToClean.insert(idPath);
    }
  }

  bool CVideoInfoScanner::DownloadFailed(CGUIDialogProgress* pDialog)
  {
    // A scan in the background carries on without asking: the failure is counted, has its entry in
    // the event log and its place in the notification at the end, and its folder is looked up again
    // by the next scan
    if (!pDialog ||
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_bVideoScannerIgnoreErrors)
      return true;

    HELPERS::ShowOKDialogText(CVariant{20448}, CVariant{20449});
    return false;
  }

  bool CVideoInfoScanner::ProgressCancelled(CGUIDialogProgress* progress, int heading, const std::string &line1)
  {
    if (progress)
    {
      progress->SetHeading(CVariant{heading});
      progress->SetLine(0, CVariant{line1});
      progress->Progress();
      return progress->IsCanceled();
    }
    return m_bStop;
  }

  CInfoScanner::InfoRet CVideoInfoScanner::AddBlurayPlaylistVersions(
      const CFileItemList& blurayItems, const ScraperPtr& scraper, bool bDirNames, bool useLocal)
  {
    if (blurayItems.IsEmpty())
    {
      CLog::LogF(LOGDEBUG, "No bluray playlist versions to add for the movie");
      return InfoRet::NOT_NEEDED;
    }

    bool added{false};
    bool versioned{false};
    bool known{false};
    int targetDbId{-1};
    for (const auto& item : blurayItems)
    {
      // The playlists are ordered with the disc's main title first, so only that one may become
      // the default version - otherwise each playlist added after it displaces it in turn, leaving
      // the shortest of them as the default
      const bool isMainPlaylist{item == blurayItems.Get(0)};

      // A playlist already in the library keeps its movie, which the disc's new playlists join.
      // Adding it again would return that movie, which a declined merge below would then delete.
      if (const int knownDbId{m_database.GetMovieId(item->GetDynPath())}; knownDbId >= 0)
      {
        known = true;
        if (isMainPlaylist)
          targetDbId = knownDbId;
        continue;
      }

      const int newMovieDbId{static_cast<int>(
          AddVideo(item.get(), scraper, bDirNames, useLocal, nullptr, false, ContentType::MOVIES))};
      if (newMovieDbId < 0)
      {
        CLog::LogF(LOGERROR, "Failed to add bluray playlist '{}' for movie",
                   CURL::GetRedacted(item->GetDynPath()));
        continue;
      }
      added = true;

      // Each playlist is added as a movie in its own right first, then merged as a version of the
      // one before it. Nothing to merge into if versioning is turned off, so they stay separate
      if (m_similarVideoAction != SimilarVideoScanAction::ASK &&
          m_similarVideoAction != SimilarVideoScanAction::AUTO)
        continue;

      const auto [result, chosenTargetMovieDbId] = ProcessVideoVersion(
          ContentToVideoDbType(ContentType::MOVIES), newMovieDbId, targetDbId, isMainPlaylist);
      if (result == VersionConversionResult::SUCCESS)
      {
        CLog::LogF(LOGDEBUG, "Added bluray playlist '{}' as a version of movie id {}",
                   CURL::GetRedacted(item->GetDynPath()), chosenTargetMovieDbId);
        m_summary.added.back().type = ScanSummary::Type::VERSION;
        targetDbId = chosenTargetMovieDbId;
        versioned = true;
      }
      else if (isMainPlaylist)
      {
        // Not merged into another movie, so the disc's main title stays one and the other
        // playlists become versions of it
        targetDbId = newMovieDbId;
      }
      else if (result == VersionConversionResult::FAILED ||
               result == VersionConversionResult::CANCELLED)
      {
        // Declined, or merging was not possible
        if (m_database.DeleteMovie(newMovieDbId))
        {
          m_database.DeleteFile(item->GetVideoInfoTag()->m_iFileId);
          m_summary.added.pop_back();
        }
        CLog::LogF(LOGDEBUG,
                   "Not adding bluray playlist '{}' as a version - declined or merge not possible",
                   CURL::GetRedacted(item->GetDynPath()));
      }
    }

    if (versioned)
      RemovePartNumberFromTitle(targetDbId, VideoDbContentType::MOVIES, m_database);
    if (!added)
      return known ? InfoRet::HAVE_ALREADY : InfoRet::INFO_ERROR;
    return versioned ? InfoRet::HAVE_ALREADY : InfoRet::ADDED;
  }

  std::pair<VersionConversionResult, int> CVideoInfoScanner::ProcessVideoVersion(
      VideoDbContentType itemType,
      int dbId,
      int targetDbId /* = -1 */,
      bool canBecomeDefault /* = true */)
  {
    if (!m_database.Open())
      return {VersionConversionResult::FAILED, -1};
    const auto result{CGUIDialogVideoManagerVersions::ProcessVideoVersion(
        itemType, dbId, m_database, targetDbId, canBecomeDefault)};
    m_database.Close();
    return result;
  }

  void CVideoInfoScanner::RemovePartNumberFromTitle(int dbId,
                                                    VideoDbContentType itemType,
                                                    CVideoDatabase& db)
  {
    return CGUIDialogVideoManagerVersions::RemovePartNumberFromTitle(dbId, itemType, db);
  }

  void CVideoInfoScanner::NotAdded(ScanSummary::Type type, const std::string& path, bool failed)
  {
    (failed ? m_summary.failed : m_summary.notFound).push_back({type, path, {}});

    auto* eventLog{CServiceBroker::GetEventLog()};
    if (!eventLog)
      return;

    MEDIA::TYPE mediaType{MEDIA::TYPE::MOVIE};
    if (type == ScanSummary::Type::TV_SHOW)
      mediaType = MEDIA::TYPE::TV_SHOW;
    else if (type == ScanSummary::Type::EPISODE)
      mediaType = MEDIA::TYPE::EPISODE;
    else if (type == ScanSummary::Type::MUSIC_VIDEO)
      mediaType = MEDIA::TYPE::MUSIC_VIDEO;

    const std::string name{type == ScanSummary::Type::TV_SHOW ? CURL::GetRedacted(path)
                                                              : URIUtils::GetFileName(path)};
    const std::string& text{
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(failed ? 24191 : 24147)};
    eventLog->Add(std::make_shared<CMediaLibraryEvent>(
        mediaType, path, 24145, StringUtils::Format(text, MEDIA::NameOf(mediaType), name),
        EventLevel::Warning));
  }

  void CVideoInfoScanner::ReportSummary(std::chrono::steady_clock::duration took)
  {
    using enum ScanSummary::Type;
    const auto count{[](const std::vector<ScanSummary::Item>& items, ScanSummary::Type type)
                     { return std::ranges::count(items, type, &ScanSummary::Item::type); }};
    const auto name{[](ScanSummary::Type type) -> std::string_view
                    {
                      switch (type)
                      {
                        case VERSION:
                          return "version";
                        case TV_SHOW:
                          return "tv show";
                        case EPISODE:
                          return "episode";
                        case MUSIC_VIDEO:
                          return "music video";
                        case MOVIE:
                          break;
                      }
                      return "movie";
                    }};

    const auto& [added, existing, unchangedDirectories, notFound, failed] = m_summary;
    CLog::Log(LOGINFO, "VideoInfoScanner: Scan summary");
    CLog::Log(LOGINFO,
              "VideoInfoScanner:   added - movies: {}, versions: {}, tv shows: {}, episodes: {}, "
              "music videos: {}",
              count(added, MOVIE), count(added, VERSION), count(added, TV_SHOW),
              count(added, EPISODE), count(added, MUSIC_VIDEO));
    CLog::Log(LOGINFO,
              "VideoInfoScanner:   rescanned but already in the library - movies: {}, versions: "
              "{}, tv shows: {}, episodes: {}, music videos: {}",
              count(existing, MOVIE), count(existing, VERSION), count(existing, TV_SHOW),
              count(existing, EPISODE), count(existing, MUSIC_VIDEO));
    CLog::Log(LOGINFO, "VideoInfoScanner:   unchanged directories skipped: {}",
              unchangedDirectories);
    CLog::Log(LOGINFO,
              "VideoInfoScanner:   not found - movies: {}, tv shows: {}, episodes: {}, music "
              "videos: {}",
              count(notFound, MOVIE), count(notFound, TV_SHOW), count(notFound, EPISODE),
              count(notFound, MUSIC_VIDEO));
    CLog::Log(LOGINFO,
              "VideoInfoScanner:   failed - movies: {}, tv shows: {}, episodes: {}, music "
              "videos: {}",
              count(failed, MOVIE), count(failed, TV_SHOW), count(failed, EPISODE),
              count(failed, MUSIC_VIDEO));
    for (const std::string& line : m_stats.Report(took))
      CLog::Log(LOGINFO, "VideoInfoScanner:   {}", line);

    // There can be very many of these on a first scan
    for (const auto& item : added)
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Added {} '{}' as '{}'", name(item.type),
                CURL::GetRedacted(item.path), item.title);

    for (const auto& item : notFound)
      CLog::Log(LOGINFO, "VideoInfoScanner: Not added {} '{}' as no information was found",
                name(item.type), CURL::GetRedacted(item.path));
    for (const auto& item : failed)
      CLog::Log(LOGINFO, "VideoInfoScanner: Not added {} '{}' as its lookup failed",
                name(item.type), CURL::GetRedacted(item.path));

    if (auto* eventLog{CServiceBroker::GetEventLog()}; eventLog)
    {
      // Shown when a lookup failed, as a scan in the background no longer asks about each failure
      eventLog->Add(
          std::make_shared<CNotificationEvent>(
              24145,
              StringUtils::Format(
                  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24190),
                  added.size(), existing.size(), unchangedDirectories, notFound.size(),
                  failed.size()),
              notFound.empty() && failed.empty() ? EventLevel::Basic : EventLevel::Warning),
          !failed.empty(), false);
    }
  }

  void CVideoInfoScanner::SkipRelatedDirectories(std::string_view originalDirectory)
  {
    std::string directory{originalDirectory};

    // Look for an existing parent directory
    std::string parentDir = URIUtils::GetParentPath(directory);
    while (!parentDir.empty() && parentDir != directory && !CDirectory::Exists(parentDir))
    {
      directory = parentDir;
      parentDir = URIUtils::GetParentPath(directory);
    }

    if (directory != originalDirectory)
    {
      const std::string& parentMsg =
          parentDir.empty()
              ? "no existing root parent directory found"
              : StringUtils::Format("first existing parent directory is '{}'", parentDir);

      CLog::LogF(LOGWARNING, "{}, skipping '{}' and its sub directories", parentMsg, directory);
    }

    if (auto count = RemoveSubDirectories(m_pathsToScan, directory, nullptr))
    {
      m_progress.Finished(count);
      CLog::LogF(LOGWARNING, "skipped {} sub directories.", count);
    }
  }

  size_t CVideoInfoScanner::RemoveSubDirectories(std::set<std::string, std::less<>>& directories,
                                                 std::string_view directory,
                                                 std::function<void(const std::string&)> f)
  {
    size_t count{0};

    if (!URIUtils::HasSlashAtEnd(directory))
    {
      CLog::LogF(LOGWARNING, "The parameter '{}' doesn't end with a path separator. Skipping...",
                 directory);
      return count;
    }

    auto it{directories.lower_bound(directory)};

    while (it != directories.end() && (*it).starts_with(directory))
    {
      if (f)
        f(*it);

      it = directories.erase(it);
      ++count;
    }
    return count;
  }
  } // namespace KODI::VIDEO
