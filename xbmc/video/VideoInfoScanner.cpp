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
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "playlists/PlayListFileItemClassify.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "tags/SetInfoTagLoaderFactory.h"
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
#include "utils/StreamDetails.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/FilenameAttributes.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"
#include "video/VideoUtils.h"
#include "video/dialogs/GUIDialogVideoManagerVersions.h"
#include "video/geometry/ContentGeometryScanner.h"
#include "video/geometry/GeometrySettings.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

using namespace XFILE;
using namespace ADDON;
using namespace KODI::MESSAGING;
using namespace KODI;

using KODI::UTILITY::CDigest;

namespace
{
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

// Local heuristic used only when discovering show roots from nested folders.
// Episode extraction remains delegated to Kodi's existing episode scanner.
bool IsLikelySeasonFolder(const std::string& folderPath,
                          int episodeSeason,
                          const std::string& episodeShowPrefix)
{
  const std::string name{URIUtils::GetFileOrFolderName(folderPath)};
  // Kodi supports season-zero episodes in nonnumeric "Specials" folders.
  if (episodeSeason == 0 &&
      (StringUtils::EqualsNoCase(name, "Specials") ||
       StringUtils::EqualsNoCase(name, "Special")))
    return true;
  if (episodeSeason < 0)
    return false;
  const size_t lastNonDigit{name.find_last_not_of("0123456789")};
  const size_t start{lastNonDigit == std::string::npos ? 0 : lastNonDigit + 1};
  if (start == name.size() || name.size() - start > 3)
    return false;

  const int folderSeason{std::stoi(name.substr(start))};
  if (folderSeason != episodeSeason)
    return false;

  std::string prefix{name.substr(0, start)};
  StringUtils::Trim(prefix, " ._-");
  if (prefix.empty())
    return true;

  std::string parsedShowPrefix{episodeShowPrefix};
  StringUtils::Trim(parsedShowPrefix, " ._-");
  return !StringUtils::EqualsNoCase(prefix, parsedShowPrefix);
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

} // namespace

namespace KODI::VIDEO
{

CVideoInfoScanner::CVideoInfoScanner()
  : m_advancedSettings(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings())
{
  m_scanAll = false;
  // What a scan writes comes from NFO files, or the record an item had before
  m_database.SetAnnounceFileChanges(false);

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  m_similarVideoAction = static_cast<SimilarVideoScanAction>(
      settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION));
  m_ignoreVideoExtras = settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_IGNOREVIDEOEXTRAS);
}

CVideoInfoScanner::~CVideoInfoScanner()
{
}

  void CVideoInfoScanner::Process()
  {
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
          m_database.CleanDatabase(m_handle, paths, false);
        }

        if (m_handle)
          m_handle->MarkFinished();
        m_handle = NULL;

        m_bRunning = false;

        return;
      }

      auto start = std::chrono::steady_clock::now();

      m_database.Open();

      m_bCanInterrupt = true;

      CLog::Log(LOGINFO, "VideoInfoScanner: Starting scan .. (grouping of similar videos is {})",
                SimilarVideoScanActionToStr(m_similarVideoAction));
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
            // Only recursive TV sources need the additional cleanup of their
            // episode paths. Do not change the cleanup scope of movie or music-video
            // sources (or the legacy, non-recursive TV scanner).
            bool cleanRecursiveTvShowPaths = false;
            if (m_bClean)
            {
              SScanSettings scanSettings;
              bool foundDirectly = false;
              const ScraperPtr sourceScraper = m_database.GetScraperForPath(
                  directory, scanSettings, foundDirectly, &m_scraperCache);
              cleanRecursiveTvShowPaths =
                  sourceScraper && sourceScraper->Content() == ContentType::TVSHOWS &&
                  scanSettings.recursive_tvshow_source;
            }

            // Checking each folder is only worth its cost when the count is logged
            const bool countMissing{CServiceBroker::GetLogging().IsLogLevelLogged(LOGDEBUG)};
            auto f{[this, &missing, countMissing, cleanRecursiveTvShowPaths](const std::string& dir)
                   {
                     if (m_bClean)
                     {
                       m_pathsToClean.insert(m_database.GetPathId(dir));
                       // A moved or removed recursive TV show can leave its former
                       // directory in m_pathsToScan without its season/episode
                       // directories. Only extend cleanup for opted-in recursive TV
                       // sources, and only for a show linked to this exact path.
                       if (cleanRecursiveTvShowPaths)
                       {
                         if (const int idShow = GetExactTvShowId(dir); idShow >= 0)
                           m_database.GetPathsForTvShow(idShow, m_pathsToClean);
                       }
                     }

                     // CPluginDirectory::Exists always says yes, so treat a plugin path as missing
                     if (!countMissing || (!URIUtils::IsPlugin(dir) && CDirectory::Exists(dir)))
                       return;

                     ++missing;
                   }};

            RemoveSubDirectories(m_pathsToScan, directory, f);
            if (missing)
              CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipped {} missing sub directories of {}.",
                        missing, directory);
          }
        }
      }

      if (!bCancelled)
      {
        // An empty set cleans the whole library, which a scan of part of it must not do
        if (m_bClean && !(m_scanSubtree && m_pathsToClean.empty()))
          m_database.CleanDatabase(m_handle, m_pathsToClean, false);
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

      CLog::Log(LOGINFO, "VideoInfoScanner: Finished scan. Scanning for video info took {} ms",
                duration.count());
      ReportSummary();

      // Deliberately after the scan is timed and the library is browsable, so that fetching the
      // art doesn't hold either back
      m_art.FlushDeferred();
    }
    catch (...)
    {
      CLog::Log(LOGERROR, "VideoInfoScanner: Exception while scanning.");
    }

    m_bRunning = false;
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::ScanFinished{}});

    if (m_handle)
      m_handle->MarkFinished();
    m_handle = NULL;
  }

  void CVideoInfoScanner::Start(const std::string& strDirectory, bool scanAll)
  {
    m_scanAll = scanAll;
    m_scanSubtree = !strDirectory.empty();
    m_pathsToScan.clear();
    m_pathsToClean.clear();
    m_recursiveTvListings.clear();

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
        m_pathsToScan.insert(*it);
        std::vector<std::pair<int, std::string>> subpaths;
        m_database.GetSubPaths(*it, subpaths);
        for (std::vector<std::pair<int, std::string>>::iterator it = subpaths.begin(); it < subpaths.end(); ++it)
          m_pathsToScan.insert(it->second);
      }
    }
    m_database.Close();
    m_bClean = m_advancedSettings->m_bVideoLibraryCleanOnUpdate;

    m_bRunning = true;
    Process();
  }

  void CVideoInfoScanner::Stop()
  {
    if (m_bCanInterrupt)
      m_database.Interrupt();

    m_bStop = true;
  }

  std::string CVideoInfoScanner::GetRecursiveTvShowTitle(const std::string& name,
                                                       std::string* year)
  {
    std::string title{name};
    StringUtils::Replace(title, '.', ' ');
    StringUtils::Replace(title, '_', ' ');
    std::string titleAndYear, parsedYear;
    CUtil::CleanString(title, title, titleAndYear, parsedYear, true);
    CRegExp suffix{true, CRegExp::autoUtf8,
                  R"((?:^|[ ._-])(?:s[0-9]{1,3}(?:[ ._-]*e[0-9]+)?|integrale|complete|remaster(?:ed)?)(?:[ ._-]|$))"};
    if (const int offset = suffix.RegFind(title.c_str()); offset > 0)
      title.resize(static_cast<size_t>(offset));
    StringUtils::Trim(title, " ._-");
    StringUtils::RemoveDuplicatedSpacesAndTabs(title);
    if (year)
      *year = parsedYear;
    return title;
  }

  bool CVideoInfoScanner::IsOpticalSeasonFolder(const std::string& name,
                                              const std::string& parentName)
  {
    CRegExp token{true, CRegExp::autoUtf8,
                 R"((?:^|[ ._-])s0*[0-9]{1,3}(?:[ ._-]|$))"};
    const int offset{token.RegFind(name.c_str())};
    if (offset < 0)
      return false;
    const std::string prefix{GetRecursiveTvShowTitle(name.substr(0, offset))};
    return prefix.empty() ||
           StringUtils::EqualsNoCase(prefix, GetRecursiveTvShowTitle(parentName));
  }

  bool CVideoInfoScanner::IsOpticalDiscVolume(const std::string& name,
                                              const std::string& parentName)
  {
    CRegExp disc{
        true, CRegExp::autoUtf8,
        R"((?:[ ._-]*(?:disc|disk|dvd|cd|d)[ ._-]*[0-9]+)(?=$|[ ._-]+(?:multi|complete|integrale|remaster(?:ed)?|blu-?ray|uhd|(?:480|576|720|1080|2160)[pi]|vostfr|subfrench|french|fra|vf(?:f|q)?)(?:[ ._-]|$)))"};
    const int offset{disc.RegFind(name.c_str())};
    if (offset < 0)
      return false;
    const std::string prefix{GetRecursiveTvShowTitle(name.substr(0, offset))};
    return prefix.empty() || StringUtils::EqualsNoCase(prefix, GetRecursiveTvShowTitle(parentName));
  }

  int CVideoInfoScanner::GetExactTvShowId(const std::string& path)
  {
    // GetTvShowId() deliberately looks at ancestors; this is appropriate for
    // episode lookups but unsafe for identifying independently nested shows.
    const int showId = m_database.GetTvShowId(path);
    if (showId < 0)
      return -1;

    std::vector<std::string> showPaths;
    if (!m_database.GetPathsLinkedToTvShow(showId, showPaths))
      return -1;

    return std::ranges::any_of(showPaths, [&path](const std::string& linked)
                               { return URIUtils::PathEquals(linked, path, true); })
               ? showId
               : -1;
  }

  bool CVideoInfoScanner::ListRecursiveTvFolder(const std::string& path, CFileItemList& items)
  {
    std::string key{path};
    URIUtils::AddSlashAtEnd(key);
    if (const auto found = m_recursiveTvListings.find(key); found != m_recursiveTvListings.end())
    {
      items.Copy(*found->second);
      return true;
    }
    if (!CDirectory::GetDirectory(path, items,
                                  CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                                  DIR_FLAG_NO_FILE_DIRS | DIR_FLAG_NO_FILE_INFO))
      return false;

    // Bound look-ahead memory while sharing listings within this scan.
    if (m_recursiveTvListings.size() >= 256)
      m_recursiveTvListings.erase(m_recursiveTvListings.begin());
    auto listing = std::make_shared<CFileItemList>();
    listing->Copy(items);
    m_recursiveTvListings.emplace(std::move(key), std::move(listing));
    return true;
  }

  std::pair<CInfoScanner::ScanComplete, CInfoScanner::ContentFound> CVideoInfoScanner::DoScan(
      const std::string& strDirectory)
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
    m_pathsToScan.erase(strDirectory);

    // load subfolder
    CFileItemList items;
    bool foundDirectly = false;
    bool bSkip = false;
    bool recursiveTvShowRoot = false;

    SScanSettings settings;
    ScraperPtr info =
        m_database.GetScraperForPath(strDirectory, settings, foundDirectly, &m_scraperCache);
    ContentType content = info ? info->Content() : ContentType::NONE;
    const bool recursiveTvShowScan =
        content == ContentType::TVSHOWS && settings.recursive_tvshow_source;

    // Technical optical-disc folders are never TV show roots.
    if (content == ContentType::TVSHOWS &&
        VIDEO::IsInOpticalDiscStructure(strDirectory))
    {
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping optical disc internals '{}'",
                CURL::GetRedacted(strDirectory));
      return std::make_pair(ScanComplete::Completed, ContentFound::None);
    }

    // exclude folders that match our exclude regexps
    const std::vector<std::string>& regexps =
        content == ContentType::TVSHOWS ? m_advancedSettings->m_tvshowExcludeFromScanRegExps
                                        : m_advancedSettings->m_moviesExcludeFromScanRegExps;

    if (CUtil::ExcludeFileOrFolder(strDirectory, regexps, &m_regexpCache))
      return std::make_pair(ScanComplete::Completed, ContentFound::None);

    if (HasNoMedia(strDirectory))
      return std::make_pair(ScanComplete::Completed, ContentFound::None);

    bool ignoreFolder = !m_scanAll && settings.noupdate;
    if (content == ContentType::NONE || ignoreFolder)
      return std::make_pair(ScanComplete::Completed, ContentFound::None);

    // A video extras folder (eg. "Extras", "Bonus Disc") holds no movie of its own. Skip it and
    // anything below it when video extras are ignored.
    // A path with content set on it (a source root) is never skipped.
    if (m_ignoreVideoExtras && content == ContentType::MOVIES && !foundDirectly &&
        IsVideoExtrasFolderName(URIUtils::GetFileOrFolderName(strDirectory)))
    {
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping extras dir '{}'",
                CURL::GetRedacted(strDirectory));
      RemoveSubDirectories(m_pathsToScan, strDirectory, {});
      return std::make_pair(ScanComplete::Completed, ContentFound::None);
    }

    if (URIUtils::IsPlugin(strDirectory) && !CPluginDirectory::IsMediaLibraryScanningAllowed(TranslateContent(content), strDirectory))
    {
      CLog::Log(
          LOGINFO,
          "VideoInfoScanner: Plugin '{}' does not support media library scanning for '{}' content",
          CURL::GetRedacted(strDirectory), content);
      return std::make_pair(ScanComplete::Completed, ContentFound::None);
    }

    std::string hash, dbHash;
    bool listingHash = false; // hash came from GetPathHash over a fetched listing
    if (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS)
    {
      if (m_handle)
      {
        int str = content == ContentType::MOVIES ? 20317 : 20318;
        m_handle->SetTitle(StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(str), info->Name()));
      }

      std::string fastHash;
      if (m_advancedSettings->m_bVideoLibraryUseFastHash && !URIUtils::IsPlugin(strDirectory))
        fastHash = UTILS::GetFastHash(strDirectory, regexps);

      // An extra added beside a disc rip changes neither this folder nor the rip's, so the
      // listing is still needed for the checks made from it
      const bool addExtras{content == ContentType::MOVIES && settings.parent_name &&
                           !m_ignoreVideoExtras};
      if (m_database.GetPathHash(strDirectory, dbHash) && !fastHash.empty() &&
          StringUtils::EqualsNoCase(fastHash, dbHash) && !addExtras)
      { // fast hashes match - no need to process anything
        hash = fastHash;
      }
      else
      { // need to fetch the folder
        CDirectory::GetDirectory(strDirectory, items, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                                 DIR_FLAG_DEFAULTS);
        NoteListed(items);

        // mark subfolders whose stored fast hash matches the listing mtime digest;
        // the disc structure probes in Stack() and the recursion loop (which also
        // drops them from m_pathsToScan) skip marked items. Full listing hashes
        // never match here, so folders containing subfolders are still visited.
        std::vector<CRegExp> stackRegExps{m_advancedSettings->m_folderStackRegExps};
        for (int i = items.Size() - 1; i >= 0; --i)
        {
          if (!items[i]->IsFolder())
            continue;
          // a marked folder-stack member (label like "cd1") stays a folder in
          // Stack() and its stack cannot form; leave such folders unmarked
          std::string label = StringUtils::ToLower(items[i]->GetLabel());
          URIUtils::RemoveSlashAtEnd(label);
          std::string dbh;
          int64_t rawTime = items[i]->GetProperty(DIR_PROPERTY_STAT_MTIME).asInteger(0);
          if (rawTime == 0)
            rawTime = items[i]->GetProperty(DIR_PROPERTY_STAT_CTIME).asInteger(0);
          if (m_advancedSettings->m_bVideoLibraryUseFastHash &&
              std::none_of(stackRegExps.begin(), stackRegExps.end(),
                           [&label](CRegExp& re) { return re.RegFind(label) != -1; }) &&
              m_database.GetPathHash(items[i]->GetPath(), dbh) && !dbh.empty() &&
              StringUtils::EqualsNoCase(rawTime != 0
                                            ? UTILS::GetFastHash(regexps, rawTime)
                                            : UTILS::GetFastHash(items[i]->GetPath(), regexps),
                                        dbh))
            items[i]->SetProperty(PROPERTY_UNCHANGED, true);
          else if (HasNoMedia(items[i]->GetPath()))
            items.Remove(i);
        }
        items.Stack();

        // force sorting consistency to avoid hash mismatch between platforms
        // sort by filename as always present for any files, but keep case sensitivity
        items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);

        // A folder holding a disc rip is listed as its disc only until the folder's own hash is
        // stored, after which it is marked unchanged above and stays a folder. It is hashed as the
        // folder, so that this folder's hash doesn't change between the two.
        CFileItemList hashed;
        for (const auto& item : items)
        {
          std::string discFolder;
          if (!item->IsFolder() && !URIUtils::IsStack(item->GetPath()) &&
              URIUtils::IsOpticalMediaFile(item->GetPath()))
          {
            discFolder = URIUtils::RemoveDiscPath(item->GetPath());
            URIUtils::AddSlashAtEnd(discFolder);
          }
          if (discFolder.empty() || URIUtils::PathEquals(discFolder, strDirectory, true))
          {
            hashed.Add(item);
            continue;
          }
          auto folder{std::make_shared<CFileItem>(*item, discFolder)};
          folder->SetFolder(true);
          hashed.Add(folder);
        }
        hashed.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);

        // check whether to re-use previously computed fast hash
        listingHash = !CanFastHash(hashed, regexps) || fastHash.empty();
        if (listingHash)
          UTILS::GetPathHash(hashed, hash);
        else
          hash = fastHash;
      }

      if (StringUtils::EqualsNoCase(hash, dbHash))
      { // hash matches - skipping
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change{}",
                  CURL::GetRedacted(strDirectory), listingHash ? "" : " (fasthash)");
        bSkip = true;
        ++m_summary.unchangedDirectories;
      }
      else if (hash.empty())
      { // directory empty or non-existent - add to clean list and skip
        CLog::Log(LOGDEBUG,
                  "VideoInfoScanner: Skipping dir '{}' as it's empty or doesn't exist - adding to "
                  "clean list",
                  CURL::GetRedacted(strDirectory));
        if (m_bClean)
          AddPathToClean(strDirectory);
        bSkip = true;
      }
      else if (dbHash.empty())
      { // new folder - scan
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Scanning dir '{}' as not in the database",
                  CURL::GetRedacted(strDirectory));
      }
      else
      { // hash changed - rescan
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Rescanning dir '{}' due to change ({} != {})",
                  CURL::GetRedacted(strDirectory), dbHash, hash);
      }
    }
    else if (content == ContentType::TVSHOWS)
    {
      if (m_handle)
        m_handle->SetTitle(StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20319), info->Name()));

      if (recursiveTvShowScan)
      {
        // Traverse grouping directories through DoScan(), just as we do for movies.
        // Do not expand archives or disc images into virtual folders during TV
        // show discovery; once a show root is identified the existing episode
        // enumerator takes over, including all subdirectories of that show.
        if (!ListRecursiveTvFolder(strDirectory, items))
        {
          CLog::Log(LOGWARNING,
                    "VideoInfoScanner: Cannot list recursive TV folder '{}'; skipping subtree "
                    "and disabling cleanup for this scan",
                    CURL::GetRedacted(strDirectory));
          m_bClean = false;
          RemoveSubDirectories(m_pathsToScan, strDirectory, {});
          return std::make_pair(ScanComplete::Completed, ContentFound::None);
        }

        NoteListed(items);
        items.SetPath(strDirectory);

        // Recognise playable disc entry points using the same native helper as
        // the movie scanner. Do NOT Stack() an intermediate grouping listing:
        // converting child disc folders into file items would prevent DoScan()
        // from descending to the proper TV show directory.
        std::map<std::string, bool> opticalFolders;
        const auto hasOpticalMedia = [&opticalFolders](const CFileItem& folder)
        {
          const auto [entry, inserted] = opticalFolders.try_emplace(folder.GetPath(), false);
          if (inserted)
            entry->second = !VIDEO::UTILS::GetOpticalMediaPath(folder).empty();
          return entry->second;
        };
        const CFileItem currentFolder(strDirectory, true);
        const bool isOpticalDiscRoot = !foundDirectly && hasOpticalMedia(currentFolder);

        // Disc-volume subfolders (Disc 1, DVD 2, etc.) are identified with the
        // existing configurable Kodi folder-stacking expressions. Also accept
        // title-prefixed short volume names such as GAVAN D1 and GAVAN D2.
        // Unlike a generic disc child this associates volumes with their parent
        // show instead of incorrectly classifying a genre folder as a show.
        std::vector<CRegExp> stackRegExps{m_advancedSettings->m_folderStackRegExps};
        const std::string currentName{URIUtils::GetFileOrFolderName(strDirectory)};
        bool hasDiscVolumes = false;
        for (const auto& child : items)
        {
          if (foundDirectly || !child->IsFolder() || child->IsParentFolder() ||
              CUtil::ExcludeFileOrFolder(child->GetPath(), regexps, &m_regexpCache))
            continue;

          const std::string childName{URIUtils::GetFileOrFolderName(child->GetPath())};
          const std::string lowerName{StringUtils::ToLower(childName)};
          // Kodi's folder-stacking patterns capture the show prefix in group
          // 1 and the disc/part number in group 2. An empty group 1 (e.g.
          // "Part 1") identifies a generic volume belonging to this show.
          std::string volumePrefix;
          bool matchesStack = false;
          for (auto& re : stackRegExps)
          {
            if (re.RegFind(lowerName) >= 0 && re.GetSubCount() >= 2)
            {
              volumePrefix = re.GetMatch(1);
              matchesStack = true;
              break;
            }
          }

          // Accept release tags after the volume number while retaining show ownership.
          if (!matchesStack)
          {
            if (!IsOpticalDiscVolume(childName, currentName) || !hasOpticalMedia(*child))
              continue;
            hasDiscVolumes = true;
            break;
          }

          // A grouping directory may contain "Show A DVD 1" and "Show B
          // DVD 1". Only generic volume names or volume names whose captured
          // prefix matches the candidate show may promote it to a show root.
          StringUtils::Trim(volumePrefix, " ._-");
          if ((volumePrefix.empty() ||
               StringUtils::EqualsNoCase(GetRecursiveTvShowTitle(volumePrefix),
                                         GetRecursiveTvShowTitle(currentName))) &&
              hasOpticalMedia(*child))
          {
            hasDiscVolumes = true;
            break;
          }
        }
        items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);

        // Keep optical season evidence available when constructing the show item.
        bool hasOpticalSeasonSubfolders = false;
        if (!foundDirectly)
        {
          // The source root is a collection, not a show. Below the root, the
          // first directory holding actual videos, tvshow.nfo, or an exact
          // previously indexed TV show path becomes the show root.
          // In particular, no season-directory naming convention is required.
          // A random video file is not sufficient evidence of a TV series:
          // folders containing films and OAVs are common inside franchises.
          // Only accept an episode matched by Kodi's existing naming rules.
          // Also detect media belonging to different series in the *same*
          // folder before passing the entire folder to EnumerateSeriesFolder(),
          // which assumes that every episode it receives belongs to one show.
          std::map<std::string, unsigned int> episodeTitleCounts;
          unsigned int numberedEpisodes = 0;
          for (const auto& file : items)
          {
            if (file->IsFolder() || !VIDEO::IsVideo(*file) ||
                URIUtils::HasExtension(file->GetPath(), ".mpls") ||
                (VIDEO::IsInOpticalDiscStructure(file->GetPath()) &&
                 !URIUtils::IsOpticalMediaFile(file->GetPath())) ||
                CUtil::ExcludeFileOrFolder(file->GetPath(), regexps, &m_regexpCache))
              continue;

            EPISODELIST episodes;
            if (!CEpisodeUtils::EnumerateEpisodeItem(file.get(), episodes, &m_regexpCache) ||
                std::ranges::none_of(
                    episodes, [](const auto& episode)
                    {
                      return (episode.iSeason >= 0 && episode.iEpisode >= 0) ||
                             episode.cDate.IsValid() || !episode.strTitle.empty();
                    }))
              continue;
            ++numberedEpisodes;

            // The default by-title expression requires the directory separator.
            // Match against the same complete path as EnumerateEpisodeItem().
            const std::string filePath{file->GetPath()};
            const size_t nameStart{filePath.size() - URIUtils::GetFileName(filePath).size()};
            for (const auto& expression : m_advancedSettings->m_tvshowEnumRegExps)
            {
              const auto regex{KODI::REGEXP::GetRegExp(
                  expression.regexp, &m_regexpCache, true, CRegExp::autoUtf8)};
              if (!regex)
                continue;

              const int offset{regex->RegFind(filePath.c_str())};
              if (offset < 0)
                continue;

              std::string title;
              if (expression.byTitle)
                title = regex->GetMatch(1);
              else if (static_cast<size_t>(offset) > nameStart)
                title = filePath.substr(nameStart, static_cast<size_t>(offset) - nameStart);
              std::string normalizedTitle{StringUtils::ToLower(GetRecursiveTvShowTitle(title))};
              StringUtils::Replace(normalizedTitle, "'", "");
              StringUtils::Replace(normalizedTitle, "’", "");
              if (!normalizedTitle.empty())
                ++episodeTitleCounts[normalizedTitle];
              break;
            }
          }

          // Ignore a single weak numeric-only match in an unnumbered movie
          // directory, unless a user explicitly identifies the series by NFO.
          std::string normalizedFolderTitle{StringUtils::ToLower(
              GetRecursiveTvShowTitle(URIUtils::GetFileOrFolderName(strDirectory)))};
          StringUtils::Replace(normalizedFolderTitle, "'", "");
          StringUtils::Replace(normalizedFolderTitle, "’", "");

          // A single file with a weak numeric match (e.g. a movie named
          // "Dragon Ball GT 100 ans") must not turn an unrelated directory
          // into a series. Single-episode shows require matching filename
          // and folder titles, or explicit metadata.
          const bool hasVideo =
              numberedEpisodes >= 2 ||
              (numberedEpisodes == 1 && episodeTitleCounts.contains(normalizedFolderTitle));
          // Even one episode from each of two different shows is ambiguous.
          // Counting only titles with multiple files would silently merge
          // "Show A S01E01" and "Show B S01E02" into a single TV show.
          const bool hasNfo = CFile::Exists(URIUtils::AddFileToFolder(strDirectory, "tvshow.nfo"));
          const bool isKnownShow = GetExactTvShowId(strDirectory) >= 0;
          const bool hasMixedSeries = episodeTitleCounts.size() > 1 && !hasNfo && !isKnownShow;
          if (hasMixedSeries)
          {
            CLog::Log(LOGERROR,
                      "VideoInfoScanner: Recursive TV folder '{}' contains episodes of {} "
                      "different series. Split them into separate series directories; "
                      "skipping this folder instead of merging episodes.",
                      CURL::GetRedacted(strDirectory), episodeTitleCounts.size());
            // This directory cannot be scanned safely as a single TV show.
            // Continue scanning unrelated folders, but suppress automatic
            // cleanup for this run to preserve any previously indexed entries
            // in the ambiguous subtree until the user reorganizes its files.
            RemoveSubDirectories(m_pathsToScan, strDirectory, {});
            if (m_bClean)
            {
              CLog::Log(LOGWARNING,
                        "VideoInfoScanner: Disabling automatic library cleanup for this "
                        "scan because '{}' contains episodes from multiple series",
                        CURL::GetRedacted(strDirectory));
              m_bClean = false;
            }
            return std::make_pair(ScanComplete::Completed, ContentFound::None);
          }

          // Discover episode-bearing folders from their media upwards rather
          // than assigning the first media-containing *descendant* to a show.
          // This keeps a franchise (Dragon Ball) distinct from sibling shows
          // (Dragon Ball / Dragon Ball Z) and handles one or more season folders
          // beneath a show (Nicky Larson/Saison 1/City Hunter S01E01.mp4).
          struct EpisodeSample
          {
            int season{-1};
            std::string showPrefix;
          };
          const auto sampleFromFiles = [this, &regexps](const CFileItemList& candidates)
              -> std::optional<EpisodeSample>
          {
            for (const auto& file : candidates)
            {
              if (file->IsFolder() || !VIDEO::IsVideo(*file) ||
                  VIDEO::IsInOpticalDiscStructure(file->GetPath()) ||
                  CUtil::ExcludeFileOrFolder(file->GetPath(), regexps, &m_regexpCache))
                continue;

              EPISODELIST episodes;
              if (!CEpisodeUtils::EnumerateEpisodeItem(file.get(), episodes, &m_regexpCache))
                continue;

              const auto episode = std::ranges::find_if(
                  episodes, [](const auto& e)
                  {
                    return (e.iSeason >= 0 && e.iEpisode >= 0) || e.cDate.IsValid() ||
                           !e.strTitle.empty();
                  });
              if (episode == episodes.end())
                continue;

              const std::string filePath{file->GetPath()};
              const size_t nameStart{filePath.size() - URIUtils::GetFileName(filePath).size()};
              for (const auto& expression : m_advancedSettings->m_tvshowEnumRegExps)
              {
                const auto regex{KODI::REGEXP::GetRegExp(
                    expression.regexp, &m_regexpCache, true, CRegExp::autoUtf8)};
                if (!regex)
                  continue;
                const int offset{regex->RegFind(filePath.c_str())};
                if (offset < 0)
                  continue;
                std::string prefix;
                if (expression.byTitle)
                  prefix = regex->GetMatch(1);
                else if (static_cast<size_t>(offset) >= nameStart)
                  prefix = filePath.substr(nameStart, static_cast<size_t>(offset) - nameStart);
                StringUtils::Trim(prefix, " ._-");
                return EpisodeSample{episode->iSeason, std::move(prefix)};
              }
            }
            return std::nullopt;
          };

          // Inspect direct children and one more level for their episode
          // evidence. A sibling series may store all videos under "Saison 1",
          // while a season folder itself directly contains its video files.
          bool hasSeasonSubfolders = false;
          unsigned int independentShowChildren = 0;
          std::string currentYear;
          const std::string currentTitle{GetRecursiveTvShowTitle(currentName, &currentYear)};
          std::set<std::string> seasonPackYears;
          if (!hasVideo && !isOpticalDiscRoot && !hasDiscVolumes && !hasNfo)
          {
            for (const auto& child : items)
            {
              if (!child->IsFolder() || child->IsParentFolder() ||
                  HasNoMedia(child->GetPath()) ||
                  CUtil::ExcludeFileOrFolder(child->GetPath(), regexps, &m_regexpCache) ||
                  VIDEO::IsInOpticalDiscStructure(child->GetPath()))
                continue;

              CFileItemList childItems;
              if (!ListRecursiveTvFolder(child->GetPath(), childItems))
              {
                CLog::Log(LOGWARNING,
                          "VideoInfoScanner: Cannot inspect TV folder '{}'; skipping subtree "
                          "and disabling cleanup for this scan",
                          CURL::GetRedacted(child->GetPath()));
                m_bClean = false;
                std::string failedPath{child->GetPath()};
                URIUtils::AddSlashAtEnd(failedPath);
                RemoveSubDirectories(m_pathsToScan, failedPath, {});
                continue;
              }

              const auto sample{sampleFromFiles(childItems)};
              const std::string childName{URIUtils::GetFileOrFolderName(child->GetPath())};
              std::string childYear;
              const std::string childTitle{GetRecursiveTvShowTitle(childName, &childYear)};
              // A season pack may include a year omitted by the show folder.
              const bool seasonPack = IsOpticalSeasonFolder(childName, currentName);
              const bool seasonPackWithYear =
                  seasonPack && currentYear.empty() && !childYear.empty();
              const bool sameTitle = StringUtils::EqualsNoCase(childTitle, currentTitle);
              const bool sameTitleOtherYear = sameTitle && !childYear.empty() &&
                                              childYear != currentYear && !seasonPackWithYear;
              const bool namedAfterItsShow =
                  sample && !sample->showPrefix.empty() && !seasonPack && !sameTitle &&
                  StringUtils::EqualsNoCase(childTitle,
                                            GetRecursiveTvShowTitle(sample->showPrefix));
              const bool matchesParentShow =
                  sample && !sample->showPrefix.empty() && !sameTitleOtherYear &&
                  !namedAfterItsShow && !StringUtils::EqualsNoCase(childName, currentName) &&
                  StringUtils::EqualsNoCase(GetRecursiveTvShowTitle(sample->showPrefix),
                                            currentTitle);
              if (sample && !sameTitleOtherYear && !namedAfterItsShow &&
                  (IsLikelySeasonFolder(child->GetPath(), sample->season, sample->showPrefix) ||
                   matchesParentShow))
              {
                hasSeasonSubfolders = true;
                if (seasonPackWithYear)
                  seasonPackYears.insert(childYear);
                continue;
              }

              // A season can contain optical disc volumes rather than
              // individual episode files. For instance:
              // FRIENDS/FRIENDS_S1_COMPLETE_UHD/FRIENDS_S1_D1/BDMV/index.bdmv.
              // Kodi's normal episode regexps cannot identify a season folder
              // solely by scanning BDMV entry points, so use the language-
              // independent "S1" / "S01" token as a hint for this case only.
              // It is not a requirement for ordinary video episode folders.
              if (seasonPack && !sameTitleOtherYear)
              {
                if (std::ranges::any_of(childItems, [&hasOpticalMedia](const auto& volume)
                    { return volume->IsFolder() && !volume->IsParentFolder() &&
                             hasOpticalMedia(*volume); }))
                {
                  hasSeasonSubfolders = true;
                  hasOpticalSeasonSubfolders = true;
                  if (seasonPackWithYear)
                    seasonPackYears.insert(childYear);
                  CLog::Log(LOGDEBUG,
                            "VideoInfoScanner: Nested optical-disc season '{}' belongs to '{}'",
                            CURL::GetRedacted(child->GetPath()),
                            CURL::GetRedacted(strDirectory));
                  continue;
                }
              }

              // The child contains its own show media, or is a show with its
              // own season folders. In either case it is not a season folder
              // of the current directory.
              bool childIsShow = sample.has_value() || hasOpticalMedia(*child);
              for (const auto& grandchild : childItems)
              {
                if (childIsShow)
                  break;
                if (!grandchild->IsFolder() || grandchild->IsParentFolder() ||
                    HasNoMedia(grandchild->GetPath()) ||
                    CUtil::ExcludeFileOrFolder(grandchild->GetPath(), regexps, &m_regexpCache) ||
                    VIDEO::IsInOpticalDiscStructure(grandchild->GetPath()))
                  continue;

                if (hasOpticalMedia(*grandchild))
                {
                  childIsShow = true;
                  break;
                }
                CFileItemList grandchildren;
                if (!ListRecursiveTvFolder(grandchild->GetPath(), grandchildren))
                {
                  CLog::Log(LOGWARNING,
                            "VideoInfoScanner: Cannot inspect TV subfolder '{}'; skipping "
                            "subtree and disabling cleanup for this scan",
                            CURL::GetRedacted(grandchild->GetPath()));
                  m_bClean = false;
                  std::string failedPath{grandchild->GetPath()};
                  URIUtils::AddSlashAtEnd(failedPath);
                  RemoveSubDirectories(m_pathsToScan, failedPath, {});
                  continue;
                }
                if (sampleFromFiles(grandchildren))
                {
                  childIsShow = true;
                  break;
                }
              }

              if (childIsShow)
                ++independentShowChildren;
            }
          }

          // Independent show folders remain distinct even if their titles match.
          const bool isFranchiseGrouping =
              independentShowChildren >= 2 || seasonPackYears.size() > 1;
          if (isFranchiseGrouping)
            CLog::Log(LOGDEBUG,
                      "VideoInfoScanner: '{}' contains independent TV show folders or season packs "
                      "with different years",
                      CURL::GetRedacted(strDirectory));

          // Optical discs count as media even without an MKV/MP4 file.
          recursiveTvShowRoot =
              !isFranchiseGrouping &&
              (hasVideo || isOpticalDiscRoot || hasDiscVolumes || hasNfo || isKnownShow ||
               (hasSeasonSubfolders && independentShowChildren == 0));
        }

        if (recursiveTvShowRoot)
        {
          // The episode enumerator owns the entire show subtree.
          RemoveSubDirectories(m_pathsToScan, strDirectory, {});
          // A TV show is handled as a *single folder item*. Kodi already
          // descends recursively inside it to enumerate episodes, even when
          // episodes live both in this folder and in nested season folders.
          items.Clear();
          CFileItemPtr show(new CFileItem(URIUtils::GetFileName(strDirectory)));
          show->SetPath(strDirectory);
          show->SetFolder(true);
          show->SetProperty("recursive_tvshow_discovery", true);
          // The series can be identified by its discs even when it has no
          // episode-labelled files yet. Keep its metadata without inventing
          // episode-to-playlist associations.
          if (isOpticalDiscRoot || hasDiscVolumes || hasOpticalSeasonSubfolders)
            show->SetProperty("recursive_tvshow_optical", true);
          items.Add(show);
          items.SetPath(URIUtils::GetParentPath(strDirectory));
          CLog::Log(LOGDEBUG, "VideoInfoScanner: Found recursive TV show '{}'",
                    CURL::GetRedacted(strDirectory));
        }
        else
        {
          // Grouping directory: do not scrape its name or add any media here.
          // Its subdirectories are handled by the same DoScan() recursion
          // used by movies, subject to the source's remaining depth.
          bSkip = true;
        }
      }
      else if (foundDirectly && !settings.parent_name_root)
      {
        if (!CDirectory::GetDirectory(strDirectory, items,
                                      CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
                                      DIR_FLAG_DEFAULTS))
        {
          CLog::Log(LOGWARNING, "VideoInfoScanner: Unable to list TV source '{}'",
                    CURL::GetRedacted(strDirectory));
          return std::make_pair(ScanComplete::Completed, ContentFound::None);
        }
        NoteListed(items);
        items.SetPath(strDirectory);

        // force sorting consistency to avoid hash mismatch between platforms
        // sort by filename as always present for any files, but keep case sensitivity
        items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);
        UTILS::GetPathHash(items, hash);
        bSkip = true;
        if (!m_database.GetPathHash(strDirectory, dbHash) ||
            !StringUtils::EqualsNoCase(dbHash, hash))
          bSkip = false;
        else
          items.Clear();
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
    // its name. Done after hashing so that the stored hash still describes the whole listing.
    if (m_ignoreVideoExtras && content == ContentType::MOVIES)
    {
      for (int i = items.Size() - 1; i >= 0; --i)
      {
        const std::string extrasFolder{GetExtrasFolder(strDirectory, items[i]->GetPath())};
        if (extrasFolder.empty())
          continue;

        // Leave a folder with content set on it (a source root) alone
        SScanSettings extrasSettings;
        bool extrasFoundDirectly{false};
        if (m_database.GetScraperForPath(extrasFolder, extrasSettings, extrasFoundDirectly,
                                         &m_scraperCache) &&
            extrasFoundDirectly)
          continue;

        CLog::Log(LOGDEBUG, "VideoInfoScanner: Ignoring extras item '{}'",
                  CURL::GetRedacted(items[i]->GetPath()));
        RemoveSubDirectories(m_pathsToScan, extrasFolder, {});
        items.Remove(i);
      }
    }

    // Video extras folders whose movie is found once this listing has been scanned. Stack() lists
    // an extras folder holding a disc structure as the disc's file, which is taken out here rather
    // than scraped as a movie.
    std::vector<std::string> extrasFolders;
    // Whether an unchanged listing has extras folders, which may have changed below their own folder
    bool skippedExtras{false};
    // As Process() does for the folders a scan leaves
    const auto removeExtrasFolder{
        [this](const std::string& folder)
        {
          RemoveSubDirectories(m_pathsToScan, folder,
                               [this](const std::string& dir)
                               {
                                 if (m_bClean)
                                   m_pathsToClean.insert(m_database.GetPathId(dir));
                               });
        }};
    if (!m_ignoreVideoExtras && content == ContentType::MOVIES && settings.parent_name)
    {
      for (int i = items.Size() - 1; i >= 0; --i)
      {
        if (items[i]->IsFolder())
          continue;

        const std::string extrasFolder{GetExtrasFolder(strDirectory, items[i]->GetPath())};
        if (extrasFolder.empty())
          continue;

        SScanSettings extrasSettings;
        bool extrasFoundDirectly{false};
        if (m_database.GetScraperForPath(extrasFolder, extrasSettings, extrasFoundDirectly,
                                         &m_scraperCache) &&
            extrasFoundDirectly)
          continue;

        removeExtrasFolder(extrasFolder);
        if (!bSkip)
          extrasFolders.emplace_back(extrasFolder);
        else
          skippedExtras = true;
        items.Remove(i);
      }
    }

    bool foundSomething = false;
    // The directory's hash stands for its own items and the archives in it, so it isn't stored
    // where a lookup failed in either, and the next scan tries them again
    bool lookupFailed{false};
    if (!bSkip)
    {
      // parent_name_root, passed as bDirNames below, is false for a source's own root even when
      // folder names are used
      m_useFolderNames = settings.parent_name || recursiveTvShowRoot;

      const unsigned int failedLookups{m_failedLookups};
      foundSomething = RetrieveVideoInfo(items, settings.parent_name_root || recursiveTvShowRoot,
                                         content, true, nullptr, true, nullptr,
                                         recursiveTvShowScan);
      lookupFailed = m_failedLookups != failedLookups;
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
        // an all-folder listing has nothing to directly import, so foundSomething
        // is false here even when nothing changed; store the hash or GetPathHash
        // output never matches dbHash and every scan repeats the full rescan.
        // Only store a listing-hash, as an mtime-hash would match the fasthash
        // gate before the listing is fetched, hiding content that never imported.
        if ((content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS) &&
            listingHash && !URIUtils::IsArchive(CURL(strDirectory)) &&
            std::all_of(items.begin(), items.end(),
                        [](const auto& item) { return item->IsFolder(); }))
          m_database.SetPathHash(strDirectory, hash);
        if (m_bClean)
          AddPathToClean(strDirectory);
        CLog::Log(LOGDEBUG, "VideoInfoScanner: No (new) information was found in dir {}",
                  CURL::GetRedacted(strDirectory));
      }
    }
    else if (!StringUtils::EqualsNoCase(hash, dbHash) &&
             (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS))
    {
      // update the hash either way - we may have changed the hash to a fast version
      if (!URIUtils::IsArchive(CURL(strDirectory)))
        m_database.SetPathHash(strDirectory, hash);
    }

    if (m_handle)
      OnDirectoryScanned(strDirectory);

    // The folders the library knows have an extras folder, looked up once rather than per folder
    // or disc
    std::set<std::string> foldersWithExtras;
    if (content == ContentType::MOVIES && settings.parent_name && !m_ignoreVideoExtras &&
        std::ranges::any_of(items,
                            [](const auto& item)
                            {
                              return item->GetProperty(PROPERTY_UNCHANGED).asBoolean() ||
                                     (!item->IsFolder() && !URIUtils::IsStack(item->GetPath()) &&
                                      URIUtils::IsOpticalMediaFile(item->GetPath()));
                            }))
    {
      for (const std::string& path :
           CVideoInfoScannerExtras::GetKnownFolders(m_database, strDirectory))
      {
        if (IsVideoExtrasFolderName(URIUtils::GetFileOrFolderName(path)))
          foldersWithExtras.insert(URIUtils::GetParentPath(path));
      }
    }

    bool foundSomethingInArchive = false;
    for (int i = 0; i < items.Size(); ++i)
    {
      CFileItemPtr pItem = items[i];

      if (m_bStop)
        break;

      // add video extras to library. An extras folder holds no movie of its own, so it is never
      // scanned for one.
      bool addAsExtras{content == ContentType::MOVIES && settings.parent_name &&
                       !m_ignoreVideoExtras && IsVideoExtrasFolder(*pItem)};
      if (addAsExtras)
      {
        SScanSettings extrasSettings;
        bool extrasFoundDirectly{false};
        m_database.GetScraperForPath(pItem->GetPath(), extrasSettings, extrasFoundDirectly,
                                     &m_scraperCache);
        addAsExtras = !extrasFoundDirectly;
      }
      if (addAsExtras)
      {
        removeExtrasFolder(pItem->GetPath());
        // Added once the folders beside it (eg. Disc 1, Disc 2) are scanned, to the one movie there
        if (!bSkip)
          extrasFolders.emplace_back(pItem->GetPath());
        else
          skippedExtras = true;

        // no further processing required
        continue;
      }

      // Disc rips are anchored in files/path several ways: BD subfolder rips
      // under the raw BDMV/ row (older imports or failed playlist detection)
      // or under a bluray:// playlist row (current imports); DVD rips under
      // VIDEO_TS/; flat rips with the structure file directly in the movie
      // folder. In every form the movie folder itself, the item the scanner
      // lists, has no hashed row, so each parent rescan re-imports the movie
      // from NFO. Store its fast hash here; GetMovieId resolves all anchor
      // forms. ISOs hash normally as plain files and never reach this block.
      if (content == ContentType::MOVIES && !URIUtils::IsPlugin(strDirectory) &&
          !pItem->IsFolder() && !URIUtils::IsStack(pItem->GetPath()) &&
          URIUtils::IsOpticalMediaFile(pItem->GetPath()))
      {
        std::string discFolder = URIUtils::RemoveDiscPath(pItem->GetPath());
        URIUtils::AddSlashAtEnd(discFolder);
        if (!URIUtils::PathEquals(discFolder, strDirectory, true))
        {
          std::string fh;
          if (m_advancedSettings->m_bVideoLibraryUseFastHash)
          {
            int64_t rawTime = pItem->GetProperty(DIR_PROPERTY_STAT_MTIME).asInteger(0);
            if (rawTime == 0)
              rawTime = pItem->GetProperty(DIR_PROPERTY_STAT_CTIME).asInteger(0);
            fh = rawTime != 0 ? UTILS::GetFastHash(regexps, rawTime)
                              : UTILS::GetFastHash(discFolder, regexps);
          }
          std::string dbh;
          const bool unchanged{!fh.empty() && m_database.GetPathHash(discFolder, dbh) &&
                               StringUtils::EqualsNoCase(fh, dbh)};

          // An extra deleted beside the disc changes its extras folder, or the disc's folder
          if (settings.parent_name && !m_ignoreVideoExtras &&
              (((!unchanged || foldersWithExtras.contains(discFolder)) &&
                m_extras.AddVideoExtrasBesideDisc(discFolder, !unchanged)) ||
               !unchanged) &&
              m_bClean)
            AddPathToClean(discFolder);

          if (!fh.empty() && !unchanged && m_database.HasMovieInfo(pItem->GetDynPath()))
            m_database.SetPathHash(discFolder, fh);
        }
      }

      // The movie scanner already recurses into folders using DoScan().
      // Reuse that traversal for recursive TV collection/grouping directories;
      // stop at a detected TV show because EnumerateSeriesFolder() handles
      // recursion inside the show itself.
      if ((content != ContentType::TVSHOWS ||
           (recursiveTvShowScan && !recursiveTvShowRoot)) &&
          settings.recurse > 0 && pItem->IsFolder() && !pItem->IsParentFolder() &&
          !PLAYLIST::IsPlayList(*pItem))
      {
        if (recursiveTvShowScan)
        {
          if (VIDEO::IsInOpticalDiscStructure(pItem->GetPath()) ||
              URIUtils::IsArchive(pItem->GetPath()) ||
              URIUtils::IsArchive(CURL(pItem->GetPath())) ||
              URIUtils::IsDiscImage(pItem->GetPath()) ||
              URIUtils::IsOpticalMediaFile(pItem->GetPath()))
          {
            CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping TV disc/archive internals '{}'",
                      CURL::GetRedacted(pItem->GetPath()));
            continue;
          }
        }
        if (pItem->GetProperty(PROPERTY_UNCHANGED).asBoolean())
        {
          CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change (fasthash)",
                    CURL::GetRedacted(pItem->GetPath()));
          m_pathsToScan.erase(pItem->GetPath());
          ++m_summary.unchangedDirectories;

          // An unchanged folder is not listed, so its extras folders are looked at here
          if (foldersWithExtras.contains(pItem->GetPath()) &&
              m_extras.AddVideoExtrasBesideDisc(pItem->GetPath(), false) && m_bClean)
            AddPathToClean(pItem->GetPath());
          continue;
        }
        const unsigned int failedLookups{m_failedLookups};
        if (const auto [scanComplete, foundContentOnRecursion] = DoScan(pItem->GetPath());
            scanComplete == ScanComplete::Stopped)
        {
          m_bStop = true;
        }
        // If this subdirectory is an archive and content was found inside it,
        // store the hash for the physical parent directory instead of the archive (eg. rar://) path.
        // This ensures change detection works correctly on the real filesystem path.
        else if (!foundSomething && !m_bStop &&
                 foundContentOnRecursion == ContentFound::NewContentFound &&
                 (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS) &&
                 URIUtils::IsArchive(CURL(pItem->GetPath())))
        {
          foundSomethingInArchive = true;
        }
        if (URIUtils::IsArchive(CURL(pItem->GetPath())) && m_failedLookups != failedLookups)
          lookupFailed = true;
      }
    }

    for (const std::string& extrasFolder : extrasFolders)
    {
      if (m_bStop)
        break;

      const int dbId{m_database.GetMovieIdInFolder(strDirectory, extrasFolder)};
      if (dbId < 0)
      {
        CLog::Log(LOGDEBUG, "VideoInfoScanner: No single movie found for video extras {}",
                  CURL::GetRedacted(extrasFolder));
        continue;
      }

      m_extras.AddVideoExtras(dbId, extrasFolder);
      m_extras.SetVideoExtrasHash(extrasFolder);
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Finished adding video extras from dir {}",
                CURL::GetRedacted(extrasFolder));
    }

    if (skippedExtras && m_extras.AddVideoExtrasBesideDisc(strDirectory, false) && m_bClean)
      AddPathToClean(strDirectory);

    // Content found directly or in an archive subfolder is recorded by the hash of the physical
    // directory, rather than of the archive's (eg. rar://) virtual path, once every lookup of it
    // has been made
    if (!bSkip && !m_bStop && !lookupFailed && (foundSomething || foundSomethingInArchive) &&
        (content == ContentType::MOVIES || content == ContentType::MUSICVIDEOS) &&
        !URIUtils::IsArchive(CURL(strDirectory)))
    {
      m_database.SetPathHash(strDirectory, hash);
      if (foundSomethingInArchive)
        CLog::LogF(LOGDEBUG,
                   "Stored hash for physical dir '{}' after finding content in "
                   "archive subfolder",
                   CURL::GetRedacted(strDirectory));
    }

    return std::make_pair(m_bStop ? ScanComplete::Stopped : ScanComplete::Completed,
                          foundSomething || foundSomethingInArchive ? ContentFound::NewContentFound
                                                                    : ContentFound::None);
  }

  bool CVideoInfoScanner::UpdateSetInTag(CVideoInfoTag& tag)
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
    const auto isWanted = [addAll, exactName, &movieSetArtTypes](const std::string& artType) {
      return addAll ||
             CVideoThumbLoader::IsArtTypeInWhitelist(artType, movieSetArtTypes, exactName);
    };

    const std::string movieSetInfoPath{GetMovieSetInfoFolder(tag.m_set.GetTitle())};
    if (!movieSetInfoPath.empty())
    {
      // Look for set.nfo
      if (const std::unique_ptr setLoader{
              CSetInfoTagLoaderFactory::CreateLoader(tag.m_set.GetTitle())};
          setLoader)
      {
        CSetInfoTag setTag;
        InfoType result{setLoader->Load(setTag, false)};
        if (result != InfoType::NONE && !setTag.IsEmpty())
        {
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
                                            CGUIDialogProgress* pDlgProgress,
                                            bool recursiveTvShowScan)
  {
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

    bool FoundSomeInfo = false;
    std::vector<int> seenPaths;
    seenPaths.reserve(items.Size());
    for (int i = 0; i < items.Size(); ++i)
    {
      CFileItemPtr pItem = items[i];

      // Allow playable optical entry points, not technical disc internals.
      if (content == ContentType::TVSHOWS &&
          VIDEO::IsInOpticalDiscStructure(pItem->GetPath()) &&
          (pItem->IsFolder() ||
           (!URIUtils::IsOpticalMediaFile(pItem->GetPath()) &&
            !URIUtils::IsBlurayPath(pItem->GetPath()))))
        continue;

      if (pItem->IsFolder() && pItem->GetProperty(PROPERTY_UNCHANGED).asBoolean())
        continue;

      // we do this since we may have a override per dir
      ScraperPtr info2 = m_database.GetScraperForPath(
          pItem->IsFolder() ? pItem->GetPath() : items.GetPath(), &m_scraperCache);
      if (!info2) // skip
        continue;

      // Discard all .nomedia folders
      if (pItem->IsFolder() && HasNoMedia(pItem->GetPath()))
        continue;

      // Discard all exclude files defined by regExExclude
      if (CUtil::ExcludeFileOrFolder(pItem->GetPath(),
                                     (content == ContentType::TVSHOWS)
                                         ? m_advancedSettings->m_tvshowExcludeFromScanRegExps
                                         : m_advancedSettings->m_moviesExcludeFromScanRegExps,
                                     &m_regexpCache))
        continue;

      if (info2->Content() == ContentType::MOVIES || info2->Content() == ContentType::MUSICVIDEOS)
      {
        if (m_handle)
          m_handle->SetPercentage(i*100.f/items.Size());
      }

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
      InfoRet ret = InfoRet::CANCELLED;
      if (info2->Content() == ContentType::TVSHOWS)
      {
        // Only delete a record created during this attempt. An unknown path can
        // reuse an existing metadata-only show via GetMatchingTvShow().
        pItem->ClearProperty("recursive_tvshow_created_new");
        ret = RetrieveInfoForTvShow(pItem.get(), bDirNames, info2, useLocal, pURL, fetchEpisodes,
                                    pDlgProgress);
        if (ret == InfoRet::ADDED && pItem->IsFolder() &&
            pItem->GetProperty("recursive_tvshow_created_new").asBoolean() &&
            !pItem->GetProperty("recursive_tvshow_optical").asBoolean())
        {
          const int discoveredShow = GetExactTvShowId(pItem->GetPath());
          EpisodeFileMap importedEpisodes;
          if (discoveredShow >= 0 && m_database.GetEpisodeMap(discoveredShow, importedEpisodes) &&
              importedEpisodes.empty())
          {
            m_database.DeleteTvShow(discoveredShow);
            m_database.SetPathHash(pItem->GetPath(), "");
            CLog::Log(LOGDEBUG,
                      "VideoInfoScanner: No episodes imported for '{}'; discarding new show",
                      CURL::GetRedacted(pItem->GetPath()));
            if (ret == InfoRet::ADDED)
              ret = InfoRet::NOT_NEEDED;
          }
        }
      }
      else if (info2->Content() == ContentType::MOVIES)
      {
        knownMovie = m_database.HasMovieInfo(pItem->GetDynPath());
        ret = RetrieveInfoForMovie(pItem.get(), bDirNames, info2, useLocal, pURL, pDlgProgress);
      }
      else if (info2->Content() == ContentType::MUSICVIDEOS)
        ret = RetrieveInfoForMusicVideo(pItem.get(), bDirNames, info2, useLocal, pURL, pDlgProgress);
      else
      {
        CLog::Log(LOGERROR, "VideoInfoScanner: Unknown content type {} ({})", info2->Content(),
                  CURL::GetRedacted(pItem->GetPath()));
        FoundSomeInfo = false;
        break;
      }
      if (ret == InfoRet::CANCELLED || ret == InfoRet::INFO_ERROR)
      {
        CLog::Log(LOGWARNING,
                  "VideoInfoScanner: Error {} occurred while retrieving"
                  "information for {}.",
                  static_cast<int>(ret), CURL::GetRedacted(pItem->GetPath()));
        if (ret == InfoRet::CANCELLED)
        {
          FoundSomeInfo = false;
          break;
        }
        // The other items are still added, and the directory is tried again by the next scan
        ++m_failedLookups;
        NotAdded(type, pItem->GetPath(), true);
      }
      else if (ret == InfoRet::ADDED || ret == InfoRet::HAVE_ALREADY)
      {
        FoundSomeInfo = true;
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
        if (info2->Content() == ContentType::MOVIES && !m_ignoreVideoExtras &&
            !m_deferMovieExtras && !knownMovie)
          m_extras.AddMovieDiscExtras(*pItem);
      }
      else if (ret == InfoRet::NOT_FOUND)
      {
        CLog::Log(LOGWARNING,
                  "No information found for item '{}', it won't be added to the library.",
                  CURL::GetRedacted(pItem->GetPath()));

        // Nothing found by a lookup that failed isn't the same as nothing to find
        NotAdded(type, pItem->GetPath(), m_failedLookups != failedLookups);
      }

      pURL = NULL;

      // Keep track of directories we've seen
      if (m_bClean && pItem->IsFolder())
        seenPaths.push_back(m_database.GetPathId(pItem->GetPath()));
    }

    // Recursive source scans contain show roots at different depths. The list
    // of subpaths also includes season directories and category folders, which
    // are not missing TV shows; let the regular database clean handle removals.
    if (content == ContentType::TVSHOWS && !recursiveTvShowScan && !seenPaths.empty())
    {
      std::vector<std::pair<int, std::string>> libPaths;
      m_database.GetSubPaths(items.GetPath(), libPaths);
      for (std::vector<std::pair<int, std::string> >::iterator i = libPaths.begin(); i < libPaths.end(); ++i)
      {
        if (find(seenPaths.begin(), seenPaths.end(), i->first) == seenPaths.end())
          m_pathsToClean.insert(i->first);
      }
    }
    if(pDlgProgress)
      pDlgProgress->ShowProgressBar(false);

    m_database.Close();
    return FoundSomeInfo;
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
                                                                 CGUIDialogProgress* pDlgProgress)
  {
    const bool isSeason =
        pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::SEASON;

    int idTvShow = -1;
    std::string strPath = pItem->GetPath();

    // Refreshes recover the source opt-in when the item has no discovery property.
    if (pItem->IsFolder() && !isSeason && !pItem->IsPlugin() &&
        !pItem->GetProperty("recursive_tvshow_discovery").asBoolean())
    {
      SScanSettings scanSettings;
      bool foundDirectly = false;
      const ScraperPtr sourceScraper =
          m_database.GetScraperForPath(strPath, scanSettings, foundDirectly, &m_scraperCache);
      if (sourceScraper && sourceScraper->Content() == ContentType::TVSHOWS &&
          !foundDirectly && scanSettings.recursive_tvshow_source)
        pItem->SetProperty("recursive_tvshow_discovery", true);
    }

    if (pItem->IsFolder())
    {
      idTvShow = pItem->GetProperty("recursive_tvshow_discovery").asBoolean()
                     ? GetExactTvShowId(strPath)
                     : m_database.GetTvShowId(strPath);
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

    // If we only want to refresh show details (and not the episodes), the
    // episode-folder hash comparison below is irrelevant: it exists purely to decide
    // whether episodes need to be re-scanned.
    const bool refreshShowInfoOnly =
        idTvShow > -1 && pItem->IsFolder() && !isSeason && !fetchEpisodes;

    // Enumerate episodes here as this compares hashes of folders containing episodes from this show
    //  and we want to do this before processing nfo files
    EPISODELIST files;
    if (!refreshShowInfoOnly)
    {
      const auto epResult = EnumerateSeriesFolder(pItem, files);
      if (epResult == EpisodeResult::NOT_CHANGED)
        return InfoRet::HAVE_ALREADY;
      if (epResult == EpisodeResult::NO_MEDIA)
        return InfoRet::NOT_NEEDED;
      const bool opticalDiscovery =
          pItem->IsFolder() &&
          pItem->GetProperty("recursive_tvshow_optical").asBoolean();
      // An optical-only series is a real show even though a disc/volume name
      // (FRIENDS_S1_D1) cannot identify its individual episodes. Allow metadata
      // import; do not infer episode numbers from the disc number.
      if (epResult == EpisodeResult::NO_EPISODES && !opticalDiscovery)
        return InfoRet::NOT_NEEDED;
      if (opticalDiscovery &&
          (epResult == EpisodeResult::NO_FILES || epResult == EpisodeResult::NO_EPISODES))
        CLog::Log(LOGINFO,
                  "VideoInfoScanner: Recognised optical TV show '{}' without numbered episodes; "
                  "retaining series metadata (disc-to-episode mapping requires metadata)",
                  CURL::GetRedacted(pItem->GetPath()));
      // Normal Kodi sources permit metadata-only TV shows. Avoid introducing
      // phantom empty shows from newly discovered recursive directories.
      if (epResult == EpisodeResult::NO_FILES && idTvShow < 0 &&
          pItem->GetProperty("recursive_tvshow_discovery").asBoolean() &&
          !opticalDiscovery && pItem->IsFolder())
      {
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Ignoring empty recursively discovered TV folder '{}'",
                  CURL::GetRedacted(pItem->GetPath()));
        return InfoRet::NOT_NEEDED;
      }
      if (isSeason && idTvShow < 0)
        return InfoRet::NOT_NEEDED;
    }

    // An episode whose lookup failed leaves the folder unhashed, so the next scan tries it again
    const auto setFolderHash = [this, pItem, failedLookups = m_failedLookups]
    {
      if (pItem->IsFolder() && m_failedLookups == failedLookups)
        m_database.SetPathHash(pItem->GetPath(), pItem->GetProperty("hash").asString());
    };

    if (ProgressCancelled(pDlgProgress, pItem->IsFolder() ? 20353 : 20361,
                          pItem->IsFolder() ? pItem->GetVideoInfoTag()->m_strShowTitle
                                            : pItem->GetVideoInfoTag()->m_strTitle))
      return InfoRet::CANCELLED;

    if (m_handle)
      m_handle->SetText(pItem->GetMovieName(bDirNames));

    InfoType result = InfoType::NONE;
    CScraperUrl scrUrl;
    // handle .nfo files
    std::unique_ptr<IVideoInfoTagLoader> loader;
    if (useLocal)
      std::tie(result, loader) = ReadInfoTag(*pItem, info2, bDirNames, true);

    if (result == InfoType::FULL && (idTvShow < 0 || refreshShowInfoOnly))
    {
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
    if (result == InfoType::URL || result == InfoType::COMBINED)
    {
      scrUrl = loader->ScraperUrl();
      pURL = &scrUrl;
    }

    // Process episodes added later after nfo is scanned in case there is an episode group and parsing url
    if (idTvShow > -1 && (fetchEpisodes || !pItem->IsFolder()))
    {
      const InfoRet ret = files.empty() ? InfoRet::NOT_NEEDED
                                        : RetrieveInfoForEpisodes(pItem, idTvShow, files, info2,
                                                                  useLocal, pDlgProgress);
      if (ret == InfoRet::ADDED || ret == InfoRet::NOT_NEEDED)
        setFolderHash();
      return ret;
    }

    CScraperUrl url;
    int retVal = 0;
    std::string movieTitle = pItem->GetMovieName(bDirNames);
    int movieYear = -1; // hint that movie title was not found
    if (result == InfoType::TITLE)
    {
      CVideoInfoTag* tag = pItem->GetVideoInfoTag();
      movieTitle = tag->GetTitle();
      movieYear = tag->GetYear(); // movieYear is expected to be >= 0
    }

    std::string identifierType;
    std::string identifier;
    long lResult = -1;
    ADDON::CScraper::UniqueIDs uniqueIDs;
    // The ids a refresh looks the show up by are those it has, which an identifier in its name
    // may contradict, and are those its details were already read by
    if (!m_uniqueIDs.empty() && !(pURL && pURL->HasUrls()))
      uniqueIDs = m_uniqueIDs;
    else if (CFilenameAttributes(movieTitle, &m_regexpCache)
                 .GetIdentifier(identifierType, identifier))
      uniqueIDs = {{identifierType, identifier}};
    if (!uniqueIDs.empty())
    {
      if (GetDetails(pItem, uniqueIDs, url, info2,
                     (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                    : nullptr,
                     pDlgProgress))
      {
        if ((lResult = AddVideo(pItem, info2, false, useLocal)) < 0)
          return InfoRet::INFO_ERROR;

        if (fetchEpisodes && !files.empty())
        {
          const InfoRet ret =
              RetrieveInfoForEpisodes(pItem, lResult, files, info2, useLocal, pDlgProgress, true);
          if (ret == InfoRet::ADDED)
          {
            setFolderHash();
            return InfoRet::ADDED;
          }
        }
        else if (files.empty())
        {
          setFolderHash();
        }
        return InfoRet::ADDED;
      }
    }

    if (pURL && pURL->HasUrls())
      url = *pURL;
    else
    {
      if (pItem->GetProperty("recursive_tvshow_discovery").asBoolean() &&
          result != InfoType::TITLE)
      {
        std::string year;
        movieTitle = GetRecursiveTvShowTitle(movieTitle, &year);
        if (!year.empty())
          movieYear = std::stoi(year);
      }
      if ((retVal = FindVideo(movieTitle, movieYear, info2, url, pDlgProgress)) <= 0)
        return retVal < 0 ? InfoRet::CANCELLED : InfoRet::NOT_FOUND;
    }

    CLog::Log(LOGDEBUG, "VideoInfoScanner: Fetching url '{}' using {} scraper (content: '{}')",
              url.GetFirstThumbUrl(), info2->Name(), info2->Content());

    // Without the show's details there is nothing to add its episodes to. The folder isn't hashed,
    // so that the next scan tries again.
    if (!GetDetails(pItem, {}, url, info2,
                    (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                   : nullptr,
                    pDlgProgress))
    {
      ++m_failedLookups; // found, but its details couldn't be retrieved
      return InfoRet::NOT_FOUND;
    }

    if ((lResult = AddVideo(pItem, info2, false, useLocal)) < 0)
      return InfoRet::INFO_ERROR;

    if (fetchEpisodes && !files.empty())
    {
      const InfoRet ret =
          RetrieveInfoForEpisodes(pItem, lResult, files, info2, useLocal, pDlgProgress, true);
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
      if (CDVDFileInfo::GetFileDuration(paths[part], duration) && duration > 0)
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

  } // unnamed namespace

  bool CVideoInfoScanner::ReadBlurayStack(CFileItem& item)
  {
    std::vector<std::string> parts;
    if (!ResolveBlurayStack(&item, false) || !item.GetVideoInfoTag()->HasStreamDetails() ||
        !CStackDirectory::GetPaths(item.GetDynPath(), parts))
      return false;

    // Of the external subtitles, the player loads those of the first part as it plays that
    CFileItem firstPart{item};
    firstPart.SetDynPath(parts.front());
    CDVDFileInfo::AddExternalSubtitles(firstPart, item.GetVideoInfoTag()->m_streamDetails);
    item.GetVideoInfoTag()->m_streamDetails = firstPart.GetVideoInfoTag()->m_streamDetails;
    return true;
  }

  std::string CVideoInfoScanner::GetEditionFromFolderName(const std::string& folderName)
  {
    if (folderName.empty())
      return {};

    // Editions known to the library (both the built-in ones and any the user has added) are the
    // only ones worth looking for, and they don't change during a scan, so the list is cached.
    if (!m_videoVersionTypesCached)
    {
      m_videoVersionTypesCached = true;

      CFileItemList types;
      if (m_database.GetVideoVersionTypes(VideoDbContentType::MOVIES, VideoAssetType::VERSION,
                                          types))
      {
        const std::string standardEdition{
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                VIDEO_VERSION_ID_DEFAULT)};

        for (const auto& type : types)
        {
          // The default edition is what an unrecognised movie gets anyway
          if (const std::string & name{type->GetLabel()}; !name.empty() && name != standardEdition)
            m_videoVersionTypes.emplace_back(name);
        }
      }
    }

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
                                                                CGUIDialogProgress* pDlgProgress)
  {
    if (pItem->IsFolder() || !IsVideo(*pItem) || pItem->IsNFO() ||
        (PLAYLIST::IsPlayList(*pItem) && !URIUtils::HasExtension(pItem->GetPath(), ".strm")))
      return InfoRet::NOT_NEEDED;

    if (ProgressCancelled(pDlgProgress, 198, pItem->GetLabel()))
      return InfoRet::CANCELLED;

    // A movie already in the library keeps its details.
    // This means adding a version to an existing nfo is not processed but
    // this doesn't cause a hash change anyway. A refresh will re-read.
    if (m_movieInPlace < 0 && m_database.HasMovieInfo(pItem->GetDynPath()))
      return InfoRet::HAVE_ALREADY;

    // For a movie refreshed in place on a playlist: whether the library has the disc itself too
    const bool isDiscStored{
        m_movieInPlace > 0 && URIUtils::IsBlurayPath(pItem->GetDynPath()) &&
        m_database.GetVideoVersionInfo(URIUtils::GetDiscFile(pItem->GetDynPath())).IsAsset()};

    if (m_handle)
      m_handle->SetText(pItem->GetMovieName(bDirNames));

    const CFilenameAttributes filenameAttributes(URIUtils::GetFileName(pItem->GetPath()),
                                                 &m_regexpCache);

    //! @todo: do something about edition values slightly different from db due to
    //! available filesystem characters. ex. "directors cut" in file name vs "Director's Cut"
    std::string editionFromFilename{filenameAttributes.GetEdition()};

    // When each movie is in its own folder an edition the filename doesn't give is taken from the
    // folder name instead, as an attribute pair (ex. "[edition=Director's Cut]"). Neither a disc
    // nor a stack may have a filename that says anything about the movie, so for those an edition
    // name spelt out in the folder's title is also looked for.
    if (const bool discOrStack{URIUtils::IsStack(pItem->GetPath()) || IsDisc(pItem->GetPath())};
        editionFromFilename.empty() && (bDirNames || (m_useFolderNames && discOrStack)))
    {
      editionFromFilename =
          CFilenameAttributes(GetMovieFolderName(*pItem), &m_regexpCache).GetEdition();
      if (editionFromFilename.empty() && discOrStack)
        editionFromFilename = GetEditionFromFolderName(pItem->GetMovieName(true));
    }

    // Handle sets, filename-derived edition, bluray playlist(s) (if any) and add to the library
    const auto HandleMovieSetAndVersions = [this, pItem, &info2, bDirNames, useLocal, isDiscStored,
                                            &editionFromFilename]() -> InfoRet
    {
      if (UpdateSetInTag(*pItem->GetVideoInfoTag()) && !AddSet(pItem->GetVideoInfoTag()->m_set))
        return InfoRet::INFO_ERROR;

      // Determine bluray playlist(s) (if possible)
      // Also populates streamdetails if playlist(s) found
      CFileItemList blurayItems;
      if (m_movieInPlace < 0)
      {
        ApplyEdition(pItem, editionFromFilename);
        ResolveBlurayPlaylist(pItem, blurayItems);
      }
      else
        StayOnFile(*pItem, isDiscStored);
      if (!blurayItems.IsEmpty())
        return AddBlurayPlaylistVersions(blurayItems, info2, bDirNames, useLocal);

      const int movieDbId{static_cast<int>(AddVideo(pItem, info2, bDirNames, useLocal))};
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

    InfoType result = InfoType::NONE;
    CScraperUrl scrUrl;

    // handle .nfo files
    std::unique_ptr<IVideoInfoTagLoader> loader;
    CFileItem item{*pItem};
    if (useLocal)
      std::tie(result, loader) = ReadInfoTag(item, info2, bDirNames, true);
    if (result == InfoType::FULL)
    {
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

        movieId = static_cast<int>(AddVideo(&item, info2, bDirNames, true));
        if (movieId < 0)
          return InfoRet::INFO_ERROR;

        // Deal with set
        if (UpdateSetInTag(*item.GetVideoInfoTag()) && !AddSet(item.GetVideoInfoTag()->m_set))
          return InfoRet::INFO_ERROR;
      }

      // A refresh finds the movie again by where its nfo put it
      if (m_deferMovieExtras)
        pItem->SetDynPath(item.GetDynPath());

      // Look for default version
      int defaultVersionFileId{-1};
      std::string defaultVersionFile{item.GetDynPath()};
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
        {
          defaultVersionFileId = tag->m_iFileId; // Updated in AddVideoAsset()
          defaultVersionFile = item.GetDynPath();
        }
      }

      // Set default version
      if (defaultVersionFileId > -1 && m_movieInPlace < 0)
      {
        m_database.SetDefaultVideoVersion(VideoDbContentType::MOVIES, movieId,
                                          defaultVersionFileId);
        if (m_deferMovieExtras)
          pItem->SetDynPath(defaultVersionFile);
      }

      // For the rest of the scan the movie's extras are those its nfos record
      if (restoring)
        m_extras.SetRestoredFromNfo(movieId);

      return mergedIntoExistingMovie ? InfoRet::HAVE_ALREADY : InfoRet::ADDED;
    }

    if (result == InfoType::URL || result == InfoType::COMBINED)
    {
      scrUrl = loader->ScraperUrl();
      pURL = &scrUrl;
    }

    CScraperUrl url;
    int retVal = 0;
    std::string movieTitle = pItem->GetMovieName(bDirNames);
    int movieYear = -1; // hint that movie title was not found
    if (result == InfoType::TITLE)
    {
      if (item.HasVideoInfoTag())
      {
        const CVideoInfoTag* tag = item.GetVideoInfoTag();
        movieTitle = tag->GetTitle();
        movieYear = tag->GetYear(); // movieYear is expected to be >= 0
      }
      else
      {
        CLog::Log(LOGWARNING,
                  "VideoInfoScanner: RetrieveInfoForMovie/ReadInfoTag did not create a video info "
                  "tag for {}",
                  CURL::GetRedacted(item.GetDynPath()));
      }
    }

    std::string identifierType;
    std::string identifier;
    // The ids a refresh looks the movie up by come first: an identifier in the file or folder
    // name may name another film, and the ids are those its details were already read by
    if (m_uniqueIDs.empty() && !(m_preferUrl && pURL && pURL->HasUrls()) &&
        GetMovieIdentifier(*pItem, bDirNames, filenameAttributes, identifierType, identifier))
    {
      const ADDON::CScraper::UniqueIDs uniqueIDs{{identifierType, identifier}};
      if (GetDetails(pItem, uniqueIDs, url, info2,
                     (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                    : nullptr,
                     pDlgProgress))
        return HandleMovieSetAndVersions();
    }

    if (!m_uniqueIDs.empty() && !(pURL && pURL->HasUrls()) &&
        GetDetails(pItem, m_uniqueIDs, url, info2,
                   (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                  : nullptr,
                   pDlgProgress))
      return HandleMovieSetAndVersions();

    if (pURL && pURL->HasUrls())
      url = *pURL;
    else if ((retVal = FindVideo(movieTitle, movieYear, info2, url, pDlgProgress)) <= 0)
      return retVal < 0 ? InfoRet::CANCELLED : InfoRet::NOT_FOUND;

    CLog::Log(LOGDEBUG, "VideoInfoScanner: Fetching url '{}' using {} scraper (content: '{}')",
              url.GetFirstThumbUrl(), info2->Name(), info2->Content());

    if (GetDetails(pItem, {}, url, info2,
                   (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                  : nullptr,
                   pDlgProgress))
      return HandleMovieSetAndVersions();

    //! @todo This is not strictly correct as we could fail to download information here or error, or be cancelled
    ++m_failedLookups; // found, but its details couldn't be retrieved
    return InfoRet::NOT_FOUND;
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

    InfoType result = InfoType::NONE;
    CScraperUrl scrUrl;
    // handle .nfo files
    std::unique_ptr<IVideoInfoTagLoader> loader;
    if (useLocal)
      std::tie(result, loader) = ReadInfoTag(*pItem, info2, bDirNames, true);
    if (result == InfoType::FULL)
    {
      pItem->SetProperty("from_nfo", true);
      if (AddVideo(pItem, info2, bDirNames, true) < 0)
        return InfoRet::INFO_ERROR;
      return InfoRet::ADDED;
    }
    if (result == InfoType::URL || result == InfoType::COMBINED)
    {
      scrUrl = loader->ScraperUrl();
      pURL = &scrUrl;
    }

    CScraperUrl url;
    int retVal = 0;
    std::string movieTitle = pItem->GetMovieName(bDirNames);
    int movieYear = -1; // hint that movie title was not found
    if (result == InfoType::TITLE)
    {
      CVideoInfoTag* tag = pItem->GetVideoInfoTag();
      movieTitle = tag->GetTitle();
      movieYear = tag->GetYear(); // movieYear is expected to be >= 0
    }

    std::string identifierType;
    std::string identifier;
    if (CFilenameAttributes(movieTitle, &m_regexpCache).GetIdentifier(identifierType, identifier))
    {
      const ADDON::CScraper::UniqueIDs uniqueIDs{{identifierType, identifier}};
      if (GetDetails(pItem, uniqueIDs, url, info2,
                     (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                    : nullptr,
                     pDlgProgress))
      {
        if (AddVideo(pItem, info2, bDirNames, useLocal) < 0)
          return InfoRet::INFO_ERROR;
        return InfoRet::ADDED;
      }
    }

    if (pURL && pURL->HasUrls())
      url = *pURL;
    else if ((retVal = FindVideo(movieTitle, movieYear, info2, url, pDlgProgress)) <= 0)
      return retVal < 0 ? InfoRet::CANCELLED : InfoRet::NOT_FOUND;

    CLog::Log(LOGDEBUG, "VideoInfoScanner: Fetching url '{}' using {} scraper (content: '{}')",
              url.GetFirstThumbUrl(), info2->Name(), info2->Content());

    if (GetDetails(pItem, {}, url, info2,
                   (result == InfoType::COMBINED || result == InfoType::OVERRIDE) ? loader.get()
                                                                                  : nullptr,
                   pDlgProgress))
    {
      if (AddVideo(pItem, info2, bDirNames, useLocal) < 0)
        return InfoRet::INFO_ERROR;
      return InfoRet::ADDED;
    }
    //! @todo This is not strictly correct as we could fail to download information here or error, or be cancelled
    ++m_failedLookups; // found, but its details couldn't be retrieved
    return InfoRet::NOT_FOUND;
  }

  CInfoScanner::InfoRet CVideoInfoScanner::RetrieveInfoForEpisodes(CFileItem* item,
                                                                   long showID,
                                                                   EPISODELIST& files,
                                                                   const ADDON::ScraperPtr& scraper,
                                                                   bool useLocal,
                                                                   CGUIDialogProgress* progress,
                                                                   bool alreadyHasArt /* = false */)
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

    InfoRet ret = OnProcessSeriesFolder(files, scraper, useLocal, showInfo, progress);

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
        for (const auto& [season, art] : seasonArt)
        {
          m_art.Cache(art);

          const int seasonID{m_database.AddSeason(static_cast<int>(showID), season)};
          m_database.SetArtForItem(seasonID, MEDIA::TYPE::SEASON, art);
        }
      }
    }
    return ret;
  }

  CVideoInfoScanner::EpisodeResult CVideoInfoScanner::EnumerateSeriesFolder(
      CFileItem* item, EPISODELIST& episodeList)
  {
    CFileItemList items;
    const std::vector<std::string>& regexps = m_advancedSettings->m_tvshowExcludeFromScanRegExps;

    bool bSkip = false;

    if (item->IsFolder())
    {
      /*
       * Note: DoScan() will not remove this path as it's not recursing for tvshows.
       * Remove this path from the list we're processing in order to avoid hitting
       * it twice in the main loop.
       */
      m_pathsToScan.erase(item->GetPath());

      if (HasNoMedia(item->GetPath()))
        return EpisodeResult::NO_MEDIA;

      std::string hash, dbHash;
      bool allowEmptyHash = false;
      if (item->IsPlugin())
      {
        // if plugin has already calculated a hash for directory contents - use it
        // in this case we don't need to get directory listing from plugin for hash checking
        if (item->HasProperty("hash"))
        {
          hash = item->GetProperty("hash").asString();
          allowEmptyHash = true;
        }
      }
      else if (m_advancedSettings->m_bVideoLibraryUseFastHash)
        hash = GetRecursiveFastHash(item->GetPath(), regexps);

      const bool pathKnown = m_database.GetPathHash(item->GetPath(), dbHash);
      if (pathKnown && (allowEmptyHash || !hash.empty()) && StringUtils::EqualsNoCase(dbHash, hash))
      {
        // fast hashes match - no need to process anything
        bSkip = true;
      }

      // fast hash cannot be computed or we need to rescan. fetch the listing.
      if (!bSkip)
      {
        int flags = DIR_FLAG_DEFAULTS;
        if (!hash.empty())
          flags |= DIR_FLAG_NO_FILE_INFO;

        // Preserve native DVD/Blu-ray entry points, but do not walk into
        // technical subdirectories (BDMV/PLAYLIST, STREAM, BACKUP, etc.).
        CDirectory::EnumerateDirectory(
            item->GetPath(),
            [this, &items](const std::shared_ptr<CFileItem>& video)
            {
              if (VIDEO::IsInOpticalDiscStructure(video->GetPath()) &&
                  !URIUtils::IsOpticalMediaFile(video->GetPath()))
                return;
              items.Add(video);
              m_listedFolders.insert(URIUtils::GetDirectory(video->GetPath()));
            },
            [](const std::shared_ptr<CFileItem>& folder)
            {
              return !HasNoMedia(folder->GetPath()) &&
                     (!VIDEO::IsInOpticalDiscStructure(folder->GetPath()) ||
                      URIUtils::IsDiscPath(folder->GetPath()));
            },
            true, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(), flags);

        // fast hash failed - compute slow one
        if (hash.empty())
        {
          // force sorting consistency to avoid hash mismatch between platforms
          // sort by filename as always present for any files, but keep case sensitivity
          items.Sort(SortBy::FILE, SortOrder::ASCENDING, SortAttributeNone);
          UTILS::GetPathHash(items, hash);
          if (pathKnown && StringUtils::EqualsNoCase(dbHash, hash))
          {
            // slow hashes match - no need to process anything
            bSkip = true;
          }
        }
      }

      if (bSkip)
      {
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Skipping dir '{}' due to no change",
                  CURL::GetRedacted(item->GetPath()));
        ++m_summary.unchangedDirectories;
        // update our dialog with our progress
        if (m_handle)
          OnDirectoryScanned(item->GetPath());
        return EpisodeResult::NOT_CHANGED;
      }

      if (dbHash.empty())
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Scanning dir '{}' as not in the database",
                  CURL::GetRedacted(item->GetPath()));
      else
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Rescanning dir '{}' due to change ({} != {})",
                  CURL::GetRedacted(item->GetPath()), dbHash, hash);

      if (m_bClean)
      {
        m_pathsToClean.insert(m_database.GetPathId(item->GetPath()));
        // Recursive discovery cleans only episodes linked to this exact show path.
        const int idShow =
            item->GetProperty("recursive_tvshow_discovery").asBoolean()
                ? GetExactTvShowId(item->GetPath())
                : m_database.GetTvShowId(item->GetPath());
        if (idShow >= 0)
          m_database.GetPathsForTvShow(idShow, m_pathsToClean);
      }
      item->SetProperty("hash", hash);
    }
    else
    {
      CFileItemPtr newItem(new CFileItem(*item));
      items.Add(newItem);
    }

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

    // A Blu-ray's index is INDEX.BDMV, and an AVCHD disc's INDEX.BDM
    const auto isIndex = [](const std::string& upperFile)
    { return upperFile == "INDEX.BDMV" || upperFile == "INDEX.BDM"; };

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
      if (isIndex(URIUtils::GetFileName(file)) && !isBackupIndex(file))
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
                      file != "VIDEO_TS.IFO" && (!isIndex(file) || isBackupIndex(fileAndPath));
             });

    bool hasEpisodeCandidates = false;
    bool onlyOpticalCandidates = true;
    const bool recursiveDiscovery = item->GetProperty("recursive_tvshow_discovery").asBoolean();
    CRegExp seasonCompilation{true, CRegExp::autoUtf8};
    if (recursiveDiscovery)
      seasonCompilation.RegComp(
          R"((?:^|[ ._-])s[0-9]+[ ._-]+p(?:ar)?t[ ._-]*[0-9]+(?:[ ._-]|$))");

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
      if (CUtil::ExcludeFileOrFolder(items[i]->GetPath(), regexps, &m_regexpCache))
        continue;

      hasEpisodeCandidates = true;
      onlyOpticalCandidates &= URIUtils::IsOpticalMediaFile(items[i]->GetPath());

      /*
       * Check if the media source has already set the season and episode or original air date in
       * the VideoInfoTag. If it has, do not try to parse any of them from the file path to avoid
       * any false positive matches.
       */
      if (ProcessItemByVideoInfoTag(items[i].get(), episodeList))
        continue;

      if (recursiveDiscovery &&
          seasonCompilation.RegFind(URIUtils::GetFileName(items[i]->GetPath()).c_str()) >= 0 &&
          !CFile::Exists(URIUtils::ReplaceExtension(items[i]->GetPath(), ".nfo")))
      {
        CLog::Log(LOGWARNING, "VideoInfoScanner: Season compilation '{}' needs episode metadata",
                  CURL::GetRedacted(items[i]->GetPath()));
        continue;
      }

      if (!CEpisodeUtils::EnumerateEpisodeItem(items[i].get(), episodeList, &m_regexpCache))
        CLog::Log(LOGDEBUG, "VideoInfoScanner: Could not enumerate file {}",
                  CURL::GetRedacted(items[i]->GetPath()));
    }
    if (!hasEpisodeCandidates)
      return EpisodeResult::NO_FILES;
    if (recursiveDiscovery && item->IsFolder() && episodeList.empty() && onlyOpticalCandidates)
      item->SetProperty("recursive_tvshow_optical", true);
    return episodeList.empty() ? EpisodeResult::NO_EPISODES : EpisodeResult::FOUND_EPISODES;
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
    // ensure our database is open (this can get called via other classes)
    if (!m_database.Open())
      return -1;

    const ContentType content{
        !scraper || contentOverride != ContentType::NONE ? contentOverride : scraper->Content()};
    const bool usingLocalScraper{!scraper || scraper->IsLocalInformationOnly()};
    const CVideoInfoScannerArt::UseRemoteArtWithLocalScraper useRemoteArt{
        usingLocalScraper && m_advancedSettings->m_bNoRemoteArtWithLocalScraper
            ? CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::NO
            : CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::YES};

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

    // The edition that an nfo gives a movie refreshed in place. Reading the playlist below calls
    // one without it the standard edition.
    const std::string editionInPlace{
        m_movieInPlace > 0 ? pItem->GetVideoInfoTag()->GetAssetInfo().GetTitle() : std::string{}};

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
    KODI::ART::Artwork art = pItem->GetArt();
    if (art.empty())
      art[ART::TYPE::THUMB] = "";

    CVideoInfoTag &movieDetails = *pItem->GetVideoInfoTag();
    if (movieDetails.m_basePath.empty())
      movieDetails.m_basePath = pItem->GetBaseMoviePath(videoFolder);

    movieDetails.m_strFileNameAndPath = path;

    if (pItem->IsFolder())
      movieDetails.m_strPath = path;

    std::string strTitle(movieDetails.m_strTitle);

    if (showInfo && content == ContentType::TVSHOWS)
    {
      strTitle = StringUtils::Format("{} - {}x{} - {}", showInfo->m_strTitle,
                                     movieDetails.m_iSeason, movieDetails.m_iEpisode, strTitle);
    }

    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS))
    {
      // At this stage potential sources of stream details are:
      // NFO - Local NFO (CVideoTagLoaderNFO)
      // NFO - NFO embedded in MKV (CVideoTagLoaderFFmpeg::LoadMKV() → CNfoFile::GetDetails())
      // NFO - Library import (ImportFromXML)
      // MEDIA - Bluray (ResolveBlurayPlaylist())
      // EXTERNAL - Plugin content (CVideoTagLoaderPlugin)

      // The folder the subtitles are looked for in is read from the cache where the scan has just
      // listed it, but not one holding a disc folder, which it finds by name, nor that of a video it
      // is given, as a refresh is.
      std::string subtitleFolder;
      std::string videoName;
      CUtil::GetVideoBasePathAndFileName(pItem->GetSubtitleAnchorPath(), subtitleFolder, videoName);
      const int listingFlags{m_listedFolders.contains(subtitleFolder) ? DIR_FLAG_READ_CACHE
                                                                      : DIR_FLAG_DEFAULTS};
      if (!movieDetails.HasStreamDetails())
      {
        // The episodes of a file are added one after the other, and the file is probed for the
        // first of them only: each still has its own external subtitles.
        if (m_lastProbed && m_lastProbed->first == path)
        {
          CDVDFileInfo::AddExternalSubtitles(*pItem, m_lastProbed->second, listingFlags);
          CLog::LogF(LOGDEBUG, "Filestream details of video file {} already extracted",
                     CURL::GetRedacted(path));
        }
        else if (CStreamDetails probed;
                 CDVDFileInfo::GetFileStreamDetails(pItem, listingFlags, &probed))
        {
          m_lastProbed.emplace(path, std::move(probed));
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
        CDVDFileInfo::AddExternalSubtitles(*pItem, movieDetails.m_streamDetails, listingFlags);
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
        CDVDFileInfo::AddExternalSubtitles(
            firstDisc, movieDetails.m_streamDetails,
            m_listedFolders.contains(subtitleFolder) ? DIR_FLAG_READ_CACHE : DIR_FLAG_DEFAULTS);
        movieDetails.m_streamDetails = firstDisc.GetVideoInfoTag()->m_streamDetails;
        CLog::LogF(LOGDEBUG, "Filestream details from the playlists of bluray stack {}",
                   CURL::GetRedacted(path));
      }
      else
        CLog::LogF(LOGDEBUG, "Filestream details already present for {}", CURL::GetRedacted(path));
    }

    // A measurement that found nothing is stored too, once the file is added, so the sweep
    // does not measure the file again.
    std::optional<GEOMETRY::ContentGeometryRecord> unread;
    if (GEOMETRY::ContentGeometryNonLiveFromSettings() && !movieDetails.HasContentGeometry())
    {
      if (const std::optional<GEOMETRY::FileIdentity> identity{
              GEOMETRY::MeasurableIdentity(*pItem)})
      {
        const std::optional<GEOMETRY::ContentGeometryRecord> geometry{
            GEOMETRY::MeasureContentGeometry(*pItem, *identity, GEOMETRY::SamplingDepth::Normal,
                                             [this]() { return m_bStop.load(); })};

        if (geometry && geometry->HasReading())
          movieDetails.m_contentGeometry.Set(*geometry);
        else if (geometry)
          unread = *geometry;
      }
    }

    if (content == ContentType::MOVIES)
    {
      // find local trailer first
      std::string strTrailer = UTILS::FindTrailer(*pItem, videoFolder, &m_regexpCache);
      if (!strTrailer.empty())
        movieDetails.m_strTrailer = strTrailer;
    }

    KODI::ART::SeasonsArtwork seasonArt;
    if (content == ContentType::TVSHOWS && pItem->IsFolder() && !libraryImport)
    {
      CVideoInfoScannerArt::GetSeasonThumbs(
          movieDetails, seasonArt, CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::SEASON),
          useLocal && !pItem->IsPlugin(), useRemoteArt, &m_regexpCache);
      for (const auto& seasonArtwork : seasonArt | std::views::values)
        m_art.Cache(seasonArtwork);
    }

    // A file's date added may be read from the file itself, and a show's from its folders
    if (!movieDetails.m_dateAdded.IsValid())
    {
      if (!pItem->IsFolder())
        m_database.PrepareDateAdded(path);
      else if (content == ContentType::TVSHOWS)
      {
        std::vector<std::string> showPaths;
        if (!URIUtils::IsMultiPath(path) || !CMultiPathDirectory::GetPaths(path, showPaths))
          showPaths.push_back(path);
        for (const std::string& showPath : showPaths)
          m_database.PrepareDateAdded(showPath);
      }
    }

    CLog::Log(LOGDEBUG, "VideoInfoScanner: Adding new item to {}:{}", content,
              CURL::GetRedacted(path));
    long lResult = -1;

    // Written in one transaction, with nothing left to wait on but the database. A caller writing
    // more with it has its own open.
    const bool ownTransaction{!m_database.InTransaction()};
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
                                                editionInPlace, VideoAssetType::VERSION)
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

        const bool recursiveDiscovery{
            pItem->GetProperty("recursive_tvshow_discovery").asBoolean()};
        bool createdNewShow{false};
        lResult = m_database.SetDetailsForTvShow(multipath, movieDetails, art, seasonArt, -1,
                                                 recursiveDiscovery, &createdNewShow);
        if (recursiveDiscovery && createdNewShow && lResult >= 0)
          pItem->SetProperty("recursive_tvshow_created_new", true);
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

    if (unread && lResult > -1)
      m_database.SetContentGeometry(m_database.GetFileId(*pItem), *unread);

    // An episode added without its details leaves no episode behind, and a video whose transaction
    // couldn't be committed isn't added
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
    m_database.ForgetPreparedDatesAdded();

    m_database.Close();

    if (lResult > -1)
    {
      ScanSummary::Type type{ScanSummary::Type::MOVIE};
      if (content == ContentType::MOVIE_VERSIONS)
        type = ScanSummary::Type::VERSION;
      else if (content == ContentType::TVSHOWS)
        type = showInfo ? ScanSummary::Type::EPISODE : ScanSummary::Type::TV_SHOW;
      else if (content == ContentType::MUSICVIDEOS)
        type = ScanSummary::Type::MUSIC_VIDEO;
      m_summary.added.push_back({type, path, strTitle});

      // Announce() copies the item before it returns, so it is lent here rather than copied twice
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::Update{
              .type = movieDetails.GetMediaType(),
              .id = movieDetails.m_iDbId,
              .item = std::shared_ptr<const CFileItem>(pItem, [](const CFileItem*) {}),
              .transaction = m_bRunning,
              .added = true}});
    }
    return lResult;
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
                  bool resetTag)
  {
    if (std::unique_ptr<IVideoInfoTagLoader> loader{
            CVideoInfoTagLoaderFactory::CreateLoader(item, scraper, lookInFolder)};
        loader)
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

  void CVideoInfoScanner::NoteListed(const CFileItemList& items)
  {
    for (const auto& item : items)
    {
      if (!item->IsFolder())
        m_listedFolders.insert(URIUtils::GetDirectory(item->GetPath()));
    }
  }

  CInfoScanner::InfoRet CVideoInfoScanner::OnProcessSeriesFolder(
      EPISODELIST& files,
      const ADDON::ScraperPtr& scraper,
      bool useLocal,
      const CVideoInfoTag& showInfo,
      CGUIDialogProgress* pDlgProgress /* = NULL */)
  {
    if (pDlgProgress)
    {
      pDlgProgress->SetLine(1, CVariant{20361}); // Loading episode details
      pDlgProgress->SetPercentage(0);
      pDlgProgress->ShowProgressBar(true);
      pDlgProgress->Progress();
    }

    EPISODELIST episodes;
    bool hasEpisodeGuide = false;
    bool episodeGuideFailed{false};

    std::unordered_map<std::string, int> episodeMap;
    for (const auto& file : files)
      episodeMap[file.strPath]++;

    int iMax = files.size();
    int iCurr = 1;
    for (EPISODELIST::iterator file = files.begin(); file != files.end(); ++file)
    {
      if (pDlgProgress)
      {
        pDlgProgress->SetLine(1, CVariant{20361}); // Loading episode details
        pDlgProgress->SetLine(
            2, StringUtils::Format(
                   "{} {}", CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20373),
                   file->iSeason)); // Season x
        pDlgProgress->SetLine(
            3, StringUtils::Format(
                   "{} {}", CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20359),
                   file->iEpisode)); // Episode y
        pDlgProgress->SetPercentage((int)((float)(iCurr++)/iMax*100));
        pDlgProgress->Progress();
      }
      if (m_handle)
        m_handle->SetPercentage(100.f*iCurr++/iMax);

      if ((pDlgProgress && pDlgProgress->IsCanceled()) || m_bStop)
        return InfoRet::CANCELLED;

      if (m_database.GetEpisodeId(file->strPath, file->iEpisode, file->iSeason) > -1)
      {
        if (m_handle)
          m_handle->SetText(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20415));
        m_summary.existing.push_back({ScanSummary::Type::EPISODE, file->strPath, {}});
        continue;
      }

      CFileItem item{file->item ? *file->item : CFileItem{file->strPath, ""}};
      if (!file->item)
      {
        item.GetVideoInfoTag()->m_iSeason = file->iSeason;
        item.GetVideoInfoTag()->m_iEpisode = file->iEpisode;
      }

      // handle .nfo files
      InfoType result = InfoType::NONE;
      CScraperUrl scrUrl;
      const ScraperPtr& info(scraper);
      std::unique_ptr<IVideoInfoTagLoader> loader;
      if (useLocal)
        std::tie(result, loader) = ReadInfoTag(item, info, false, false);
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
          if (episodeMap[file->strPath] > 1 ||
              (URIUtils::IsInArchive(file->strPath) && nfoLoader &&
               URIUtils::PathEquals(
                   nfoLoader->GetNFOPath(),
                   URIUtils::ReplaceExtension(ART::GetTBNFile(item, file->iSeason, file->iEpisode),
                                              ".nfo"))))
            item.SetProperty(MULTIPLE_EPISODES, true);
        }
        if (AddVideo(&item, info, file->isFolder, true, &showInfo, false, ContentType::TVSHOWS) < 0)
          return InfoRet::INFO_ERROR;
        continue;
      }

      if (!hasEpisodeGuide)
      {
        // fetch episode guide
        if (!showInfo.m_strEpisodeGuide.empty() && !scraper->IsLocalInformationOnly())
        {
          CScraperUrl url;
          url.ParseAndAppendUrlsFromEpisodeGuide(showInfo.m_strEpisodeGuide);

          if (pDlgProgress)
          {
            pDlgProgress->SetLine(1, CVariant{20354}); // Fetching episode guide
            pDlgProgress->Progress();
          }

          episodes = scraper->GetEpisodeList(url);
          if (episodes.empty())
          {
            CLog::Log(LOGWARNING, "VideoInfoScanner: Unable to fetch the episode guide of '{}'",
                      showInfo.m_strTitle);
            ++m_failedLookups;
            episodeGuideFailed = true;
          }

          hasEpisodeGuide = true;
        }
      }

      if (episodes.empty())
      {
        NotAdded(ScanSummary::Type::EPISODE, file->strPath, episodeGuideFailed);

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
      EPISODELIST::iterator guide = episodes.begin();
      EPISODELIST matches;

      for (; guide != episodes.end(); ++guide )
      {
        if ((file->iEpisode!=-1) && (file->iSeason!=-1))
        {
          if (key==*guide)
          {
            bFound = true;
            break;
          }
          else if ((file->iSubepisode!=0) && (backupkey==*guide))
          {
            matches.push_back(*guide);
            continue;
          }
        }
        if (file->cDate.IsValid() && guide->cDate.IsValid() && file->cDate==guide->cDate)
        {
          matches.push_back(*guide);
          continue;
        }
        if (!guide->strTitle.empty() && StringUtils::EqualsNoCase(guide->strTitle, file->strTitle))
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
          guide = matches.begin();
          bFound = true;
        }
        else if (!file->strTitle.empty())
        {
          CLog::Log(LOGDEBUG, "VideoInfoScanner: analyzing parsed title '{}'", file->strTitle);
          double minscore = 0; // Default minimum score is 0 to find whatever is the best match.

          EPISODELIST *candidates;
          if (matches.empty()) // No matches found using earlier criteria. Use fuzzy match on titles across all episodes.
          {
            minscore = 0.8; // 80% should ensure a good match.
            candidates = &episodes;
          }
          else // Multiple matches found. Use fuzzy match on the title with already matched episodes to pick the best.
            candidates = &matches;

          std::vector<std::string> titles;
          for (guide = candidates->begin(); guide != candidates->end(); ++guide)
          {
            std::string title{guide->strTitle};
            StringUtils::ToLower(title);
            titles.push_back(title);
          }

          double matchscore;
          std::string loweredTitle(file->strTitle);
          StringUtils::ToLower(loweredTitle);
          int index = StringUtils::FindBestMatch(loweredTitle, titles, matchscore);
          if (index >= 0 && matchscore >= minscore)
          {
            guide = candidates->begin() + index;
            bFound = true;
            CLog::Log(LOGDEBUG,
                      "{} fuzzy title match for show: '{}', title: '{}', match: '{}', score: {:f} "
                      ">= {:f}",
                      __FUNCTION__, showInfo.m_strTitle, file->strTitle, titles[index], matchscore,
                      minscore);
          }
        }
      }

      if (bFound)
      {
        CFileItem scraperItem{file->strPath, ""};
        if (!scraper->GetVideoDetails({}, guide->cScraperUrl, false /*fMovie*/,
                                      *scraperItem.GetVideoInfoTag()))
        {
          CLog::Log(LOGWARNING, "VideoInfoScanner: Unable to fetch the details of episode {}",
                    CURL::GetRedacted(file->strPath));
          ++m_failedLookups;
          NotAdded(ScanSummary::Type::EPISODE, file->strPath, true);
          continue;
        }

        if (result == InfoType::COMBINED || result == InfoType::OVERRIDE)
          scraperItem.GetVideoInfoTag()->Merge(*item.GetVideoInfoTag());

        // Only set season/epnum from filename when it is not already set by a scraper
        if (scraperItem.GetVideoInfoTag()->m_iSeason == -1)
          scraperItem.GetVideoInfoTag()->m_iSeason = guide->iSeason;
        if (scraperItem.GetVideoInfoTag()->m_iEpisode == -1)
          scraperItem.GetVideoInfoTag()->m_iEpisode = guide->iEpisode;

        // Determine bluray playlist(s) (if possible)
        // Also populates streamdetails if playlist(s) found
        // Resolved as an episode whether or not the scraper gave the media type
        scraperItem.GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::EPISODE);
        CFileItemList blurayItems;
        ResolveBlurayPlaylist(&scraperItem, blurayItems);

        if (AddVideo(&scraperItem, info, file->isFolder, useLocal, &showInfo, false,
                     ContentType::TVSHOWS) < 0)
          return InfoRet::INFO_ERROR;
      }
      else
      {
        CLog::Log(
            LOGDEBUG,
            "{} - no match for show: '{}', season: {}, episode: {}.{}, airdate: '{}', title: '{}'",
            __FUNCTION__, showInfo.m_strTitle, file->iSeason, file->iEpisode, file->iSubepisode,
            file->cDate.GetAsLocalizedDate(), file->strTitle);
        NotAdded(ScanSummary::Type::EPISODE, file->strPath, false);
      }
    }
    return InfoRet::ADDED;
  }

  bool CVideoInfoScanner::GetDetails(CFileItem* pItem,
                                     const ADDON::CScraper::UniqueIDs& uniqueIDs,
                                     CScraperUrl& url,
                                     const ScraperPtr& scraper,
                                     IVideoInfoTagLoader* loader,
                                     CGUIDialogProgress* pDialog /* = NULL */)
  {
    CVideoInfoTag movieDetails;

    if (m_handle && !url.GetTitle().empty())
      m_handle->SetText(url.GetTitle());

    bool ret = scraper->GetVideoDetails(uniqueIDs, url, true /*fMovie*/, movieDetails);

    if (ret)
    {
      if (loader)
        loader->Load(movieDetails, true);

      if (m_handle && url.GetTitle().empty())
        m_handle->SetText(movieDetails.m_strTitle);

      if (pDialog)
      {
        if (!pDialog->HasText())
          pDialog->SetLine(0, CVariant{movieDetails.m_strTitle});
        pDialog->Progress();
      }

      *pItem->GetVideoInfoTag() = movieDetails;

      // A <playlist> nfo element identifies the disc playlist the info belongs to
      if (const int playlist{loader ? loader->GetBlurayPlaylist() : -1}; playlist > -1)
        pItem->SetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);

      return true;
    }
    return false; // no info found, or cancelled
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

  bool CVideoInfoScanner::CanFastHash(const CFileItemList &items, const std::vector<std::string> &excludes) const
  {
    if (!m_advancedSettings->m_bVideoLibraryUseFastHash || items.IsPlugin())
      return false;

    for (int i = 0; i < items.Size(); ++i)
    {
      // For the purposes of fast hashing archives are not considered folders
      if (items[i]->IsFolder() && !URIUtils::IsArchive(CURL(items[i]->GetPath())) &&
          !CUtil::ExcludeFileOrFolder(items[i]->GetPath(), excludes, &m_regexpCache))
        return false;
    }
    return true;
  }

  std::string CVideoInfoScanner::GetRecursiveFastHash(const std::string &directory,
      const std::vector<std::string> &excludes) const
  {
    CFileItemList items;
    items.Add(std::make_shared<CFileItem>(directory, true));
    CUtil::GetRecursiveDirsListing(directory, items, DIR_FLAG_NO_FILE_DIRS | DIR_FLAG_NO_FILE_INFO);

    CDigest digest{CDigest::Type::MD5};

    if (!excludes.empty())
      digest.Update(StringUtils::Join(excludes, "|"));

    int64_t time = 0;
    for (int i=0; i < items.Size(); ++i)
    {
      int64_t stat_time = 0;
      struct __stat64 buffer;
      if (XFILE::CFile::Stat(items[i]->GetPath(), &buffer) == 0)
      {
        //! @todo some filesystems may return the mtime/ctime inline, in which case this is
        //! unnecessarily expensive. Consider supporting Stat() in our directory cache?
        stat_time = buffer.st_mtime ? buffer.st_mtime : buffer.st_ctime;
        time += stat_time;
      }

      if (!stat_time)
        return "";
    }

    if (time)
    {
      digest.Update((unsigned char *)&time, sizeof(time));
      return digest.Finalize();
    }
    return "";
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

  int CVideoInfoScanner::FindVideo(const std::string &title, int year, const ScraperPtr &scraper, CScraperUrl &url, CGUIDialogProgress *progress)
  {
    std::vector<CScraperUrl> found;
    try
    {
      found = scraper->FindMovie(title, year);
    }
    catch (const CScraperError&)
    {
      if (m_bStop || !DownloadFailed(progress))
      { // the user wants to cancel the scan
        m_bStop = true;
        return -1; // cancelled
      }
      ++m_failedLookups; // carried on past a search that failed, rather than one that found nothing
    }
    if (!found.empty())
    {
      url = found[0];
      return 1;  // found a movie
    }
    return 0;    // didn't find anything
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

  void CVideoInfoScanner::ReportSummary() const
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
      CLog::LogF(LOGWARNING, "skipped {} sub directories.", count);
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
