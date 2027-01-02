/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIWindowVideoBase.h"

#include "Autorun.h"
#include "ContextMenuManager.h"
#include "FileItemList.h"
#include "GUIPassword.h"
#include "GUIUserMessages.h"
#include "PartyModeManager.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/gui/GUIDialogAddonInfo.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogSmartPlaylistEditor.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/AddonsDirectory.h"
#include "filesystem/Directory.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/VideoDatabaseDirectory.h"
#include "filesystem/VideoDatabaseDirectory/DirectoryNode.h"
#include "filesystem/VideoDatabaseDirectory/QueryParams.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "media/LibraryQuery.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "music/dialogs/GUIDialogMusicInfo.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayList.h"
#include "playlists/PlayListFactory.h"
#include "playlists/PlayListFileItemClassify.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/dialogs/GUIDialogContentSettings.h"
#include "storage/MediaManager.h"
#include "utils/ArtTypes.h"
#include "utils/ArtUtils.h"
#include "utils/ContentNames.h"
#include "utils/DefaultArt.h"
#include "utils/DiscsUtils.h"
#include "utils/FileExtensionProvider.h"
#include "utils/FileUtils.h"
#include "utils/GroupUtils.h"
#include "utils/ItemProperties.h"
#include "utils/PlaceholderPaths.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/guilib/GUIContentUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoDbPaths.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoLibraryQueue.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoUtils.h"
#include "video/dialogs/GUIDialogVideoInfo.h"
#include "video/guilib/VideoGUIUtils.h"
#include "video/guilib/VideoPlayActionProcessor.h"
#include "video/guilib/VideoSelectActionProcessor.h"
#include "view/GUIViewState.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <vector>

using namespace XFILE;
using namespace VIDEODATABASEDIRECTORY;
using namespace ADDON;
using namespace KODI;
using namespace PVR;
using namespace KODI::MESSAGING;

#define CONTROL_BTNVIEWASICONS     2
#define CONTROL_BTNSORTBY          3
#define CONTROL_BTNSORTASC         4
#define CONTROL_LABELFILES        12

#define CONTROL_PLAY_DVD           6

CGUIWindowVideoBase::CGUIWindowVideoBase(int id, const std::string &xmlFile)
    : CGUIMediaWindow(id, xmlFile.c_str())
{
  m_thumbLoader.SetObserver(this);
  m_stackingAvailable = true;
  m_dlgProgress = NULL;
}

CGUIWindowVideoBase::~CGUIWindowVideoBase() = default;

bool CGUIWindowVideoBase::OnAction(const CAction &action)
{
  if (action.GetID() == ACTION_SCAN_ITEM)
    return OnContextButton(m_viewControl.GetSelectedItem(),CONTEXT_BUTTON_SCAN);
  else if (action.GetID() == ACTION_SHOW_PLAYLIST)
  {
    if (CServiceBroker::GetPlaylistPlayer().GetCurrentPlaylist() == PLAYLIST::Id::TYPE_VIDEO ||
        CServiceBroker::GetPlaylistPlayer().GetPlaylist(PLAYLIST::Id::TYPE_VIDEO).size() > 0)
    {
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_VIDEO_PLAYLIST);
      return true;
    }
  }

  return CGUIMediaWindow::OnAction(action);
}

bool CGUIWindowVideoBase::OnPopupMenu(int iItem)
{
  return CGUIMediaWindow::OnPopupMenu(iItem);
}

bool CGUIWindowVideoBase::OnMessage(CGUIMessage& message)
{
  switch ( message.GetMessage() )
  {
  case GUI_MSG_WINDOW_DEINIT:
    m_restartThumbLoader = false;
    if (m_thumbLoader.IsLoading())
      m_thumbLoader.StopThread();
    m_database.Close();
    break;

  case GUI_MSG_WINDOW_INIT:
    {
      m_database.Open();
      m_dlgProgress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);
      return CGUIMediaWindow::OnMessage(message);
    }
    break;

  case GUI_MSG_CLICKED:
    {
      int iControl = message.GetSenderId();
#if defined(HAS_OPTICAL_DRIVE)
      if (iControl == CONTROL_PLAY_DVD)
      {
        // play movie...
        MEDIA_DETECT::CAutorun::PlayDiscAskResume(
            CServiceBroker::GetMediaManager().TranslateDevicePath(""));
      }
      else
#endif
      if (m_viewControl.HasControl(iControl))  // list/thumb control
      {
        // get selected item
        int iItem = m_viewControl.GetSelectedItem();
        int iAction = message.GetParam1();

        // iItem is checked for validity inside these routines
        if (iAction == ACTION_QUEUE_ITEM || iAction == ACTION_MOUSE_MIDDLE_CLICK)
        {
          OnQueueItem(iItem);
          return true;
        }
        else if (iAction == ACTION_QUEUE_ITEM_NEXT)
        {
          OnQueueItem(iItem, true);
          return true;
        }
        else if (iAction == ACTION_SHOW_INFO)
        {
          OnItemInfo(iItem);
          return true;
        }
        else if (iAction == ACTION_PLAYER_PLAY)
        {
          const auto& components = CServiceBroker::GetAppComponents();
          const auto appPlayer = components.GetComponent<CApplicationPlayer>();
          // if playback is paused or playback speed != 1, return
          if (appPlayer->IsPlayingVideo())
          {
            if (appPlayer->IsPausedPlayback())
              return false;
            if (appPlayer->GetPlaySpeed() != 1)
              return false;
          }

          // not playing video, or playback speed == 1
          return OnPlayOrResumeItem(iItem);
        }
        else if (iAction == ACTION_DELETE_ITEM)
        {
          const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

          // is delete allowed?
          if (profileManager->GetCurrentProfile().canWriteDatabases())
          {
            // must be at the title window
            if (GetID() == WINDOW_VIDEO_NAV)
              OnDeleteItem(iItem);

            // or be at the video playlists location
            else if (m_vecItems->IsPath(CUtil::PlaylistsPathOf(KODI::MEDIA::MediaSection::VIDEO)))
              OnDeleteItem(iItem);
            else
              return false;

            return true;
          }
        }
      }
    }
    break;
    case GUI_MSG_NOTIFY_ALL:
      if (message.GetParam1() == GUI_MSG_UPDATE_ITEM && message.GetItem())
      {
        const auto newItem{std::static_pointer_cast<CFileItem>(message.GetItem())};
        // the item that CFileItemList::UpdateItem() updates
        const auto it{std::ranges::find_if(
            *m_vecItems, [&newItem](const auto& item)
            { return !item->IsParentFolder() && item->IsSamePath(newItem.get()); })};
        const std::shared_ptr<CFileItem> listItem{it != m_vecItems->end() ? *it : nullptr};
        const CBackgroundInfoLoader::CItemHold itemHold{m_thumbLoader, listItem.get()};
        return CGUIMediaWindow::OnMessage(message);
      }
      break;
    case GUI_MSG_PLAYBACK_AVSTARTED:
    {
      // queued after the player's switch to fullscreen, which deinitializes the window. External
      // players do not switch, the loader restarts once they stop.
      const auto appPlayer{CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()};
      if (m_restartThumbLoader && !appPlayer->IsExternalPlaying())
        CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1,
                                                   &m_restartThumbLoaderCallback);
      break;
    }
    case GUI_MSG_PLAYBACK_ERROR:
    case GUI_MSG_PLAYBACK_STOPPED:
    case GUI_MSG_PLAYBACK_ENDED:
    {
      const auto appPlayer{CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()};
      if (!appPlayer->IsPlaying() && !appPlayer->HasNextItem())
        RestartThumbLoader();
      break;
    }
    case GUI_MSG_SEARCH:
      OnSearch();
      break;
  }
  return CGUIMediaWindow::OnMessage(message);
}

bool CGUIWindowVideoBase::OnItemInfo(const CFileItem& fileItem)
{
  if (fileItem.IsParentFolder() || fileItem.IsShareOrDrive() ||
      fileItem.IsPath(ITEM::PLACEHOLDER::ADD_SOURCE) ||
      (PLAYLIST::IsPlayList(fileItem) && !URIUtils::HasExtension(fileItem.GetDynPath(), ".strm")))
    return false;

  // the item may be one of the list, which the loader thread writes
  const CBackgroundInfoLoader::CItemHold itemHold{m_thumbLoader, &fileItem};

  // "Videos/Video Add-ons" lists addons in the video window
  if (fileItem.HasAddonInfo())
    return CGUIDialogAddonInfo::ShowForItem(std::make_shared<CFileItem>(fileItem));

  if (URIUtils::IsPVR(fileItem.GetPath()))
    return KODI::UTILS::GUILIB::CGUIContentUtils::ShowInfoForItem(fileItem);

  // Video version
  if (fileItem.HasVideoInfoTag() &&
      fileItem.GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::VIDEO_VERSION)
    return false;

  // Movie set
  if (fileItem.IsFolder() && VIDEO::IsVideoDb(fileItem) &&
      fileItem.GetVideoContentType() == VideoDbContentType::MOVIE_SETS)
    return ShowInfoAndRefresh(std::make_shared<CFileItem>(fileItem), nullptr, fileItem.GetPath());

  // Music video. Match visibility test of CMusicInfo::IsVisible
  if (VIDEO::IsVideoDb(fileItem) && fileItem.HasVideoInfoTag() &&
      (fileItem.HasProperty(ITEM::PROPERTY::ARTIST_MUSICID) ||
       fileItem.HasProperty(ITEM::PROPERTY::ALBUM_MUSICID)))
  {
    CGUIDialogMusicInfo::ShowFor(std::make_shared<CFileItem>(fileItem).get());
    return true;
  }

  std::string strDir;
  if (VIDEO::IsVideoDb(fileItem) && fileItem.HasVideoInfoTag() &&
      !fileItem.GetVideoInfoTag()->m_strPath.empty())
    strDir = fileItem.GetVideoInfoTag()->m_strPath;
  else
    strDir = URIUtils::GetDirectory(fileItem.GetPath());

  m_database.Open();

  VIDEO::SScanSettings settings;
  bool foundDirectly = false;
  ADDON::ScraperPtr scraper = m_database.GetScraperForPath(strDir, settings, foundDirectly);

  if (!fileItem.HasVideoInfoTag() && !scraper && !(fileItem.IsPlugin() || fileItem.IsScript()) &&
      !m_database.HasVideoInfo(fileItem))
  {
    // We have no chance to fill a video info tag, neither scraper nor db data available.
    HELPERS::ShowOKDialogText(CVariant{20176}, // Show video information
                              CVariant{19055}); // no information available
    m_database.Close();
    return false;
  }

  m_database.Close();

  if (scraper && scraper->Content() == ContentType::TVSHOWS && foundDirectly &&
      !settings.parent_name_root) // dont lookup on root tvshow folder
  {
    // an add-on can list its items at the root of such a source, show their own information
    if (!fileItem.IsPlugin() && !fileItem.IsScript())
      return true;
    scraper.reset();
  }

  CFileItem item(fileItem);
  if ((VIDEO::IsVideoDb(item) && item.HasVideoInfoTag()) ||
      (item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId != -1))
  {
    if (item.GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::SEASON)
    { // clear out the art - we're really grabbing the info on the show here
      item.ClearArt();
      item.GetVideoInfoTag()->m_iDbId = item.GetVideoInfoTag()->m_iIdShow;
    }
  }
  else
  {
    if (item.IsFolder() && scraper && scraper->Content() != ContentType::TVSHOWS)
    {
      CFileItemList items;
      const std::string fileExts = CServiceBroker::GetFileExtensionProvider().GetVideoExtensions();
      CDirectory::GetDirectory(item.GetPath(), items, fileExts, DIR_FLAG_DEFAULTS);

      // Check for cases 1_dir/1_dir/.../file (e.g. by packages where have a extra folder)
      while (items.Size() == 1 && items[0]->IsFolder() &&
             VIDEO::UTILS::GetOpticalMediaPath(*items[0]).empty())
      {
        const std::string path = items[0]->GetPath();
        items.Clear();
        CDirectory::GetDirectory(path, items, fileExts, DIR_FLAG_DEFAULTS);
      }

      items.Stack();

      // check for media files
      bool bFoundFile(false);
      const std::vector<std::string>& excludeFromScan = CServiceBroker::GetSettingsComponent()
                                                            ->GetAdvancedSettings()
                                                            ->m_moviesExcludeFromScanRegExps;
      KODI::REGEXP::RegExpCache cache;
      for (const auto& i : items)
      {
        if (VIDEO::IsVideo(*i) && !PLAYLIST::IsPlayList(*i) &&
            !CUtil::ExcludeFileOrFolder(i->GetPath(), excludeFromScan, &cache))
        {
          item = CFileItem{item, i->GetPath()};
          item.SetFolder(false);
          bFoundFile = true;
          break;
        }
      }

      // no video file in this folder
      if (!bFoundFile)
      {
        HELPERS::ShowOKDialogText(CVariant{13346}, CVariant{20349});
        return false;
      }
    }
  }

  // we need to also request any thumbs be applied to the folder item
  if (fileItem.IsFolder())
    item.SetProperty(ITEM::PROPERTY::SET_FOLDER_THUMB, fileItem.GetPath());

  return ShowInfoAndRefresh(std::make_shared<CFileItem>(item), scraper, fileItem.GetPath());
}

// ShowInfo is called as follows:
// 1.  To lookup info on a file.
// 2.  To lookup info on a folder (which may or may not contain a file)
// 3.  To lookup info just for fun (no file or folder related)

// We just need the item object for this.
// A "blank" item object is sent for 3.
// If a folder is sent, currently it sets strFolder and bFolder
// this is only used for setting the folder thumb, however.

// Steps should be:

// 1.  Check database to see if we have this information already
// 2.  Else, check for a nfoFile to get the URL
// 3.  Run a loop to check for refresh
// 4.  If no URL is present do a search to get the URL
// 4.  Once we have the URL, download the details
// 5.  Once we have the details, add to the database if necessary (case 1,2)
//     and show the information.
// 6.  Check for a refresh, and if so, go to 3.

CGUIWindowVideoBase::ShowInfoResult CGUIWindowVideoBase::ShowInfo(
    const std::shared_ptr<CFileItem>& item2,
    const std::shared_ptr<ADDON::CScraper>& info2,
    std::shared_ptr<CFileItem>& updatedItem)
{
  using enum CGUIWindowVideoBase::ShowInfoResult;

  CGUIDialogVideoInfo* pDlgInfo = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogVideoInfo>(WINDOW_DIALOG_VIDEO_INFO);
  if (!pDlgInfo)
    return RESULT_ERROR;

  const ScraperPtr& info(info2); // use this as nfo might change it..
  CFileItemPtr item(item2); // we might replace item..

  // 1.  Check for already downloaded information, and if we have it, display our dialog
  //     Return if no Refresh is needed.
  bool bHasInfo=false;

  CVideoInfoTag movieDetails;
  if (info)
  {
    m_database.Open(); // since we can be called from the music library

    const int dbId{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->m_iDbId : -1};
    if (info->Content() == ContentType::MOVIES)
    {
      const int versionId{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->GetAssetInfo().GetId()
                                                  : -1};
      const int fileId{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->m_iFileId : -1};
      bHasInfo = m_database.GetMovieInfo(item->GetPath(), movieDetails, dbId, versionId, fileId);
    }
    if (info->Content() == ContentType::TVSHOWS)
    {
      if (item->IsFolder())
      {
        const CVideoInfoTag* videoTag = item->GetVideoInfoTag();
        if (videoTag && videoTag->GetMediaType() == MEDIA::TYPE::SEASON &&
            videoTag->m_iSeason != -1)
          bHasInfo = m_database.GetSeasonInfo(videoTag->m_iIdSeason, movieDetails);
        if (!bHasInfo)
          bHasInfo = m_database.GetTvShowInfo(item->GetPath(), movieDetails, dbId);
      }
      else
      {
        bHasInfo = m_database.GetEpisodeInfo(item->GetPath(), movieDetails, dbId);
        if (!bHasInfo)
        {
          // !! WORKAROUND !!
          // As we cannot add an episode to a non-existing tvshow entry, we have to check the parent directory
          // to see if it`s already in our video database. If it's not yet part of the database we will exit here.
          // (Ticket #4764)
          //
          // NOTE: This will fail for episodes on multipath shares, as the parent path isn't what is stored in the
          //       database.  Possible solutions are to store the paths in the db separately and rely on the show
          //       stacking stuff, or to modify GetTvShowId to do support multipath:// shares
          std::string strParentDirectory;
          URIUtils::GetParentPath(item->GetPath(), strParentDirectory);
          if (m_database.GetTvShowId(strParentDirectory) < 0)
          {
            CLog::Log(LOGERROR, "{}: could not add episode [{}]. tvshow does not exist yet..",
                      __FUNCTION__, item->GetPath());
            m_database.Close();
            return RESULT_ERROR;
          }
        }
      }
    }
    if (info->Content() == ContentType::MUSICVIDEOS)
    {
      bHasInfo = m_database.GetMusicVideoInfo(item->GetDynPath(), movieDetails);
    }
    m_database.Close();
  }
  else if (item->HasVideoInfoTag() && !item->GetVideoInfoTag()->IsEmpty())
  {
    const CVideoInfoTag* listedTag{item->GetVideoInfoTag()};
    // a library movie can lack a scraper (removed or disabled after the scan); its stored
    // details are still authoritative, so read them for changes made since the list was built
    if (listedTag->GetMediaType() == MEDIA::TYPE::MOVIE && VIDEO::IsVideoDb(*item) &&
        m_database.Open())
    {
      bHasInfo = m_database.GetMovieInfo(item->GetPath(), movieDetails, listedTag->m_iDbId,
                                         listedTag->GetAssetInfo().GetId(), listedTag->m_iFileId);
      m_database.Close();
    }
    if (!bHasInfo)
    {
      bHasInfo = true;
      movieDetails = *listedTag;
    }
  }

  // The dialog itself refuses to refresh a movie version
  pDlgInfo->EnableItemRefresh((info != nullptr && info->Content() != ContentType::NONE) ||
                              item->GetVideoContentType() == VideoDbContentType::MOVIE_SETS);

  bool needsRefresh = false;
  // changes made in the dialog before a refresh, which may fail or not run at all
  bool hasChanges = false;
  // collected over all openings of the dialog
  bool hasUpdatedItems = false;
  if (bHasInfo)
  {
    item->SetProperty(ITEM::PROPERTY::CHECK_AUTOPLAY_NEXT_ITEM, IsActive());
    *item->GetVideoInfoTag() = movieDetails;
    pDlgInfo->SetMovie(item.get());
    pDlgInfo->Open();
    hasChanges = pDlgInfo->HasUpdatedUserrating() || pDlgInfo->HasUpdatedThumb() ||
                 pDlgInfo->HasUpdatedItems();
    hasUpdatedItems = pDlgInfo->HasUpdatedItems();
    needsRefresh = pDlgInfo->NeedRefresh();
    if (!needsRefresh)
    {
      if (pDlgInfo->HasUpdatedUserrating() || pDlgInfo->HasUpdatedItems())
        return RESULT_OK_UPDATED;
      if (!pDlgInfo->HasUpdatedThumb())
        return RESULT_OK_NOT_UPDATED;

      updatedItem = std::make_shared<CFileItem>(*pDlgInfo->GetCurrentListItem());
      return RESULT_OK_ART_UPDATED;
    }
    // check if the item in the video info dialog has changed and if so, get the new item
    else if (pDlgInfo->GetCurrentListItem() != NULL)
      item = pDlgInfo->GetCurrentListItem();
  }

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  // quietly return if Internet lookups are disabled
  if (!profileManager->GetCurrentProfile().canWriteDatabases() && !g_passwordManager.bMasterUser)
    return hasChanges ? RESULT_OK_UPDATED : RESULT_ERROR;

  if (!info && item->GetVideoContentType() != VideoDbContentType::MOVIE_SETS)
    return hasChanges ? RESULT_OK_UPDATED : RESULT_ERROR;

  if (CVideoLibraryQueue::GetInstance().IsScanningLibrary())
  {
    HELPERS::ShowOKDialogText(CVariant{13346}, CVariant{14057});
    return hasChanges ? RESULT_OK_UPDATED : RESULT_ERROR;
  }

  bool listNeedsUpdating = false;
  bool refreshFailed = false;
  bool removed = false;
  // A refresh can change an item's path. Listed copies of the item take its new info but keep the
  // path they were listed under, so later notifications must name that path. The dialog can refresh
  // several times and switch to other items, such as the movies of a set, so keep it per item.
  //! @todo Give the listed copies the new path, so they need not be tracked here
  std::map<std::string, std::string> listedPaths;
  // 3. Run a loop so that if we Refresh we re-run this block
  do
  {
    // reload images
    //! @todo we need this to update images in video info dialog immediately after refresh, but why?
    CGUIMessage reload(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_REFRESH_THUMBS, 0, item);
    OnMessage(reload);

    const int dbId{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->m_iDbId : -1};
    const int showId{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->m_iIdShow : -1};
    if (!CVideoLibraryQueue::GetInstance().RefreshItemModal(item, needsRefresh,
                                                            pDlgInfo->RefreshAll(), removed))
    {
      refreshFailed = true;
      break;
    }
    const std::string oldPath{item->GetPath()};
    item = VIDEO::UTILS::UpdateMediaId(item, dbId, showId);
    if (item->GetPath() != oldPath)
    {
      const auto it{listedPaths.find(oldPath)};
      const std::string listedPath{it != listedPaths.end() ? it->second : oldPath};
      listedPaths[item->GetPath()] = listedPath;
      VIDEO::UTILS::NotifyItemPathChanged(*item, listedPath);
    }

    // remove directory caches and reload images
    CUtil::DeleteVideoDatabaseDirectoryCache();
    OnMessage(reload);

    pDlgInfo->SetMovie(item.get());
    pDlgInfo->Open();
    hasUpdatedItems = hasUpdatedItems || pDlgInfo->HasUpdatedItems();
    item->SetArt(ART::TYPE::THUMB, pDlgInfo->GetThumbnail());
    needsRefresh = pDlgInfo->NeedRefresh();
    if (needsRefresh && pDlgInfo->GetCurrentListItem() != nullptr)
      item = pDlgInfo->GetCurrentListItem();
    listNeedsUpdating = true;
  } while (needsRefresh);

  if (refreshFailed)
    return (listNeedsUpdating || removed || hasChanges) ? RESULT_OK_UPDATED : RESULT_OK_NOT_UPDATED;

  // changes the dialog made to other items are only picked up by refreshing the list
  const std::shared_ptr<CFileItem> dialogItem{pDlgInfo->GetCurrentListItem()};
  if (hasUpdatedItems || !dialogItem || !dialogItem->HasVideoInfoTag() ||
      !item->HasVideoInfoTag() ||
      dialogItem->GetVideoInfoTag()->m_strFileNameAndPath !=
          item->GetVideoInfoTag()->m_strFileNameAndPath)
    return RESULT_OK_UPDATED;

  updatedItem = std::make_shared<CFileItem>(*item);
  return RESULT_OK_INFO_REFRESHED;
}

bool CGUIWindowVideoBase::ShowInfoAndRefresh(const CFileItemPtr& item,
                                             const ScraperPtr& info,
                                             const std::string& listItemPath)
{
  const std::string originalFile{item->HasVideoInfoTag() &&
                                         !item->GetVideoInfoTag()->m_strFileNameAndPath.empty()
                                     ? item->GetVideoInfoTag()->m_strFileNameAndPath
                                     : item->GetPath()};
  // the dialog can send the refreshed details to the list item before they are compared
  const std::optional<CVideoInfoTag> listedDetails{
      item->HasVideoInfoTag() ? std::make_optional(*item->GetVideoInfoTag()) : std::nullopt};
  std::shared_ptr<CFileItem> updatedItem;
  const ShowInfoResult result{ShowInfo(item, info, updatedItem)};
  switch (result)
  {
    using enum ShowInfoResult;

    case RESULT_ERROR:
      return false;
    case RESULT_OK_NOT_UPDATED:
      return true;
    case RESULT_OK_UPDATED:
    case RESULT_OK_ART_UPDATED:
    case RESULT_OK_INFO_REFRESHED:
    {
      // Test IsActive() since we can be called from other windows (music, home) we need this check
      if (IsActive() && (result == RESULT_OK_UPDATED ||
                         !UpdateMovieListItem(listItemPath, originalFile, *updatedItem,
                                              result == RESULT_OK_INFO_REFRESHED,
                                              listedDetails ? &*listedDetails : nullptr)))
      {
        const int selectedItem{m_viewControl.GetSelectedItem()};
        Refresh(true);
        m_viewControl.SetSelectedItem(selectedItem);
      }
      return true;
    }
    default:
      break;
  }

  CLog::LogF(LOGWARNING, "Unhandled ShowInfoResult value treated as error.");
  return false;
}

bool CGUIWindowVideoBase::UpdateMovieListItem(const std::string& listItemPath,
                                              const std::string& originalFile,
                                              const CFileItem& item,
                                              bool infoRefreshed,
                                              const CVideoInfoTag* listedDetails)
{
  // the information dialog can move on to another item
  if (!item.HasVideoInfoTag() || item.GetVideoInfoTag()->GetMediaType() != MEDIA::TYPE::MOVIE ||
      item.GetVideoInfoTag()->m_strFileNameAndPath != originalFile)
    return false;

  std::shared_ptr<CFileItem> listItem;
  for (const auto& listedItem : *m_vecItems)
  {
    if (listedItem->GetPath() == listItemPath)
    {
      listItem = listedItem;
      break;
    }
  }
  if (!listItem)
    return false;

  // stop before the item is read or changed, the loader thread writes it
  if (m_thumbLoader.IsLoading())
    m_thumbLoader.StopThread();

  std::shared_ptr<CFileItem> newItem;
  if (infoRefreshed)
  {
    // the refreshed details may change which items a filter, the watched mode or the movie set
    // grouping shows
    const bool wasWatched{listedDetails && listedDetails->GetPlayCount() > 0};
    if (IsFiltered() || !GetProperty("filter").empty() ||
        CURL(m_strFilterPath).HasOption("filter") ||
        wasWatched != (item.GetVideoInfoTag()->GetPlayCount() > 0) ||
        (listedDetails && listedDetails->m_set.GetID() != item.GetVideoInfoTag()->m_set.GetID()))
      return false;

    if (!m_database.Open())
      return false;

    // path.db holds the library path of a smart playlist listing
    const std::string dbPath{VIDEO::IsVideoDb(*m_vecItems)
                                 ? m_vecItems->GetPath()
                                 : m_vecItems->GetProperty(ITEM::PROPERTY::PATH_DB).asString()};
    if (URIUtils::IsVideoDb(dbPath))
    {
      // a query by id finds the movie even when a limit leaves it out of the listing
      const CURL dbUrl{dbPath};
      MEDIA::CLibraryQuery xsp;
      const bool hasLimit{dbUrl.HasOption("xsp") && xsp.LoadFromJson(dbUrl.GetOption("xsp")) &&
                          xsp.GetLimit() > 0};

      // the refresh adds the movie again with a new id, query it the way the listing did
      const CDatabase::Filter filter{
          StringUtils::Format("movie_view.idMovie = {}", item.GetVideoInfoTag()->m_iDbId)};
      CFileItemList items;
      if (!hasLimit &&
          CVideoDatabaseDirectory::GetDirectoryChildType(dbPath) == NodeType::TITLE_MOVIES &&
          m_database.GetMoviesByWhere(dbPath, filter, items) && items.Size() == 1)
      {
        newItem = items.Get(0);
        newItem->SetProperty(ITEM::PROPERTY::PARENT_PATH,
                             listItem->GetProperty(ITEM::PROPERTY::PARENT_PATH));
        // the program count holds the order of a smart playlist
        newItem->SetProgramCount(listItem->GetProgramCount());
      }
    }
    else
    {
      CFileItemList items{m_vecItems->GetPath()};
      newItem = std::make_shared<CFileItem>(*listItem);
      // the copy keeps the old details unless the library has a match for it
      if (newItem->HasVideoInfoTag())
        newItem->GetVideoInfoTag()->m_iDbId = -1;
      items.Add(newItem);
      LoadVideoInfo(items, m_database);
      newItem = items.Get(0);
      if (!newItem->HasVideoInfoTag() ||
          newItem->GetVideoInfoTag()->m_iDbId != item.GetVideoInfoTag()->m_iDbId)
        newItem.reset();
    }

    m_database.Close();

    if (!newItem)
      return false;
  }

  if (newItem)
  {
    const bool selected{listItem->IsSelected()};
    *listItem = *newItem;
    listItem->Select(selected);
  }

  listItem->ClearArt();
  ART::FillInDefaultIcon(*listItem);
  listItem->FreeMemory(true);

  if (newItem)
  {
    const int selected{m_viewControl.GetSelectedItem()};
    const std::shared_ptr<CFileItem> selectedItem{
        selected >= 0 && selected < m_vecItems->Size() ? m_vecItems->Get(selected) : nullptr};
    const std::vector<std::shared_ptr<CFileItem>> order{m_vecItems->cbegin(), m_vecItems->cend()};

    m_vecItems->ClearSortState();
    FormatAndSort(*m_vecItems);

    // rebinding the items resets the scroll position, so only do it when the order changed
    if (!std::ranges::equal(order, *m_vecItems))
    {
      m_viewControl.SetItems(*m_vecItems);
      if (selectedItem)
        m_viewControl.SetSelectedItem(selectedItem->GetPath());
    }
  }

  // loading the art can open the video file, so it is left to the loader thread
  m_restartThumbLoader = false;
  m_thumbLoader.Load(*m_vecItems);

  RemoveDiscCache(m_vecItems->GetPath());
  return true;
}

void CGUIWindowVideoBase::OnQueueItem(int iItem, bool first)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return;

  OnQueueItem(m_vecItems->Get(iItem), iItem, first);
}

void CGUIWindowVideoBase::OnQueueItem(const std::shared_ptr<CFileItem>& item, int iItem, bool first)
{
  // don't re-queue items from playlist window
  if (GetID() == WINDOW_VIDEO_PLAYLIST)
    return;

  if (item->IsRAR() || item->IsZIP())
    return;

  VIDEO::UTILS::QueueItem(item, first ? VIDEO::UTILS::QueuePosition::POSITION_BEGIN
                                      : VIDEO::UTILS::QueuePosition::POSITION_END);

  // select next item
  m_viewControl.SetSelectedItem(iItem + 1);
}

namespace
{
class CVideoPlayActionProcessor : public VIDEO::GUILIB::CVideoPlayActionProcessor
{
public:
  CVideoPlayActionProcessor(CGUIWindowVideoBase& window,
                            const std::shared_ptr<CFileItem>& item,
                            const std::string& player)
    : VIDEO::GUILIB::CVideoPlayActionProcessor(item), m_window(window), m_player(player)
  {
  }

protected:
  bool OnResumeSelected() override { return m_window.PlayItem(GetItem(), m_player); }

  bool OnPlaySelected() override { return m_window.PlayItem(GetItem(), m_player); }

private:
  CGUIWindowVideoBase& m_window;
  const std::string m_player;
};

class CVideoSelectActionProcessor : public VIDEO::GUILIB::CVideoSelectActionProcessor
{
public:
  CVideoSelectActionProcessor(CGUIWindowVideoBase& window,
                              const std::shared_ptr<CFileItem>& item,
                              int itemIndex,
                              const std::string& player)
    : VIDEO::GUILIB::CVideoSelectActionProcessor(item),
      m_window(window),
      m_itemIndex(itemIndex),
      m_player(player)
  {
  }

protected:
  bool OnPlaySelected() override
  {
    CVideoPlayActionProcessor proc{m_window, GetItem(), m_player};
    return proc.ProcessDefaultAction();
  }

  bool OnQueueSelected() override
  {
    m_window.OnQueueItem(GetItem(), m_itemIndex);
    return true;
  }

  bool OnInfoSelected() override { return m_window.OnItemInfo(*GetItem()); }

  bool OnChooseSelected() override
  {
    // window only shows the default version, so no window specific context menu items available
    const auto item{GetItem()};
    if (item->HasVideoVersions() && !item->GetVideoInfoTag()->IsDefaultVideoVersion())
      return CONTEXTMENU::ShowFor(item, CContextMenuManager::MAIN);

    m_window.OnPopupMenu(m_itemIndex);
    return true;
  }

private:
  CGUIWindowVideoBase& m_window;
  const int m_itemIndex{-1};
  const std::string m_player;
};

enum ChoosePlaylistAction
{
  CHOOSE_PLAYLIST_SAVE = 1,
  CHOOSE_PLAYLIST_PLAY,
};

bool ChooseAndSaveDiscPlaylist(CFileItem& item, bool offerMenu)
{
  const std::string oldPath{item.GetDynPath()};
  const int oldFileId{item.GetVideoInfoTag()->m_iFileId};
  if (!VIDEO::UTILS::ChooseDiscPlaylist(item, offerMenu))
    return false;

  // The disc's menu is played, but is no playlist to save
  if (item.GetDynPath() == oldPath || URIUtils::IsBlurayMenuPath(item.GetDynPath()))
    return true;

  if (!VIDEO::UTILS::SaveDiscPlaylist(item))
  {
    CLog::LogF(LOGERROR, "Failed to save playlist {} for {}", CURL::GetRedacted(item.GetDynPath()),
               item.GetVideoInfoTag()->m_strTitle);
    return false;
  }

  VIDEO::UTILS::NotifyItemPathChanged(item, oldPath, oldFileId);
  return true;
}
} // namespace

bool CGUIWindowVideoBase::OnSelect(int iItem)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return false;

  const std::shared_ptr<CFileItem> item{m_vecItems->Get(iItem)};

  const std::string path{item->GetPath()};
  if (!item->IsFolder() && path != ITEM::PLACEHOLDER::ADD_SOURCE &&
      ((!ITEM::PLACEHOLDER::IsNewItem(path) && !URIUtils::IsScript(path) &&
        !URIUtils::IsPlugin(path)) ||
       (URIUtils::IsPlugin(path) &&
        item->GetProperty(ITEM::PROPERTY::IS_PLAYABLE).asBoolean(false))))
  {
    CVideoSelectActionProcessor proc(*this, item, iItem, "");
    return proc.ProcessDefaultAction();
  }

  return CGUIMediaWindow::OnSelect(iItem);
}

bool CGUIWindowVideoBase::OnItemInfo(int iItem)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return false;

  return OnItemInfo(*m_vecItems->Get(iItem));
}

void CGUIWindowVideoBase::OnRestartItem(int iItem, const std::string &player)
{
  CGUIMediaWindow::OnClick(iItem, player);
}

void CGUIWindowVideoBase::LoadVideoInfo(CFileItemList& items,
                                        CVideoDatabase& database,
                                        bool allowReplaceLabels,
                                        int getDetails)
{
  //! @todo this could possibly be threaded as per the music info loading,
  //!       we could also cache the info
  if (!items.GetContent().empty() && !items.IsPlugin())
    return; // don't load for listings that have content set and weren't created from plugins

  std::string content = items.GetContent();
  // determine content only if it isn't set
  if (content.empty())
  {
    content = database.GetContentForPath(items.GetPath());
    items.SetContent((content.empty() && !items.IsPlugin()) ? MEDIA::CONTENT::FILES : content);
  }

  /*
    If we have a matching item in the library, so we can assign the metadata to it. In addition, we can choose
    * whether the item is stacked down (eg in the case of folders representing a single item)
    * whether or not we assign the library's labels to the item, or leave the item as is.

    As certain users (read: certain developers) don't want either of these to occur, we compromise by stacking
    items down only if stacking is available and enabled.

    Similarly, we assign the "clean" library labels to the item only if the "Replace filenames with library titles"
    setting is enabled.
    */
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool stackItems =
      items.GetProperty(ITEM::PROPERTY::IS_STACKED).asBoolean() ||
      (StackingAvailable(items) && settings->GetBool(CSettings::SETTING_MYVIDEOS_STACKVIDEOS));
  const bool replaceLabels =
      allowReplaceLabels && settings->GetBool(CSettings::SETTING_MYVIDEOS_REPLACELABELS);

  CFileItemList dbItems;
  /* NOTE: In the future when GetItemsForPath returns all items regardless of whether they're "in the library"
           we won't need the fetchedPlayCounts code, and can "simply" do this directly on absence of content. */
  bool fetchedPlayCounts = false;
  if (!content.empty())
  {
    database.GetItemsForPath(content, items.GetPath(), dbItems, getDetails);

    // Determine episode ranges for multi-episode items sharing the same basePath (same file).
    if (content == MEDIA::CONTENT::EPISODES && !dbItems.IsEmpty())
    {
      std::map<std::string, std::vector<int>> episodesByPath;
      for (int i = 0; i < dbItems.Size(); i++)
      {
        const auto& dbItem = dbItems.Get(i);
        if (dbItem->HasVideoInfoTag())
          episodesByPath[dbItem->GetPath()].emplace_back(i);
      }

      std::unordered_map<int, std::string> showPlotCache;
      for (const auto& episodes : episodesByPath | std::views::values)
      {
        if (episodes.size() < 2)
          continue;

        const auto& firstItem{dbItems.Get(episodes[0])};
        int numSpecials{0};
        std::string episodeString;
        for (int e : episodes)
        {
          const auto* tag{dbItems.Get(e)->GetVideoInfoTag()};
          if (!tag)
            continue;
          if (tag->m_iSeason == 0)
            numSpecials++;
          else
            episodeString += fmt::format("S{:02d}E{:02d};", tag->m_iSeason, tag->m_iEpisode);
        }

        // Store on the first item (saved by SetFastLookup)
        firstItem->SetProperty("episodes", episodeString);
        firstItem->SetProperty(ITEM::PROPERTY::EPISODES_SPECIALS, numSpecials);

        // Pre-fetch show plot for multi-episode range labels (as the individual episode plot is not relevant)
        if (firstItem->HasVideoInfoTag())
        {
          const int idShow{firstItem->GetVideoInfoTag()->m_iIdShow};
          auto [it, inserted] = showPlotCache.emplace(idShow, std::string{});
          if (inserted)
            it->second = database.GetPlotByShowId(idShow);
          firstItem->SetProperty(ITEM::PROPERTY::EPISODES_SHOW_PLOT, it->second);
        }
      }
    }

    dbItems.SetFastLookup(true);
  }

  for (auto& pItem : items)
  {
    std::shared_ptr<CFileItem> match;

    if (pItem->IsFolder() && !pItem->IsParentFolder())
    {
      // we need this for enabling the right context menu entries, like mark watched / unwatched
      pItem->SetProperty(ITEM::PROPERTY::IS_VIDEO_FOLDER, true);
    }

    if (!content
             .empty()) /* optical media will be stacked down, so it's path won't match the base path */
    {
      std::string pathToMatch =
          pItem->IsOpticalMediaFile() ? pItem->GetLocalMetadataPath() : pItem->GetPath();
      if (URIUtils::IsMultiPath(pathToMatch))
        pathToMatch = CMultiPathDirectory::GetFirstPath(pathToMatch);
      match = dbItems.Get(pathToMatch);
    }
    if (match)
    {
      pItem->UpdateInfo(*match, replaceLabels, MultipleEpisodes::GROUP_MULTIPLE_EPISODES);

      if (match->HasProperty("episodes") && !pItem->GetPath().empty())
      {
        CURL url("episodes://");
        url.SetHostName(pItem->GetPath());
        if (pItem->HasVideoInfoTag())
          url.SetOptions("?show=" + std::to_string(pItem->GetVideoInfoTag()->m_iIdShow));
        pItem = std::make_shared<CFileItem>(*pItem, url.Get());
        pItem->SetFolder(true);
      }
      else if (stackItems)
      {
        pItem = std::make_shared<CFileItem>(
            *pItem, match->IsFolder() ? match->GetVideoInfoTag()->m_strPath
                                      : match->GetVideoInfoTag()->m_strFileNameAndPath);
        // if we switch from a file to a folder item it means we really shouldn't be sorting files and
        // folders separately
        if (pItem->IsFolder() != match->IsFolder())
        {
          items.SetSortIgnoreFolders(true);
          pItem->SetFolder(match->IsFolder());
        }
      }
    }
    else
    {
      /* NOTE: Currently we GetPlayCounts on our items regardless of whether content is set
                as if content is set, GetItemsForPaths doesn't return anything not in the content tables.
                This code can be removed once the content tables are always filled */
      if (!pItem->IsFolder() && !fetchedPlayCounts)
      {
        database.GetPlayCounts(items.GetPath(), items);
        fetchedPlayCounts = true;
      }

      // set the watched overlay
      if (VIDEO::IsVideo(*pItem))
        pItem->SetOverlayImage(pItem->HasVideoInfoTag() &&
                                       pItem->GetVideoInfoTag()->GetPlayCount() > 0
                                   ? CGUIListItem::ICON_OVERLAY_WATCHED
                                   : CGUIListItem::ICON_OVERLAY_UNWATCHED);
    }
  }

  // the fast lookup map misses the items replaced above
  if (items.GetFastLookup())
  {
    items.SetFastLookup(false);
    items.SetFastLookup(true);
  }
}

bool CGUIWindowVideoBase::OnPlayOrResumeItem(int iItem, const std::string& player)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return false;

  CVideoPlayActionProcessor proc{*this, m_vecItems->Get(iItem), player};
  return proc.ProcessDefaultAction();
}

void CGUIWindowVideoBase::GetContextButtons(int itemNumber, CContextButtons &buttons)
{
  CFileItemPtr item;
  if (itemNumber >= 0 && itemNumber < m_vecItems->Size())
    item = m_vecItems->Get(itemNumber);

  // contextual buttons
  if (item)
  {
    if (!item->IsParentFolder())
    {
      if (PLAYLIST::IsSmartPlayList(*item))
      {
        buttons.Add(CONTEXT_BUTTON_PLAY_PARTYMODE, 15216); // Play in Partymode
      }

      // if the item isn't a folder or script, is not explicitly marked as not playable,
      // is a member of a list rather than a single item and we're not on the last element of the list,
      // then add either 'play from here' or 'play only this' depending on default behaviour
      if (!(item->IsFolder() || item->IsScript()) &&
          (!item->HasProperty(ITEM::PROPERTY::IS_PLAYABLE) ||
           item->GetProperty(ITEM::PROPERTY::IS_PLAYABLE).asBoolean()) &&
          m_vecItems->Size() > 1 && itemNumber < m_vecItems->Size() - 1)
      {
        if (VIDEO::UTILS::IsAutoPlayNextItem(*item))
          buttons.Add(CONTEXT_BUTTON_PLAY_ONLY_THIS, 13434);
        else
          buttons.Add(CONTEXT_BUTTON_PLAY_AND_QUEUE, 13412);
      }
      if (PLAYLIST::IsSmartPlayList(*item) || PLAYLIST::IsSmartPlayList(*m_vecItems))
        buttons.Add(CONTEXT_BUTTON_EDIT_SMART_PLAYLIST, 586);

      // Either a resolved bluray:// playlist, or a disc (BDMV folder or ISO) for which a
      // playlist has not been chosen yet
      if (!item->IsFolder() && (URIUtils::IsBlurayPath(item->GetDynPath()) ||
                                VIDEO::IsBDFile(*item) || ::UTILS::DISCS::IsBlurayDiscImage(*item)))
      {
        buttons.Add(CONTEXT_BUTTON_CHOOSE_PLAYLIST,
                    VIDEO::UTILS::CanSaveDiscPlaylist(*item) ? 13484 : 13424);
      }
    }
  }
  CGUIMediaWindow::GetContextButtons(itemNumber, buttons);
}

bool CGUIWindowVideoBase::OnContextButton(int itemNumber, CONTEXT_BUTTON button)
{
  CFileItemPtr item;
  if (itemNumber >= 0 && itemNumber < m_vecItems->Size())
    item = m_vecItems->Get(itemNumber);
  switch (button)
  {
  case CONTEXT_BUTTON_SET_CONTENT:
    {
      OnAssignContent(item->HasVideoInfoTag() && !item->GetVideoInfoTag()->m_strPath.empty() ? item->GetVideoInfoTag()->m_strPath : item->GetPath());
      return true;
    }
  case CONTEXT_BUTTON_PLAY_PARTYMODE:
    g_partyModeManager.Enable(PartyModeContext::VIDEO, m_vecItems->Get(itemNumber)->GetPath());
    return true;

  case CONTEXT_BUTTON_SCAN:
    if (!item)
      return false;

    if (VIDEO::IsVideoDb(*item) &&
        (!item->IsFolder() || item->GetVideoInfoTag()->m_strPath.empty()))
      return false;

    if (item->IsFolder())
    {
      const std::string strPath =
          VIDEO::IsVideoDb(*item) ? item->GetVideoInfoTag()->m_strPath : item->GetPath();
      OnScan(strPath, true);
    }
    else
      OnItemInfo(*item);

    return true;

  case CONTEXT_BUTTON_DELETE:
    OnDeleteItem(itemNumber);
    return true;
  case CONTEXT_BUTTON_EDIT_SMART_PLAYLIST:
    {
      const std::string playlist =
          PLAYLIST::IsSmartPlayList(*m_vecItems->Get(itemNumber))
              ? m_vecItems->Get(itemNumber)->GetPath()
              : m_vecItems->GetPath(); // save path as activatewindow will destroy our items
      if (CGUIDialogSmartPlaylistEditor::EditPlaylist(playlist,
                                                      CGUIDialogSmartPlaylistEditor::Mode::VIDEO))
        Refresh(true); // need to update
      return true;
    }
  case CONTEXT_BUTTON_RENAME:
    OnRenameItem(itemNumber);
    return true;
  case CONTEXT_BUTTON_PLAY_AND_QUEUE:
    return OnPlayAndQueueMedia(item);
  case CONTEXT_BUTTON_PLAY_ONLY_THIS:
    return OnPlayMedia(itemNumber);
  case CONTEXT_BUTTON_CHOOSE_PLAYLIST:
  {
    const CBackgroundInfoLoader::CItemHold itemHold{m_thumbLoader, item.get()};

    // A chosen playlist is assigned to a library item either way, so ask whether to play it
    if (VIDEO::UTILS::CanSaveDiscPlaylist(*item))
    {
      CContextButtons choices;
      choices.Add(CHOOSE_PLAYLIST_SAVE, 13485); // and Save
      choices.Add(CHOOSE_PLAYLIST_PLAY, 13486); // and Play
      const int choice{CGUIDialogContextMenu::ShowAndGetChoice(choices)};
      if (choice != CHOOSE_PLAYLIST_SAVE && choice != CHOOSE_PLAYLIST_PLAY)
        return false;

      const auto chosenItem{std::make_shared<CFileItem>(*item)};
      if (!ChooseAndSaveDiscPlaylist(*chosenItem, choice == CHOOSE_PLAYLIST_PLAY &&
                                                      VIDEO::UTILS::IsDiscMenuPlayable(*item, "")))
        return false;

      Refresh(true);

      if (choice == CHOOSE_PLAYLIST_PLAY)
      {
        // The playlist or menu is already chosen, so don't ask again when playing it
        chosenItem->SetProperty(ITEM::PROPERTY::PLAYLIST_CHOSEN, true);
        // A resume request left on the item is for what it played before
        chosenItem->SetStartOffset(0);
        return OnPlayMedia(chosenItem, "");
      }
      return true;
    }

    item->SetProperty(ITEM::PROPERTY::FORCE_PLAYLIST_SELECTION, true);
    item->SetStartOffset(0); // Nor is a resume request meant for what is chosen here
    return OnPlayMedia(itemNumber);
  }
  default:
    break;
  }
  return CGUIMediaWindow::OnContextButton(itemNumber, button);
}

bool CGUIWindowVideoBase::OnPlayMedia(const std::shared_ptr<CFileItem>& pItem,
                                      const std::string& player)
{
  const bool partyMode{g_partyModeManager.IsEnabled(PartyModeContext::VIDEO)};
  // before the hold, so that the loader stops instead of going on with another item
  const bool loaderStopped{!partyMode && m_thumbLoader.IsLoading()};
  if (loaderStopped)
    m_thumbLoader.StopAsync();

  const CBackgroundInfoLoader::CItemHold itemHold{m_thumbLoader, pItem.get()};

  // party mode
  if (partyMode)
  {
    PLAYLIST::CPlayList playlistTemp;
    playlistTemp.Add(pItem);
    g_partyModeManager.AddUserSongs(playlistTemp, true);
    pItem->ClearProperty(ITEM::PROPERTY::PLAYLIST_CHOSEN);
    return true;
  }

  // Reset Playlistplayer, playback started now does
  // not use the playlistplayer.
  CServiceBroker::GetPlaylistPlayer().Reset();
  CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(PLAYLIST::Id::TYPE_NONE);

  auto itemCopy = std::make_shared<CFileItem>(*pItem);
  CLog::Log(LOGDEBUG, "{} {}", __FUNCTION__, CURL::GetRedacted(itemCopy->GetPath()));

  itemCopy->SetProperty("playlist_type_hint", static_cast<int>(m_guiState->GetPlaylist()));

  CServiceBroker::GetPlaylistPlayer().Play(itemCopy, player);
  itemCopy->ClearProperty(ITEM::PROPERTY::PLAYLIST_CHOSEN);

  // Reset force selection flag
  pItem->ClearProperty(ITEM::PROPERTY::FORCE_PLAYLIST_SELECTION);

  if (loaderStopped)
  {
    const auto appPlayer{CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()};
    if (appPlayer->IsPlaying() || appPlayer->HasNextItem())
      m_restartThumbLoader = true;
    else
      m_thumbLoader.Load(*m_vecItems);
  }
  return true;
}

void CGUIWindowVideoBase::RestartThumbLoader()
{
  if (!m_restartThumbLoader || !IsActive())
    return;

  m_restartThumbLoader = false;
  m_thumbLoader.Load(*m_vecItems);
}

bool CGUIWindowVideoBase::OnPlayMedia(int iItem, const std::string& player)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return false;

  return OnPlayMedia(m_vecItems->Get(iItem), player);
}

bool CGUIWindowVideoBase::OnPlayAndQueueMedia(const CFileItemPtr& item, const std::string& player)
{
  // Get the current playlist and make sure it is not shuffled
  PLAYLIST::Id playlistId = m_guiState->GetPlaylist();
  if (playlistId != PLAYLIST::Id::TYPE_NONE &&
      CServiceBroker::GetPlaylistPlayer().IsShuffled(playlistId))
  {
    CServiceBroker::GetPlaylistPlayer().SetShuffle(playlistId, false);
  }

  CFileItemPtr movieItem(new CFileItem(*item));

  // Call the base method to actually queue the items
  // and start playing the given item
  return CGUIMediaWindow::OnPlayAndQueueMedia(movieItem, player);
}

void CGUIWindowVideoBase::OnDeleteItem(int iItem)
{
  if ( iItem < 0 || iItem >= m_vecItems->Size())
    return;

  OnDeleteItem(m_vecItems->Get(iItem));

  Refresh(true);
  m_viewControl.SetSelectedItem(iItem);
}

void CGUIWindowVideoBase::OnDeleteItem(const CFileItemPtr& item)
{
  // HACK: stacked files need to be treated as folders in order to be deleted
  if (item->IsStack())
    item->SetFolder(true);

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  if (profileManager->GetCurrentProfile().getLockMode() != LockMode::EVERYONE &&
      profileManager->GetCurrentProfile().filesLocked())
  {
    if (!g_passwordManager.IsMasterLockUnlocked(true))
      return;
  }

  if ((CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
           CSettings::SETTING_FILELISTS_ALLOWFILEDELETION) ||
       m_vecItems->IsPath(CUtil::PlaylistsPathOf(KODI::MEDIA::MediaSection::VIDEO))) &&
      CUtil::SupportsDeleteAndRename(item->GetPath()))
  {
    CFileUtils::DeleteItemWithConfirm(item);
  }
}

void CGUIWindowVideoBase::LoadPlayList(const std::string& strPlayList,
                                       PLAYLIST::Id playlistId /* = PLAYLIST::TYPE_VIDEO */)
{
  // if partymode is active, we disable it
  if (g_partyModeManager.IsEnabled())
    g_partyModeManager.Disable();

  // load a playlist like .m3u, .pls
  // first get correct factory to load playlist
  std::unique_ptr<PLAYLIST::CPlayList> pPlayList(PLAYLIST::CPlayListFactory::Create(strPlayList));
  if (pPlayList)
  {
    // load it
    if (!pPlayList->Load(strPlayList))
    {
      HELPERS::ShowOKDialogText(CVariant{6}, CVariant{477});
      return; //hmmm unable to load playlist?
    }
  }

  if (g_application.ProcessAndStartPlaylist(strPlayList, *pPlayList, playlistId))
  {
    if (m_guiState)
      m_guiState->SetPlaylistDirectory("playlistvideo://");
  }
}

bool CGUIWindowVideoBase::PlayItem(const std::shared_ptr<CFileItem>& pItem,
                                   const std::string& player)
{
  if (URIUtils::IsStack(pItem->GetDynPath()))
  {
    VIDEO::UTILS::PlayItem(pItem, player);
    return true;
  }
  if (!pItem->IsFolder() && VIDEO::IsVideoDb(*pItem) && !pItem->Exists())
  {
    CLog::LogF(LOGDEBUG, "File '{}' for library item '{}' doesn't exist.", pItem->GetDynPath(),
               pItem->GetPath());

    const auto profileManager{CServiceBroker::GetSettingsComponent()->GetProfileManager()};

    if (profileManager->GetCurrentProfile().canWriteDatabases() || g_passwordManager.bMasterUser)
    {
      if (CGUIDialogVideoInfo::DeleteVideoItemFromDatabase(pItem, true))
      {
        int itemIndex{0};
        const std::string path{pItem->GetPath()};
        for (int i = 0; i < m_vecItems->Size(); ++i)
        {
          if (m_vecItems->Get(i)->GetPath() == path)
          {
            itemIndex = i;
            break;
          }
        }

        // update list
        Refresh(true);
        m_viewControl.SetSelectedItem(itemIndex);
      }
    }
    else
    {
      HELPERS::ShowOKDialogText(CVariant{257}, // Error
                                CVariant{662}); // This file is no longer available.
    }
    return true;
  }

  //! @todo get rid of "videos with versions as folder" hack!
  if (pItem->IsFolder() && !pItem->IsPlugin() &&
      !(pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->IsDefaultVideoVersion()))
  {
    // take a copy so we can alter the queue state
    const auto item{std::make_shared<CFileItem>(*pItem)};

    //  Allow queuing of unqueueable items
    //  when we try to queue them directly
    if (!item->CanQueue())
      item->SetCanQueue(true);

    // recursively add items to list
    CFileItemList queuedItems;
    VIDEO::UTILS::GetItemsForPlayList(item, queuedItems,
                                      ContentUtils::PlayMode::CHECK_AUTO_PLAY_NEXT_ITEM);

    CServiceBroker::GetPlaylistPlayer().ClearPlaylist(PLAYLIST::Id::TYPE_VIDEO);
    CServiceBroker::GetPlaylistPlayer().Reset();
    CServiceBroker::GetPlaylistPlayer().Add(PLAYLIST::Id::TYPE_VIDEO, queuedItems);
    CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(PLAYLIST::Id::TYPE_VIDEO);
    CServiceBroker::GetPlaylistPlayer().Play();
    return true;
  }
  else if (PLAYLIST::IsPlayList(*pItem) && !pItem->IsType(".strm"))
  {
    // Note: strm files being somehow special playlists need to be handled in OnPlay*Media

    // load the playlist the old way
    LoadPlayList(pItem->GetDynPath(), PLAYLIST::Id::TYPE_VIDEO);
    return true;
  }
  else if (m_guiState.get() && m_guiState->AutoPlayNextItem() && !g_partyModeManager.IsEnabled())
    return OnPlayAndQueueMedia(pItem, player);
  else
    return OnPlayMedia(pItem, player);
}

bool CGUIWindowVideoBase::Update(const std::string &strDirectory, bool updateFilterPath /* = true */)
{
  m_restartThumbLoader = false;
  if (m_thumbLoader.IsLoading())
    m_thumbLoader.StopThread();

  if (!CGUIMediaWindow::Update(strDirectory, updateFilterPath))
    return false;

  // might already be running from OnFilterItems
  if (!m_thumbLoader.IsLoading())
    m_thumbLoader.Load(*m_vecItems);

  return true;
}

bool CGUIWindowVideoBase::GetDirectory(const std::string &strDirectory, CFileItemList &items)
{
  bool bResult = CGUIMediaWindow::GetDirectory(strDirectory, items);

  // add in the "New Playlist" item if we're in the playlists folder
  if ((items.GetPath() == CUtil::PlaylistsPathOf(KODI::MEDIA::MediaSection::VIDEO)) &&
      !items.Contains(ITEM::PLACEHOLDER::NEW_PLAYLIST))
  {
    const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

    CFileItemPtr newPlaylist(new CFileItem(profileManager->GetUserDataItem("PartyMode-Video.xsp"),false));
    newPlaylist->SetLabel(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16035));
    newPlaylist->SetLabelPreformatted(true);
    newPlaylist->SetArt(ART::TYPE::ICON, ART::DEFAULT::PARTY_MODE);
    newPlaylist->SetFolder(true);
    items.Add(newPlaylist);

    /*    newPlaylist.reset(new CFileItem("newplaylist://", false));
    newPlaylist->SetLabel(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(525));
    newPlaylist->SetLabelPreformatted(true);
    items.Add(newPlaylist);
*/
    newPlaylist = std::make_shared<CFileItem>(
        std::string{ITEM::PLACEHOLDER::NEW_SMART_PLAYLIST} + "video", false);
    newPlaylist->SetLabel(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
        21437)); // "new smart playlist..."
    newPlaylist->SetArt(ART::TYPE::ICON, ART::DEFAULT::ADD_SOURCE);
    newPlaylist->SetLabelPreformatted(true);
    items.Add(newPlaylist);
  }

  m_stackingAvailable = StackingAvailable(items);
  // we may also be in a tvshow files listing
  // (ideally this should be removed, and our stack regexps tidied up if necessary
  // No "normal" episodes should stack, and multi-parts should be supported)
  ADDON::ScraperPtr info = m_database.GetScraperForPath(strDirectory);
  if (info && info->Content() == ContentType::TVSHOWS)
    m_stackingAvailable = false;

  // Do not stack episodes that are in a multi-episode file
  if (strDirectory.starts_with("episodes://"))
    m_stackingAvailable = false;

  if (m_stackingAvailable && !items.IsStack() && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_MYVIDEOS_STACKVIDEOS))
    items.Stack();

  return bResult;
}

bool CGUIWindowVideoBase::StackingAvailable(const CFileItemList &items)
{
  CURL url(items.GetPath());
  return !(items.IsPlugin() || items.IsAddonsPath() || items.IsRSS() ||
           NETWORK::IsInternetStream(items) || VIDEO::IsVideoDb(items) ||
           url.IsProtocol("playlistvideo"));
}

void CGUIWindowVideoBase::GetGroupedItems(CFileItemList &items)
{
  CGUIMediaWindow::GetGroupedItems(items);

  std::string group;
  bool mixed = false;
  if (items.HasProperty(ITEM::PROPERTY::GROUP_BY))
  {
    group = items.GetProperty(ITEM::PROPERTY::GROUP_BY).asString();
  }
  if (items.HasProperty(ITEM::PROPERTY::GROUP_MIXED))
  {
    mixed = items.GetProperty(ITEM::PROPERTY::GROUP_MIXED).asBoolean();
  }

  // group == "none" completely suppresses any grouping
  const std::optional<MEDIA::LIBRARY_QUERY::GROUP> groupBy{
      MEDIA::LIBRARY_QUERY::GroupFromName(group)};
  if (groupBy != MEDIA::LIBRARY_QUERY::GROUP::NONE)
  {
    CQueryParams params;
    CVideoDatabaseDirectory dir;
    dir.GetQueryParams(items.GetPath(), params);
    NodeType nodeType = CVideoDatabaseDirectory::GetDirectoryChildType(m_strFilterPath);
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (items.GetContent() == MEDIA::CONTENT::MOVIES && params.GetSetId() <= 0 &&
        params.GetVideoVersionId() < 0 && nodeType == NodeType::TITLE_MOVIES &&
        (settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_GROUPMOVIESETS) ||
         (groupBy == MEDIA::LIBRARY_QUERY::GROUP::SET && mixed)))
    {
      CFileItemList groupedItems;
      GroupAttribute groupAttributes = settings->GetBool(CSettings::SETTING_VIDEOLIBRARY_GROUPSINGLEITEMSETS) ? GroupAttributeNone : GroupAttributeIgnoreSingleItems;
      if (GroupUtils::GroupAndMix(GroupBySet, m_strFilterPath, items, groupedItems, groupAttributes))
      {
        items.ClearItems();
        items.Append(groupedItems);
      }
    }
  }
}

void CGUIWindowVideoBase::OnFilterItems(const std::string& filter)
{
  m_restartThumbLoader = false;
  // stop before the items are changed, the loader thread reads them
  if (m_thumbLoader.IsLoading())
    m_thumbLoader.StopThread();

  CGUIMediaWindow::OnFilterItems(filter);

  // reload thumbs after filtering and grouping
  m_thumbLoader.Load(*m_vecItems);
}

bool CGUIWindowVideoBase::CheckFilterAdvanced(CFileItemList &items) const
{
  const std::string& content = items.GetContent();
  if ((VIDEO::IsVideoDb(items) || CanContainFilter(m_strFilterPath)) &&
      (StringUtils::EqualsNoCase(content, MEDIA::CONTENT::MOVIES) ||
       StringUtils::EqualsNoCase(content, MEDIA::CONTENT::TVSHOWS) ||
       StringUtils::EqualsNoCase(content, MEDIA::CONTENT::EPISODES) ||
       StringUtils::EqualsNoCase(content, MEDIA::CONTENT::MUSICVIDEOS)))
    return true;

  return false;
}

bool CGUIWindowVideoBase::CanContainFilter(const std::string &strDirectory) const
{
  return URIUtils::IsVideoDb(strDirectory);
}

/// \brief Search the current directory for a string got from the virtual keyboard
void CGUIWindowVideoBase::OnSearch()
{
  std::string strSearch;
  if (!CGUIKeyboardFactory::ShowAndGetInput(
          strSearch,
          CVariant{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16017)}, false))
    return ;

  StringUtils::ToLower(strSearch);
  if (m_dlgProgress)
  {
    m_dlgProgress->SetHeading(CVariant{194});
    m_dlgProgress->SetLine(0, CVariant{strSearch});
    m_dlgProgress->SetLine(1, CVariant{""});
    m_dlgProgress->SetLine(2, CVariant{""});
    m_dlgProgress->Open();
    m_dlgProgress->Progress();
  }
  CFileItemList items;
  DoSearch(strSearch, items);

  if (m_dlgProgress)
    m_dlgProgress->Close();

  if (items.Size())
  {
    CGUIDialogSelect* pDlgSelect = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
    pDlgSelect->Reset();
    pDlgSelect->SetHeading(CVariant{283});

    for (int i = 0; i < items.Size(); i++)
    {
      CFileItemPtr pItem = items[i];
      pDlgSelect->Add(pItem->GetLabel());
    }

    pDlgSelect->Open();

    int iItem = pDlgSelect->GetSelectedItem();
    if (iItem < 0)
      return;

    OnSearchItemFound(items[iItem].get());
  }
  else
  {
    HELPERS::ShowOKDialogText(CVariant{194}, CVariant{284});
  }
}

/// \brief React on the selected search item
/// \param pItem Search result item
void CGUIWindowVideoBase::OnSearchItemFound(const CFileItem* pSelItem)
{
  if (pSelItem->IsFolder())
  {
    std::string strPath = pSelItem->GetPath();
    std::string strParentPath;
    URIUtils::GetParentPath(strPath, strParentPath);

    Update(strParentPath);

    if (VIDEO::IsVideoDb(*pSelItem) &&
        CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_MYVIDEOS_FLATTEN))
      SetHistoryForPath("");
    else
      SetHistoryForPath(strParentPath);

    strPath = pSelItem->GetPath();
    CURL url(strPath);
    if (pSelItem->IsSmb() && !URIUtils::HasSlashAtEnd(strPath))
      strPath += "/";

    for (int i = 0; i < m_vecItems->Size(); i++)
    {
      CFileItemPtr pItem = m_vecItems->Get(i);
      if (pItem->GetPath() == strPath)
      {
        m_viewControl.SetSelectedItem(i);
        break;
      }
    }
  }
  else
  {
    const std::string selPath = pSelItem->GetPath();
    std::string selPathWithSlash = selPath;
    URIUtils::AddSlashAtEnd(selPathWithSlash);
    const bool isMovieUrl = selPath.starts_with(VIDEO::DB_PATH::MOVIE_TITLES) ||
                            selPath.starts_with(VIDEO::DB_PATH::MOVIE_SETS);
    const bool isVideoDb = VIDEO::IsVideoDb(*pSelItem);
    const std::string parentPath = URIUtils::GetDirectory(selPath);

    Update(parentPath);

    if (VIDEO::IsVideoDb(*pSelItem) &&
        CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_MYVIDEOS_FLATTEN))
      SetHistoryForPath("");
    else
      SetHistoryForPath(parentPath);

    for (int i = 0; i < m_vecItems->Size(); i++)
    {
      CFileItemPtr pItem = m_vecItems->Get(i);
      const std::string itemPath = pItem->GetPath();
      CURL url(itemPath);
      if (isVideoDb)
        url.SetOptions("");
      const std::string urlPath = url.Get();
      // Relax match condition for movie with versions / extras
      // The selected item looks like videodb://movies/titles/1234 but the list items look
      // like videodb://movies/titles/1234/-2/
      // Allow a match on the beginning of the string instead of an exact match.
      // Same for movies in sets (url starts with videodb://movies/sets/)
      if (urlPath == selPath || (isMovieUrl && urlPath.starts_with(selPathWithSlash)))
      {
        m_viewControl.SetSelectedItem(i);
        break;
      }
    }
  }
  m_viewControl.SetFocused();
}

int CGUIWindowVideoBase::GetScraperForItem(CFileItem* item,
                                           ADDON::ScraperPtr& info,
                                           VIDEO::SScanSettings& settings)
{
  if (!item)
    return 0;

  if (m_vecItems->IsPlugin() || m_vecItems->IsRSS())
  {
    info.reset();
    return 0;
  }
  else if(m_vecItems->IsLiveTV())
  {
    info.reset();
    return 0;
  }

  bool foundDirectly = false;
  info = m_database.GetScraperForPath(item->HasVideoInfoTag() && !item->GetVideoInfoTag()->m_strPath.empty() ? item->GetVideoInfoTag()->m_strPath : item->GetPath(), settings, foundDirectly);
  return foundDirectly ? 1 : 0;
}

void CGUIWindowVideoBase::OnScan(const std::string& strPath, bool scanAll)
{
  CVideoLibraryQueue::GetInstance().ScanLibrary(strPath, scanAll, true);
}

std::string CGUIWindowVideoBase::GetStartFolder(const std::string &dir)
{
  std::string lower(dir); StringUtils::ToLower(lower);
  if (lower == "$playlists" || lower == "playlists")
    return CUtil::PlaylistsPathOf(KODI::MEDIA::MediaSection::VIDEO);
  else if (lower == "plugins" || lower == "addons")
    return XFILE::CAddonsDirectory::SourcesPathOf(MEDIA::MediaSection::VIDEO);
  return CGUIMediaWindow::GetStartFolder(dir);
}

void CGUIWindowVideoBase::AppendAndClearSearchItems(CFileItemList &searchItems, const std::string &prependLabel, CFileItemList &results)
{
  if (!searchItems.Size())
    return;

  searchItems.Sort(SortBy::LABEL, SortOrder::ASCENDING,
                   CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                       CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
                       ? SortAttributeIgnoreArticle
                       : SortAttributeNone);
  for (int i = 0; i < searchItems.Size(); i++)
    searchItems[i]->SetLabel(prependLabel + searchItems[i]->GetLabel());
  results.Append(searchItems);

  searchItems.Clear();
}

bool CGUIWindowVideoBase::OnUnAssignContent(const std::string &path, int header, int text)
{
  bool bCanceled;
  CVideoDatabase db;
  db.Open();
  if (CGUIDialogYesNo::ShowAndGetInput(CVariant{header}, CVariant{text}, bCanceled, CVariant{ "" }, CVariant{ "" }, CGUIDialogYesNo::NO_TIMEOUT))
  {
    CGUIDialogProgress *progress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);
    db.RemoveContentForPath(path, progress);
    db.Close();
    CUtil::DeleteVideoDatabaseDirectoryCache();
    return true;
  }
  else
  {
    if (!bCanceled)
    {
      ADDON::ScraperPtr info;
      VIDEO::SScanSettings settings;
      settings.exclude = true;
      db.SetScraperForPath(path,info,settings);
    }
  }
  db.Close();

  return false;
}

void CGUIWindowVideoBase::OnAssignContent(const std::string &path)
{
  bool bScan=false;
  CVideoDatabase db;
  db.Open();

  VIDEO::SScanSettings settings;
  ADDON::ScraperPtr info = db.GetScraperForPath(path, settings);

  ADDON::ScraperPtr info2(info);

  if (CGUIDialogContentSettings::Show(info, settings))
  {
    if(settings.exclude || (!info && info2))
    {
      OnUnAssignContent(path, 20375, 20340);
    }
    else if (info != info2)
    {
      if (OnUnAssignContent(path, 20442, 20443))
        bScan = true;
    }
    db.SetScraperForPath(path, info, settings);
  }

  if (bScan)
  {
    CVideoLibraryQueue::GetInstance().ScanLibrary(path, true, true);
  }
}
