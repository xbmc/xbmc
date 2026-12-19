/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SaveFileStateJob.h"

#include "FileItem.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "URIUtils.h"
#include "URL.h"
#include "Util.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "interfaces/AnnouncementManager.h"
#include "log.h"
#include "music/MusicDatabase.h"
#include "music/MusicFileItemClassify.h"
#include "music/tags/MusicInfoTag.h"
#include "network/upnp/UPnP.h"
#include "utils/Variant.h"
#include "video/Bookmark.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"

using namespace KODI;
using namespace KODI::VIDEO;

std::string CSaveFileState::ProgressTrackingFileOf(const CFileItem& item)
{
  // A disc in a drive is known by its label and serial, which playback reads its state back by
  if (item.HasVideoInfoTag() &&
      item.GetVideoInfoTag()->m_strFileNameAndPath.starts_with("removable://"))
    return item.GetVideoInfoTag()->m_strFileNameAndPath;

  std::string progressTrackingFile = item.GetPath();
  if (CUtil::UseDynPathForAddOrUpdate(item))
  {
    progressTrackingFile = item.GetDynPath();
  }
  else if (item.HasVideoInfoTag() && IsVideoDb(item))
  {
    progressTrackingFile =
        item.GetVideoInfoTag()
            ->m_strFileNameAndPath; // we need the file url of the video db item to create the bookmark
  }
  else if (item.HasProperty("original_listitem_url"))
  {
    // only use original_listitem_url for Python, UPnP and Bluray sources
    std::string original = item.GetProperty("original_listitem_url").asString();
    if (URIUtils::IsPlugin(original) || URIUtils::IsUPnP(original) ||
        URIUtils::IsBlurayPath(item.GetPath()))
      progressTrackingFile = original;
  }
  return progressTrackingFile;
}

void CSaveFileState::DoWork(CFileItem& item, CBookmark& bookmark, bool updatePlayCount)
{
  const std::string progressTrackingFile{ProgressTrackingFileOf(item)};
  if (!progressTrackingFile.empty())
  {
#ifdef HAS_UPNP
    // checks if UPnP server of this file is available and supports updating
    if (URIUtils::IsUPnP(progressTrackingFile)
        && UPNP::CUPnP::SaveFileState(item, bookmark, updatePlayCount))
    {
      if (auto* gui = CServiceBroker::GetGUI())
      {
        CFileItem updatedItem(item);
        if (updatedItem.HasVideoInfoTag())
          updatedItem.GetVideoInfoTag()->SetResumePoint(bookmark);
        if (updatedItem.HasProperty("original_listitem_url"))
          updatedItem.SetPath(updatedItem.GetProperty("original_listitem_url").asString());
        else
          updatedItem.SetPath(
              progressTrackingFile); // fallback to progressTrackingFile which should be the upnp path

        CGUIMessage message(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_ITEM, 0,
                            std::make_shared<CFileItem>(updatedItem));
        gui->GetWindowManager().SendThreadMessage(message);
      }
      return;
    }
#endif
    if (IsVideo(item))
    {
      std::string redactPath = CURL::GetRedacted(progressTrackingFile);
      CLog::Log(LOGDEBUG, "{} - Saving file state for video item {}", __FUNCTION__, redactPath);

      CVideoDatabase videodatabase;
      if (!videodatabase.Open())
      {
        CLog::Log(LOGWARNING, "{} - Unable to open video database. Can not save file state!",
                  __FUNCTION__);
      }
      else
      {
        if (URIUtils::IsPlugin(progressTrackingFile) && !(item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId >= 0))
        {
          // FileItem from plugin can lack information, make sure all needed fields are set
          CVideoInfoTag *tag = item.GetVideoInfoTag();
          CStreamDetails streams = tag->m_streamDetails;
          if (videodatabase.LoadVideoInfo(progressTrackingFile, *tag))
          {
            item.SetPath(progressTrackingFile);
            item.ClearProperty("original_listitem_url");
            tag->m_streamDetails = streams;
          }
        }

        // See if idFile of library item needs updating
        const CVideoInfoTag* tag{item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr};

        const bool updateNeeded{
            [&item, &tag]
            {
              if (!tag || tag->m_iFileId < 0)
                return false; // No tag or file to update
              if (tag->m_iDbId < 0 && item.GetVideoContentType() != VideoDbContentType::UNKNOWN)
                return false; // No video db item to update
              if (URIUtils::IsBlurayPath(item.GetDynPath()) &&
                  !URIUtils::IsStack(tag->m_strFileNameAndPath) &&
                  tag->m_strFileNameAndPath != item.GetDynPath())
                return true; // Bluray path to update
              if (item.GetProperty("new_playlist_path").asBoolean(false))
                return true; // Bluray playlist chosen by the user, or main title of a disc
              if (item.GetProperty("new_stack_path").asBoolean(false))
                return true; // Stack path to update
              return false;
            }()};

        // A disc's play count stays on the drive's file, which SetPlayCount writes, not on its id
        const bool discInDrive{progressTrackingFile.starts_with("removable://")};

        bool updateListing = false;
        // Whether a resume point was written, so that the item can move to the file below
        bool resumePointWritten{true};
        // No resume & watched status for livetv
        if (!item.IsLiveTV())
        {
          if (updatePlayCount)
          {
            // no watched for not yet finished pvr recordings
            if (!item.IsInProgressPVRRecording())
            {
              CLog::Log(LOGDEBUG, "{} - Marking video item {} as watched", __FUNCTION__,
                        redactPath);

              // consider this item as played
              videodatabase.BeginTransaction();
              const CDateTime newLastPlayed =
                  discInDrive ? videodatabase.IncrementPlayCount(CFileItem{item.GetPath(), false})
                              : videodatabase.IncrementPlayCount(item);
              if (newLastPlayed.IsValid())
                videodatabase.CommitTransaction();
              else
                videodatabase.RollbackTransaction();

              item.SetOverlayImage(CGUIListItem::ICON_OVERLAY_WATCHED);
              updateListing = true;

              if (item.HasVideoInfoTag())
              {
                if (item.GetVideoInfoTag()->IncrementPlayCount())
                  item.SetProperty("playcount_incremented", CVariant{true});

                if (newLastPlayed.IsValid())
                  item.GetVideoInfoTag()->m_lastPlayed = newLastPlayed;

                CVariant data;
                data["id"] = item.GetVideoInfoTag()->m_iDbId;
                data["type"] = item.GetVideoInfoTag()->m_type;
                CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::VideoLibrary,
                                                                   "OnUpdate", data);
              }
            }
          }
          else
          {
            videodatabase.BeginTransaction();
            const CDateTime newLastPlayed =
                discInDrive ? videodatabase.UpdateLastPlayed(CFileItem{item.GetPath(), false})
                            : videodatabase.UpdateLastPlayed(item);
            if (newLastPlayed.IsValid())
              videodatabase.CommitTransaction();
            else
              videodatabase.RollbackTransaction();

            if (item.HasVideoInfoTag() && newLastPlayed.IsValid())
              item.GetVideoInfoTag()->m_lastPlayed = newLastPlayed;
          }

          // The item's resume point is that of the file it was played from. A file it moves to
          // below has none of its own yet, and the old file may be deleted with its resume point.
          if (!item.HasVideoInfoTag() || updateNeeded ||
              item.GetVideoInfoTag()->GetResumePoint().timeInSeconds != bookmark.timeInSeconds)
          {
            videodatabase.BeginTransaction();
            bool success{true};
            if (bookmark.timeInSeconds <= 0.0)
              success = videodatabase.ClearBookMarksOfFile(progressTrackingFile, CBookmark::RESUME);
            else
            {
              success = videodatabase.AddBookMarkToFile(progressTrackingFile, bookmark,
                                                        CBookmark::RESUME);
              resumePointWritten = success;
            }
            if (success)
              videodatabase.CommitTransaction();
            else
              videodatabase.RollbackTransaction();

            if (item.HasVideoInfoTag() && success)
              item.GetVideoInfoTag()->SetResumePoint(bookmark);

            // UPnP announce resume point changes to clients
            // however not if playcount is modified as that already announces
            if (item.HasVideoInfoTag() && !updatePlayCount)
            {
              CVariant data;
              data["id"] = item.GetVideoInfoTag()->m_iDbId;
              data["type"] = item.GetVideoInfoTag()->m_type;
              CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::VideoLibrary,
                                                                 "OnUpdate", data);
            }

            updateListing = true;
          }
        }

        if (item.HasVideoInfoTag() && item.GetVideoInfoTag()->HasStreamDetails() &&
            !item.IsLiveTV())
        {
          CFileItem dbItem(item);

          // Check whether the item's db streamdetails need updating
          if (!videodatabase.GetStreamDetails(dbItem) ||
              (dbItem.GetVideoInfoTag()->m_streamDetails !=
                   item.GetVideoInfoTag()->m_streamDetails &&
               dbItem.GetVideoInfoTag()->m_streamDetails.ShouldUpdateWithNewDetails(
                   item.GetVideoInfoTag()->m_streamDetails)))
          {
            videodatabase.BeginTransaction();

            if (videodatabase.SetStreamDetailsForFile(item.GetVideoInfoTag()->m_streamDetails,
                                                      progressTrackingFile))
            {
              videodatabase.CommitTransaction();
              updateListing = true;
            }
            else
            {
              videodatabase.RollbackTransaction();
            }
          }
        }

        int replacedFileId{-1};
        if (updateNeeded && !resumePointWritten)
        {
          // Moving could delete the old file, and with it the only resume point left
          CLog::LogF(LOGWARNING,
                     "{} {} stays on file {}, as its resume point could not be saved to {}",
                     tag->m_type, tag->m_iDbId, tag->m_iFileId, redactPath);
        }
        else if (updateNeeded)
        {
          videodatabase.BeginTransaction();
          // tag->m_iFileId contains the idFile originally played and may be different to the idFile
          // in the movie table entry if it's a non-default video version
          const int oldFileId{tag->m_iFileId};
          const int newFileId{videodatabase.SetFileForMedia(
              progressTrackingFile, item.GetVideoContentType(), tag->m_iDbId,
              CVideoDatabase::FileRecord{.m_idFile = oldFileId,
                                         .m_playCount = tag->GetPlayCount(),
                                         .m_lastPlayed = tag->m_lastPlayed,
                                         .m_dateAdded = tag->m_dateAdded})};
          if (newFileId > 0)
          {
            videodatabase.CommitTransaction();
            item.GetVideoInfoTag()->m_iFileId = newFileId;
            if (newFileId != oldFileId)
            {
              CLog::LogF(LOGDEBUG, "{} {} now uses file {} ({}) instead of file {}", tag->m_type,
                         tag->m_iDbId, newFileId, redactPath, oldFileId);
              replacedFileId = oldFileId;
              updateListing = true;
            }
          }
          else
            videodatabase.RollbackTransaction();
        }

        if (updateListing)
        {
          CUtil::DeleteVideoDatabaseDirectoryCache();
          CFileItemPtr msgItem(new CFileItem(item));
          if (item.HasProperty("original_listitem_url"))
            msgItem->SetPath(item.GetProperty("original_listitem_url").asString());
          if (replacedFileId > 0)
            msgItem->SetProperty("replaced_file_id", replacedFileId);

          int64_t updateFlags = 0;
          if (item.IsStrm() && !item.IsPlugin() && item.GetDynPath() != item.GetPath())
          {
            // Prevent replacing the library title with the remote resource name.
            updateFlags |= GUI_MSG_FLAG_KEEP_CURRENT_LABELS;
          }
          CGUIMessage message(GUI_MSG_NOTIFY_ALL,
                              CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow(), 0,
                              GUI_MSG_UPDATE_ITEM, updateFlags, msgItem);
          CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(message);

          // Widgets reload on the announcement, which must follow the file change
          if (replacedFileId > 0)
            CVideoDatabase::AnnounceUpdate(tag->m_type, tag->m_iDbId);
        }

        CLog::LogF(LOGDEBUG, "Finished saving file state for video item {} (listing update {})",
                   redactPath, updateListing ? "sent" : "not needed");

        videodatabase.Close();
      }
    }

    if (MUSIC::IsAudio(item))
    {
      std::string redactPath = CURL::GetRedacted(progressTrackingFile);
      CLog::Log(LOGDEBUG, "{} - Saving file state for audio item {}", __FUNCTION__, redactPath);

      CMusicDatabase musicdatabase;
      if (!musicdatabase.Open())
      {
        CLog::LogF(LOGWARNING, "Unable to open music database. Can not save file state!");
      }
      else
      {
        bool updated{false};
        if (updatePlayCount)
        {
          // consider this item as played
          CLog::LogF(LOGDEBUG, "Marking audio item {} as listened", redactPath);
          musicdatabase.IncrementPlayCount(item);
          updated = true;
        }

        if (MUSIC::IsAudioBook(item) && item.GetEndOffset() > 0) // Audio file with chapters
        {
          int bookmarkMs;
          if (bookmark.timeInSeconds > 0.0)
            bookmarkMs = static_cast<int>(item.GetStartOffset() +
                                          CUtil::ConvertSecsToMilliSecs(bookmark.timeInSeconds));
          else
            bookmarkMs = 0; // bookmarkMs of <= 0 clears the bookmark

          CLog::LogF(LOGDEBUG, "Setting resume point at {} for audio item {}", bookmarkMs,
                     redactPath);
          musicdatabase.SetResumeBookmarkForAudioBook(item, bookmarkMs);
          updated = true;
        }

        musicdatabase.Close();

        // UPnP announce resume point changes to clients
        // however not if playcount is modified as that already announces
        if (updated && MUSIC::IsMusicDb(item))
        {
          CVariant data;
          data["id"] = item.GetMusicInfoTag()->GetDatabaseId();
          data["type"] = item.GetMusicInfoTag()->GetType();
          CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::AudioLibrary, "OnUpdate",
                                                             data);
        }
      }
    }
  }
}
