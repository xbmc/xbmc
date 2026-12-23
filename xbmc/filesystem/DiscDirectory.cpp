/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscDirectory.h"

#include "DiscCache.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "filesystem/DirectoryFactory.h"
#include "language/LanguageTag.h"
#include "utils/EpisodeUtils.h"
#include "utils/ItemProperties.h"
#include "utils/RegExp.h"
#include "utils/StreamDetails.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>

using namespace std::chrono_literals;

namespace XFILE
{
namespace
{
// Average number of times a playlist's clips must be played for it to be considered a loop
// rather than a movie that revisits a clip
constexpr size_t MIN_LOOPED_CLIP_PLAYS{3};

void AddOptionsAndSortMethods(const CURL& url,
                              CFileItemList& items,
                              CDiscDirectoryHelper::AllTitles allTitlesType,
                              bool menuSupport)
{
  // Add all titles and menu options
  std::string file{url.GetFileName()};
  URIUtils::RemoveSlashAtEnd(file);
  CDiscDirectoryHelper::AddRootOptions(
      url, items, allTitlesType,
      (!StringUtils::EndsWith(file, "/all") ? AddMenuAndAllTitlesOptions::ADD_ALL_TITLES
                                            : AddMenuAndAllTitlesOptions::NONE) |
          (menuSupport ? AddMenuAndAllTitlesOptions::ADD_MENU : AddMenuAndAllTitlesOptions::NONE));

  items.AddSortMethod(SortBy::TRACK_NUMBER, 554,
                      LABEL_MASKS("%L", "%D", "%L", "")); // FileName, Duration | Foldername, empty
  items.AddSortMethod(SortBy::SIZE, 553,
                      LABEL_MASKS("%L", "%I", "%L", "%I")); // FileName, Size | Foldername, Size
}

void RemoveDuplicatePlaylists(std::vector<PlaylistInformation>& playlists)
{
  // The stream number table describes what a playlist exposes rather than what its clip contains,
  // so two playlists sharing a clip but offering different streams are not seen as identical.
  // The duration is compared as well as the chapters, as two playlists can play the same clips
  // from the same chapter starts but to different out times (ie. they are distinct cuts).
  // Kodi does not play the secondary video, so a picture-in-picture copy is a copy all the same -
  // but it is the one discarded, as it never leads the movie search. Of other copies the one with
  // a Dolby Vision enhancement layer is kept, then the lowest numbered.
  const auto isDiscarded{[](const PlaylistInformation& a, const PlaylistInformation& b)
                         {
                           if (a.hasSecondaryVideo != b.hasSecondaryVideo)
                             return a.hasSecondaryVideo;
                           if (a.hasDolbyVision != b.hasDolbyVision)
                             return b.hasDolbyVision;
                           return a.playlist > b.playlist;
                         }};

  std::unordered_set<unsigned int> duplicatePlaylists;
  for (size_t i = 0; i + 1 < playlists.size(); ++i)
  {
    for (size_t j = i + 1; j < playlists.size(); ++j)
    {
      if (playlists[i].duration == playlists[j].duration &&
          playlists[i].audioStreams == playlists[j].audioStreams &&
          playlists[i].pgStreams == playlists[j].pgStreams &&
          playlists[i].presentedStreams == playlists[j].presentedStreams &&
          playlists[i].chapters == playlists[j].chapters &&
          playlists[i].clips == playlists[j].clips)
      {
        duplicatePlaylists.emplace(isDiscarded(playlists[i], playlists[j]) ? playlists[i].playlist
                                                                           : playlists[j].playlist);
      }
    }
  }
  std::erase_if(playlists, [&duplicatePlaylists](const PlaylistInformation& p)
                { return duplicatePlaylists.contains(p.playlist); });
}

//! The streams' languages, comma separated
template<typename Streams>
std::string LanguagesOf(const Streams& streams)
{
  const auto language = [](const auto& stream) { return stream.language.ToString(); };
  return fmt::format("{}", fmt::join(streams | std::views::transform(language), ","));
}
} // namespace

std::string CDiscDirectory::GetCachePath(const CURL& url, const std::string& realPath)
{
  if (url.Get().empty())
    return realPath;
  std::string path{url.GetHostName()};
  if (path.empty())
    path = url.Get(); // Could be drive letter
  return path;
}

void CDiscDirectory::CheckCachedDisc(const std::string& cachePath, const std::string& discFile)
{
  const std::string fingerprint{CDiscCache::GetFingerprint(discFile)};
  if (!fingerprint.empty())
    CServiceBroker::GetDiscCache()->CheckDisc(cachePath, fingerprint);
}

std::shared_ptr<CFileItem> CDiscDirectory::CreatePlaylistItem(const CURL& url,
                                                              const PlaylistInformation& playlist)
{
  const auto item{std::make_shared<CFileItem>(
      URIUtils::GetDiscTitlePath(url.Get(), static_cast<int>(playlist.playlist)), false)};
  const int duration{static_cast<int>(playlist.duration.count() / 1000)};
  item->GetVideoInfoTag()->SetDuration(duration);
  item->SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST, playlist.playlist);
  return item;
}

void CDiscDirectory::SetStreamDetails(const PlaylistInformation& p, CStreamDetails& details)
{
  // The playlist's details replace any there were, whether it has a video stream or not
  details.Reset();

  // Video stream (first one only), as CStreamDetails::SetStreams() sets it, and with the second
  // HDR type, which CStreamDetailVideo doesn't take from a VideoStreamInfo
  if (!p.videoStreams.empty() && p.videoStreams[0].valid)
  {
    const VideoStreamInfo& video{p.videoStreams[0]};
    auto detail{std::make_unique<CStreamDetailVideo>(
        video, static_cast<int>(p.duration.count() / 1000), CStreamDetail::MEDIA)};
    detail->m_strHdrTypeAlt = CStreamDetails::HdrTypeToString(video.hdrTypeAlt);

    // The database keeps one HDR type for each video stream, so the second type is also given as a
    // virtual stream of its own, as CDVDFileInfo::DemuxerToStreamDetails() gives it for a file
    std::unique_ptr<CStreamDetailVideo> alternate;
    if (!detail->m_strHdrTypeAlt.empty())
    {
      alternate = std::make_unique<CStreamDetailVideo>(*detail);
      alternate->m_strHdrType = alternate->m_strHdrTypeAlt;
      // The HDR detail is only of Dolby Vision
      if (alternate->m_strHdrType != "dolbyvision")
        alternate->m_strHdrDetail.clear();
      if (detail->m_strHdrType != "dolbyvision")
        detail->m_strHdrDetail.clear();
    }

    // Each is given up only once added, as adding can throw before AddStream() owns it
    details.AddStream(detail.get());
    detail.release();
    if (alternate)
    {
      details.AddStream(alternate.get());
      alternate.release();
    }
  }

  // Audio streams
  for (const auto& audio : p.audioStreams)
    details.AddStream(new CStreamDetailAudio(audio, CStreamDetail::MEDIA));

  // Subtitles
  for (const auto& subtitle : p.pgStreams)
    details.AddStream(new CStreamDetailSubtitle(subtitle, CStreamDetail::MEDIA));

  details.DetermineBestStreams();
}

bool CDiscDirectory::FilterPlaylists(std::vector<PlaylistInformation>& playlists)
{
  // Log each removal, as a playlist dropped here is otherwise indistinguishable from one that
  // isn't on the disc at all
  const auto Remove{[&playlists](std::string_view reason, const auto& shouldRemove)
                    {
                      for (const auto& playlist : playlists | std::views::filter(shouldRemove))
                        CLog::LogFC(LOGDEBUG, LOGBLURAY, "Discarding playlist {} - {}",
                                    playlist.playlist, reason);
                      std::erase_if(playlists, shouldRemove);
                    }};

  // Remove playlists with no clips
  Remove("no clips", [](const PlaylistInformation& playlist) { return playlist.clips.empty(); });

  // Remove all clips less than a second in length
  Remove("shorter than a second",
         [](const PlaylistInformation& playlist) { return playlist.duration < 1s; });

  // Remove looping playlists - a few clips played over and over, as a menu background or a reel
  // assembled from everything on the disc (some discs have a playlist of 3 clips repeated 80 times).
  // A movie may revisit a clip, so a playlist is only discarded when its clips are played
  // MIN_LOOPED_CLIP_PLAYS times over
  Remove(
      "looping clips",
      [](const PlaylistInformation& playlist)
      {
        const std::unordered_set<unsigned int> clips{playlist.clips.begin(), playlist.clips.end()};
        if (clips.size() == playlist.clips.size())
          return false; // No clip is played more than once

        return clips.size() == 1 || playlist.clips.size() >= clips.size() * MIN_LOOPED_CLIP_PLAYS;
      });

  // Remove duplicate playlists
  RemoveDuplicatePlaylists(playlists);

  return !playlists.empty();
}

void CDiscDirectory::ProcessPlaylist(PlaylistMap& playlists,
                                     PlaylistInformation& titleInfo,
                                     ClipMap& clips)
{
  const unsigned int playlist{titleInfo.playlist};

  // Record which playlists each clip belongs to, and how long it is
  for (const auto& clip : titleInfo.clips)
  {
    const auto& it = clips.find(clip);
    if (it == clips.end())
    {
      // First reference to clip
      ClipInfo clipInfo;
      clipInfo.duration = titleInfo.clipDuration[clip];
      clipInfo.playlists.push_back(playlist);
      clips[clip] = clipInfo;
    }
    else
    {
      // Additional reference to clip, add this playlist
      if (std::ranges::find(it->second.playlists, playlist) == it->second.playlists.end())
        it->second.playlists.push_back(playlist);
    }
  }

  // Get languages
  titleInfo.languages = LanguagesOf(titleInfo.audioStreams);

  // Saved as a whole, so a field added to PlaylistInformation reaches the playlist map without
  // having to be added here too
  PlaylistInformation info{titleInfo};

  // The duration of each clip is held once, in the clip map above
  info.clipDuration.clear();

  playlists[playlist] = std::move(info);
}

void CDiscDirectory::GetPlaylistsInformation(CFileItemList& allTitles,
                                             ClipMap& clips,
                                             PlaylistMap& playlists)
{
  try
  {
    // Check cache
    const std::string path{GetCachePath(m_url, m_realPath)};
    if (CServiceBroker::GetDiscCache()->GetMaps(path, GetDiscType(), playlists, clips, allTitles))
    {
      CLog::LogF(LOGDEBUG, "Playlist information for {} retrieved from cache", path);
      return;
    }

    // Get the playlists on disc, without the invalid ones (no clips, looping clips, duplicate
    // playlists, length < 1s)
    std::vector<PlaylistInformation> discPlaylists;
    if (ReadPlaylists(discPlaylists))
      FilterPlaylists(discPlaylists);

    // Get information on all playlists
    // Including relationship between clips and playlists
    // List all playlists
    CLog::LogF(LOGDEBUG, "*** Playlist information ***");

    for (PlaylistInformation& titleInfo : discPlaylists)
    {
      // Stream details are filled in later, per selected playlist
      const auto title{CreatePlaylistItem(m_url, titleInfo)};
      allTitles.Add(title);

      ProcessPlaylist(playlists, titleInfo, clips);

      CLog::LogF(LOGDEBUG,
                 "Playlist {}, Duration {}, Langs {}, Subs {}, Clips {}, Continuous joins {}",
                 titleInfo.playlist, title->GetVideoInfoTag()->GetDuration(), titleInfo.languages,
                 LanguagesOf(titleInfo.pgStreams), fmt::join(titleInfo.clips, ","),
                 titleInfo.continuousJoins);
    }

    // List clip info (automatically sorted as map)
    for (const auto& c : clips)
    {
      const auto& [clip, clipInformation] = c;
      CLog::LogF(LOGDEBUG, "Clip {:d} duration {:.3f} - playlists {}", clip,
                 std::chrono::duration<double>(clipInformation.duration).count(),
                 fmt::join(clipInformation.playlists, ","));
    }

    CLog::LogF(LOGDEBUG, "*** Playlist information End ***");

    // Nothing could be read from the disc
    // Don't cache in case temporary read error etc.
    if (playlists.empty() || clips.empty())
    {
      CLog::LogF(LOGERROR, "No playlist information could be read from {}, so not caching it",
                 CURL::GetRedacted(path));
      return;
    }

    // Cache
    CServiceBroker::GetDiscCache()->SetMaps(path, GetDiscType(), playlists, clips, allTitles);
    CLog::LogF(LOGDEBUG, "Playlist information for {} cached", path);
  }
  catch (const std::out_of_range& e)
  {
    CLog::LogF(LOGERROR, "Error getting playlists information - error {}", e.what());
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "Error getting playlists information - error {}", e.what());
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Error getting playlists information");
  }
}

bool CDiscDirectory::GetDirectory(const CURL& url, CFileItemList& items)
{
  m_url = url;

  // Deal with options
  unsigned int duration{0};
  if (m_url.HasOption("duration"))
  {
    duration = StringUtils::ToUint32(m_url.GetOption("duration"), 0);
    m_url.RemoveOption("duration");
  }

  // What the scraper calls the episode
  std::string title;
  if (m_url.HasOption("title"))
  {
    title = m_url.GetOption("title");
    m_url.RemoveOption("title");
  }

  std::string root{m_url.GetHostName()};
  std::string file{m_url.GetFileName()};
  URIUtils::RemoveSlashAtEnd(file);
  URIUtils::RemoveSlashAtEnd(root);

  // Resolve the path but don't read the disc, as most requests are served from the disc cache or by
  // reading a single playlist
  SetRealPath(root);

  CheckCachedDisc(GetCachePath(m_url, m_realPath), URIUtils::GetDiscFile(m_url.Get()));

  //
  // These options also return 'All Titles' and 'Menu' options (if supported on disc)
  //
  // /root/titles                       - get main (length >70% longest) playlists (sorted by longest -> shortest - for movies)
  // /root/titles/episodes              - get main playlists (sorted by longest -> shortest - for episodes)
  //
  // These options just return the requested playlist(s) (or nothing if not found)
  //
  // /root/main	                        - get the single main movie playlist only (assumes longest)
  // /root/main/all                     - get all main movie playlists to store (ie. multiple versions on disc)
  // /root/episode/<season>/<episode>   - get playlists that correspond with S<season>E<episode>
  // /root/episode/all                  - get all episodes
  // /root/extras                       - get the playlists the disc names as extras of the movie
  // /root/extras/titles                - get the playlists the disc's titles play that may be extras
  //
  // /root/titles/all                   - get all playlists (sorted by longest -> shortest - for movies)
  // /root/titles/episodes/all          - get all playlists (sorted by playlist number - for episodes)
  //

  if (StringUtils::StartsWith(file, "root"))
  {
    ClipMap clips;
    PlaylistMap playlists;
    CFileItemList allTitles;
    GetPlaylistsInformation(allTitles, clips, playlists);

    CDiscDirectoryHelper helper{[this, &playlists](unsigned int playlist, CFileItem& item)
                                {
                                  if (const auto it{playlists.find(playlist)};
                                      it != playlists.end())
                                    SetPlaylistStreamDetails(it->second, item);
                                }};
    helper.SetPlaylistHints(GetPlaylistHints(playlists));

    if (StringUtils::StartsWith(file, "root/titles") && file != "root/titles/episodes")
    {

      if (file == "root/titles")
        helper.GetMoviePlaylists(m_url, items, allTitles, GetMainPlaylist(), GetTitle::MAIN, clips,
                                 playlists);
      else if (file == "root/titles/all")
        helper.GetMoviePlaylists(m_url, items, allTitles, GetMainPlaylist(), GetTitle::ALL, clips,
                                 playlists);
      else if (file == "root/titles/episodes/all")
        helper.GetAllEpisodePlaylists(m_url, items, allTitles, GetTitle::ALL, {}, clips, playlists);
      else
        CLog::LogF(LOGDEBUG, "Invalid path {} for disc playlist parsing", file);

      if (items.IsEmpty())
        return false;

      // Add all titles and menu option (if menus supported on disc)
      AddOptionsAndSortMethods(m_url, items, CDiscDirectoryHelper::AllTitles::MOVIES,
                               HasMenuSupport());

      return true;
    }

    if (StringUtils::StartsWith(file, "root/main"))
    {
      if (file == "root/main")
        helper.GetMoviePlaylists(m_url, items, allTitles, GetMainPlaylist(), GetTitle::SINGLE,
                                 clips, playlists);
      else if (file == "root/main/all")
      {
        helper.GetMoviePlaylists(m_url, items, allTitles, GetMainPlaylist(), GetTitle::MAIN, clips,
                                 playlists);
        KeepVersions(items, playlists, clips);
      }
      else
        CLog::LogF(LOGDEBUG, "Invalid path {} for disc playlist parsing", file);

      return !items.IsEmpty();
    }

    if (file == "root/extras/titles")
    {
      helper.GetMovieTitleExtraPlaylists(m_url, items, allTitles, GetMainPlaylist(), clips,
                                         playlists, GetTitlePlaylists(playlists));
      return true;
    }

    // A disc naming no extras has none to list, which is no failure
    if (file == "root/extras")
    {
      helper.GetMovieExtraPlaylists(m_url, items, allTitles, GetMainPlaylist(), clips, playlists);
      return true;
    }

    if (StringUtils::StartsWith(file, "root/episode") || file == "root/titles/episodes")
    {
      // Get episodes on disc by parsing file/path
      // Done first as if called from VideoInfoScanner during library scan
      //  not all episodes may be in database yet
      std::string path = URIUtils::GetDiscBase(m_url.Get());
      URIUtils::RemoveSlashAtEnd(path);
      CFileItem item(path, false);
      Episodes episodesOnDisc;
      CEpisodeUtils::EnumerateEpisodeItem(&item, episodesOnDisc);

      // Now get any available information from database
      const std::vector<CVideoInfoTag> episodesInDatabase{
          CDiscDirectoryHelper::GetEpisodesOnDisc(m_url)};
      if (!episodesInDatabase.empty())
      {
        // Update data with database information (where available)
        for (auto& episode : episodesOnDisc)
        {
          const auto& it{std::ranges::find_if(
              episodesInDatabase, [&episode](const CVideoInfoTag& e)
              { return e.m_iSeason == episode.iSeason && e.m_iEpisode == episode.iEpisode; })};
          if (it != episodesInDatabase.end())
          {
            episode.duration = it->GetDuration();
            episode.strTitle = it->GetTitle();
          }
        }
      }

      int episodeIndex{-1};
      if (file != "root/episode/all" && file != "root/titles/episodes")
      {
        // Get desired episode from path
        CRegExp regex{true, CRegExp::autoUtf8, R"((root\/episode\/)(\d{1,4})\/(\d{1,4}))"};
        if (regex.RegFind(file) == -1)
          return false; // Invalid episode path
        const int season{std::stoi(regex.GetMatch(2))};
        const int episode{std::stoi(regex.GetMatch(3))};

        // Check desired episode is on disc
        const auto& it{
            std::ranges::find_if(episodesOnDisc, [&season, &episode](const Episode& e)
                                 { return e.iSeason == season && e.iEpisode == episode; })};
        if (it == episodesOnDisc.end())
          return false; // Episode not on disc
        episodeIndex = static_cast<int>(std::distance(episodesOnDisc.begin(), it));

        // Add duration and title from scraper
        if (duration > 0)
          it->duration = duration;
        if (!title.empty())
          it->strTitle = title;
      }

      // Get episode playlists
      bool success{false};
      if (file == "root/titles/episodes")
      {
        helper.GetAllEpisodePlaylists(m_url, items, allTitles, GetTitle::MAIN, episodesOnDisc,
                                      clips, playlists);
        success = !items.IsEmpty();
        AddOptionsAndSortMethods(m_url, items, CDiscDirectoryHelper::AllTitles::EPISODES,
                                 HasMenuSupport());
      }
      else
      {
        helper.GetEpisodePlaylists(m_url, items, allTitles, episodeIndex, episodesOnDisc, clips,
                                   playlists);
        success = !items.IsEmpty();
        AddOptionsAndSortMethods(m_url, items, CDiscDirectoryHelper::AllTitles::EPISODES,
                                 HasMenuSupport());
      }

      return success;
    }

    return false;
  }

  return ListPath(items);
}

void CDiscDirectory::KeepVersions(CFileItemList& items,
                                  const PlaylistMap& playlists,
                                  const ClipMap& clips)
{
  const auto numberOf{
      [](const std::shared_ptr<CFileItem>& item)
      { return static_cast<unsigned int>(URIUtils::GetDiscTitleFromPath(item->GetPath())); }};
  std::vector<unsigned int> titles;
  std::ranges::transform(items, std::back_inserter(titles), numberOf);

  const std::vector<unsigned int> versions{GetVersions(titles, playlists, clips)};
  for (int i = items.Size() - 1; i >= 0; --i)
  {
    if (std::ranges::find(versions, numberOf(items[i])) == versions.end())
      items.Remove(i);
  }
}

void CDiscDirectory::SetRealPath(const std::string& root)
{
  m_realPath = root;

  if (const auto fileHandler{CDirectoryFactory::Create(CURL{root})}; fileHandler)
    m_realPath = fileHandler->ResolveMountPoint(root);

#if defined(HAS_UDFREAD)
  m_udfKeep.emplace(root);
#endif
}
} // namespace XFILE
