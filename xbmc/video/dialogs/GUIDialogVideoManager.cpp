/*
 *  Copyright (C) 2023-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogVideoManager.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "dialogs/GUIDialogOK.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/Directory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"
#include "video/VideoUtils.h"
#include "video/dialogs/GUIDialogVideoInfo.h"
#include "video/dialogs/GUIDialogVideoManagerVersions.h"
#include "video/guilib/VideoGUIUtils.h"
#include "video/guilib/VideoPlayActionProcessor.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

using namespace KODI;
using KODI::MEDIA::PluralNameOf;

static constexpr unsigned int CONTROL_LABEL_TITLE = 2;

static constexpr unsigned int CONTROL_BUTTON_PLAY = 21;
static constexpr unsigned int CONTROL_BUTTON_REMOVE = 26;
static constexpr unsigned int CONTROL_BUTTON_CHOOSE_ART = 27;

static constexpr unsigned int CONTROL_LIST_ASSETS = 50;

CGUIDialogVideoManager::CGUIDialogVideoManager(int windowId)
  : CGUIDialog(windowId, "DialogVideoManager.xml"),
    m_videoAsset(std::make_shared<CFileItem>()),
    m_videoAssetsList(std::make_unique<CFileItemList>()),
    m_selectedVideoAsset(std::make_shared<CFileItem>())
{
  m_loadType = KEEP_IN_MEMORY;
}

bool CGUIDialogVideoManager::OnMessage(CGUIMessage& message)
{
  switch (message.GetMessage())
  {
    case GUI_MSG_WINDOW_DEINIT:
    {
      Clear();
      break;
    }

    case GUI_MSG_CLICKED:
    {
      const int control{message.GetSenderId()};
      if (control == CONTROL_LIST_ASSETS)
      {
        const int action{message.GetParam1()};
        if (action == ACTION_SELECT_ITEM || action == ACTION_MOUSE_LEFT_CLICK)
        {
          if (UpdateSelectedAsset())
            SET_CONTROL_FOCUS(CONTROL_BUTTON_PLAY, 0);
        }
      }
      else if (control == CONTROL_BUTTON_PLAY)
      {
        Play();
      }
      else if (control == CONTROL_BUTTON_REMOVE)
      {
        Remove();
      }
      else if (control == CONTROL_BUTTON_CHOOSE_ART)
      {
        ChooseArt();
      }
      break;
    }
  }

  return CGUIDialog::OnMessage(message);
}

bool CGUIDialogVideoManager::OnAction(const CAction& action)
{
  const int actionId{action.GetID()};
  if (actionId == ACTION_MOVE_DOWN || actionId == ACTION_MOVE_UP || actionId == ACTION_PAGE_DOWN ||
      actionId == ACTION_PAGE_UP || actionId == ACTION_FIRST_PAGE || actionId == ACTION_LAST_PAGE)
  {
    if (GetFocusedControlID() == CONTROL_LIST_ASSETS)
    {
      CGUIDialog::OnAction(action);
      return UpdateSelectedAsset();
    }
  }

  return CGUIDialog::OnAction(action);
}

void CGUIDialogVideoManager::OnInitWindow()
{
  if (!m_database.IsOpen() && !m_database.Open())
    CLog::LogF(LOGERROR, "Failed to open video database!");

  CGUIDialog::OnInitWindow();

  SET_CONTROL_LABEL(
      CONTROL_LABEL_TITLE,
      StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(GetHeadingId()),
          m_videoAsset->GetVideoInfoTag()->GetTitle()));

  CGUIMessage msg{GUI_MSG_LABEL_BIND, GetID(), CONTROL_LIST_ASSETS, 0, 0, m_videoAssetsList.get()};
  OnMessage(msg);

  UpdateControls();
}

void CGUIDialogVideoManager::OnDeinitWindow(int nextWindowID)
{
  CGUIDialog::OnDeinitWindow(nextWindowID);
  m_database.Close();
}

void CGUIDialogVideoManager::Clear()
{
  m_videoAssetsList->Clear();
}

void CGUIDialogVideoManager::UpdateButtons()
{
  // Enabled if list not empty
  if (!m_videoAssetsList->IsEmpty())
  {
    CONTROL_ENABLE(CONTROL_BUTTON_CHOOSE_ART);
    CONTROL_ENABLE(CONTROL_BUTTON_REMOVE);
    CONTROL_ENABLE(CONTROL_BUTTON_PLAY);

    SET_CONTROL_FOCUS(CONTROL_LIST_ASSETS, 0);
  }
  else
  {
    CONTROL_DISABLE(CONTROL_BUTTON_CHOOSE_ART);
    CONTROL_DISABLE(CONTROL_BUTTON_REMOVE);
    CONTROL_DISABLE(CONTROL_BUTTON_PLAY);
  }
}

void CGUIDialogVideoManager::UpdateAssetsList()
{
  // find new item in list and select it
  for (int i = 0; i < m_videoAssetsList->Size(); ++i)
  {
    if (m_videoAssetsList->Get(i)->GetVideoInfoTag()->m_iDbId ==
        m_selectedVideoAsset->GetVideoInfoTag()->m_iDbId)
    {
      CONTROL_SELECT_ITEM(CONTROL_LIST_ASSETS, i);
      break;
    }
  }
}

bool CGUIDialogVideoManager::UpdateSelectedAsset()
{
  CGUIMessage msg{GUI_MSG_ITEM_SELECTED, GetID(), CONTROL_LIST_ASSETS};
  OnMessage(msg);

  const int item{msg.GetParam1()};
  if (item >= 0 && item < m_videoAssetsList->Size())
  {
    m_selectedVideoAsset = m_videoAssetsList->Get(item);
    UpdateControls();
    return true;
  }
  return false;
}

void CGUIDialogVideoManager::DisableRemove()
{
  CONTROL_DISABLE(CONTROL_BUTTON_REMOVE);
}

void CGUIDialogVideoManager::EnableRemove()
{
  CONTROL_ENABLE(CONTROL_BUTTON_REMOVE);
}

void CGUIDialogVideoManager::UpdateControls()
{
  UpdateButtons();
  UpdateAssetsList();
}

void CGUIDialogVideoManager::Refresh()
{
  if (!m_database.IsOpen() && !m_database.Open())
    CLog::LogF(LOGERROR, "Failed to open video database!");

  Clear();

  const int dbId{m_videoAsset->GetVideoInfoTag()->m_iDbId};
  const MEDIA::TYPE mediaType{m_videoAsset->GetVideoInfoTag()->GetMediaType()};
  const VideoDbContentType itemType{m_videoAsset->GetVideoContentType()};
  const int selectedId =
      m_selectedVideoAsset != nullptr ? m_selectedVideoAsset->GetVideoInfoTag()->m_iDbId : -1;

  //! @todo db refactor: should not be versions, but assets
  m_database.GetVideoVersions(itemType, dbId, *m_videoAssetsList, GetVideoAssetType());
  m_videoAssetsList->SetContent(PluralNameOf(mediaType));

  CVideoThumbLoader loader;

  for (auto& item : *m_videoAssetsList)
  {
    loader.LoadItem(item.get());

    if (selectedId != -1 && item.get()->GetVideoInfoTag()->m_iDbId == selectedId)
      m_selectedVideoAsset = item;
  }

  // A list that was empty has nothing, or the empty item Remove() leaves, selected
  if ((!m_selectedVideoAsset || selectedId == -1) && !m_videoAssetsList->IsEmpty())
    m_selectedVideoAsset = m_videoAssetsList->Get(0);

  CGUIMessage msg{GUI_MSG_LABEL_BIND, GetID(), CONTROL_LIST_ASSETS, 0, 0, m_videoAssetsList.get()};
  OnMessage(msg);
}

void CGUIDialogVideoManager::SetVideoAsset(const std::shared_ptr<CFileItem>& item)
{
  if (!item || !item->HasVideoInfoTag() || item->GetVideoInfoTag()->GetMediaType() != MEDIA::TYPE::MOVIE)
  {
    CLog::LogF(LOGERROR, "Unexpected video item!");
    return;
  }

  m_videoAsset = item;
  m_hasUpdatedItems = false;

  // An extra is managed from its movie, whose disc and folder its own may not be
  if (VIDEO::IsVideoAssetFile(*item) &&
      item->GetVideoInfoTag()->GetAssetInfo().GetType() == VideoAssetType::EXTRA &&
      (m_database.IsOpen() || m_database.Open()))
  {
    const auto movie{std::make_shared<CFileItem>()};
    if (m_database.GetDetailsByTypeAndId(*movie, VideoDbContentType::MOVIES,
                                         item->GetVideoInfoTag()->m_iDbId))
      m_videoAsset = movie;
  }

  Refresh();

  m_selectedVideoAsset.reset();
  if (item->HasVideoInfoTag())
  {
    // versions on one disc share its file, so the version tells them apart when known
    const int idVersion{item->GetVideoInfoTag()->GetAssetInfo().GetVersionId()};
    const int fileId{item->GetVideoInfoTag()->m_iFileId};
    const auto it{std::find_if(
        m_videoAssetsList->cbegin(), m_videoAssetsList->cend(),
        [idVersion, fileId](const auto& entry)
        {
          if (!entry->HasVideoInfoTag())
            return false;
          const CVideoInfoTag* tag{entry->GetVideoInfoTag()};
          return idVersion >= 0 ? tag->GetAssetInfo().GetVersionId() == idVersion
                                : tag->m_iFileId == fileId;
        })};

    if (it != m_videoAssetsList->cend())
      m_selectedVideoAsset = (*it);
  }
}

void CGUIDialogVideoManager::CloseAll()
{
  // close our dialog
  Close(true);

  // close the video info dialog if exists
  CGUIDialogVideoInfo* dialog{
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogVideoInfo>(
          WINDOW_DIALOG_VIDEO_INFO)};
  if (dialog)
    dialog->Close(true);
}

void CGUIDialogVideoManager::Play()
{
  CloseAll();

  KODI::VIDEO::GUILIB::CVideoPlayActionProcessor proc{m_selectedVideoAsset};
  proc.ProcessDefaultAction();
}

void CGUIDialogVideoManager::Remove()
{
  const VideoAssetType assetType = GetVideoAssetType();
  int titleMsgId;
  int textMsgId;

  switch (assetType)
  {
    case VideoAssetType::VERSION:
      titleMsgId = 40018;
      textMsgId = 40020;
      break;
    case VideoAssetType::EXTRA:
      titleMsgId = 40039;
      textMsgId = 40040;
      break;
    default:
      assert(false);
      CLog::LogF(LOGERROR, "Unknown asset type ({})", static_cast<int>(assetType));
      return;
  }

  // confirm the removal
  if (!m_selectedVideoAsset || !m_selectedVideoAsset->HasVideoInfoTag() ||
      !CGUIDialogYesNo::ShowAndGetInput(
          titleMsgId,
          StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(textMsgId),
              m_selectedVideoAsset->GetVideoInfoTag()->GetAssetInfo().GetTitle())))
  {
    return;
  }

  if (!m_database.RemoveVideoAsset(m_selectedVideoAsset->GetVideoInfoTag()->m_iDbId))
    return;

  m_hasUpdatedItems = true;

  // refresh data and controls
  Refresh();
  RefreshSelectedVideoAsset();
  UpdateControls();
}

void CGUIDialogVideoManager::Rename()
{
  const int idAsset{
      ChooseVideoAsset(m_videoAsset, GetVideoAssetType(), m_selectedVideoAsset->GetTitle())};
  if (idAsset != -1)
  {
    //! @todo db refactor: should not be version, but asset
    m_database.SetVideoVersion(m_selectedVideoAsset->GetVideoInfoTag()->m_iDbId, idAsset);
  }

  // refresh data and controls
  Refresh();
  UpdateControls();
}

void CGUIDialogVideoManager::ChooseArt()
{
  if (!CGUIDialogVideoInfo::ChooseAndManageVideoItemArtwork(m_selectedVideoAsset))
    return;

  m_hasUpdatedItems = true;

  // Sync the item art if the art was modified on the video asset the dialog was opened for
  if (m_videoAsset->HasVideoInfoTag() && m_selectedVideoAsset->HasVideoInfoTag())
  {
    const auto tag = m_videoAsset->GetVideoInfoTag();
    const auto selTag = m_selectedVideoAsset->GetVideoInfoTag();

    if (tag->GetAssetInfo().GetVersionId() >= 0
            ? tag->GetAssetInfo().GetVersionId() == selTag->GetAssetInfo().GetVersionId()
            : tag->m_iFileId > 0 && tag->m_iFileId == selTag->m_iFileId)
      m_videoAsset->SetArt(m_selectedVideoAsset->GetArt());
  }

  // refresh data and controls
  Refresh();
  UpdateControls();
}

void CGUIDialogVideoManager::SetSelectedVideoAsset(const std::shared_ptr<CFileItem>& asset)
{
  const int dbId{asset->GetVideoInfoTag()->m_iDbId};
  const auto it{std::find_if(m_videoAssetsList->cbegin(), m_videoAssetsList->cend(),
                             [dbId](const auto& entry)
                             { return entry->GetVideoInfoTag()->m_iDbId == dbId; })};
  if (it != m_videoAssetsList->cend())
    m_selectedVideoAsset = (*it);
  else
    CLog::LogF(LOGERROR, "Item to select not found in asset list!");

  UpdateControls();
}

int CGUIDialogVideoManager::ChooseVideoAsset(const std::shared_ptr<CFileItem>& item,
                                             VideoAssetType assetType,
                                             const std::string& defaultName)
{
  if (!item || !item->HasVideoInfoTag())
    return -1;

  const VideoDbContentType itemType{item->GetVideoContentType()};
  if (itemType != VideoDbContentType::MOVIES)
    return -1;

  int dialogHeadingMsgId{};
  int dialogButtonMsgId{};
  int dialogNewHeadingMsgId{};

  switch (assetType)
  {
    case VideoAssetType::VERSION:
      dialogHeadingMsgId = 40215;
      dialogButtonMsgId = 40216;
      dialogNewHeadingMsgId = 40217;
      break;
    case VideoAssetType::EXTRA:
      dialogHeadingMsgId = 40218;
      dialogButtonMsgId = 40219;
      dialogNewHeadingMsgId = 40220;
      break;
    default:
      CLog::LogF(LOGERROR, "Unknown asset type ({})", static_cast<int>(assetType));
      return -1;
  }

  CVideoDatabase videodb;
  if (!videodb.Open())
  {
    CLog::LogF(LOGERROR, "Failed to open video database!");
    return -1;
  }

  CGUIDialogSelect* dialog{CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
      WINDOW_DIALOG_SELECT)};
  if (!dialog)
  {
    CLog::LogF(LOGERROR, "Unable to get WINDOW_DIALOG_SELECT instance!");
    return -1;
  }

  //! @todo db refactor: should not be version, but asset
  CFileItemList list;
  videodb.GetVideoVersionTypes(itemType, assetType, list);
  const std::string origAssetTitle =
      item->HasVideoInfoTag() ? item->GetVideoInfoTag()->GetAssetInfo().GetTitle() : "";

  int assetId{-1};
  while (true)
  {
    std::string assetTitle;

    dialog->Reset();
    dialog->SetItems(list);
    if (!origAssetTitle.empty())
      dialog->SetSelected(origAssetTitle);
    dialog->SetHeading(dialogHeadingMsgId);
    dialog->EnableButton(true, dialogButtonMsgId);
    dialog->Open();

    if (dialog->IsButtonPressed())
    {
      // create a new asset
      assetTitle = defaultName;
      if (CGUIKeyboardFactory::ShowAndGetInput(
              assetTitle,
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                  dialogNewHeadingMsgId),
              false))
      {
        assetTitle = StringUtils::Trim(assetTitle);
        //! @todo db refactor: should not be version, but asset
        assetId = videodb.AddVideoVersionType(assetTitle, VideoAssetTypeOwner::USER, assetType);
      }
    }
    else if (dialog->IsConfirmed())
    {
      const std::shared_ptr<CFileItem> selectedItem{dialog->GetSelectedFileItem()};
      assetId = selectedItem->GetVideoInfoTag()->GetAssetInfo().GetId();
      assetTitle = selectedItem->GetVideoInfoTag()->GetAssetInfo().GetTitle();
    }
    else
      return -1;

    if (assetId < 0)
      return -1;

    // A movie may have several extras of a kind (eg. trailers)
    if (assetType == VideoAssetType::EXTRA)
      break;

    const int dbId{item->GetVideoInfoTag()->m_iDbId};

    //! @todo db refactor: should not be versions, but assets
    CFileItemList assets;
    videodb.GetVideoVersions(itemType, dbId, assets, assetType);

    // the selected video asset already exists
    if (std::ranges::any_of(assets, [assetId](const std::shared_ptr<CFileItem>& asset)
                            { return asset->GetVideoInfoTag()->m_iDbId == assetId; }))
    {
      CGUIDialogOK::ShowAndGetInput(
          CVariant{40005},
          StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(40007), assetTitle));
    }
    else
      break;
  }

  return assetId;
}

bool CGUIDialogVideoManager::ChoosePlaylist(const std::shared_ptr<CFileItem>& item,
                                            ReplaceExistingFile replaceExistingFile)
{
  // Open database
  if (!m_database.IsOpen() && !m_database.Open())
  {
    CLog::LogF(LOGERROR, "Failed to open video database!");
    return false;
  }

  // Select the playlist using the simple menu
  const std::string oldPath{item->GetDynPath()};

  CFileItem chosen{*item};
  if (!KODI::VIDEO::UTILS::ChooseDiscPlaylist(chosen))
    return false;

  const CFileItem& owner{item->GetVideoInfoTag()->GetMediaType() == KODI::MEDIA::TYPE::VIDEO_VERSION
                             ? *m_videoAsset
                             : *item};
  // Versions on one disc share its file, so the version tells whether the playlist is this one's
  const VideoAssetInfo existing{m_database.GetVideoVersionInfo(chosen.GetDynPath())};
  if (existing.m_idVersion >= 0 && existing.m_mediaType == KODI::MEDIA::TYPE::MOVIE &&
      existing.m_idMedia == owner.GetVideoInfoTag()->m_iDbId &&
      (replaceExistingFile == ReplaceExistingFile::NO ||
       existing.m_idVersion != item->GetVideoInfoTag()->GetAssetInfo().GetVersionId()))
  {
    CGUIDialogOK::ShowAndGetInput(
        CVariant{257}, CVariant{GetVideoAssetType() == VideoAssetType::EXTRA ? 40055 : 40047});
    return false;
  }

  // The list row is item itself, so it is put back on any exit that skips Refresh()
  const CFileItem original{*item};
  *item = chosen;

  // Chosen before the transaction below, whose lock would stop a new asset type being added
  int idVideoVersion{-1};
  if (replaceExistingFile == ReplaceExistingFile::NO)
  {
    // An extra is offered the name the disc gives its playlist
    idVideoVersion = ChooseVideoAsset(item, GetVideoAssetType(),
                                      GetVideoAssetType() == VideoAssetType::EXTRA
                                          ? item->GetVideoInfoTag()->GetAssetInfo().GetTitle()
                                          : "");
    if (idVideoVersion < 0)
    {
      *item = original;
      return false;
    }
  }

  // Add playlist file as bluray://
  bool videoDbSuccess{false};
  try
  {
    int idFile{-1};
    std::optional<std::pair<KODI::MEDIA::TYPE, int>> announce;
    m_database.BeginTransaction();
    if (replaceExistingFile == ReplaceExistingFile::YES)
    {
      idFile = KODI::VIDEO::UTILS::SaveDiscPlaylistToLibrary(
          *item, owner.GetVideoContentType(), owner.GetVideoInfoTag()->m_iDbId, m_database);
      videoDbSuccess = idFile > 0;
      if (videoDbSuccess)
      {
        // The resume point belongs to the playlist replaced
        if (const int idVersion{original.GetVideoInfoTag()->GetAssetInfo().GetVersionId()};
            idVersion >= 0)
          m_database.ClearBookMarksOfFile(idFile, CBookmark::RESUME, idVersion);
        // A version keeps its id (m_iDbId of a version item) when its file is replaced
        CVideoInfoTag* tag{item->GetVideoInfoTag()};
        const int oldFileId{tag->m_iFileId};
        tag->m_iFileId = idFile;
        KODI::VIDEO::UTILS::NotifyItemPathChanged(*item, oldPath, oldFileId);
        announce = {owner.GetVideoInfoTag()->GetMediaType(), owner.GetVideoInfoTag()->m_iDbId};
      }
    }
    else
    {
      // The playlist's file starts unplayed and unmeasured, whatever the chosen item shows
      CFileItem asset{*item};
      asset.GetVideoInfoTag()->SetPlayCount(0);
      asset.GetVideoInfoTag()->m_lastPlayed.Reset();
      asset.GetVideoInfoTag()->m_contentGeometry.Set({});
      if (!m_database.AddVideoAsset(item->GetVideoContentType(), owner.GetVideoInfoTag()->m_iDbId,
                                    idVideoVersion, GetVideoAssetType(), asset))
      {
        m_database.RollbackTransaction();
        *item = original;
        return false;
      }
      idFile = asset.GetVideoInfoTag()->m_iFileId;
      videoDbSuccess = true;
    }

    if (videoDbSuccess)
    {
      // Remove (Disc n) from title if we are now spanning discs or folders
      if (GetVideoAssetType() == VideoAssetType::VERSION &&
          !URIUtils::CompareDiscPaths(m_videoAsset->GetDynPath(), item->GetDynPath()))
        CGUIDialogVideoManagerVersions::RemovePartNumberFromTitle(
            m_videoAsset->GetVideoInfoTag()->m_iDbId, m_videoAsset->GetVideoContentType(),
            m_database);

      // New disc video version will not have any art so use the art from the disc. The playlist
      // path identifies the version: versions on one disc share its file
      int idVersion{m_database.GetVideoVersionIdByPath(item->GetDynPath())};
      if (idVersion < 0)
        idVersion = m_database.GetVideoVersionId(idFile, owner.GetVideoInfoTag()->m_iDbId,
                                                 KODI::MEDIA::TYPE::MOVIE);
      m_database.SetArtForItem(idVersion, KODI::MEDIA::TYPE::VIDEO_VERSION, item->GetArt());

      m_database.CommitTransaction();

      // Widgets reload on the announcement
      if (announce)
      {
        CUtil::DeleteVideoDatabaseDirectoryCache();
        CVideoDatabase::AnnounceUpdate(announce->first, announce->second);
      }
    }
    else
      m_database.RollbackTransaction();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Exception adding bluray playlist '{}'",
               CURL::GetRedacted(item->GetDynPath()));
    m_database.RollbackTransaction();
    *item = original;
    return false;
  }

  // refresh data and controls
  Refresh();
  UpdateControls();
  m_hasUpdatedItems = true;

  return videoDbSuccess;
}

void CGUIDialogVideoManager::AppendItemFolderToFileBrowserSources(
    std::vector<CMediaSource>& sources)
{
  const std::string itemDir{URIUtils::GetBasePath(m_videoAsset->GetDynPath())};
  if (!itemDir.empty() && XFILE::CDirectory::Exists(itemDir))
  {
    CMediaSource& itemSource = sources.emplace_back();
    itemSource.strName =
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36041); // * Item folder
    itemSource.strPath = itemDir;
  }
}

void CGUIDialogVideoManager::RefreshSelectedVideoAsset()
{
  if (!m_selectedVideoAsset || !m_selectedVideoAsset->HasVideoInfoTag() ||
      !m_videoAssetsList->Size())
  {
    m_selectedVideoAsset = std::make_shared<CFileItem>();
    return;
  }

  const int dbId{m_selectedVideoAsset->GetVideoInfoTag()->m_iDbId};
  const auto it{std::find_if(m_videoAssetsList->cbegin(), m_videoAssetsList->cend(),
                             [dbId](const auto& entry)
                             { return entry->GetVideoInfoTag()->m_iDbId == dbId; })};

  if (it == m_videoAssetsList->cend())
    m_selectedVideoAsset = m_videoAssetsList->Get(0);
}
