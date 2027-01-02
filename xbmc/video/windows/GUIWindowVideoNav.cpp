/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIWindowVideoNav.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIPassword.h"
#include "PartyModeManager.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogMediaSource.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/Directory.h"
#include "filesystem/SourcesDirectory.h"
#include "filesystem/VideoDatabaseDirectory.h"
#include "filesystem/VideoDatabaseDirectory/DirectoryNode.h"
#include "filesystem/VideoDatabaseDirectory/QueryParams.h"
#include "filesystem/VideoDatabaseFile.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "music/MusicDatabase.h"
#include "music/MusicDbPaths.h"
#include "music/Song.h"
#include "playlists/PlayListFileItemClassify.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/IRunnable.h"
#include "utils/ArtTypes.h"
#include "utils/Artwork.h"
#include "utils/ContentNames.h"
#include "utils/FileUtils.h"
#include "utils/ItemProperties.h"
#include "utils/PlaceholderPaths.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoDbPaths.h"
#include "video/VideoDbUrl.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoLibrary.h"
#include "video/VideoLibraryQueue.h"
#include "video/VideoUtils.h"
#include "video/dialogs/GUIDialogVideoInfo.h"
#include "video/jobs/VideoLibraryRefreshingSourceJob.h"
#include "view/GUIViewState.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <utility>

using namespace XFILE;
using namespace VIDEODATABASEDIRECTORY;
using namespace KODI;
using namespace KODI::MESSAGING;
using KODI::MEDIA::MediaSection;

using KODI::MEDIA::MediaTypeFromName;

#define CONTROL_BTNVIEWASICONS     2
#define CONTROL_BTNSORTBY          3
#define CONTROL_BTNSORTASC         4
#define CONTROL_BTNSEARCH          8
#define CONTROL_LABELFILES        12

#define CONTROL_BTN_FILTER        19
#define CONTROL_BTNSHOWMODE       10
#define CONTROL_BTNSHOWALL        14
#define CONTROL_UNLOCK            11

#define CONTROL_FILTER            15
#define CONTROL_BTNPARTYMODE      16
#define CONTROL_LABELEMPTY        18

#define CONTROL_UPDATE_LIBRARY    20

CGUIWindowVideoNav::CGUIWindowVideoNav(void)
    : CGUIWindowVideoBase(WINDOW_VIDEO_NAV, "MyVideoNav.xml")
{
  m_thumbLoader.SetObserver(this);
  m_watchedMode = WatchedMode::ALL;
}

CGUIWindowVideoNav::~CGUIWindowVideoNav(void) = default;

bool CGUIWindowVideoNav::OnAction(const CAction &action)
{
  if (action.GetID() == ACTION_TOGGLE_WATCHED)
  {
    CFileItemPtr pItem = m_vecItems->Get(m_viewControl.GetSelectedItem());
    if (pItem->IsParentFolder())
      return false;

    if (pItem && pItem->HasVideoInfoTag())
    {
      const bool watched = pItem->GetVideoInfoTag()->GetPlayCount() == 0;
      if (VIDEO::UTILS::CanMarkWatched(*pItem, watched))
        CVideoLibraryQueue::GetInstance().MarkAsWatched(pItem, watched);
      return true;
    }
  }
  return CGUIWindowVideoBase::OnAction(action);
}

bool CGUIWindowVideoNav::OnMessage(CGUIMessage& message)
{
  switch (message.GetMessage())
  {
  case GUI_MSG_WINDOW_RESET:
    m_vecItems->SetPath("");
    break;
  case GUI_MSG_WINDOW_DEINIT:
    if (m_thumbLoader.IsLoading())
      m_thumbLoader.StopThread();
    break;
  case GUI_MSG_WINDOW_INIT:
    {
      /* We don't want to show Autosourced items (ie removable pendrives, memorycards) in Library mode */
      m_rootDir.AllowNonLocalSources(false);

      SetProperty("flattened", CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_MYVIDEOS_FLATTEN));
      if (message.GetNumStringParams() && StringUtils::EqualsNoCase(message.GetStringParam(0), "Files") &&
          CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO).empty())
      {
        message.SetStringParam("");
      }

      if (!CGUIWindowVideoBase::OnMessage(message))
        return false;

      if (!message.GetStringParam(0).empty())
      {
        CURL url(message.GetStringParam(0));

        int i = 0;
        for (; i < m_vecItems->Size(); i++)
        {
          CFileItemPtr pItem = m_vecItems->Get(i);

          // skip ".."
          if (pItem->IsParentFolder())
            continue;

          if (URIUtils::PathEquals(pItem->GetPath(), message.GetStringParam(0), true, true))
          {
            m_viewControl.SetSelectedItem(i);
            i = -1;
            if (url.GetOption("showinfo") == "true")
            {
              OnItemInfo(*pItem);
            }
            break;
          }
        }
        if (i >= m_vecItems->Size())
        {
          SelectDefaultItem();

          if (url.GetOption("showinfo") == "true")
          {
            // We are here if the item is filtered out in the nav window
            const std::string& path = message.GetStringParam(0);
            CFileItem item(path, URIUtils::HasSlashAtEnd(path));
            if (VIDEO::IsVideoDb(item))
            {
              *(item.GetVideoInfoTag()) = XFILE::CVideoDatabaseFile::GetVideoTag(item.GetURL());
              if (!item.GetVideoInfoTag()->IsEmpty())
              {
                item.SetDynPath(item.GetVideoInfoTag()->m_strFileNameAndPath);
                OnItemInfo(item);
              }
            }
          }
        }
      }
      else
      {
        // This needs to be done again, because the initialization of CGUIWindow overwrites it with default values
        // Mostly affects cases where GUIWindowVideoNav is constructed and we're already in a show, e.g. entering from the homescreen
        SelectDefaultItem();
      }

      return true;
    }
    break;

  case GUI_MSG_CLICKED:
    {
      int iControl = message.GetSenderId();
      if (iControl == CONTROL_BTNPARTYMODE)
      {
        if (g_partyModeManager.IsEnabled())
          g_partyModeManager.Disable();
        else
        {
          if (!g_partyModeManager.Enable(PartyModeContext::VIDEO))
          {
            SET_CONTROL_SELECTED(GetID(),CONTROL_BTNPARTYMODE,false);
            return false;
          }

          // Playlist directory is the root of the playlist window
          if (m_guiState)
            m_guiState->SetPlaylistDirectory("playlistvideo://");

          return true;
        }
        UpdateButtons();
      }

      if (iControl == CONTROL_BTNSEARCH)
      {
        OnSearch();
      }
      else if (iControl == CONTROL_BTNSHOWMODE)
      {
        CMediaSettings::CycleWatchedMode(m_watchedMode);
        if (m_persistWatchedMode)
        {
          CMediaSettings::GetInstance().SetWatchedMode(m_vecItems->GetContent(), m_watchedMode);
          CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
        }
        OnFilterItems(GetProperty("filter").asString());
        UpdateButtons();
        return true;
      }
      else if (iControl == CONTROL_BTNSHOWALL)
      {
        if (m_watchedMode == WatchedMode::ALL)
          m_watchedMode = WatchedMode::UNWATCHED;
        else
          m_watchedMode = WatchedMode::ALL;
        if (m_persistWatchedMode)
        {
          CMediaSettings::GetInstance().SetWatchedMode(m_vecItems->GetContent(), m_watchedMode);
          CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
        }
        OnFilterItems(GetProperty("filter").asString());
        UpdateButtons();
        return true;
      }
      else if (iControl == CONTROL_UPDATE_LIBRARY)
      {
        if (!CVideoLibraryQueue::GetInstance().IsScanningLibrary())
          OnScan("");
        else
          CVideoLibraryQueue::GetInstance().StopLibraryScanning();
        return true;
      }
    }
    break;
    // update the display
    case GUI_MSG_REFRESH_THUMBS:
      Refresh();
      break;
  }
  return CGUIWindowVideoBase::OnMessage(message);
}

SelectFirstUnwatchedItem CGUIWindowVideoNav::GetSettingSelectFirstUnwatchedItem()
{
  const int value{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOLIBRARY_TVSHOWSSELECTFIRSTUNWATCHEDITEM)};

  if (value >= static_cast<int>(SelectFirstUnwatchedItem::NEVER) &&
      value <= static_cast<int>(SelectFirstUnwatchedItem::ALWAYS))
    return static_cast<SelectFirstUnwatchedItem>(value);
  else
    return SelectFirstUnwatchedItem::NEVER;
}

IncludeAllSeasonsAndSpecials CGUIWindowVideoNav::GetSettingIncludeAllSeasonsAndSpecials()
{
  int iValue = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOLIBRARY_TVSHOWSINCLUDEALLSEASONSANDSPECIALS);
  if (iValue >= static_cast<int>(IncludeAllSeasonsAndSpecials::NEITHER) &&
      iValue <= static_cast<int>(IncludeAllSeasonsAndSpecials::SPECIALS))
    return static_cast<IncludeAllSeasonsAndSpecials>(iValue);

  return IncludeAllSeasonsAndSpecials::NEITHER;
}

int CGUIWindowVideoNav::GetFirstUnwatchedItemIndex(bool includeAllSeasons, bool includeSpecials)
{
  int iIndex = 0;
  int iUnwatchedSeason = INT_MAX;
  int iUnwatchedEpisode = INT_MAX;
  NodeType nodeType = CVideoDatabaseDirectory::GetDirectoryChildType(m_vecItems->GetPath());

  // Run through the list of items and find the first unwatched season/episode
  for (int i = 0; i < m_vecItems->Size(); ++i)
  {
    CFileItemPtr pItem = m_vecItems->Get(i);
    if (pItem->IsParentFolder() || !pItem->HasVideoInfoTag())
      continue;

    CVideoInfoTag *pTag = pItem->GetVideoInfoTag();

    if ((!includeAllSeasons && pTag->m_iSeason < 0) || (!includeSpecials && pTag->m_iSeason == 0))
      continue;

    // Use the special sort values if they're available
    int iSeason = pTag->m_iSpecialSortSeason >= 0 ? pTag->m_iSpecialSortSeason : pTag->m_iSeason;
    int iEpisode = pTag->m_iSpecialSortEpisode >= 0 ? pTag->m_iSpecialSortEpisode : pTag->m_iEpisode;

    if (nodeType == NodeType::SEASONS)
    {
      // Is the season unwatched, and is its season number lower than the currently identified
      // first unwatched season
      if (pTag->GetPlayCount() == 0 && iSeason < iUnwatchedSeason)
      {
        iUnwatchedSeason = iSeason;
        iIndex = i;
      }
    }

    if (nodeType == NodeType::EPISODES)
    {
      // Is the episode unwatched, and is its season number lower
      // or is its episode number lower within the current season
      if (pTag->GetPlayCount() == 0 && (iSeason < iUnwatchedSeason || (iSeason == iUnwatchedSeason && iEpisode < iUnwatchedEpisode)))
      {
        iUnwatchedSeason = iSeason;
        iUnwatchedEpisode = iEpisode;
        iIndex = i;
      }
    }
  }

  return iIndex;
}

bool CGUIWindowVideoNav::Update(const std::string &strDirectory, bool updateFilterPath /* = true */)
{
  if (!CGUIWindowVideoBase::Update(strDirectory, updateFilterPath))
    return false;

  SelectDefaultItem();

  return true;
}

void CGUIWindowVideoNav::SelectDefaultItem()
{
  if (!VIDEO::IsVideoDb(*m_vecItems))
    return;

  const NodeType nodeType{CVideoDatabaseDirectory::GetDirectoryChildType(m_vecItems->GetPath())};
  const bool isItemSelected{m_viewControl.GetSelectedItem() > 0};

  switch (nodeType)
  {
    case NodeType::SEASONS:
    case NodeType::EPISODES:
    {
      // Check if we should select the first unwatched item
      const auto selectFirstUnwatched{GetSettingSelectFirstUnwatchedItem()};
      if (selectFirstUnwatched != SelectFirstUnwatchedItem::NEVER)
      {
        if (selectFirstUnwatched == SelectFirstUnwatchedItem::ALWAYS ||
            (selectFirstUnwatched == SelectFirstUnwatchedItem::ON_FIRST_ENTRY && !isItemSelected))
        {
          const auto incAllSeasonsSpecials{GetSettingIncludeAllSeasonsAndSpecials()};

          const bool includeAllSeasons{
              (incAllSeasonsSpecials == IncludeAllSeasonsAndSpecials::BOTH ||
               incAllSeasonsSpecials == IncludeAllSeasonsAndSpecials::ALL_SEASONS)};
          const bool includeSpecials{
              (incAllSeasonsSpecials == IncludeAllSeasonsAndSpecials::BOTH ||
               incAllSeasonsSpecials == IncludeAllSeasonsAndSpecials::SPECIALS)};

          const int index{GetFirstUnwatchedItemIndex(includeAllSeasons, includeSpecials)};
          m_viewControl.SetSelectedItem(index);
        }
      }
      break;
    }
    case NodeType::MOVIE_ASSETS:
    case NodeType::MOVIE_ASSETS_VERSIONS:
    {
      //! @todo: worth a setting? some users may prefer the selection to remain on the .. parent item
      if (!isItemSelected)
        if (const int index{GetFirstSelectedItemIndex()}; index > 0)
          m_viewControl.SetSelectedItem(index);
      break;
    }
    default:
      break;
  }
}

bool CGUIWindowVideoNav::GetDirectory(const std::string &strDirectory, CFileItemList &items)
{
  if (m_thumbLoader.IsLoading())
    m_thumbLoader.StopThread();

  items.ClearArt();
  items.ClearProperties();

  bool bResult = CGUIWindowVideoBase::GetDirectory(strDirectory, items);
  if (bResult)
  {
    const bool isVideoDb = VIDEO::IsVideoDb(items);
    // The content is already set for videodb paths, set content for the other paths.
    if (!isVideoDb)
    {
      if (URIUtils::PathEquals(items.GetPath(), CUtil::PlaylistsPathOf(MediaSection::VIDEO)))
        items.SetContent(MEDIA::CONTENT::PLAYLISTS);
      else if (!items.IsVirtualDirectoryRoot())
      { // load info from the database
        std::string label;
        if (items.GetLabel().empty() &&
            m_rootDir.IsSource(items.GetPath(),
                               &CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO),
                               &label))
          items.SetLabel(label);
        if (!items.IsSourcesPath() && !items.IsLibraryFolder())
          LoadVideoInfo(items, m_database);
      }
    }

    m_persistWatchedMode = true;
    if (const CVariant prop = items.GetProperty(ITEM::PROPERTY::WATCHED_MODE); prop.isInteger())
    {
      if (const auto wm = CMediaSettings::ToWatchedMode(prop.asInteger()); wm.has_value())
      {
        m_watchedMode = wm.value();
        m_persistWatchedMode = false;
      }
    }

    if (m_persistWatchedMode)
      m_watchedMode = CMediaSettings::GetInstance().GetWatchedMode(items.GetContent());

    if (isVideoDb)
    {
      XFILE::CVideoDatabaseDirectory dir;
      CQueryParams params;
      dir.GetQueryParams(items.GetPath(),params);
      const auto node = dir.GetDirectoryChildType(items.GetPath());

      int iFlatten = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOLIBRARY_FLATTENTVSHOWS);
      int itemsSize = items.GetObjectCount();
      int firstIndex = items.Size() - itemsSize;

      // perform the flattening logic for tvshows with a single (unwatched) season (+ optional special season)
      if (node == NodeType::SEASONS && !items.IsEmpty())
      {
        // check if the last item is the "All seasons" item which should be ignored for flattening
        if (!items[items.Size() - 1]->HasVideoInfoTag() || items[items.Size() - 1]->GetVideoInfoTag()->m_iSeason < 0)
          itemsSize -= 1;

        bool bFlatten = (itemsSize == 1 && iFlatten == 1) || iFlatten == 2 ||                              // flatten if one one season or if always flatten is enabled
                        (itemsSize == 2 && iFlatten == 1 &&                                                // flatten if one season + specials
                         (items[firstIndex]->GetVideoInfoTag()->m_iSeason == 0 || items[firstIndex + 1]->GetVideoInfoTag()->m_iSeason == 0));

        if (iFlatten > 0 && !bFlatten && m_watchedMode == WatchedMode::UNWATCHED)
        {
          int count = 0;
          for(int i = 0; i < items.Size(); i++)
          {
            const CFileItemPtr item = items.Get(i);
            if (item->GetProperty(ITEM::PROPERTY::UNWATCHED_EPISODES).asInteger() != 0 &&
                item->GetVideoInfoTag()->m_iSeason > 0)
              count++;
          }
          bFlatten = (count < 2); // flatten if there is only 1 unwatched season (not counting specials)
        }

        if (bFlatten)
        { // flatten if one season or flatten always
          items.Clear();

          CVideoDbUrl videoUrl;
          if (!videoUrl.FromString(items.GetPath()))
            return false;

          videoUrl.AppendPath("-2/");
          return GetDirectory(videoUrl.ToString(), items);
        }
      }

      if (node == NodeType::EPISODES || node == NodeType::SEASONS ||
          node == NodeType::RECENTLY_ADDED_EPISODES)
      {
        CLog::Log(LOGDEBUG, "WindowVideoNav::GetDirectory");
        // grab the show thumb
        CVideoInfoTag details;
        m_database.GetTvShowInfo("", details, params.GetTvShowId());
        KODI::ART::Artwork art;
        if (m_database.GetArtForItem(details.m_iDbId, details.m_type, art) && !art.empty())
        {
          items.AppendArt(art, details.m_type);
          items.SetArtFallback(ART::TYPE::FANART, "tvshow.fanart");
          if (node == NodeType::SEASONS)
          { // set an art fallback for "thumb"
            if (items.HasArt("tvshow.poster"))
              items.SetArtFallback(ART::TYPE::THUMB, "tvshow.poster");
            else if (items.HasArt("tvshow.banner"))
              items.SetArtFallback(ART::TYPE::THUMB, "tvshow.banner");
          }
        }

        // Grab fanart data
        items.SetProperty("fanart_color1", details.m_fanart.GetColor(0));
        items.SetProperty("fanart_color2", details.m_fanart.GetColor(1));
        items.SetProperty("fanart_color3", details.m_fanart.GetColor(2));

        // save the show description (showplot)
        items.SetProperty("showplot", details.m_strPlot);
        items.SetProperty("showtitle", details.m_strShowTitle);

        // the container folder thumb is the parent (i.e. season or show)
        if (itemsSize && (node == NodeType::EPISODES || node == NodeType::RECENTLY_ADDED_EPISODES))
        {
          int seasonID = -1;
          int seasonParam = params.GetSeason();

          // grab all season art when flatten always
          if (seasonParam == -2 && iFlatten == 2)
            seasonParam = -1;

          if (seasonParam >= -1)
            seasonID = m_database.GetSeasonId(details.m_iDbId, seasonParam);
          else
            seasonID = items[firstIndex]->GetVideoInfoTag()->m_iIdSeason;

          KODI::ART::Artwork seasonArt;
          if (seasonID > -1 && m_database.GetArtForItem(seasonID, MEDIA::TYPE::SEASON, seasonArt) &&
              !seasonArt.empty())
          {
            items.AppendArt(seasonArt, NameOf(MEDIA::TYPE::SEASON));
            // set an art fallback for "thumb"
            if (items.HasArt("season.poster"))
              items.SetArtFallback(ART::TYPE::THUMB, "season.poster");
            else if (items.HasArt("season.banner"))
              items.SetArtFallback(ART::TYPE::THUMB, "season.banner");
          }
        }
      }
      else if (node == NodeType::TITLE_MOVIES || node == NodeType::RECENTLY_ADDED_MOVIES)
      {
        if (params.GetSetId() > 0)
        {
          KODI::ART::Artwork setArt;
          if (m_database.GetArtForItem(params.GetSetId(), MEDIA::TYPE::VIDEO_COLLECTION, setArt) &&
              !setArt.empty())
          {
            items.AppendArt(setArt, NameOf(MEDIA::TYPE::VIDEO_COLLECTION));
            items.SetArtFallback(ART::TYPE::FANART, "set.fanart");
            if (items.HasArt("set.poster"))
              items.SetArtFallback(ART::TYPE::THUMB, "set.poster");
          }
        }
      }
    }

    CVideoDbUrl videoUrl;
    if (videoUrl.FromString(items.GetPath()))
    {
      if (items.GetContent() == MEDIA::CONTENT::TAGS &&
          !items.Contains(ITEM::PLACEHOLDER::NEW_TAG + videoUrl.GetType()))
      {
        const auto newTag{
            std::make_shared<CFileItem>(ITEM::PLACEHOLDER::NEW_TAG + videoUrl.GetType(), false)};
        newTag->SetLabel(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20462));
        newTag->SetLabelPreformatted(true);
        newTag->SetSpecialSort(SortSpecial::TOP);
        items.Add(newTag);
      }
    }
  }
  return bResult;
}

void CGUIWindowVideoNav::UpdateButtons()
{
  CGUIWindowVideoBase::UpdateButtons();

  // Update object count
  int iItems = m_vecItems->Size();
  if (iItems)
  {
    // check for parent dir and "all" items
    // should always be the first two items
    for (int i = 0; i <= (iItems>=2 ? 1 : 0); i++)
    {
      CFileItemPtr pItem = m_vecItems->Get(i);
      if (pItem->IsParentFolder()) iItems--;
      if (StringUtils::EndsWith(pItem->GetPath(), "/-1/")) iItems--;
    }
    // or the last item
    if (m_vecItems->Size() > 2 &&
      StringUtils::EndsWith(m_vecItems->Get(m_vecItems->Size()-1)->GetPath(), "/-1/"))
      iItems--;
  }
  std::string items = StringUtils::Format(
      "{} {}", iItems, CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(127));
  SET_CONTROL_LABEL(CONTROL_LABELFILES, items);

  // set the filter label
  std::string strLabel;

  // "Playlists"
  if (m_vecItems->IsPath(CUtil::PlaylistsPathOf(MediaSection::VIDEO)))
    strLabel = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(136);
  // "{Playlist Name}"
  else if (PLAYLIST::IsPlayList(*m_vecItems))
  {
    // get playlist name from path
    std::string strDummy;
    URIUtils::Split(m_vecItems->GetPath(), strDummy, strLabel);
  }
  else if (m_vecItems->IsPath(CSourcesDirectory::PathOf(MediaSection::VIDEO)))
    strLabel = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(744);
  // everything else is from a videodb:// path
  else if (VIDEO::IsVideoDb(*m_vecItems))
  {
    CVideoDatabaseDirectory dir;
    dir.GetLabel(m_vecItems->GetPath(), strLabel);
  }
  else
    strLabel = URIUtils::GetFileName(m_vecItems->GetPath());

  SET_CONTROL_LABEL(CONTROL_FILTER, strLabel);

  SET_CONTROL_LABEL(CONTROL_BTNSHOWMODE,
                    CMediaSettings::GetInstance().LocalizeWatchedMode(m_watchedMode));

  SET_CONTROL_SELECTED(GetID(), CONTROL_BTNSHOWALL, m_watchedMode != WatchedMode::ALL);

  SET_CONTROL_SELECTED(GetID(),CONTROL_BTNPARTYMODE, g_partyModeManager.IsEnabled());

  CONTROL_ENABLE_ON_CONDITION(CONTROL_UPDATE_LIBRARY, !m_vecItems->IsAddonsPath() && !m_vecItems->IsPlugin() && !m_vecItems->IsScript());
}

bool CGUIWindowVideoNav::GetFilteredItems(const std::string &filter, CFileItemList &items)
{
  bool listchanged = CGUIMediaWindow::GetFilteredItems(filter, items);
  listchanged |= ApplyWatchedFilter(items);

  return listchanged;
}

/// \brief Search for names, genres, artists, directors, and plots with search string \e strSearch in the
/// \brief video databases and return the found \e items
/// \param strSearch The search string
/// \param items Items Found
void CGUIWindowVideoNav::DoSearch(const std::string& strSearch, CFileItemList& items)
{
  CFileItemList tempItems;

  struct Entry
  {
    int id;
    std::function<void()> func;
    int prefix = 0;
  };

  const auto entries = std::array{
      Entry{20338,
            [&strSearch, &tempItems, this]() { m_database.GetMoviesByName(strSearch, tempItems); }},
      Entry{20359, [&strSearch, &tempItems, this]()
            { m_database.GetEpisodesByName(strSearch, tempItems); }},
      Entry{20364, [&strSearch, &tempItems, this]()
            { m_database.GetTvShowsByName(strSearch, tempItems); }},
      Entry{20391, [&strSearch, &tempItems, this]()
            { m_database.GetMusicVideosByName(strSearch, tempItems); }},
      Entry{558, [&strSearch, &tempItems, this]()
            { m_database.GetMusicVideosByAlbum(strSearch, tempItems); }},
      Entry{20342, [&strSearch, &tempItems, this]()
            { m_database.GetMovieGenresByName(strSearch, tempItems); }, 515},
      Entry{20343, [&strSearch, &tempItems, this]()
            { m_database.GetTvShowGenresByName(strSearch, tempItems); }, 515},
      Entry{20389, [&strSearch, &tempItems, this]()
            { m_database.GetMusicVideoGenresByName(strSearch, tempItems); }, 515},
      Entry{20342, [&strSearch, &tempItems, this]()
            { m_database.GetMovieActorsByName(strSearch, tempItems); }, 20337},
      Entry{20343, [&strSearch, &tempItems, this]()
            { m_database.GetTvShowsActorsByName(strSearch, tempItems); }, 20337},
      Entry{20389, [&strSearch, &tempItems, this]()
            { m_database.GetMusicVideoArtistsByName(strSearch, tempItems); }, 20337},
      Entry{20342, [&strSearch, &tempItems, this]()
            { m_database.GetMovieDirectorsByName(strSearch, tempItems); }, 20339},
      Entry{20343, [&strSearch, &tempItems, this]()
            { m_database.GetTvShowsDirectorsByName(strSearch, tempItems); }, 20339},
      Entry{20389, [&strSearch, &tempItems, this]()
            { m_database.GetMusicVideoDirectorsByName(strSearch, tempItems); }, 20339},
      Entry{20365, [&strSearch, &tempItems, this]()
            { m_database.GetEpisodesByPlot(strSearch, tempItems); }},
      Entry{20323,
            [&strSearch, &tempItems, this]() { m_database.GetMoviesByPlot(strSearch, tempItems); }},
      Entry{40211, [&strSearch, &tempItems, this]()
            { m_database.GetMovieExtrasByName(strSearch, tempItems); }},
  };

  std::for_each(entries.begin(), entries.end(), [this, &items, &tempItems](const auto& entry) {
    entry.func();
    std::string msg;
    if (entry.prefix > 0)
    {
      msg = fmt::format(
          "[{} - {}] ",
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(entry.prefix),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(entry.id));
    }
    else
      msg = fmt::format("[{}] ",
                        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(entry.id));

    this->AppendAndClearSearchItems(tempItems, msg, items);
  });
}

void CGUIWindowVideoNav::OnDeleteItem(const CFileItemPtr& pItem)
{
  if (m_vecItems->IsParentFolder())
    return;

  if (!VIDEO::IsVideoDb(*m_vecItems) && !VIDEO::IsVideoDb(*pItem))
  {
    if (!pItem->IsPath(std::string{ITEM::PLACEHOLDER::NEW_SMART_PLAYLIST} + "video") &&
        !pItem->IsPath(CUtil::PlaylistsPathOf(MediaSection::VIDEO)) &&
        !pItem->IsPath(CSourcesDirectory::PathOf(MediaSection::VIDEO)) &&
        !URIUtils::IsProtocol(pItem->GetPath(), "newtag"))
      CGUIWindowVideoBase::OnDeleteItem(pItem);
  }
  else if (StringUtils::StartsWithNoCase(pItem->GetPath(), VIDEO::DB_PATH::MOVIE_SETS) &&
           pItem->GetPath().size() > 22 && pItem->IsFolder())
  {
    CGUIDialogYesNo* pDialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO);

    if (!pDialog)
      return;

    pDialog->SetHeading(CVariant{432});
    std::string strLabel =
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                                pItem->HasVideoVersions() ? 40021 : 433),
                            pItem->GetLabel());
    pDialog->SetLine(1, CVariant{std::move(strLabel)});
    pDialog->SetLine(2, CVariant{""});
    pDialog->Open();
    if (pDialog->IsConfirmed())
    {
      CFileItemList items;
      CDirectory::GetDirectory(pItem->GetPath(),items,"",DIR_FLAG_NO_FILE_DIRS);
      for (int i=0;i<items.Size();++i)
        OnDeleteItem(items[i]);

      CVideoDatabaseDirectory dir;
      CQueryParams params;
      dir.GetQueryParams(pItem->GetPath(),params);
      m_database.DeleteSet(params.GetSetId());
    }
  }
  else if (CUtil::IsPlaylistsPath(m_vecItems->GetPath(), MediaSection::VIDEO))
  {
    pItem->SetFolder(false);
    CFileUtils::DeleteItemWithConfirm(pItem);
  }
  else
  {
    if (!CGUIDialogVideoInfo::DeleteVideoItem(pItem))
      return;
  }
  int itemNumber = m_viewControl.GetSelectedItem();
  int select = itemNumber >= m_vecItems->Size()-1 ? itemNumber-1 : itemNumber;
  m_viewControl.SetSelectedItem(select);

  CUtil::DeleteVideoDatabaseDirectoryCache();
}

namespace
{
bool RestorePlaybackHistory(const std::string& destination)
{
  if (!g_passwordManager.IsMasterLockUnlocked(true))
    return false;

  struct CHistoryJob : IRunnable
  {
    void Run() override
    {
      CVideoDatabase db;
      if (db.Open())
        work(db);
    }
    void Cancel() override { cancelled = true; }

    std::atomic_bool cancelled{false};
    std::function<void(CVideoDatabase&)> work;
  } job;

  // Keep other drive roots within reach of a remote even if a drive has thousands of folders.
  std::optional<std::multimap<size_t, std::string>> roots;
  job.work = [&](CVideoDatabase& db)
  {
    if (const auto paths = db.GetPlaybackHistoryRoots(destination))
    {
      roots.emplace();
      for (const auto& path : *paths)
      {
        if (job.cancelled)
          return;
        roots->emplace(
            std::count_if(path.begin(), path.end(), [](char c) { return c == '/' || c == '\\'; }),
            path);
      }
    }
  };
  if (!CGUIDialogBusy::Wait(&job, 100, true))
    return false;
  if (!roots || roots->empty())
  {
    HELPERS::ShowOKDialogText(CVariant{16108}, CVariant{roots ? 16110 : 16112});
    return false;
  }

  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
      WINDOW_DIALOG_SELECT);
  if (!dialog)
    return false;

  dialog->Reset();
  dialog->SetHeading(CVariant{16109});
  for (const auto& [depth, path] : *roots)
    dialog->Add(path);
  dialog->Open();
  if (!dialog->IsConfirmed() || dialog->GetSelectedItem() < 0)
    return false;

  const auto& source = std::next(roots->begin(), dialog->GetSelectedItem())->second;
  std::optional<CVideoDatabase::PlaybackHistoryPlan> plan;
  job.work = [&](CVideoDatabase& db)
  {
    plan = db.PreviewPlaybackHistory(source, destination, [&job] { return job.cancelled.load(); });
  };
  if (!CGUIDialogBusy::Wait(&job, 100, true))
    return false;
  if (!plan)
  {
    HELPERS::ShowOKDialogText(CVariant{16108}, CVariant{16112});
    return false;
  }

  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const std::string preview{StringUtils::Format(strings.Get(16111), source, destination,
                                                plan->matches.size(), plan->skipped,
                                                plan->conflicts)};
  if (plan->matches.empty())
  {
    HELPERS::ShowOKDialogText(CVariant{16108}, CVariant{preview});
    return false;
  }

  bool cancelled{false};
  if (!CGUIDialogYesNo::ShowAndGetInput(CVariant{16108}, CVariant{preview}, cancelled,
                                        CVariant{222}, CVariant{16113}, 0))
    return false;

  bool restored{false};
  job.work = [&](CVideoDatabase& db) { restored = db.RestorePlaybackHistory(*plan); };
  CGUIDialogBusy::Wait(&job, 100, false);
  if (!restored)
    HELPERS::ShowOKDialogText(CVariant{16108}, CVariant{16112});
  else
    HELPERS::ShowOKDialogText(
        CVariant{16108}, CVariant{StringUtils::Format(strings.Get(16114), plan->matches.size())});
  return restored;
}
} // unnamed namespace

void CGUIWindowVideoNav::GetContextButtons(int itemNumber, CContextButtons &buttons)
{
  CFileItemPtr item;
  if (itemNumber >= 0 && itemNumber < m_vecItems->Size())
    item = m_vecItems->Get(itemNumber);

  CGUIWindowVideoBase::GetContextButtons(itemNumber, buttons);

  CVideoDatabaseDirectory dir;
  const auto node = dir.GetDirectoryChildType(m_vecItems->GetPath());

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  if (!item)
  {
    // nothing to do here
  }
  else if (m_vecItems->IsPath(CSourcesDirectory::PathOf(MediaSection::VIDEO)))
  {
    // get the usual shares
    CGUIDialogContextMenu::GetContextButtons(MediaSection::VIDEO, item, buttons);
    if (!item->IsDVD() && item->GetPath() != ITEM::PLACEHOLDER::ADD_SOURCE &&
        !item->IsParentFolder() &&
        (profileManager->GetCurrentProfile().canWriteDatabases() || g_passwordManager.bMasterUser))
    {
      ADDON::ScraperPtr info = VIDEO::LIBRARY::GetScraperForPath(item->GetPath());

      if (!item->IsLiveTV() && !item->IsAddonsPath() && !URIUtils::IsUPnP(item->GetPath()))
      {
        if (info && info->Content() != ADDON::ContentType::NONE)
        {
          buttons.Add(CONTEXT_BUTTON_SET_CONTENT, 20442);
          buttons.Add(CONTEXT_BUTTON_SCAN, 13349);
          if (CVideoLibraryQueue::GetInstance().IsRefreshingSource(item->GetPath()))
            buttons.Add(CONTEXT_BUTTON_STOP_REFRESHING_CONTENT, 13364);
          else
            buttons.Add(CONTEXT_BUTTON_REFRESH_ALL_CONTENT, 13363);
        }
        else
          buttons.Add(CONTEXT_BUTTON_SET_CONTENT, 20333);
      }
    }
  }
  else
  {
    // are we in the playlists location?
    const bool inPlaylists{CUtil::IsPlaylistsPath(m_vecItems->GetPath(), MediaSection::VIDEO)};

    if (item->HasVideoInfoTag() && item->HasProperty(ITEM::PROPERTY::ARTIST_MUSICID))
      buttons.Add(CONTEXT_BUTTON_GO_TO_ARTIST, 20396);

    if (item->HasVideoInfoTag() && item->HasProperty(ITEM::PROPERTY::ALBUM_MUSICID))
      buttons.Add(CONTEXT_BUTTON_GO_TO_ALBUM, 20397);

    if (item->HasVideoInfoTag() && !item->GetVideoInfoTag()->m_strAlbum.empty() &&
        !item->GetVideoInfoTag()->m_artist.empty()                              &&
        !item->GetVideoInfoTag()->m_strTitle.empty())
    {
      CMusicDatabase database;
      database.Open();
      if (database.GetSongByArtistAndAlbumAndTitle(StringUtils::Join(item->GetVideoInfoTag()->m_artist, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator),
                                                   item->GetVideoInfoTag()->m_strAlbum,
                                                   item->GetVideoInfoTag()->m_strTitle) > -1)
      {
        buttons.Add(CONTEXT_BUTTON_PLAY_OTHER, 20398);
      }
    }
    if (!item->IsParentFolder())
    {
      ADDON::ScraperPtr info;
      VIDEO::SScanSettings settings;
      GetScraperForItem(item.get(), info, settings);

      // can we update the database?
      if (profileManager->GetCurrentProfile().canWriteDatabases() || g_passwordManager.bMasterUser)
      {
        if (!CVideoLibraryQueue::GetInstance().IsScanningLibrary() && VIDEO::IsVideoDb(*item) &&
            item->HasVideoInfoTag())
        {
          const MEDIA::TYPE type = item->GetVideoInfoTag()->GetMediaType();
          if (type == MEDIA::TYPE::MOVIE || type == MEDIA::TYPE::TV_SHOW ||
              type == MEDIA::TYPE::SEASON || type == MEDIA::TYPE::EPISODE ||
              type == MEDIA::TYPE::MUSIC_VIDEO || type == MEDIA::TYPE::VIDEO_COLLECTION ||
              type == MEDIA::TYPE::TAG)
            buttons.Add(CONTEXT_BUTTON_EDIT, 16106);
        }
        if (node == NodeType::ACTOR)
        {
          // Add 'Choose art' for all not 'all items' folders
          if (item->IsFolder() && !CVideoDatabaseDirectory::IsAllItem(item->GetPath()))
            buttons.Add(CONTEXT_BUTTON_SET_ART, 13511); // Choose art
        }
      }

      if (!VIDEO::IsVideoDb(*m_vecItems) && !m_vecItems->IsVirtualDirectoryRoot())
      { // non-video db items, file operations are allowed
        if ((CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                 CSettings::SETTING_FILELISTS_ALLOWFILEDELETION) &&
             CUtil::SupportsDeleteAndRename(item->GetPath())) ||
            (inPlaylists && !URIUtils::IsInArchive(item->GetPath()) &&
             URIUtils::GetFileName(item->GetPath()) != "PartyMode-Video.xsp" &&
             (PLAYLIST::IsPlayList(*item) || PLAYLIST::IsSmartPlayList(*item))))
        {
          buttons.Add(CONTEXT_BUTTON_DELETE, 117);
          buttons.Add(CONTEXT_BUTTON_RENAME, 118);
        }
        // add "Set/Change content" to folders
        if (item->IsFolder() && !VIDEO::IsVideoDb(*item) && !PLAYLIST::IsPlayList(*item) &&
            !PLAYLIST::IsSmartPlayList(*item) && !item->IsLibraryFolder() && !item->IsLiveTV() &&
            !item->IsPlugin() && !item->IsAddonsPath() && !URIUtils::IsUPnP(item->GetPath()))
        {
          if (info && info->Content() != ADDON::ContentType::NONE)
            buttons.Add(CONTEXT_BUTTON_SET_CONTENT, 20442);
          else
            buttons.Add(CONTEXT_BUTTON_SET_CONTENT, 20333);

          if (info && info->Content() != ADDON::ContentType::NONE)
            buttons.Add(CONTEXT_BUTTON_SCAN, 13349);
        }
      }

      if ((!item->HasVideoInfoTag() || item->GetVideoInfoTag()->m_iDbId == -1) && info &&
          info->Content() != ADDON::ContentType::NONE)
        buttons.Add(CONTEXT_BUTTON_SCAN_TO_LIBRARY, 21845);

    }
  }

  if (item && VIDEO::IsBrowsableFolder(*item) && !item->IsParentFolder() &&
      !VIDEO::IsVideoDb(*m_vecItems) && !m_vecItems->IsPlugin() &&
      CVideoDatabase::IsPlaybackHistoryFolder(item->GetPath()) &&
      (!item->IsFileFolder() ||
       URIUtils::HasSlashAtEnd(URIUtils::SubstitutePath(item->GetPath()))) &&
      (profileManager->GetCurrentProfile().canWriteDatabases() || g_passwordManager.bMasterUser))
    buttons.Add(CONTEXT_BUTTON_RESTORE_PLAYBACK_HISTORY, 16115);
}

bool CGUIWindowVideoNav::OnPopupMenu(int iItem)
{
  if (iItem >= 0 && iItem < m_vecItems->Size())
  {
    const auto item = m_vecItems->Get(iItem);
    item->SetProperty(ITEM::PROPERTY::CHECK_AUTOPLAY_NEXT_ITEM, true);
  }

  return CGUIWindowVideoBase::OnPopupMenu(iItem);
}

bool CGUIWindowVideoNav::OnContextButton(int itemNumber, CONTEXT_BUTTON button)
{
  CFileItemPtr item;
  if (itemNumber >= 0 && itemNumber < m_vecItems->Size())
    item = m_vecItems->Get(itemNumber);
  if (CGUIDialogContextMenu::OnContextButton(MediaSection::VIDEO, item, button))
  {
    if (button == CONTEXT_BUTTON_REMOVE_SOURCE && !item->IsLiveTV() 
        &&!item->IsRSS() && !URIUtils::IsUPnP(item->GetPath()))
    {
      // if the source has been properly removed, remove the cached source list because the list has changed
      if (OnUnAssignContent(item->GetPath(), 20375, 20340))
        m_vecItems->RemoveDiscCache(GetID());
    }
    Refresh();
    return true;
  }
  switch (button)
  {
    case CONTEXT_BUTTON_RESTORE_PLAYBACK_HISTORY:
    {
      if (item && RestorePlaybackHistory(URIUtils::AppendSlash(item->GetPath())))
      {
        CUtil::DeleteVideoDatabaseDirectoryCache();
        Refresh(true);
      }
      return true;
    }
  case CONTEXT_BUTTON_EDIT:
    {
      // the dialogs change the list item, which the loader thread writes
      const CBackgroundInfoLoader::CItemHold itemHold{m_thumbLoader, item.get()};
      const int ret{CGUIDialogVideoInfo::ManageVideoItem(item)};

      // changed art of a movie only needs its own list item updated
      if (ret == CONTEXT_BUTTON_SET_ART && item->HasVideoInfoTag() &&
          UpdateMovieListItem(item->GetPath(), item->GetVideoInfoTag()->m_strFileNameAndPath, *item,
                              false, nullptr))
        return true;

      if (ret >= 0)
      {
        Refresh(true);
        if (ret == CONTEXT_BUTTON_DELETE)
        {
          int select = itemNumber >= m_vecItems->Size()-1 ? itemNumber-1:itemNumber;
          m_viewControl.SetSelectedItem(select);
        }
      }
      return true;
    }
    case CONTEXT_BUTTON_SET_ART:
    {
      const CBackgroundInfoLoader::CItemHold itemHold{m_thumbLoader, item.get()};
      const bool result{
          CGUIDialogVideoInfo::ChooseAndManageVideoItemArtwork(m_vecItems->Get(itemNumber))};
      Refresh();
      return result;
    }
  case CONTEXT_BUTTON_GO_TO_ARTIST:
    {
      std::string strPath;
      strPath = StringUtils::Format("{}{}/", MUSIC::DB_PATH::ARTISTS,
                                    item->GetProperty(ITEM::PROPERTY::ARTIST_MUSICID).asInteger());
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_MUSIC_NAV, strPath);
      return true;
    }
  case CONTEXT_BUTTON_GO_TO_ALBUM:
    {
      std::string strPath;
      strPath = StringUtils::Format("{}{}/", MUSIC::DB_PATH::ALBUMS,
                                    item->GetProperty(ITEM::PROPERTY::ALBUM_MUSICID).asInteger());
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_MUSIC_NAV, strPath);
      return true;
    }
  case CONTEXT_BUTTON_PLAY_OTHER:
    {
      CMusicDatabase database;
      database.Open();
      CSong song;
      if (database.GetSong(database.GetSongByArtistAndAlbumAndTitle(StringUtils::Join(m_vecItems->Get(itemNumber)->GetVideoInfoTag()->m_artist, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator),m_vecItems->Get(itemNumber)->GetVideoInfoTag()->m_strAlbum,
                                                                        m_vecItems->Get(itemNumber)->GetVideoInfoTag()->m_strTitle),
                                                                        song))
      {
        CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, 0, 0,
                                                   static_cast<void*>(new CFileItem(song)));
      }
      return true;
    }
  case CONTEXT_BUTTON_SCAN_TO_LIBRARY:
    CGUIDialogVideoInfo::ShowFor(*item);
    return true;

  case CONTEXT_BUTTON_REFRESH_ALL_CONTENT:
    if (CVideoLibraryQueue::GetInstance().IsScanningLibrary())
    {
      HELPERS::ShowOKDialogText(CVariant{13363}, CVariant{14057});
      return true;
    }
    CVideoLibraryQueue::GetInstance().AddJob(new CVideoLibraryRefreshingSourceJob(item->GetPath()));
    return true;

  case CONTEXT_BUTTON_STOP_REFRESHING_CONTENT:
    CVideoLibraryQueue::GetInstance().StopRefreshingSource(item->GetPath());
    return true;

  default:
    break;

  }
  return CGUIWindowVideoBase::OnContextButton(itemNumber, button);
}

bool CGUIWindowVideoNav::OnAddMediaSource()
{
  return CGUIDialogMediaSource::ShowAndAddMediaSource(MediaSection::VIDEO);
}

bool CGUIWindowVideoNav::OnClick(int iItem, const std::string &player)
{
  CFileItemPtr item = m_vecItems->Get(iItem);
  if (StringUtils::StartsWithNoCase(item->GetPath(), ITEM::PLACEHOLDER::NEW_TAG))
  {
    // dont allow update while scanning
    if (CVideoLibraryQueue::GetInstance().IsScanningLibrary())
    {
      HELPERS::ShowOKDialogText(CVariant{257}, CVariant{14057});
      return true;
    }

    //Get the new title
    std::string strTag;
    if (!CGUIKeyboardFactory::ShowAndGetInput(
            strTag,
            CVariant{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20462)},
            false))
      return true;

    // get the media type and convert from plural to singular (by removing the trailing "s")
    std::string mediaType = item->GetPath().substr(9);
    mediaType.pop_back();
    std::string localizedType = CGUIDialogVideoInfo::GetLocalizedVideoType(mediaType);
    if (localizedType.empty())
      return true;

    if (VIDEO::LIBRARY::HasTag(strTag, MEDIA::MediaTypeOf(mediaType)))
    {
      std::string strError = StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20463), strTag);
      HELPERS::ShowOKDialogText(CVariant{20462}, CVariant{std::move(strError)});
      return true;
    }

    const int idTag{VIDEO::LIBRARY::AddTag(strTag)};
    std::vector<int> items;
    std::string strLabel = StringUtils::Format(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20464), localizedType);
    if (CGUIDialogVideoInfo::GetItemsForTag(strLabel, mediaType, items, idTag))
      VIDEO::LIBRARY::AddTagToItems(idTag, items, MediaTypeFromName(mediaType));

    Refresh(true);
    return true;
  }

  return CGUIWindowVideoBase::OnClick(iItem, player);
}

std::string CGUIWindowVideoNav::GetStartFolder(const std::string &dir)
{
  static const auto map = std::map<std::string, std::string>{
      {"files", CSourcesDirectory::PathOf(MediaSection::VIDEO)},
      {"inprogresstvshows", VIDEO::DB_PATH::INPROGRESS_TVSHOWS},
      {"movieactors", VIDEO::DB_PATH::MOVIE_ACTORS},
      {"moviecountries", VIDEO::DB_PATH::MOVIE_COUNTRIES},
      {"moviedirectors", VIDEO::DB_PATH::MOVIE_DIRECTORS},
      {"moviegenres", VIDEO::DB_PATH::MOVIE_GENRES},
      {"movies", VIDEO::DB_PATH::MOVIES},
      {"moviesets", VIDEO::DB_PATH::MOVIE_SETS},
      {"moviestudios", VIDEO::DB_PATH::MOVIE_STUDIOS},
      {"movietags", VIDEO::DB_PATH::MOVIE_TAGS},
      {"movietitles", VIDEO::DB_PATH::MOVIE_TITLES},
      {"movieyears", VIDEO::DB_PATH::MOVIE_YEARS},
      {"musicvideoalbums", VIDEO::DB_PATH::MUSICVIDEO_ALBUMS},
      {"musicvideoartists", VIDEO::DB_PATH::MUSICVIDEO_ARTISTS},
      {"musicvideodirectors", VIDEO::DB_PATH::MUSICVIDEO_DIRECTORS},
      {"musicvideogenres", VIDEO::DB_PATH::MUSICVIDEO_GENRES},
      {"musicvideos", VIDEO::DB_PATH::MUSICVIDEOS},
      {"musicvideostudios", VIDEO::DB_PATH::MUSICVIDEO_STUDIOS},
      {"musicvideotags", VIDEO::DB_PATH::MUSICVIDEO_TAGS},
      {"musicvideotitles", VIDEO::DB_PATH::MUSICVIDEO_TITLES},
      {"musicvideoyears", VIDEO::DB_PATH::MUSICVIDEO_YEARS},
      {"recentlyaddedepisodes", VIDEO::DB_PATH::RECENTLY_ADDED_EPISODES},
      {"recentlyaddedmovies", VIDEO::DB_PATH::RECENTLY_ADDED_MOVIES},
      {"recentlyaddedmusicvideos", VIDEO::DB_PATH::RECENTLY_ADDED_MUSICVIDEOS},
      {"tvshowactors", VIDEO::DB_PATH::TVSHOW_ACTORS},
      {"tvshowgenres", VIDEO::DB_PATH::TVSHOW_GENRES},
      {"tvshows", VIDEO::DB_PATH::TVSHOWS},
      {"tvshowstudios", VIDEO::DB_PATH::TVSHOW_STUDIOS},
      {"tvshowtags", VIDEO::DB_PATH::TVSHOW_TAGS},
      {"tvshowtitles", VIDEO::DB_PATH::TVSHOW_TITLES},
      {"tvshowyears", VIDEO::DB_PATH::TVSHOW_YEARS},
  };

  const auto it = map.find(StringUtils::ToLower(dir));
  if (it == map.end())
    return CGUIWindowVideoBase::GetStartFolder(dir);
  else
    return it->second;
}

bool CGUIWindowVideoNav::ApplyWatchedFilter(CFileItemList &items)
{
  bool listchanged = false;
  CVideoDatabaseDirectory dir;
  auto node = dir.GetDirectoryChildType(items.GetPath());

  // now filter watched items as necessary
  bool filterWatched=false;
  if (node == NodeType::EPISODES || node == NodeType::SEASONS || node == NodeType::SETS ||
      node == NodeType::TAGS || node == NodeType::TITLE_MOVIES || node == NodeType::TITLE_TVSHOWS ||
      node == NodeType::TITLE_MUSICVIDEOS || node == NodeType::RECENTLY_ADDED_EPISODES ||
      node == NodeType::RECENTLY_ADDED_MOVIES || node == NodeType::RECENTLY_ADDED_MUSICVIDEOS)
    filterWatched = true;
  if (!VIDEO::IsVideoDb(items))
    filterWatched = true;
  if (items.GetContent() == MEDIA::CONTENT::TVSHOWS &&
      (PLAYLIST::IsSmartPlayList(items) || items.IsLibraryFolder()))
    node = NodeType::TITLE_TVSHOWS; // so that the check below works

  for (int i = 0; i < items.Size(); i++)
  {
    CFileItemPtr item = items.Get(i);

    if (item->HasVideoInfoTag() && (node == NodeType::TITLE_TVSHOWS || node == NodeType::SEASONS))
    {
      if (m_watchedMode == WatchedMode::UNWATCHED)
        item->GetVideoInfoTag()->m_iEpisode =
            (int)item->GetProperty(ITEM::PROPERTY::UNWATCHED_EPISODES).asInteger();
      if (m_watchedMode == WatchedMode::WATCHED)
        item->GetVideoInfoTag()->m_iEpisode =
            (int)item->GetProperty(ITEM::PROPERTY::WATCHED_EPISODES).asInteger();
      if (m_watchedMode == WatchedMode::ALL)
        item->GetVideoInfoTag()->m_iEpisode =
            (int)item->GetProperty(ITEM::PROPERTY::TOTAL_EPISODES).asInteger();
      item->SetProperty(ITEM::PROPERTY::NUM_EPISODES, item->GetVideoInfoTag()->m_iEpisode);
      listchanged = true;
    }

    if (filterWatched)
    {
      if (!item->IsParentFolder() && // Don't delete the go to parent folder
          ((m_watchedMode == WatchedMode::WATCHED &&
            item->GetVideoInfoTag()->GetPlayCount() == 0) ||
           (m_watchedMode == WatchedMode::UNWATCHED &&
            item->GetVideoInfoTag()->GetPlayCount() > 0)))
      {
        items.Remove(i);
        i--;
        listchanged = true;
      }
    }
  }

  // Remove the parent folder icon, if it's the only thing in the folder. This is needed for hiding seasons.
  if (items.GetObjectCount() == 0 && items.GetFileCount() > 0 && items.Get(0)->IsParentFolder())
      items.Remove(0);

  if (node == NodeType::TITLE_TVSHOWS || node == NodeType::SEASONS)
  {
    // the watched filter may change the "numepisodes" property which is reflected in the TV_SHOWS and SEASONS nodes
    // therefore, the items labels have to be refreshed, and possibly the list needs resorting as well.
    items.ClearSortState(); // this is needed to force resorting even if sort method did not change
    FormatAndSort(items);
  }

  return listchanged;
}

int CGUIWindowVideoNav::GetFirstSelectedItemIndex() const
{
  // Run through the list of items and find the first selected item
  for (int i = 0; i < m_vecItems->Size(); ++i)
    if (m_vecItems->Get(i)->IsSelected())
      return i;

  return 0;
}
