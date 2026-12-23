/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDInputStream.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationStackHelper.h"
#include "cores/VideoPlayer/Interface/InputStreamConstants.h"
#include "media/MediaType.h"
#include "utils/ItemProperties.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <ranges>
#include <string>
#include <vector>

using namespace std::chrono_literals;

CDVDInputStream::CDVDInputStream(DVDStreamType streamType, const CFileItem& fileitem)
{
  m_streamType = streamType;
  m_contentLookup = true;
  m_realtime = fileitem.GetProperty(STREAM_PROPERTY_ISREALTIMESTREAM).asBoolean(false);
  m_realtimeAudioPassthrough =
      fileitem.GetProperty(STREAM_PROPERTY_REALTIMEAUDIOPASSTHROUGH).asString() == "true";
  m_item = fileitem;
}

CDVDInputStream::~CDVDInputStream() = default;

bool CDVDInputStream::Open()
{
  m_content = m_item.GetMimeType();
  m_contentLookup = m_item.ContentLookup();
  return true;
}

void CDVDInputStream::Close()
{

}

std::string CDVDInputStream::GetFileName()
{
  CURL url(m_item.GetDynPath());

  url.SetProtocolOptions("");
  return url.Get();
}

CURL CDVDInputStream::GetURL()
{
  return m_item.GetDynURL();
}

void CDVDInputStream::SavePlaylistDetails(std::vector<PlaylistInformation>& playedPlaylists,
                                          std::chrono::steady_clock::time_point startTime,
                                          const PlaylistInformation& currentPlaylistInformation)
{
  // Details for this playlist/title
  const std::chrono::steady_clock::time_point timeNow{std::chrono::steady_clock::now()};
  const auto watchedTime{
      std::chrono::duration_cast<std::chrono::milliseconds>(timeNow - startTime)};

  // See if updating last playlist entry
  if (!playedPlaylists.empty() &&
      playedPlaylists.back().playlist == currentPlaylistInformation.playlist)
  {
    // Update last playlist entry
    auto& lastPlaylist = playedPlaylists.back();

    // DVD menus are all title 0 and a title's program chains can differ in length
    lastPlaylist.duration = std::max(lastPlaylist.duration, currentPlaylistInformation.duration);

    lastPlaylist.watchedTime += watchedTime;
    lastPlaylist.details = currentPlaylistInformation.details;
    CLog::LogFC(LOGDEBUG, LOGBLURAY, "Updated playlist/title {} - watched time {} seconds",
                currentPlaylistInformation.playlist, lastPlaylist.watchedTime.count() / 1000);
  }
  else
  {
    // Update previous playlist with watched time
    if (!playedPlaylists.empty())
    {
      auto& lastPlaylist = playedPlaylists.back();
      lastPlaylist.watchedTime += watchedTime;
      CLog::LogFC(LOGDEBUG, LOGBLURAY, "Updated playlist/title {} - watched time {} seconds",
                  lastPlaylist.playlist, lastPlaylist.watchedTime.count() / 1000);
    }
    // New playlist
    playedPlaylists.emplace_back(currentPlaylistInformation);
    CLog::LogFC(LOGDEBUG, LOGBLURAY,
                "Playing playlist/title {} - menu {}, duration {} seconds, watched time {} seconds",
                currentPlaylistInformation.playlist, currentPlaylistInformation.inMenu,
                currentPlaylistInformation.duration.count() / 1000,
                currentPlaylistInformation.watchedTime.count() / 1000);
  }
}

namespace
{
void ProcessMenuPlaylists(std::vector<CDVDInputStream::PlaylistInformation>& playedPlaylists,
                          bool& mainTitlePlayed)
{
  // With BD-J discs often everything played through the menu is indistinguishable from the menu itself
  // So all playlists could be tagged as inMenu or there may be some pre-menu playlists that aren't
  mainTitlePlayed = true;
  const auto& it{
      std::ranges::find(playedPlaylists, true, &CDVDInputStream::PlaylistInformation::inMenu)};
  if (it != playedPlaylists.end())
  {
    // At least one playlist is menu
    // Now see if any non-menu playlists after first menu playlist
    const auto& it2{std::ranges::find(std::next(it), playedPlaylists.end(), false,
                                      &CDVDInputStream::PlaylistInformation::inMenu)};

    // If at least one playlist after first menu is not a menu then the main title will not be tagged as a menu
    if (it2 != playedPlaylists.end())
    {
      // Remove all non-menu playlists (if any) before the first menu playlist
      if (it != playedPlaylists.begin())
        playedPlaylists.erase(playedPlaylists.begin(), it);

      // Now remove all menu playlists, as the main item will not be tagged as menu
      std::erase_if(playedPlaylists,
                    [](const CDVDInputStream::PlaylistInformation& p) { return p.inMenu; });
    }
    else
    {
      // Last playlist is a menu - see if it occurs more than once
      // (ie. menu -> main item -> back to menu -> stopped)
      // If so, remove that playlist
      const int playlist{playedPlaylists.back().playlist};
      const auto match{[playlist](const CDVDInputStream::PlaylistInformation& p)
                       { return p.playlist == playlist; }};
      if (std::ranges::count_if(playedPlaylists, match) > 1)
        std::erase_if(playedPlaylists, match); // Remove all matching menu playlists
      else
      {
        // If the last playlist a menu, and it's the only menu then assume main title not played
        if (std::next(it) == playedPlaylists.end() &&
            std::ranges::count(playedPlaylists, true,
                               &CDVDInputStream::PlaylistInformation::inMenu) == 1)
          mainTitlePlayed = false;
      }
    }
  }
}
} // namespace

bool CDVDInputStream::IsItemsOwnTitle(const CFileItem& item)
{
  const std::string path{item.GetDynPath()};
  const bool isMovie{item.HasVideoInfoTag() &&
                     item.GetVideoInfoTag()->GetMediaType() == KODI::MEDIA::TYPE::MOVIE};
  return !isMovie && item.GetProperty(KODI::ITEM::PROPERTY::UNRESOLVED_PATH).asString(path) == path;
}

CDVDInputStream::UpdateState CDVDInputStream::UpdateItemFromPlaylistDetails(
    DVDStreamType type,
    std::vector<PlaylistInformation>& playedPlaylists,
    CFileItem& item,
    double time,
    bool& closed,
    std::chrono::milliseconds minDuration)
{
  using enum UpdateState;
  if (playedPlaylists.empty())
  {
    CLog::LogF(LOGDEBUG, "Played playlists list is empty");
    return NOT_PLAYED;
  }

  // List playlists
  for (const auto& playlist : playedPlaylists)
    CLog::LogF(LOGDEBUG,
               "Playlist/title {} - menu {}, duration {} seconds, watched time {} seconds",
               playlist.playlist, playlist.inMenu, playlist.duration.count() / 1000,
               playlist.watchedTime.count() / 1000);

  // Save position of last playlist/title watched
  playedPlaylists.back().position = std::chrono::milliseconds(static_cast<int64_t>(time));

  // Process menu playlists
  bool mainTitlePlayed;
  ProcessMenuPlaylists(playedPlaylists, mainTitlePlayed);

  // Decide if main title ever played
  if (mainTitlePlayed)
  {
    mainTitlePlayed = [&playedPlaylists, minDuration]
    {
      if (playedPlaylists.empty())
        return false; // No playlists played
      if (std::ranges::none_of(playedPlaylists, [minDuration](const PlaylistInformation& p)
                               { return p.duration > minDuration; }))
        return false; // No playlists with sufficient duration
      return true;
    }();
  }

  if (!mainTitlePlayed)
  {
    if (item.HasVideoInfoTag())
      item.GetVideoInfoTag()->m_streamDetails.Reset();
    item.SetDynPath("");
    // Not continuing to play if in stack
    item.SetProperty(KODI::ITEM::PROPERTY::NO_MAIN_TITLE, true);
    CLog::LogF(LOGDEBUG, "No main title playlist played");
    return NOT_PLAYED;
  }

  // Find the playlist that was played the longest (of those that remain)
  auto filteredPlaylists{playedPlaylists |
                         std::views::filter([minDuration](const PlaylistInformation& p)
                                            { return p.duration > minDuration; })};

  if (std::ranges::empty(filteredPlaylists))
  {
    CLog::LogF(LOGDEBUG, "Filtered played playlists list is empty");
    return NOT_PLAYED;
  }

  const auto& it3{std::ranges::max_element(filteredPlaylists, std::less<>{},
                                           &PlaylistInformation::watchedTime)};

  // Consider if watched main playlist completely
  const int count{
      static_cast<int>(std::ranges::count_if(playedPlaylists, [&it3](const PlaylistInformation& p)
                                             { return p.playlist == it3->playlist; }))};
  constexpr std::chrono::seconds CLOSE_TO_END{5s};
  const bool stoppedBeforeEnd{
      [&]
      {
        const auto& endPlaylist{playedPlaylists.back()};
        if (count > 1)
          return false; // If watched main playlist more than once then assume finished (as some discs repeat automatically)
        if (endPlaylist.playlist != it3->playlist)
          return false; // If the main playlist is not the last playlist watched then assume main playlist watched completely
        // Five seconds can be much of a short playlist, so a stop has to be closer to its end
        const std::chrono::milliseconds closeToEnd{
            closed ? std::min<std::chrono::milliseconds>(CLOSE_TO_END, endPlaylist.duration / 10)
                   : CLOSE_TO_END};
        if (endPlaylist.position == 0ms || endPlaylist.duration - endPlaylist.position < closeToEnd)
          return false; // If within 5 seconds of the end then assume watched (as sometimes slight mismatch between time and total time
        return true;
      }()};

  if (stoppedBeforeEnd)
    item.SetProperty(KODI::ITEM::PROPERTY::STOPPED_BEFORE_END, true);
  else
    closed = false; // Feed back to VideoPlayer

  const int playlist{it3->playlist};
  item.SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);
  CLog::LogF(LOGDEBUG, "Main playlist {}", playlist);

  if (type == DVDSTREAM_TYPE_DVD)
  {
    // Update streamdetails for DVD titles (bluray handled when playlist selected)
    if (item.GetProperty(KODI::ITEM::PROPERTY::UPDATE_STREAM_DETAILS).asBoolean(false) &&
        item.HasVideoInfoTag())
      item.GetVideoInfoTag()->m_streamDetails = it3->details;

    // Convert a dvd:// path of the disc's menu to one with the title. A disc opened by its file is
    // saved as that.
    if (const std::string path{item.GetDynPath()}; URIUtils::IsDiscUrl(path))
      item.SetDynPath(URIUtils::GetDiscTitlePath(path, playlist));
  }
  else if (type == DVDSTREAM_TYPE_BLURAY)
  {
    // Convert dynpath to a bluray:// path with playlist, unless it is that of a playlist already
    const std::string path{item.GetDynPath()};
    if (!URIUtils::HasExtension(path, ".mpls"))
      item.SetDynPath(URIUtils::GetBlurayPlaylistPath(path, playlist));
  }

  return stoppedBeforeEnd ? NONE : FINISHED;
}

void CDVDInputStream::UpdateStackItem(CFileItem& item, std::chrono::milliseconds length)
{
  auto& components{CServiceBroker::GetAppComponents()};
  const auto& stackHelper{components.GetComponent<CApplicationStackHelper>()};
  // Stack times are built up in part order, so a part played out of order is not added
  if (stackHelper->GetStack(item) != nullptr &&
      stackHelper->GetStackPartNumber(item) == stackHelper->GetKnownStackParts())
  {
    stackHelper->IncreaseKnownStackParts();
    CLog::LogF(LOGDEBUG, "Playing new stack part");

    // Dynamically update stack for a disc's playlist or title
    if (URIUtils::IsDiscUrl(item.GetDynPath()))
    {
      std::chrono::milliseconds time{stackHelper->GetStackTotalTime()};
      stackHelper->SetStackTotalTime(time + length);
      stackHelper->SetStackPartStartTime(item, time);
      stackHelper->SetStackPartOffsets(item, time, time + length);
      CLog::LogF(LOGDEBUG, "Updated stack times");

      const std::chrono::milliseconds end{time.count() + length.count()};
      item.SetStartOffset(time.count());
      item.SetEndOffset(end.count());

      const int part{stackHelper->GetCurrentPartNumber()};
      item.SetStartPartNumber(part);
      CLog::LogF(LOGDEBUG, "Playing part {} - absolute stack offsets {}ms - {}ms", part,
                 time.count(), end.count());

      // Update streamdetails in stack part if they aren't updated from the stream in VideoPlayer (ie. already in item)
      if (!item.GetProperty(KODI::ITEM::PROPERTY::UPDATE_STREAM_DETAILS).asBoolean(false))
        stackHelper->SetStackPartStreamDetails(item);

      stackHelper->SetStackPartPath(item);
    }
  }
}

bool CDVDInputStream::IsStreaming() const
{
  return m_streamType == DVDSTREAM_TYPE_ADDON || m_streamType == DVDSTREAM_TYPE_FFMPEG;
}
