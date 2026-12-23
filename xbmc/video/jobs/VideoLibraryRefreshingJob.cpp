/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoLibraryRefreshingJob.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "TextureDatabase.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonManager.h"
#include "addons/Scraper.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "media/MediaType.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "playlists/PlayListFileItemClassify.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/ArtUtils.h"
#include "utils/Artwork.h"
#include "utils/DiscsUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/FilenameAttributes.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoThumbLoader.h"
#include "video/VideoUtils.h"
#include "video/dialogs/GUIDialogVideoManagerVersions.h"
#include "video/tags/IVideoInfoTagLoader.h"
#include "video/tags/VideoInfoTagLoaderFactory.h"
#include "video/tags/VideoTagLoaderNFO.h"
#include "video/tags/VideoTagLoaderPlugin.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace KODI;
using namespace KODI::MESSAGING;
using namespace VIDEO;
using namespace ADDON;

namespace
{
// Whether a movie or music video has art next to it that CVideoInfoScannerArt::GetArtwork() only
// uses with local information.
bool HasLocalArt(const CFileItem& item, ADDON::ContentType content, bool useFolderNames)
{
  if ((content != ADDON::ContentType::MOVIES && content != ADDON::ContentType::MUSICVIDEOS) ||
      item.SkipLocalArt())
    return false;

  const int artLevel{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL)};
  if (artLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE)
    return false;

  const bool addAll{artLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_ALL};
  const bool exactName{artLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_BASIC};
  std::vector<std::string> artTypes{CVideoThumbLoader::GetArtTypes(
      content == ADDON::ContentType::MOVIES ? MEDIA::TYPE::MOVIE : MEDIA::TYPE::MUSIC_VIDEO)};

  // the set comes from the new scrape, so look for set art whether or not the movie is in one now
  if (content == ADDON::ContentType::MOVIES)
  {
    for (const std::string& artType : CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::VIDEO_COLLECTION))
      artTypes.push_back("set." + artType);
  }

  ART::Artwork art;
  bool useFolder{false};
  ART::AddLocalItemArtwork(art, artTypes, ART::GetLocalArtBaseFilename(item, useFolder), addAll,
                           exactName, useFolderNames);
  return !art.empty();
}

// The titles that a scan would store of a movie's dvd
std::set<int> GetTitlesToStore(const std::string& discFile)
{
  CFileItem disc{discFile, false};
  disc.GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::MOVIE);
  CFileItemList items;
  XFILE::CDiscDirectoryHelper::GetOrShowPlaylistSelection(disc, items, XFILE::MenuDecision::SILENT);

  std::set<int> titles;
  for (const auto& item : items)
    titles.emplace(URIUtils::GetDiscTitleFromPath(item->GetDynPath()));
  return titles;
}

// A library item is refreshed from its file or folder. So is a folder that stands for what its tag
// holds, such as a season's folder for its show. A folder that stands for the movie in it is no
// folder then, as the movie's nfo is looked for next to its file.
std::shared_ptr<CFileItem> GetScanItem(const std::shared_ptr<CFileItem>& item)
{
  if (!item || !item->HasVideoInfoTag())
    return item;

  const CVideoInfoTag& tag{*item->GetVideoInfoTag()};
  if (VIDEO::IsVideoDb(*item))
    return std::make_shared<CFileItem>(*item, tag.GetPath());

  if (item->IsFolder() && !tag.GetPath().empty())
  {
    auto scanItem{std::make_shared<CFileItem>(*item, tag.GetPath())};
    //! @todo get rid of "videos with versions as folder" hack to be able to fix in CFileItem::GetBaseMoviePath()
    if (tag.GetMediaType() == MEDIA::TYPE::MOVIE)
      scanItem->SetFolder(false);
    return scanItem;
  }
  return item;
}

// The disc title path of a movie or music video is below its disc, so the settings are taken from
// the disc's own path, as the scan does. A stack's settings are those of its first part, as
// GetScraperForPath() finds them.
std::string GetSettingsPath(std::string path)
{
  if (URIUtils::IsStack(path))
    path = XFILE::CStackDirectory::GetFirstStackedFile(path);
  if (URIUtils::IsDiscUrl(path))
    path = URIUtils::GetDiscFile(path);
  return path;
}

// The files a path stands for: the parts of a stack, and the disc that a playlist or title is on
std::vector<std::string> GetFiles(const std::string& path)
{
  std::vector<std::string> files{path};
  if (URIUtils::IsStack(path))
    XFILE::CStackDirectory::GetPaths(path, files);
  for (std::string& file : files)
  {
    if (URIUtils::IsDiscUrl(file))
      file = URIUtils::GetDiscFile(file);
  }
  return files;
}

bool IsMovieInLibrary(const CFileItem& item)
{
  return item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId > 0 &&
         item.GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::MOVIE;
}

// Whether a scan passes over a movie on this file, which then can't be added again on it
bool IsPassedOver(const CFileItem& item)
{
  return !VIDEO::IsVideo(item) ||
         (PLAYLIST::IsPlayList(item) && !URIUtils::HasExtension(item.GetPath(), ".strm")) ||
         CUtil::ExcludeFileOrFolder(item.GetPath(),
                                    CServiceBroker::GetSettingsComponent()
                                        ->GetAdvancedSettings()
                                        ->m_moviesExcludeFromScanRegExps,
                                    nullptr);
}

// Reads the stream details of a video again
bool ReadStreamDetails(CFileItem& item)
{
  const std::string path{item.GetPath()};
  if (URIUtils::IsDiscUrl(path))
    return XFILE::CDiscDirectoryHelper::ReadResolvedPlaylist(item);

  // Read as a file, a stack of disc playlists or titles has the length of its first disc only
  std::vector<std::string> parts;
  if (URIUtils::IsStack(path) && XFILE::CStackDirectory::GetPaths(path, parts) &&
      std::ranges::any_of(parts,
                          [](const std::string& part) { return URIUtils::IsDiscUrl(part); }))
    return VIDEO::CVideoInfoScanner::ReadDiscStack(item);

  return CDVDFileInfo::GetFileStreamDetails(&item);
}
} // unnamed namespace

CVideoLibraryRefreshingJob::CVideoLibraryRefreshingJob(std::shared_ptr<CFileItem> item,
                                                       bool forceRefresh,
                                                       bool refreshAll,
                                                       bool ignoreNfo /* = false */,
                                                       const std::string& searchTitle /* = "" */)
  : CVideoLibraryProgressJob(nullptr),
    m_item(std::move(item)),
    m_scanItem(GetScanItem(m_item)),
    m_path(m_scanItem ? m_scanItem->GetPath() : std::string{}),
    m_forceRefresh(forceRefresh),
    m_refreshAll(refreshAll),
    m_ignoreNfo(ignoreNfo),
    m_searchTitle(searchTitle)
{ }

CVideoLibraryRefreshingJob::~CVideoLibraryRefreshingJob() = default;

bool CVideoLibraryRefreshingJob::Equals(const CJob* job) const
{
  if (strcmp(job->GetType(), GetType()) != 0)
    return false;

  const CVideoLibraryRefreshingJob* refreshingJob = dynamic_cast<const CVideoLibraryRefreshingJob*>(job);
  if (refreshingJob == nullptr)
    return false;

  return m_path == refreshingJob->m_path;
}

bool CVideoLibraryRefreshingJob::UseDefaultVersion(CVideoDatabase& db)
{
  CVideoInfoTag current;
  if (!IsMovieInLibrary(*m_item) ||
      !db.GetMovieInfo({}, current, m_item->GetVideoInfoTag()->m_iDbId))
    return false;

  // The item can hold the default version and still be that of another file, as when it was opened
  // in the file view. The disc or the stack of discs that the version is on is no other file.
  const std::string file{current.m_strFileNameAndPath};
  const bool isScanned{GetFiles(m_scanItem->GetPath()) == GetFiles(file)};
  if (isScanned && m_item->GetVideoInfoTag()->m_strFileNameAndPath == file)
    return false;

  *m_item->GetVideoInfoTag() = current;
  m_item->SetDynPath(file);
  if (!isScanned)
  {
    m_scanItem = std::make_shared<CFileItem>(*m_item, file);
    m_scanItem->SetFolder(false);
  }
  return true;
}

bool CVideoLibraryRefreshingJob::Work(CVideoDatabase &db)
{
  auto& localizeStrings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  if (m_item == nullptr)
    return false;

  UseDefaultVersion(db);

  CLog::Log(LOGDEBUG,
            "CVideoLibraryRefreshingJob: refreshing '{}' (ignore nfo: {}, refresh all: {})",
            CURL::GetRedacted(m_scanItem->GetPath()), m_ignoreNfo, m_refreshAll);

  // determine the scraper for the item's path
  std::string settingsPath{m_scanItem->GetPath()};
  if (m_item->GetVideoContentType() == VideoDbContentType::MOVIES ||
      m_item->GetVideoContentType() == VideoDbContentType::MUSICVIDEOS)
    settingsPath = GetSettingsPath(settingsPath);
  VIDEO::SScanSettings scanSettings;
  CVideoDatabase::ScraperCache scrapers;
  ScraperPtr scraper = db.GetScraperForPath(settingsPath, scanSettings, &scrapers);
  if (!scraper && m_item->GetVideoContentType() == VideoDbContentType::MOVIE_SETS)
  {
    // Deal with refreshing movie set
    // Get movies in set
    CVideoInfoTag tag{*m_item->GetVideoInfoTag()};
    const int dbId{tag.m_iDbId};
    std::string setTitle{tag.GetTitle()};
    const std::string originalSetTitle{db.GetOriginalSetById(dbId)};
    CFileItemList movies;
    CVideoInfoTag movieTag;
    bool localFound{false};
    bool onlineFound{false};
    std::string overview{};

    if (db.GetMoviesBySet(m_item->GetPath(), movies, dbId))
    {
      // Scan each movie folder for an NFO file and get online information for a movie in the set
      for (const auto& movie : movies)
      {
        // Check not plugin
        if (!URIUtils::IsPlugin(movie->GetDynPath()))
        {
          // Use local scraper
          AddonPtr addon{};
          CServiceBroker::GetAddonMgr().GetAddon("metadata.local", addon, OnlyEnabled::CHOICE_YES);
          scraper = std::dynamic_pointer_cast<CScraper>(addon);

          // See if Movie NFO
          const CFileItem movieFile{*movie, movie->GetDynPath()};
          const auto nfo{std::make_unique<CVideoTagLoaderNFO>(movieFile, scraper, true)};
          if (nfo->HasInfo())
          {
            // Movie NFO found - see if it has set overview
            nfo->Load(tag, false);

            // Check set matches
            if (tag.m_set.GetTitle() == originalSetTitle)
            {
              localFound = true;
              if (tag.m_set.HasOverview())
                overview = tag.m_set.GetOverview();
            }
          }

          // Get online details (only if no movie.nfo containing set details found locally)
          if (!onlineFound && overview.empty() && !movie->GetVideoInfoTag()->GetTitle().empty())
          {
            scraper = db.GetScraperForPath(movie->GetDynPath(), scanSettings);
            if (!scraper)
              continue;
            std::vector<CScraperUrl> itemResultList;
            try
            {
              itemResultList = scraper->FindMovie(movie->GetVideoInfoTag()->GetTitle(),
                                                  movie->GetVideoInfoTag()->GetYear());
            }
            catch (const CScraperError&)
            {
              // a search that fails finds nothing for the set
            }
            if (!itemResultList.empty() &&
                scraper->GetVideoDetails({}, itemResultList.at(0), true /*fMovie*/, tag) &&
                tag.m_set.HasTitle())
            {
              onlineFound = true;
              if (overview.empty())
                overview = tag.m_set.GetOverview();
            }
          }
        }
      }
    }

    // UpdateSetInTag will update set art using the following:
    // 1 Local files
    // 2 Set.nfo <art> tag
    // 3 Online scraper (already populated above)
    bool setUpdated{CVideoInfoScanner::UpdateSetInTag(tag)};

    // Nothing found to update with
    if (!localFound && !onlineFound && !setUpdated)
      return false;

    // tag now contains up-to-date set title
    if (tag.m_set.HasTitle())
      overview = tag.m_set.GetOverview();
    db.AddSet(tag.m_set.GetTitle(), overview, tag.m_set.GetOriginalTitle(),
              tag.m_set.GetSortTitle());

    // Update set art
    ART::Artwork movieSetArt;
    if (tag.m_set.HasArt())
      movieSetArt = tag.m_set.GetArt();
    db.SetArtForItem(dbId, MEDIA::TYPE::VIDEO_COLLECTION, movieSetArt);

    // Refresh (for video info dialog)
    m_item->ClearArt();
    db.GetSetInfo(dbId, tag);
    m_item->SetFromVideoInfoTag(tag);
    return true;
  }

  if (!scraper)
    return false;

  // A movie can't be added again if its folder is for something else, such as that of a version
  // added from elsewhere
  if (IsMovieInLibrary(*m_item) && scraper->Content() != ADDON::ContentType::MOVIES)
    return false;

  if (URIUtils::IsPlugin(m_scanItem->GetPath()) &&
      !XFILE::CPluginDirectory::IsMediaLibraryScanningAllowed(TranslateContent(scraper->Content()),
                                                              m_scanItem->GetPath()))
  {
    CLog::Log(LOGINFO,
              "CVideoLibraryRefreshingJob: Plugin '{}' does not support media library scanning and "
              "refreshing",
              CURL::GetRedacted(m_scanItem->GetPath()));
    return false;
  }

  // copy the scraper in case we need it again
  ScraperPtr originalScraper(scraper);

  // a tv show, rather than one of its seasons or episodes, is refreshed as a movie is: removed and
  // added again
  const bool isTvShow{scraper->Content() == ADDON::ContentType::TVSHOWS &&
                      m_item->HasVideoInfoTag() &&
                      m_item->GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::TV_SHOW};

  // get the item's correct title
  std::string itemTitle = m_searchTitle;
  if (itemTitle.empty())
    itemTitle = m_scanItem->GetMovieName(scanSettings.parent_name_root);

  CScraperUrl scraperUrl;
  bool needsRefresh = m_forceRefresh;
  bool hasDetails = false;
  bool ignoreNfo = m_ignoreNfo;

  // run this in a loop in case we need to refresh again
  bool failure = false;
  bool lookUpByIds{true};
  // a title the user enters is searched for in place of one embedded in the file
  bool useEmbeddedTitle{m_searchTitle.empty()};
  bool askedForLocalInfo{false};
  bool isUrlFound{false}; // by a search
  do
  {
    std::unique_ptr<CVideoInfoTag> pluginTag;
    std::unique_ptr<KODI::ART::Artwork> pluginArt;
    std::string embeddedTitle;
    int embeddedYear{-1};
    bool hasFullNfo{false};

    if (!ignoreNfo)
    {
      // check if there's an NFO for the item
      CInfoScanner::InfoType nfoResult = CInfoScanner::InfoType::NONE;
      bool haveLoader{false};
      if (const std::unique_ptr<VIDEO::IVideoInfoTagLoader> loader{
              VIDEO::CVideoInfoTagLoaderFactory::CreateLoader(
                  *m_scanItem, scraper, scanSettings.parent_name_root, m_forceRefresh)};
          loader)
      {
        haveLoader = true;
        std::unique_ptr<CVideoInfoTag> tag(new CVideoInfoTag());
        nfoResult = loader->Load(*tag, false);
        hasFullNfo = nfoResult == CInfoScanner::InfoType::FULL;

        // keep some properties only if advancedsettings.xml says so
        const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
        if (!advancedSettings->m_bVideoLibraryImportWatchedState)
          tag->ResetPlayCount();
        if (!advancedSettings->m_bVideoLibraryImportResumePoint)
          tag->SetResumePoint(CBookmark());

        if (nfoResult == CInfoScanner::InfoType::FULL && m_scanItem->IsPlugin() &&
            scraper->IsLocalInformationOnly())
        {
          // get video info and art from plugin source with metadata.local scraper
          if (scraper->Content() == ADDON::ContentType::TVSHOWS && !m_scanItem->IsFolder() &&
              tag->m_iIdShow < 0)
            // preserve show_id for episode
            tag->m_iIdShow = m_item->GetVideoInfoTag()->m_iIdShow;
          pluginTag = std::move(tag);
          CVideoTagLoaderPlugin* nfo = dynamic_cast<CVideoTagLoaderPlugin*>(loader.get());
          if (nfo && nfo->GetArt())
            pluginArt = std::move(nfo->GetArt());
        }
        else if (nfoResult == CInfoScanner::InfoType::URL ||
                 nfoResult == CInfoScanner::InfoType::COMBINED)
          scraperUrl = loader->ScraperUrl();
        else if (nfoResult == CInfoScanner::InfoType::TITLE)
        {
          embeddedTitle = tag->GetTitle();
          embeddedYear = tag->GetYear();
        }
      }

      static constexpr std::array NFO_RESULTS{"none",     "full",      "url",  "override",
                                              "combined", "error nfo", "title"};
      const auto result{static_cast<size_t>(nfoResult)};
      CLog::Log(LOGDEBUG, "CVideoLibraryRefreshingJob: {} gave '{}' for '{}'",
                haveLoader ? "a tag loader" : "no tag loader",
                result < NFO_RESULTS.size() ? NFO_RESULTS[result] : "?",
                CURL::GetRedacted(m_scanItem->GetPath()));

      // if there's no NFO remember it in case we have to refresh again
      if (nfoResult == CInfoScanner::InfoType::ERROR_NFO)
        ignoreNfo = true;
      // a movie's or tv show's embedded title or override nfo still needs its details looked up
      else if (nfoResult != CInfoScanner::InfoType::NONE &&
               ((scraper->Content() != ADDON::ContentType::MOVIES && !isTvShow) ||
                (nfoResult != CInfoScanner::InfoType::TITLE &&
                 nfoResult != CInfoScanner::InfoType::OVERRIDE)))
        hasDetails = true;

      // if we are performing a forced refresh ask the user to choose between using the local
      // information and a valid scraper. A local scraper has nothing to refresh from, and an nfo
      // the scraper failed on is ignored anyway. Without an nfo the answer still covers episode
      // nfos and season art, an nfo the lookup above can miss (folder items, or parent_name
      // differing from parent_name_root) and local art.
      if (needsRefresh && !askedForLocalInfo && IsModal() && !scraper->IsLocalInformationOnly() &&
          nfoResult != CInfoScanner::InfoType::ERROR_NFO &&
          (nfoResult != CInfoScanner::InfoType::NONE ||
           scraper->Content() == ADDON::ContentType::TVSHOWS ||
           VIDEO::IsBrowsableFolder(*m_scanItem) ||
           scanSettings.parent_name != scanSettings.parent_name_root ||
           HasLocalArt(*m_scanItem, scraper->Content(), scanSettings.parent_name)))
      {
        int heading = 20159;
        if (scraper->Content() == ADDON::ContentType::MOVIES)
          heading = 13346;
        else if (scraper->Content() == ADDON::ContentType::TVSHOWS)
          heading = m_scanItem->IsFolder() ? 20351 : 20352;
        else if (scraper->Content() == ADDON::ContentType::MUSICVIDEOS)
          heading = 20393;
        askedForLocalInfo = true;
        if (CGUIDialogYesNo::ShowAndGetInput(heading, 20446))
        {
          hasDetails = false;
          hasFullNfo = false;
          ignoreNfo = true;
          scraperUrl.Clear();
          scraper = originalScraper;
        }
      }
    }

    // no need to re-fetch the episode guide for episodes
    if (scraper->Content() == ADDON::ContentType::TVSHOWS && !m_scanItem->IsFolder())
      hasDetails = true;

    // Without anyone to choose from what a search finds, a movie or tv show is looked up by the ids
    // it already has, as a search by its title may find another or nothing
    CScraper::UniqueIDs uniqueIDs;
    if (lookUpByIds && !hasDetails && !IsModal() && m_searchTitle.empty() &&
        !scraper->IsLocalInformationOnly() &&
        (scraper->Content() == ADDON::ContentType::MOVIES || isTvShow) && m_item->HasVideoInfoTag())
    {
      for (const auto& [type, value] : m_item->GetVideoInfoTag()->GetUniqueIDs())
      {
        if (!value.empty())
          uniqueIDs.try_emplace(type, value);
      }
    }

    // An id in the name of a movie in the library is what a scan looks it up by, so there is
    // nothing to choose either
    const bool isMovieInLibrary{scraper->Content() == ADDON::ContentType::MOVIES &&
                                m_item->HasVideoInfoTag() &&
                                m_item->GetVideoInfoTag()->m_iDbId > 0};
    if (isMovieInLibrary && lookUpByIds && !hasDetails && uniqueIDs.empty() &&
        !scraper->IsLocalInformationOnly())
    {
      // The scan is given the disc of a movie. With another movie on it, its name doesn't tell
      // which of them the id is of, unlike a title that is entered.
      const std::string file{m_scanItem->GetPath()};
      const std::string disc{URIUtils::IsDiscUrl(file) ? URIUtils::GetDiscFile(file) : file};
      const auto isOther{[id = m_item->GetVideoInfoTag()->m_iDbId](int idMedia)
                         { return idMedia > 0 && idMedia != id; }};
      const bool isNamed{!useEmbeddedTitle ||
                         (!isOther(db.GetVideoVersionInfo(disc).m_idMedia) &&
                          std::ranges::none_of(URIUtils::GetDiscTitlesPaths(disc),
                                               [&db, &isOther](const std::string& titles)
                                               {
                                                 return std::ranges::any_of(
                                                     db.GetPlaylistsByPath(titles),
                                                     [&isOther](const auto& playlist)
                                                     {
                                                       return playlist.mediaType ==
                                                                  VideoDbContentType::MOVIES &&
                                                              isOther(playlist.idMedia);
                                                     });
                                               }))};

      std::string type;
      std::string id;
      if (isNamed &&
          ((useEmbeddedTitle &&
            CFilenameAttributes(URIUtils::GetFileName(disc), nullptr).GetIdentifier(type, id)) ||
           CFilenameAttributes(itemTitle, nullptr).GetIdentifier(type, id)))
        uniqueIDs.try_emplace(type, id);
    }

    // if we don't have an url or need to refresh anyway do the web search
    if (!hasDetails && uniqueIDs.empty() && (needsRefresh || !scraperUrl.HasUrls()))
    {
      SetTitle(StringUtils::Format(localizeStrings.Get(197), scraper->Name()));
      SetText(itemTitle);
      SetProgress(0);

      // try adding by filename identifier
      if (!isMovieInLibrary && !scraper->IsLocalInformationOnly() &&
          CFilenameAttributes(itemTitle, nullptr).HasIdentifier())
      {
        CFileItemList items;
        items.Add(m_scanItem);
        items.SetPath(m_scanItem->IsFolder() ? URIUtils::GetParentPath(m_scanItem->GetPath())
                                             : URIUtils::GetDirectory(m_scanItem->GetPath()));
        VIDEO::CVideoInfoScanner scanner;
        if (scanner.RetrieveVideoInfo(items, scanSettings.parent_name_root, scraper->Content(),
                                      !ignoreNfo, nullptr, m_refreshAll, GetProgressDialog()))
        {
          if (m_scanItem != m_item)
          {
            // the scan may have chosen one of a disc's playlists
            m_item->SetDynPath(m_scanItem->GetDynPath());
            *m_item->GetVideoInfoTag() = *m_scanItem->GetVideoInfoTag();
            m_item->SetArt(m_scanItem->GetArt());
          }
          // the scraper's tag doesn't tell that the file is the movie's default version
          if (scraper->Content() == ADDON::ContentType::MOVIES)
            db.GetMovieInfo(m_scanItem->GetDynPath(), *m_item->GetVideoInfoTag());
          return true;
        }
      }

      // try to find a matching item
      std::vector<CScraperUrl> itemResultList;
      const bool useTagTitle{useEmbeddedTitle && !ignoreNfo && !embeddedTitle.empty()};
      bool searched{true};
      try
      {
        itemResultList = scraper->FindMovie(useTagTitle ? embeddedTitle : itemTitle,
                                            useTagTitle ? embeddedYear : -1);
      }
      catch (const CScraperError&)
      {
        searched = false;
      }

      // close the progress dialog
      MarkFinished();

      if (searched)
      {
        // there are multiple matches for the item
        if (!itemResultList.empty())
        {
          // choose the first match
          if (!IsModal())
            scraperUrl = itemResultList.at(0);
          else
          {
            // ask the user what to do
            CGUIDialogSelect* selectDialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
            selectDialog->Reset();
            selectDialog->SetHeading(scraper->Content() == ADDON::ContentType::TVSHOWS ? 20356
                                                                                       : 196);
            for (const auto& itemResult : itemResultList)
              selectDialog->Add(itemResult.GetTitle());
            selectDialog->EnableButton(true, 413); // "Manual"
            selectDialog->Open();

            // check if the user has chosen one of the results
            int selectedItem = selectDialog->GetSelectedItem();
            if (selectedItem >= 0)
              scraperUrl = itemResultList.at(selectedItem);
            // the user hasn't chosen one of the results and but has chosen to manually enter a title to use
            else if (selectDialog->IsButtonPressed())
            {
              // ask the user to input a title to use
              if (!CGUIKeyboardFactory::ShowAndGetInput(
                      itemTitle,
                      localizeStrings.Get(
                          scraper->Content() == ADDON::ContentType::TVSHOWS ? 20357 : 16009),
                      false))
                return false;

              // go through the whole process again
              useEmbeddedTitle = false;
              lookUpByIds = true; // the title may have an id
              needsRefresh = true;
              continue;
            }
            // nothing else we can do
            else
              return false;
          }

          isUrlFound = true;
          CLog::Log(LOGDEBUG, "CVideoLibraryRefreshingJob: user selected item '{}' with URL '{}'",
                    scraperUrl.GetTitle(), scraperUrl.GetFirstThumbUrl());
        }
      }
      else if (!VIDEO::CVideoInfoScanner::DownloadFailed(GetProgressDialog()))
      {
        failure = true;
        break;
      }
    }

    // if the URL is still empty, check whether or not we're allowed
    // to prompt and ask the user to input a new search title
    if (!hasDetails && uniqueIDs.empty() && !scraperUrl.HasUrls())
    {
      // a local scraper has nothing to search, so another title cannot help and asking for one
      // would only bring us back here
      if (IsModal() && !scraper->IsLocalInformationOnly())
      {
        // ask the user to input a title to use
        if (!CGUIKeyboardFactory::ShowAndGetInput(
                itemTitle,
                localizeStrings.Get(
                    scraper->Content() == ADDON::ContentType::TVSHOWS ? 20357 : 16009),
                false))
          return false;

        // go through the whole process again
        useEmbeddedTitle = false;
        lookUpByIds = true; // the title may have an id
        needsRefresh = true;
        continue;
      }

      // nothing else we can do
      failure = true;
      break;
    }

    // A movie or tv show is removed before it is added again, so its details are read first. One the
    // scraper can't give them for, as when its site doesn't answer, is left as it is.
    if ((scraper->Content() == ADDON::ContentType::MOVIES || isTvShow) &&
        (scraperUrl.HasUrls() || !uniqueIDs.empty()))
    {
      // the search closed a modal progress dialog, and the download pumps the GUI through it
      SetTitle(localizeStrings.Get(198));
      SetText(itemTitle);
      SetProgress(0);

      CVideoInfoTag details;
      const bool found{scraper->GetVideoDetails(uniqueIDs, scraperUrl, true /*fMovie*/, details)};
      // A lookup can end without seeing a cancel, and the movie is removed next
      if (IsCancelled())
        return false;
      if (!found)
      {
        // A scraper that can't look the movie up by its ids is searched for it as before
        if (!uniqueIDs.empty())
        {
          lookUpByIds = false;
          needsRefresh = true;
          continue;
        }
        CLog::Log(LOGWARNING,
                  "CVideoLibraryRefreshingJob: no details found for '{}', so it is left as it is",
                  CURL::GetRedacted(m_scanItem->GetPath()));
        failure = true;
        break;
      }

      // The search made when the ids lookup failed may have found another film, unless the user has
      // chosen it
      if (!lookUpByIds && !IsModal() && m_item->HasVideoInfoTag() &&
          m_item->GetVideoInfoTag()->HasConflictingUniqueID(details))
      {
        CLog::Log(LOGWARNING,
                  "CVideoLibraryRefreshingJob: the details found for '{}' are of another film by "
                  "their ids, so it is left as it is",
                  CURL::GetRedacted(m_scanItem->GetPath()));
        failure = true;
        break;
      }
    }

    // all this was looked up for the default version, so if that has changed it has to be again
    if (UseDefaultVersion(db))
      return Work(db);

    // put together the list of items to refresh
    std::string path = m_scanItem->GetPath();
    std::string discFile;
    std::string titlesPath; // where the disc's playlists or titles are stored
    std::string discStack;
    std::string stackPath; // the stack as it is added again, perhaps to another movie
    bool inPlace{false}; // where another movie is on the disc too
    std::optional<std::set<int>> titlesToStore; // where only some may be chosen again
    CFileItemList items;
    if (m_item->HasVideoInfoTag() && m_item->GetVideoInfoTag()->m_iDbId > 0)
    {
      // a movie on a bluray or dvd is refreshed from its disc, so that its playlists or titles are
      // chosen again. Older versions stored the disc itself (the ISO, index.bdmv or VIDEO_TS.IFO).
      if (const std::string & filePath{m_item->GetVideoInfoTag()->m_strFileNameAndPath};
          scraper->Content() == ADDON::ContentType::MOVIES)
      {
        if (XFILE::CStackDirectory::HasDiscPart(filePath))
          discStack = filePath;
        const std::string discUrl{::UTILS::DISCS::GetDiscUrl(filePath)};
        const bool isDvd{URIUtils::IsProtocol(discUrl, "dvd")};
        const bool isTitle{URIUtils::IsDiscUrl(filePath)};
        if (isTitle)
          discFile = URIUtils::GetDiscFile(filePath);
        else if (VIDEO::UTILS::IsUnresolvedDisc(CFileItem{filePath, false}))
          discFile = filePath;

        // A disc that another movie is on too, or a version or extra of one, would be found as that
        // movie once this one is removed. So this one isn't, and stays on its own file.
        const std::string disc{isTitle ? URIUtils::GetDiscFile(filePath) : filePath};
        std::string titlesPathIds;
        for (const std::string& titles : URIUtils::GetDiscTitlesPaths(disc))
          titlesPathIds += std::to_string(db.GetPathId(titles)) + ',';
        if (!titlesPathIds.empty() &&
            db.GetSingleValueInt(db.PrepareSQL(
                "SELECT COUNT(1) FROM videoversion "
                "JOIN files ON files.idFile = videoversion.idFile "
                "JOIN movie ON movie.idMovie = videoversion.idMedia "
                "WHERE (files.idPath IN (%s-1) OR files.idFile = %i) AND "
                "videoversion.media_type = '%s' AND movie.idMovie <> %i",
                titlesPathIds.c_str(), db.GetVideoVersionInfo(disc).m_idFile,
                MEDIA::NameOf(MEDIA::TYPE::MOVIE).c_str(), m_item->GetVideoInfoTag()->m_iDbId)) > 0)
        {
          discFile.clear();
          inPlace = true;
          // on its own file and with the settings of that, also when another of its versions was
          // asked for, or made the default since
          db.GetMovieInfo({}, *m_item->GetVideoInfoTag(), m_item->GetVideoInfoTag()->m_iDbId);
          db.GetScraperForPath(GetSettingsPath(m_item->GetVideoInfoTag()->m_strFileNameAndPath),
                               scanSettings, &scrapers);
        }

        // Only those titles of a dvd that surely are the movie or a version of it are stored, so
        // the user may have chosen another, which is kept. A full nfo decides for itself.
        if (isDvd && !discFile.empty() && !hasFullNfo)
          titlesToStore = GetTitlesToStore(discFile);
        if (isTitle && titlesToStore &&
            !titlesToStore->contains(URIUtils::GetDiscTitleFromPath(filePath)))
          discFile.clear();
        if (!discFile.empty())
          titlesPath = URIUtils::GetDiscTitlePath(discUrl);
      }

      // for a tvshow we need to handle all paths of it
      std::vector<std::string> tvshowPaths;
      if (m_item->GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::TV_SHOW && m_refreshAll &&
          db.GetPathsLinkedToTvShow(m_item->GetVideoInfoTag()->m_iDbId, tvshowPaths))
      {
        for (const auto& tvshowPath : tvshowPaths)
        {
          items.Add(std::make_shared<CFileItem>(tvshowPath, *m_item->GetVideoInfoTag()));
        }
      }
      else if (!discFile.empty())
        items.Add(std::make_shared<CFileItem>(discFile, false));
      // otherwise just add a copy of the item
      else
        items.Add(std::make_shared<CFileItem>(*m_item->GetVideoInfoTag()));

      // update the path to the real path (instead of a videodb:// one)
      path = discFile.empty() ? m_item->GetVideoInfoTag()->m_strPath : discFile;
    }
    else
      items.Add(std::make_shared<CFileItem>(*m_scanItem));

    // A movie is only removed if it can be added again on the file it's scanned from
    if (IsMovieInLibrary(*m_item) && IsPassedOver(*items[0]))
    {
      CLog::Log(
          LOGWARNING,
          "CVideoLibraryRefreshingJob: a scan passes over '{}', so its movie is left as it is",
          CURL::GetRedacted(items[0]->GetPath()));
      failure = true;
      break;
    }

    // before we start downloading all the necessary information cleanup any existing artwork and hashes
    CTextureDatabase textureDb;
    if (textureDb.Open())
    {
      for (const auto& artwork : m_item->GetArt())
        textureDb.InvalidateCachedTexture(artwork.second);

      textureDb.Close();
    }
    m_item->ClearArt();

    // an item created from a video info tag is given the default icon, which is not art to save
    for (const auto& item : items)
      item->ClearArt();

    // set the proper path of the list of items to lookup
    items.SetPath(VIDEO::IsBrowsableFolder(*m_scanItem) ? URIUtils::GetParentPath(path)
                                                        : URIUtils::GetDirectory(path));

    int headingLabel = 198;
    if (scraper->Content() == ADDON::ContentType::TVSHOWS)
    {
      if (m_scanItem->IsFolder())
        headingLabel = 20353;
      else
        headingLabel = 20361;
    }
    else if (scraper->Content() == ADDON::ContentType::MUSICVIDEOS)
      headingLabel = 20394;

    // prepare the progress dialog for downloading all the necessary information
    SetTitle(localizeStrings.Get(headingLabel));
    SetText(itemTitle);
    SetProgress(0);

    const int origDbId{m_item->GetVideoInfoTag()->m_iDbId};
    // Read from the database, as a scan may have added versions or extras to the movie since the
    // item was read, such as while its information dialog was open. The movie's own file is one
    // of its assets.
    const bool hasAdditionalAssets{
        m_item->HasVideoVersions() || m_item->HasVideoExtras() ||
        (origDbId > 0 && scraper->Content() == ADDON::ContentType::MOVIES &&
         db.GetSingleValueInt(db.PrepareSQL(
             "SELECT COUNT(1) FROM videoversion WHERE idMedia = %i AND media_type = '%s'", origDbId,
             MEDIA::NameOf(MEDIA::TYPE::MOVIE).c_str())) > 1)};

    // the watched state of the disc, carried over if a single playlist is found on it again, or of
    // the stack of discs, which is of other playlists or titles where it was stored as the discs
    CVideoDatabase::FileRecord discFileState;
    CBookmark discResumePoint;
    VECBOOKMARKS discBookmarks;
    if (!discFile.empty() || !discStack.empty())
    {
      // Read from the database, as it may have been played since the item was
      CVideoInfoTag tag;
      if (db.GetFileInfo(m_item->GetVideoInfoTag()->m_strFileNameAndPath, tag))
      {
        discFileState = {.m_idFile = tag.m_iFileId,
                         .m_playCount = tag.GetPlayCount(),
                         .m_lastPlayed = tag.m_lastPlayed,
                         .m_dateAdded = tag.m_dateAdded};
        db.GetResumeBookMark(tag.m_strFileNameAndPath, discResumePoint);
        db.GetBookMarksForFile(tag.m_strFileNameAndPath, discBookmarks);
      }
    }

    // A movie or episode is added again for the same files, so the hashes of its folders are kept
    // and the next scan doesn't look at them again. They are cleared should adding it again fail.
    std::string mediaPath;

    // remove any existing data for the item we're going to refresh
    bool removed{false};
    if (origDbId > 0 && !inPlace)
    {
      removed = true;
      if (scraper->Content() == ADDON::ContentType::MOVIES)
      {
        mediaPath = db.GetSingleValue(
            db.PrepareSQL("SELECT strPath FROM path JOIN files ON files.idPath = path.idPath "
                          "JOIN movie ON movie.idFile = files.idFile WHERE movie.idMovie = %i",
                          origDbId));

        // removed with the disc's versions or not at all, so that it's left whole if that fails
        db.BeginTransaction();

        // the disc's other playlists are chosen again along with it. So is a version that is the
        // disc itself, by which the scan would take the movie for still there.
        bool unlinked{true};
        if (!discFile.empty())
        {
          CFileItemList versions;
          unlinked = db.GetVideoVersions(VideoDbContentType::MOVIES, origDbId, versions,
                                         VideoAssetType::VERSION);
          for (const auto& version : versions)
          {
            // the default version goes with the movie
            const int idFile{version->GetVideoInfoTag()->m_iDbId};
            const std::string versionPath{version->GetDynPath()};
            if ((versionPath == discFile ||
                 (URIUtils::GetDiscFile(versionPath) == discFile &&
                  (!titlesToStore ||
                   titlesToStore->contains(URIUtils::GetDiscTitleFromPath(versionPath))))) &&
                !db.IsDefaultVideoVersion(idFile))
              unlinked =
                  unlinked && db.UnlinkVideoAsset(idFile, DeleteMovieHashAction::HASH_PRESERVE);
          }
        }
        // one that can't be removed is found by the scan, and left as it is
        removed = unlinked &&
                  db.DeleteMovie(origDbId, DeleteMovieCascadeAction::DEFAULT_VERSION,
                                 DeleteMovieHashAction::HASH_PRESERVE) &&
                  db.CommitTransaction();
        if (!removed)
        {
          db.RollbackTransaction();
          // A commit whose answer was lost, along with the connection to the server, may have been
          // made. If that can't be asked either, the movie is taken for still there.
          std::vector<int> ids;
          removed =
              db.GetIntValues(
                  db.PrepareSQL("SELECT idMovie FROM movie WHERE idMovie = %i", origDbId), ids) &&
              ids.empty();
        }
      }
      else if (scraper->Content() == ADDON::ContentType::MUSICVIDEOS)
        db.DeleteMusicVideo(origDbId);
      else if (scraper->Content() == ADDON::ContentType::TVSHOWS)
      {
        if (!m_scanItem->IsFolder())
        {
          mediaPath = db.GetSingleValue(db.PrepareSQL(
              "SELECT strPath FROM path JOIN files ON files.idPath = path.idPath "
              "JOIN episode ON episode.idFile = files.idFile WHERE episode.idEpisode = %i",
              origDbId));
          db.DeleteEpisode(origDbId, false, DeleteMovieHashAction::HASH_PRESERVE);
        }
        else if (m_item->GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::SEASON)
          db.DeleteSeason(origDbId);
        else if (m_refreshAll)
          db.DeleteTvShow(origDbId);
        else
          removed = false;
      }
      else
        removed = false;
    }

    if (pluginTag || pluginArt)
    {
      // set video info and art from plugin source with metadata.local scraper to items
      for (auto &i: items)
      {
        if (pluginTag)
          *i->GetVideoInfoTag() = *pluginTag;
        if (pluginArt)
          i->SetArt(*pluginArt);
      }
    }

    // finally download the information for the item. A movie's extras are added once its old
    // versions and extras are its own again, so that those already there are seen.
    VIDEO::CVideoInfoScanner scanner;
    if (isUrlFound)
      scanner.PreferUrl();
    scanner.DeferMovieExtras();
    scanner.UseScrapers(scrapers);
    scanner.LookUpBy(uniqueIDs);
    if (removed && scraper->Content() == ADDON::ContentType::MOVIES)
      scanner.SetRefreshedFile(m_item->GetVideoInfoTag()->m_strFileNameAndPath);
    if (inPlace)
      scanner.RefreshInPlace(origDbId);
    // Other movies on the same discs that were watched, which keep that. An nfo can give one a play
    // count or resume point that isn't its own, so this is read before the scan.
    auto watchedStacks{db.GetMoviesOfDiscStack(discStack)};
    std::erase_if(watchedStacks,
                  [&db](const auto& stack)
                  {
                    CVideoInfoTag tag;
                    VECBOOKMARKS bookmarks;
                    db.GetBookMarksForFile(stack.second, bookmarks);
                    return bookmarks.empty() && db.GetFileInfo(stack.second, tag) &&
                           tag.GetPlayCount() <= 0 && !tag.GetResumePoint().IsSet();
                  });

    if (!scanner.RetrieveVideoInfo(items, scanSettings.parent_name_root, scraper->Content(),
                                   !ignoreNfo, scraperUrl.HasUrls() ? &scraperUrl : nullptr,
                                   m_refreshAll, GetProgressDialog()))
    {
      // something went wrong
      MarkFinished();
      m_removedItem = removed || inPlace;

      if (!mediaPath.empty())
        db.InvalidatePathHash(mediaPath);

      // The movie has been removed. Remove its other versions and extras too, as removing it from
      // the library would, rather than leave them attached to a movie that no longer exists.
      if (removed && hasAdditionalAssets && scraper->Content() == ADDON::ContentType::MOVIES)
        db.DeleteMovie(origDbId, DeleteMovieCascadeAction::ALL_ASSETS);

      // check if the user cancelled
      if (!IsCancelled() && IsModal())
        HELPERS::ShowOKDialogText(CVariant{195}, CVariant{itemTitle});

      return false;
    }

    // retrieve the updated information from the database
    if (scraper->Content() == ADDON::ContentType::MOVIES)
    {
      // the disc's main playlist may differ from the one refreshed, so the movie is found by the
      // disc's playlists, as a file left by an older version's disc entry shadows the disc itself
      const int playlistPathId{discFile.empty() ? -1 : db.GetPathId(titlesPath)};
      int idMovie{0};
      bool isOnlyStack{false};
      if (!discStack.empty())
      {
        auto stacks{db.GetMoviesOfDiscStack(discStack)};
        // None is added when the same refresh was queued twice
        if (const auto added{scanner.GetAddedPaths()}; !added.empty())
          std::erase_if(stacks, [&added](const auto& stack)
                        { return std::ranges::find(added, stack.second) == added.end(); });
        auto stack{std::ranges::find(stacks, discStack, &std::pair<int, std::string>::second)};
        if (stack == stacks.end() && stacks.size() == 1)
          stack = stacks.begin();
        isOnlyStack = stack != stacks.end();
        if (isOnlyStack)
          std::tie(idMovie, stackPath) = *stack;
        else if (!stacks.empty() &&
                 std::ranges::all_of(stacks, [&stacks](const auto& other)
                                     { return other.first == stacks.front().first; }))
          std::tie(idMovie, stackPath) = stacks.front();
      }
      else if (playlistPathId >= 0)
        idMovie = db.GetSingleValueInt(
            db.PrepareSQL("SELECT idMovie FROM movie JOIN files ON files.idFile = "
                          "movie.idFile WHERE files.idPath = %i",
                          playlistPathId));
      if (idMovie > 0 && db.GetMovieInfo(stackPath, *m_item->GetVideoInfoTag(), idMovie))
      {
        const CVideoInfoTag& tag{*m_item->GetVideoInfoTag()};

        // it is only known which playlist was watched when the disc, or stack, has just the one.
        // What was watched of a movie already on the stack's playlists is its own.
        const bool isFoundAgain{
            discStack.empty()
                ? db.GetSingleValueInt(db.PrepareSQL(
                      "SELECT COUNT(1) FROM videoversion "
                      "JOIN files ON files.idFile = videoversion.idFile "
                      "WHERE files.idPath = %i AND videoversion.media_type = '%s' AND "
                      "videoversion.itemType = %i",
                      playlistPathId, MEDIA::NameOf(MEDIA::TYPE::MOVIE).c_str(),
                      static_cast<int>(VideoAssetType::VERSION))) == 1
                : isOnlyStack && std::ranges::find(watchedStacks, stackPath,
                                                   &std::pair<int, std::string>::second) ==
                                     watchedStacks.end()};
        if (discFileState.m_idFile > 0 && tag.m_iFileId != discFileState.m_idFile && isFoundAgain)
        {
          // the play count or last played date that an nfo gave the playlist stays when the disc
          // had none
          if (discFileState.m_playCount <= 0)
            discFileState.m_playCount = tag.GetPlayCount();
          if (!discFileState.m_lastPlayed.IsValid())
            discFileState.m_lastPlayed = tag.m_lastPlayed;

          // UNKNOWN, as with MOVIES SetFileForMovie() keeps the old file and its settings when the
          // new one is already a version of the movie, which the playlist is. This moves the file's
          // state and settings and removes the old file, which takes its bookmarks with it, so they
          // are added again before the move is committed.
          db.BeginTransaction();
          db.SetAnnounceFileChanges(false);
          const std::string path{tag.m_strFileNameAndPath};
          if (db.SetFileForMedia(path, VideoDbContentType::UNKNOWN, idMovie, discFileState) > 0 &&
              (!discResumePoint.IsSet() ||
               db.AddBookMarkToFile(path, discResumePoint, CBookmark::RESUME)) &&
              std::ranges::all_of(discBookmarks, [&db, &path](const CBookmark& bookmark)
                                  { return db.AddBookMarkToFile(path, bookmark); }))
          {
            db.CommitTransaction();
            db.GetMovieInfo(stackPath, *m_item->GetVideoInfoTag(), idMovie);
          }
          else
            db.RollbackTransaction();
          db.SetAnnounceFileChanges(true);
        }
        m_item->SetDynPath(m_item->GetVideoInfoTag()->m_strFileNameAndPath);
      }
      // the file it was added on may be another than the item's: its nfo may have put it on a
      // playlist of the disc, or another version was made the default in the information dialog
      else if (db.GetMovieInfo(items[0]->GetDynPath(), *m_item->GetVideoInfoTag()))
      {
        if (!discFile.empty())
          m_item->SetDynPath(m_item->GetVideoInfoTag()->m_strFileNameAndPath);
      }
      else
        db.GetMovieInfo(inPlace ? items[0]->GetPath() : m_scanItem->GetPath(),
                        *m_item->GetVideoInfoTag());
    }
    else if (scraper->Content() == ADDON::ContentType::MUSICVIDEOS)
      db.GetMusicVideoInfo(m_scanItem->GetPath(), *m_item->GetVideoInfoTag());
    else if (scraper->Content() == ADDON::ContentType::TVSHOWS)
    {
      // update tvshow/season info to get updated episode numbers
      if (m_scanItem->IsFolder())
      {
        // Note: don't use any database ids (m_iDbId, m_idSeason, m_IdShow) of m_item's video
        // info tag here. The db information might have been deleted and recreated afterwards,
        // invalidating the old db ids and m_item is not (yet) updated at this point.
        bool hasInfo = false;
        const CVideoInfoTag* videoTag = m_item->GetVideoInfoTag();
        if (videoTag && videoTag->GetMediaType() == MEDIA::TYPE::SEASON && videoTag->m_iSeason != -1)
          hasInfo = db.GetSeasonInfo(m_scanItem->GetPath(), videoTag->m_iSeason,
                                     *m_item->GetVideoInfoTag(), m_item.get());
        if (!hasInfo)
          db.GetTvShowInfo(m_scanItem->GetPath(), *m_item->GetVideoInfoTag());
      }
      else
        db.GetEpisodeInfo(m_scanItem->GetPath(), *m_item->GetVideoInfoTag());
    }

    if (hasAdditionalAssets)
    {
      // the versions kept from before the refresh are not scanned, so their stream details are
      // read again here
      CFileItemList keptVersions;
      if ((removed || inPlace) && scraper->Content() == ADDON::ContentType::MOVIES)
        db.GetVideoVersions(VideoDbContentType::MOVIES, origDbId, keptVersions,
                            VideoAssetType::VERSION);

      const auto videoTag{m_item->GetVideoInfoTag()};
      // A movie refreshed in place still has the file refreshed too
      erase_if(keptVersions, [videoTag](const std::shared_ptr<CFileItem>& version)
               { return version->GetDynPath() == videoTag->m_strFileNameAndPath; });
      db.UpdateAssetsOwner(videoTag->GetMediaType(), origDbId, videoTag->m_iDbId);

      // With a version kept that is on another disc than the one refreshed, the movie the disc was
      // added as again isn't named by it
      if (videoTag->m_iDbId > 0 &&
          std::ranges::any_of(keptVersions,
                              [&videoTag](const auto& version)
                              {
                                return !URIUtils::CompareDiscPaths(version->GetDynPath(),
                                                                   videoTag->m_strFileNameAndPath);
                              }))
      {
        CGUIDialogVideoManagerVersions::RemovePartNumberFromTitle(videoTag->m_iDbId,
                                                                  VideoDbContentType::MOVIES, db);
        const std::string file{videoTag->m_strFileNameAndPath};
        db.GetMovieInfo(file, *videoTag, videoTag->m_iDbId);
      }

      if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS))
        keptVersions.Clear();
      for (const auto& version : keptVersions)
      {
        CFileItem versionItem{version->GetDynPath(), false};
        if (ReadStreamDetails(versionItem))
        {
          db.SetStreamDetailsForFileId(versionItem.GetVideoInfoTag()->m_streamDetails,
                                       version->GetVideoInfoTag()->m_iDbId);
          CLog::LogF(LOGDEBUG, "Extracted filestream details from video version {}",
                     CURL::GetRedacted(versionItem.GetPath()));
        }
        else
          CLog::LogF(LOGDEBUG, "No filestream details extracted from video version {}",
                     CURL::GetRedacted(versionItem.GetPath()));
      }
    }

    // as the movie's folders are not listed, its discs and extras folders are looked at here
    if (scraper->Content() == ADDON::ContentType::MOVIES && m_item->GetVideoInfoTag()->m_iDbId > 0)
      scanner.AddMovieExtras(m_item->GetVideoInfoTag()->m_iDbId, scanSettings.parent_name);

    // we're finally done
    MarkFinished();
    break;
  } while (needsRefresh);

  if (failure && IsModal())
    HELPERS::ShowOKDialogText(CVariant{195}, CVariant{itemTitle});

  return true;
}
