/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationPlayerCallback.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationStackHelper.h"
#include "cores/VideoPlayer/LiveGeometryMonitor.h"
#ifdef HAVE_LIBBLURAY
#include "filesystem/BlurayDirectory.h"
#endif
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoscopicsManager.h"
#include "interfaces/python/XBPython.h"
#include "jobs/JobManager.h"
#include "music/MusicFileItemClassify.h"
#include "network/NetworkFileItemClassify.h"
#include "profiles/ProfileManager.h"
#include "pvr/channels/PVRChannel.h"
#if defined(TARGET_SWITCH)
#include "pvr/epg/EpgInfoTag.h"
#endif
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingsComponent.h"
#include "storage/MediaManager.h"
#include "utils/ItemProperties.h"
#include "utils/SaveFileStateJob.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"
#include "video/VideoUtils.h"
#include "video/geometry/ContentGeometryRecord.h"

#include <chrono>
#include <memory>

#if defined(TARGET_SWITCH)
#include <switch.h>
#endif

using namespace KODI;
using namespace std::chrono_literals;

namespace
{
#if defined(TARGET_SWITCH)
/*! \brief Tell Horizon that media is playing, so it leaves the panel alone.
 *
 * Horizon runs its own inactivity timer and dims the screen unless the running
 * application declares that it is playing media. A controller was the only input
 * the console was counting, so the panel dimmed in the middle of a film once it
 * powered off. Auto sleep is disabled while playing for the same reason, and both
 * are cleared when playback ends, or the console never sleeps again.
 */
void SetSwitchMediaPlaybackState(bool playing)
{
  static bool s_playing{false};
  if (playing == s_playing)
    return;

  s_playing = playing;
  appletSetAutoSleepDisabled(playing);
  appletSetMediaPlaybackState(playing);
  CLog::Log(LOGDEBUG, "Switch: media playback {}", playing ? "on" : "off");
}
#endif
} // namespace

void CApplicationPlayerCallback::OnPlayBackEnded()
{
  CLog::LogF(LOGDEBUG, "call");

#if defined(TARGET_SWITCH)
  SetSwitchMediaPlaybackState(false);
#endif

  CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Clear();

  CGUIMessage msg(GUI_MSG_PLAYBACK_ENDED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

namespace KODI::APPLICATION
{
bool ShouldUpdateStreamDetails(const CFileItem& file)
{
  // If a title/playlist hasn't been selected for a bluray/dvds then the stream details may not be known
  const bool isDiscOrStream{VIDEO::IsBDFile(file) || VIDEO::IsDVDFile(file) || file.IsDiscImage() ||
                            URIUtils::IsBlurayMenuPath(file.GetDynPath()) ||
                            NETWORK::IsInternetStream(file)};

  // A library item from an add-on can't be probed when scanned, as its file is the add-on's url
  const bool isAddonLibraryItem{file.HasVideoInfoTag() && file.GetVideoInfoTag()->m_iDbId > 0 &&
                                URIUtils::IsPlugin(file.GetVideoInfoTag()->m_strFileNameAndPath)};

  // Stream details may be already set from a previous playback or nfo
  const bool hasNoStreamDetails{!file.HasVideoInfoTag() ||
                                !file.GetVideoInfoTag()->HasStreamDetails()};

  return hasNoStreamDetails && (isDiscOrStream || isAddonLibraryItem);
}
} // namespace KODI::APPLICATION

void CApplicationPlayerCallback::OnPlayBackStarted(const CFileItem& file)
{
  CLog::LogF(LOGDEBUG, "call");

#if defined(TARGET_SWITCH)
  // VIDEO::IsVideo() deliberately reports false for PVR items, but a live TV
  // channel or a TV guide item is a video as far as Horizon's dim timer is
  // concerned. Radio channels are excluded so audio playback does not pin the
  // panel on. Set the state in both directions: switching from a TV channel to
  // radio reuses the video player and only sends another playback-started.
  const auto channel = file.GetPVRChannelInfoTag();
  const auto epgTag = file.GetEPGInfoTag();
  const bool isVideo = VIDEO::IsVideo(file) || (channel != nullptr && !channel->IsRadio()) ||
                       (channel == nullptr && epgTag != nullptr && !epgTag->IsRadio());
  SetSwitchMediaPlaybackState(isVideo);
#endif

  std::shared_ptr<CFileItem> itemCurrentFile;

  // check if VideoPlayer should set file item stream details from its current streams
  if (APPLICATION::ShouldUpdateStreamDetails(file))
  {
    auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();
    appPlayer->SetUpdateStreamDetails();
  }

  auto& components = CServiceBroker::GetAppComponents();
  const auto stackHelper = components.GetComponent<CApplicationStackHelper>();

  if (stackHelper->IsPlayingStack())
  {
    if (const auto part{stackHelper->GetStack(file)}; part)
      itemCurrentFile = std::make_shared<CFileItem>(*part);
    else
    {
      CLog::LogF(LOGERROR, "Stack part {} not found in stack", file.GetPath());
      return;
    }
  }
  else
    itemCurrentFile = std::make_shared<CFileItem>(file);

  /* When playing video pause any low priority jobs, they will be unpaused  when playback stops.
   * This should speed up player startup for files on internet filesystems (eg. webdav) and
   * increase performance on low powered systems (Atom/ARM).
   */
  if (VIDEO::IsVideo(file) || file.IsGame())
  {
    CServiceBroker::GetJobManager()->PauseJobs();
  }

  stackHelper->OnPlayBackStarted();

  CGUIMessage msg(GUI_MSG_PLAYBACK_STARTED, 0, 0, 0, 0, itemCurrentFile);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

namespace
{
#ifdef HAVE_LIBBLURAY
void UpdateRemovableBlurayPath(CFileItem& fileItem, bool updateStreamDetails)
{
  if (fileItem.HasVideoInfoTag())
  {
    const std::string dynPath{fileItem.GetDynPath()};
    if (URIUtils::IsBlurayPath(dynPath))
    {
      const CURL fileUrl{dynPath};
      CURL url;
      if (fileItem.GetVideoInfoTag()->m_strFileNameAndPath.starts_with("bluray://removable"))
      {
        // Played through Disc node
        url.Parse(fileItem.GetVideoInfoTag()->m_strFileNameAndPath);
      }
      else
      {
#ifdef HAS_OPTICAL_DRIVE
        // Played through Video->Files or Movie/TV Shows etc..
        // GetDiskUniqueId() returns a bluray://... URL for physical Blu-ray media; it may return
        // an empty string (or a non-bluray URL) for other media / failure cases.
        url.Parse(CServiceBroker::GetMediaManager().GetDiskUniqueId(fileUrl.GetHostName()));
        if (!url.IsProtocol("bluray")) // Not a bluray (ie. a DVD or CD)
          url.Reset();
#endif
      }
      // Will be empty if not a physical/mounted disc (ie. a mounted ISO file)
      if (!url.Get().empty())
      {
        url.SetFileName(fileUrl.GetFileName());
        fileItem.SetPath(url.Get());
        fileItem.SetDynPath("");
#ifdef HAS_OPTICAL_DRIVE
        CServiceBroker::GetMediaManager().ResetBlurayPlaylistStatus();
#endif
      }

      // Get streamdetails from file
      if (updateStreamDetails)
      {
        XFILE::CBlurayDirectory dir;
        CFileItemList items;
        dir.GetDirectory(CURL(fileItem.GetDynPath()), items);
        if (items.Size() == 1 && items.Get(0)->HasVideoInfoTag())
        {
          fileItem.GetVideoInfoTag()->m_streamDetails =
              items.Get(0)->GetVideoInfoTag()->m_streamDetails;
        }
      }
    }
  }
}
#endif

bool WithinPercentOfEnd(const CBookmark& bookmark, float ignorePercentAtEnd)
{
  return ignorePercentAtEnd > 0.0f &&
         (bookmark.totalTimeInSeconds - bookmark.timeInSeconds) <
             (static_cast<double>(ignorePercentAtEnd) * bookmark.totalTimeInSeconds / 100.0);
}

void ConvertRelativeStackTimesToAbsolute(
    CBookmark& bookmark,
    const CFileItem& file,
    const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  // The bookmark from player is relative; needs to be corrected for absolute position within stack
  bookmark.timeInSeconds +=
      static_cast<double>(stackHelper->GetStackPartStartTime(file).count()) / 1000.0;
  bookmark.totalTimeInSeconds =
      static_cast<double>(stackHelper->GetStackTotalTime().count()) / 1000.0;
}
} // namespace

namespace KODI::APPLICATION
{
bool UpdateDiscStackBookmark(CBookmark& bookmark,
                             const CFileItem& file,
                             const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

  const bool currentPartFinished{
      !file.GetProperty(ITEM::PROPERTY::STOPPED_BEFORE_END).asBoolean(false)};
  const bool allStackPartsPlayed{stackHelper->IsPlayingLastStackPart()};
  const bool noMainTitle{file.GetProperty(ITEM::PROPERTY::NO_MAIN_TITLE).asBoolean(false)};

  bookmark.partNumber = stackHelper->GetStackPartNumber(file);
  stackHelper->SetCurrentPartFinished(currentPartFinished);
  if (currentPartFinished)
  {
    if (noMainTitle)
    {
      if (stackHelper->GetCurrentPartNumber() > 0)
      {
        // Not played main title of this part yet
        bookmark.timeInSeconds = bookmark.partNumber;
        bookmark.totalTimeInSeconds = stackHelper->GetTotalPartNumbers();
        bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", bookmark.partNumber);
      }
      else
      {
        // Not played anything yet
        bookmark.timeInSeconds = bookmark.totalTimeInSeconds = 0;
        return false;
      }
    }
    else
    {
      if (stackHelper->IsSeekingParts())
      {
        // Left for another part rather than ended, so keep the position in this one
        ConvertRelativeStackTimesToAbsolute(bookmark, file, stackHelper);
      }
      else if (allStackPartsPlayed)
      {
        // Finished entire stack
        bookmark.timeInSeconds = -1.0;
      }
      else
      {
        // Ended in menu (or non-main title) with part(s) still to play
        // Set the bookmark as a fraction
        // (eg. played parts 1 and 2 of 4 = 2/4 - so the progress will show as 50% in the library)
        bookmark.partNumber += 1;
        bookmark.timeInSeconds = bookmark.partNumber;
        bookmark.totalTimeInSeconds = stackHelper->GetTotalPartNumbers();
        bookmark.playerState = StringUtils::Format("<nextpart>{}</nextpart>", bookmark.partNumber);
      }
    }
  }
  else
  {
    // Not finished current part
    if (allStackPartsPlayed &&
        WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd))
      bookmark.timeInSeconds = -1.0;
    else if (stackHelper->GetCurrentPartNumber() == 0 &&
             bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart)
      bookmark.timeInSeconds = 0.0;
    else if (bookmark.partNumber > 0 && bookmark.partNumber >= stackHelper->GetKnownStackParts())
    {
      // Part played out of order has no start time in the stack, so keep the time relative to the
      // part with the player state needed to restore it. Resume from its start if barely played.
      if (bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart ||
          bookmark.playerState.empty())
      {
        bookmark.timeInSeconds = bookmark.partNumber;
        bookmark.totalTimeInSeconds = stackHelper->GetTotalPartNumbers();
        bookmark.playerState = VIDEO::UTILS::MakeNextPartPlayerState(bookmark.partNumber, "");
      }
      else
      {
        bookmark.playerState =
            VIDEO::UTILS::MakeNextPartPlayerState(bookmark.partNumber, bookmark.playerState);
      }
    }
    else
      ConvertRelativeStackTimesToAbsolute(bookmark, file, stackHelper);
  }
  return true;
}

bool IsPartlyTimedDiscStack(const CFileItem& file,
                            const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  // Disc stack parts are only timed once played in order, and the stack total time covers those
  return stackHelper->GetStack(file) != nullptr && stackHelper->WasPlayingDiscStack() &&
         stackHelper->GetKnownStackParts() < stackHelper->GetTotalPartNumbers();
}
} // namespace KODI::APPLICATION

namespace
{
bool IsFinished(double timeInSeconds, double totalTimeInSeconds)
{
  // If the total time is unknown then we can't determine if finished
  constexpr double FINISH_THRESHOLD{1.0}; // 1 second from end is considered finished
  return totalTimeInSeconds > 0.0 && (totalTimeInSeconds - timeInSeconds) <= FINISH_THRESHOLD;
}

void UpdateStackAndItem(const CFileItem& file,
                        CFileItem& fileItem,
                        CBookmark& bookmark,
                        const std::shared_ptr<CApplicationStackHelper>& stackHelper)
{
  // Get stack component (current fileItem refers to single part)
  if (const auto part{stackHelper->GetStack(file)}; part)
    fileItem = *part;
  else
  {
    CLog::LogF(LOGERROR, "Stack part {} not found in stack", file.GetPath());
    return;
  }

  if (stackHelper->WasPlayingDiscStack())
  {
    stackHelper->UpdateDiscStackAndTimes(file);

    if (file.GetProperty(ITEM::PROPERTY::UPDATE_STREAM_DETAILS).asBoolean(false))
    {
      fileItem.GetVideoInfoTag()->m_streamDetails =
          file.GetVideoInfoTag()->m_streamDetails; // Update streamdetails
    }

    const std::string oldStackPath{stackHelper->GetOldStackDynPath()};
    if (!oldStackPath.empty())
    {
      fileItem.SetProperty(ITEM::PROPERTY::NEW_STACK_PATH, true);
      fileItem.SetProperty("old_stack_path", oldStackPath);
    }

    // Also update video info tag with total time of the stack (as this is read for the library display)
    fileItem.GetVideoInfoTag()->m_streamDetails.SetVideoDuration(
        0, static_cast<int>(
               std::chrono::duration_cast<std::chrono::seconds>(stackHelper->GetStackTotalTime())
                   .count()));

    // Update bookmark
    if (!APPLICATION::UpdateDiscStackBookmark(bookmark, file, stackHelper))
      fileItem.GetVideoInfoTag()
          ->m_streamDetails.Reset(); // Don't save streamdetails as nothing played
  }
  else
  {
    stackHelper->SetCurrentPartFinished(
        IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds));

    ConvertRelativeStackTimesToAbsolute(bookmark, file, stackHelper);
  }
}

bool UpdatePlayCount(const CFileItem& fileItem, const CBookmark& bookmark, bool partlyTimedStack)
{
  if (bookmark.timeInSeconds < 0.0)
    return true; // Finished

  // Neither a next part bookmark's time nor a time in a partly timed stack is progress through
  // the whole stack
  if (partlyTimedStack || VIDEO::UTILS::GetNextPartFromBookmark(bookmark))
    return false;

  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  const float percent{static_cast<float>(bookmark.timeInSeconds / bookmark.totalTimeInSeconds) *
                      100.0f};

  if (MUSIC::IsAudio(fileItem) && advancedSettings->m_audioPlayCountMinimumPercent > 0 &&
      percent >= advancedSettings->m_audioPlayCountMinimumPercent)
    return true;

  if (VIDEO::IsVideo(fileItem) && advancedSettings->m_videoPlayCountMinimumPercent > 0 &&
      percent >= advancedSettings->m_videoPlayCountMinimumPercent)
    return true;

  return false;
}
} // namespace

void CApplicationPlayerCallback::OnPlayerCloseFile(const CFileItem& file,
                                                   const CBookmark& bookmarkParam)
{
  auto& components{CServiceBroker::GetAppComponents()};
  const auto stackHelper{components.GetComponent<CApplicationStackHelper>()};
  const auto advancedSettings{CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};

  CFileItem fileItem{file};
  CBookmark bookmark{bookmarkParam};

  // Make sure we don't reset existing bookmark etc. on eg. player start failure
  if (bookmark.timeInSeconds == 0.0)
    return;

  bool partlyTimedStack{false};

  if (VIDEO::IsVideo(fileItem))
  {
#ifdef HAVE_LIBBLURAY
    // Adjust paths of new fileItem for physical/removable blurays
    // DynPath contains the mpls (playlist) played
    // VideoInfoTag()->m_strFileNameAndPath contains the removable:// path (if played through Disc node)
    // otherwise if played through Video->Files we need to retrieve the removable:// path
    // We need to update DynPath with the removable:// path (for the database), keeping the playlist
    // Also flag if we need to update stream details from the played file
    UpdateRemovableBlurayPath(
        fileItem, file.GetProperty(ITEM::PROPERTY::UPDATE_STREAM_DETAILS).asBoolean(false));
#endif

    // Update the stack
    if (stackHelper->GetStack(file) != nullptr)
    {
      partlyTimedStack = APPLICATION::IsPartlyTimedDiscStack(file, stackHelper);
      UpdateStackAndItem(file, fileItem, bookmark, stackHelper);
    }

    // Time based checks don't apply once finished, or to a next part bookmark (counts parts
    // rather than seconds)
    if (bookmark.timeInSeconds >= 0.0 && !VIDEO::UTILS::GetNextPartFromBookmark(bookmark))
    {
      // The end of a partly timed stack isn't known
      if (!partlyTimedStack &&
          (WithinPercentOfEnd(bookmark, advancedSettings->m_videoIgnorePercentAtEnd) ||
           IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds)))
      {
        bookmark.timeInSeconds = -1.0; // Finished (bookmark cleared)
      }
      else if (bookmark.timeInSeconds < advancedSettings->m_videoIgnoreSecondsAtStart)
      {
        bookmark.timeInSeconds = 0.0; // Not played enough to bookmark (bookmark cleared)
      }
    }
  }
  else if (MUSIC::IsAudio(fileItem))
  {
    if (IsFinished(bookmark.timeInSeconds, bookmark.totalTimeInSeconds))
    {
      bookmark.timeInSeconds = -1.0; // Finished (bookmark cleared)
    }
  }

  if (CServiceBroker::GetSettingsComponent()
          ->GetProfileManager()
          ->GetCurrentProfile()
          .canWriteDatabases())
  {
    CSaveFileState::DoWork(fileItem, bookmark,
                           UpdatePlayCount(fileItem, bookmark, partlyTimedStack));

    if (VIDEO::IsVideo(fileItem))
      stackHelper->SetStackFileIds(fileItem.GetVideoInfoTag()->m_iFileId);
  }
}

void CApplicationPlayerCallback::OnPlayBackPaused()
{
#if defined(TARGET_SWITCH)
  // A paused video is not playing anything; let Horizon keep its normal timers.
  SetSwitchMediaPlaybackState(false);
#endif

#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackPaused();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_PAUSED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackResumed()
{
#if defined(TARGET_SWITCH)
  if (CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsPlayingVideo())
    SetSwitchMediaPlaybackState(true);
#endif

#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackResumed();
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_RESUMED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackStopped()
{
  CLog::LogF(LOGDEBUG, "call");

#if defined(TARGET_SWITCH)
  SetSwitchMediaPlaybackState(false);
#endif

  CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Clear();

  CGUIMessage msg(GUI_MSG_PLAYBACK_STOPPED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackError()
{
  //@todo Playlists can be continued by calling OnPlaybackEnded instead
  // open error dialog
  CGUIMessage msg(GUI_MSG_PLAYBACK_ERROR, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  OnPlayBackStopped();
}

void CApplicationPlayerCallback::OnQueueNextItem()
{
  CLog::LogF(LOGDEBUG, "call");

  // informs python script currently running that we are requesting the next track
  // (does nothing if python is not loaded)
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnQueueNextItem(); // currently unimplemented
#endif

  CGUIMessage msg(GUI_MSG_QUEUE_NEXT_ITEM, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackSeek(int64_t iTime, int64_t seekOffset)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSeek(static_cast<int>(iTime),
                                               static_cast<int>(seekOffset));
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_SEEKED, 0, 0, iTime, seekOffset);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnPlayBackSeekChapter(int iChapter)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSeekChapter(iChapter);
#endif
}

void CApplicationPlayerCallback::OnPlayBackSpeedChanged(int iSpeed)
{
#ifdef HAS_PYTHON
  CServiceBroker::GetXBPython().OnPlayBackSpeedChanged(iSpeed);
#endif

  CGUIMessage msg(GUI_MSG_PLAYBACK_SPEED_CHANGED, 0, 0, iSpeed);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnAVChange()
{
  CLog::LogF(LOGDEBUG, "call");

  CServiceBroker::GetGUI()->GetStereoscopicsManager().OnStreamChange();

  CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Refresh();

  CGUIMessage msg(GUI_MSG_PLAYBACK_AVCHANGE, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnAVStarted(const CFileItem& file)
{
  CLog::LogF(LOGDEBUG, "call");

  CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Refresh();

  CGUIMessage msg(GUI_MSG_PLAYBACK_AVSTARTED, 0, 0);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CApplicationPlayerCallback::OnContentGeometryChanged(const LiveGeometryUpdate& update)
{
  const auto geometry =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>();
  if (update.clear)
    geometry->ClearLive();
  else
    geometry->SetLive(update.rect, update.varies, update.frameCorrection, update.pixelRatio);
}

void CApplicationPlayerCallback::RequestVideoSettings(const CFileItem& fileItem)
{
  CVideoDatabase dbs;
  if (dbs.Open())
  {
    CLog::Log(LOGDEBUG, "Loading settings for {}", CURL::GetRedacted(fileItem.GetPath()));

    // Load stored settings if they exist, otherwise use default
    CVideoSettings vs;
    if (!dbs.GetVideoSettings(fileItem, vs))
      vs = CMediaSettings::GetInstance().GetDefaultVideoSettings();

    auto& components = CServiceBroker::GetAppComponents();
    const auto appPlayer = components.GetComponent<CApplicationPlayer>();
    appPlayer->SetVideoSettings(vs);

    const VIDEO::GEOMETRY::ContentGeometryLookup cached{
        dbs.GetContentGeometryOfFile(dbs.GetFileId(fileItem), fileItem.GetDynPath())};

    components.GetComponent<CApplicationContentGeometry>()->SetFileInputs(cached);

    dbs.Close();
  }
}

void CApplicationPlayerCallback::StoreVideoSettings(const CFileItem& fileItem,
                                                    const CVideoSettings& vs)
{
  if (vs != CMediaSettings::GetInstance().GetDefaultVideoSettings())
  {
    VIDEO::LIBRARY::SetVideoSettings(fileItem, vs);
  }
  else
  {
    VIDEO::LIBRARY::EraseVideoSettings(fileItem);
  }
}
