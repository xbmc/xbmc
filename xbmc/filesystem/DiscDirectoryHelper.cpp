/*
 *  Copyright (C) 2005-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "DiscDirectoryHelper.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogOK.h"
#include "dialogs/GUIDialogSimpleMenu.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif
#include "media/MediaType.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/VideoVersionsSettings.h"
#include "threads/IRunnable.h"
#include "utils/ArtTypes.h"
#include "utils/DefaultArt.h"
#include "utils/DiscsUtils.h"
#include "utils/ItemProperties.h"
#include "utils/StreamUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoLibrary.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoUtils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>

using namespace XFILE;
using namespace std::chrono_literals;

using PlaylistMapEntry = std::pair<unsigned int, PlaylistInformation>;
using PlaylistVector = std::vector<std::pair<unsigned int, PlaylistInformation>>;
using PlaylistVectorEntry = std::pair<unsigned int, PlaylistInformation>;

namespace
{
class CGetDirectoryItems : public IRunnable
{
public:
  CGetDirectoryItems(std::string path, CFileItemList& items, CDirectory::CHints hints)
    : m_path(std::move(path)),
      m_items(&items),
      m_hints(std::move(hints))
  {
  }
  void Run() override { m_result = CDirectory::GetDirectory(m_path, *m_items, m_hints); }
  bool m_result{false};

private:
  std::string m_path;
  CFileItemList* m_items;
  CDirectory::CHints m_hints;
};
} // namespace

CDiscDirectoryHelper::CDiscDirectoryHelper()
{
  Reset();
}

void CDiscDirectoryHelper::Reset()
{
  m_minEpisodeDuration = std::chrono::milliseconds(CServiceBroker::GetSettingsComponent()
                                                       ->GetAdvancedSettings()
                                                       ->m_minimumEpisodePlaylistDuration *
                                                   1000);
  m_allEpisodes = AllEpisodes::SINGLE;
  m_isSpecial = IsSpecial::EPISODE;
  m_numEpisodes = 0;
  m_numSpecials = 0;
  m_multipleSpecials = false;
  m_playAllPlaylists.clear();
  m_playAllPlaylistsMap.clear();
  m_playAllPlaylistEpisodeMap.clear();
  m_groups.clear();
  m_allGroups.clear();
  m_candidatePlaylists.clear();
  m_candidateSpecials.clear();
  m_nthLongestPlaylists.clear();
}

CDiscDirectoryHelper::CDiscDirectoryHelper(StreamDetailsProvider getStreamDetails)
  : CDiscDirectoryHelper()
{
  m_getStreamDetails = std::move(getStreamDetails);
}

void CDiscDirectoryHelper::InitialiseEpisodePlaylistSearch(int episodeIndex,
                                                           const Episodes& episodesOnDisc)
{
  // Need to differentiate between specials and episodes
  m_allEpisodes = episodeIndex == -1 ? AllEpisodes::ALL : AllEpisodes::SINGLE;
  m_isSpecial = m_allEpisodes == AllEpisodes::SINGLE && episodesOnDisc[episodeIndex].iSeason == 0
                    ? IsSpecial::SPECIAL
                    : IsSpecial::EPISODE;

  m_numEpisodes = static_cast<unsigned int>(
      std::ranges::count_if(episodesOnDisc, [](const Episode& e) { return e.iSeason > 0; }));
  m_numSpecials = static_cast<unsigned int>(episodesOnDisc.size()) - m_numEpisodes;

  // If we are looking for a special then we want to find all episodes - to exclude them
  if (m_isSpecial == IsSpecial::SPECIAL && m_numEpisodes > 0)
    m_allEpisodes = AllEpisodes::ALL;

  CLog::LogF(LOGDEBUG, "*** Episode Search Start ***");

  if (m_allEpisodes == AllEpisodes::SINGLE)
  {
    CLog::LogF(LOGDEBUG, "Looking for season {} episode {} duration {}",
               episodesOnDisc[episodeIndex].iSeason, episodesOnDisc[episodeIndex].iEpisode,
               episodesOnDisc[episodeIndex].duration);
  }
  else
    CLog::LogF(LOGDEBUG, "Looking for all episodes on disc");

  // List episodes expected on disc
  for (const auto& e : episodesOnDisc)
  {
    CLog::LogF(LOGDEBUG, "Expected on disc - season {} episode {} duration {}", e.iSeason,
               e.iEpisode, e.duration);
  }
}

namespace
{
void SortEpisodes(Episodes& episodes)
{
  std::ranges::sort(episodes, std::ranges::less{}, [](const Episode& e)
                    { return std::tie(e.iSeason, e.iEpisode, e.iSubepisode); });
}

// 'Play-all' playlists
//
// This is the term given to a playlist that plays all the episodes on a disc in order.
// The underlying assumption is that the bulk of each episode is contained in a single clip and that the 'play-all'
// playlist will contain all those clips.
//
// However, in some cases there are additional 'filler' clips - ie. individual intros, credits, summaries etc..
// These may be found in the episode playlists themselves or in the play-all playlist.
//
// For example - lets assume a disc has 3 episodes, each with a single clip:
//
// Playlist 1   - clip 1 (episode 1)
// Playlist 2   - clip 2 (episode 2)
// Playlist 3   - clip 3 (episode 3)
// Playlist 800 - clips 1,2,3 - the 'play-all' playlist containing clips 1,2,3 in that order
//
// Sometimes the episode playlists may have individual intros and credits, which are not included in the play-all playlist:
//
// Playlist 1   - clip 10,1,11 (episode 1)
// Playlist 2   - clip 12,2,13 (episode 2)
// Playlist 3   - clip 14,3,15 (episode 3)
// Playlist 800 - clips 1,2,3 - the 'play-all' playlist
//
// There can also be variations of the theme (ie. a single intro clip and a single credits clip - so playlist 2 would be clip 10,2,11)
//
// There may also be additional clips in the play-all playlist, which are not found in the episode playlists. There could be a
// single intro and single credits clip (and the episode playlists may/not have their own individual intros and credits).
//
// Playlist 1   - clip 10,1,11 (episode 1)
// Playlist 2   - clip 10,2,11 (episode 2)
// Playlist 3   - clip 10,3,11 (episode 3)
// Playlist 800 - clips 12,1,2,3,13 - the 'play-all' playlist
//
// Or alternatively:
//
// Playlist 1   - clip 10,1,11 (episode 1)
// Playlist 2   - clip 10,2,11 (episode 2)
// Playlist 3   - clip 10,3,11 (episode 3)
// Playlist 800 - clips 10,1,11,10,2,11,10,3,11 - the 'play-all' playlist

// Determine the episode clips in a potential play all playlist, and their positions within it
// Done on the basis of clip duration
std::vector<size_t> GetEpisodeClipPositions(const ClipMap& clips,
                                            const PlaylistInformation& playlistInformation,
                                            std::chrono::milliseconds minEpisodeDuration)
{
  std::vector<size_t> positions;
  for (size_t position = 0; const unsigned int clip : playlistInformation.clips)
  {
    if (const auto it{clips.find(clip)};
        it != clips.end() && it->second.duration >= minEpisodeDuration)
      positions.emplace_back(position);
    ++position;
  }
  return positions;
}

// If there are filler clips (intro/credits etc.) in a 'play-all' playlist they should be in the same place
// relative to each episode clip
bool IsPlayAllPlaylistFillerRegular(const std::vector<unsigned int>& clips,
                                    const std::vector<size_t>& episodeClipPositions)
{
  const auto span = [&clips](size_t begin, size_t end)
  { return std::span{clips}.subspan(begin, end - begin); };

  const size_t first{episodeClipPositions.front()};
  const size_t last{episodeClipPositions.back()};
  const auto leading{span(0, first)};
  const auto trailing{span(last + 1, clips.size())};

  // Every pair of consecutive episode clips is separated by the same filler clips
  const auto separator{
      span(first + 1, episodeClipPositions.size() > 1 ? episodeClipPositions[1] : first + 1)};
  for (size_t i = 2; i < episodeClipPositions.size(); ++i)
  {
    if (!std::ranges::equal(span(episodeClipPositions[i - 1] + 1, episodeClipPositions[i]),
                            separator))
      return false;
  }

  // With no separator to match, allow a lone intro and/or credits clip
  if (separator.empty())
    return leading.size() <= 1 && trailing.size() <= 1;

  // The playlist begins part way through the separator and ends part way into the next one
  return leading.size() <= separator.size() &&
         std::ranges::equal(leading, separator.last(leading.size())) &&
         trailing.size() <= separator.size() &&
         std::ranges::equal(trailing, separator.first(trailing.size()));
}

// Check if the potential 'play-all' playlist:
// 1) Has the right number of episode length clips for the number of episodes on the disc
// 2) Has the filler (intro/credits etc.) clips in the same place relative to each episode clip
bool IsPotentialPlayAllPlaylist(const ClipMap& clips,
                                const PlaylistInformation& playlistInformation,
                                unsigned int numEpisodes,
                                std::chrono::milliseconds minEpisodeDuration)
{
  const std::vector<size_t> episodeClipPositions{
      GetEpisodeClipPositions(clips, playlistInformation, minEpisodeDuration)};
  if (episodeClipPositions.size() != numEpisodes)
    return false;

  return IsPlayAllPlaylistFillerRegular(playlistInformation.clips, episodeClipPositions);
}

bool IsValidSingleEpisodePlaylist(const PlaylistInformation& singleEpisodePlaylistInformation,
                                  unsigned int clip,
                                  const ClipMap& clips,
                                  std::chrono::milliseconds minEpisodeDuration)
{
  // See if potential single episode playlist contains too many clips
  // If there are 3 clips then expect the middle clip to be the main episode clip
  // If there are numEpisodes clips this could be another play all playlist
  if (singleEpisodePlaylistInformation.clips.size() == 1)
    return singleEpisodePlaylistInformation.clips[0] == clip;

  if (singleEpisodePlaylistInformation.clips.size() == 2)
  {
    if (singleEpisodePlaylistInformation.clips[0] == clip)
      return clips.at(singleEpisodePlaylistInformation.clips[1]).duration <
             minEpisodeDuration; // Allow short clip at end
    if (singleEpisodePlaylistInformation.clips[1] == clip)
      return clips.at(singleEpisodePlaylistInformation.clips[0]).duration <
             minEpisodeDuration; // Allow short clip at start
    return false;
  }

  if (singleEpisodePlaylistInformation.clips.size() == 3)
  {
    if (singleEpisodePlaylistInformation.clips[1] != clip)
      return false; // Must be in the middle between short intro and ending clips
    return clips.at(singleEpisodePlaylistInformation.clips[0]).duration < minEpisodeDuration &&
           clips.at(singleEpisodePlaylistInformation.clips[2]).duration < minEpisodeDuration;
  }

  return false;
}

bool CheckClip(const PlaylistMap& playlists,
               const ClipMap& clips,
               unsigned int playlistNumber,
               const ClipInfo& clipInformation,
               unsigned int clip,
               std::chrono::milliseconds minEpisodeDuration,
               std::vector<unsigned int>& playAllPlaylistMap)
{
  for (const auto& singleEpisodePlaylist : clipInformation.playlists)
  {
    // Exclude potential play all playlist we are currently examining
    if (singleEpisodePlaylist == playlistNumber)
      continue;

    const auto& it{playlists.find(singleEpisodePlaylist)};
    if (it == playlists.end())
      return false;

    // Check the playlist could be a single episode
    if (!IsValidSingleEpisodePlaylist(it->second, clip, clips, minEpisodeDuration))
      return false;

    playAllPlaylistMap.emplace_back(singleEpisodePlaylist);
  }

  return true;
}

bool ProcessPlaylistClips(const ClipMap& clips,
                          const PlaylistMap& playlists,
                          unsigned int playlistNumber,
                          std::chrono::milliseconds minEpisodeDuration,
                          const PlaylistInformation& playlistInformation,
                          std::map<unsigned int, std::vector<unsigned int>>& playAllPlaylistClipMap)
{
  // Loop through each clip in the potential play all playlist, whose filler clips
  // IsPotentialPlayAllPlaylist() has already found to be in the expected places
  for (const unsigned int clip : playlistInformation.clips)
  {
    const auto& it{clips.find(clip)};
    if (it == clips.end())
      return false;
    const ClipInfo& clipInformation{it->second};

    // A short clip is an intro or ending clip, not an episode
    // Record it with no episode playlists, so UsePlayAllPlaylistMethod skips over it
    if (clipInformation.duration < minEpisodeDuration)
    {
      playAllPlaylistClipMap[clip] = {};
      continue;
    }

    // An episode's clip has to appear in both the play all playlist and the individual episode
    // playlist, so a clip in no other playlist means this is not a play all playlist
    if (clipInformation.playlists.size() == 1)
      return false;

    // See if the playlists associated with the clip are valid as a single episodes
    std::vector<unsigned int> playAllPlaylistMap;
    if (!CheckClip(playlists, clips, playlistNumber, clipInformation, clip, minEpisodeDuration,
                   playAllPlaylistMap))
      return false;

    playAllPlaylistClipMap[clip] = std::move(playAllPlaylistMap);
  }

  return true;
}

bool CheckDurationsWithinTolerance(std::chrono::milliseconds episodeDuration,
                                   std::chrono::milliseconds playlistDuration,
                                   int durationTolerancePercent = DURATION_TOLERANCE_PERCENT)
{
  const auto tolerance{(episodeDuration * durationTolerancePercent) / 100};
  return episodeDuration > 0ms && std::chrono::abs(playlistDuration - episodeDuration) <= tolerance;
}

// Whether the clips of a potential play all playlist look like the episodes on the disc.
//
// Having the right number of clips does not make a playlist the episodes - a disc's extras are
// commonly gathered into a play all playlist of their own (examples The Expanse S3D3 and The Last
// of Us S2D1 Bluray, where the featurettes are collected alongside the episodes). Two things
// tell them apart:
//   1) Episodes of one another are of near-equal duration
//   2) Each clip is of a length matching the episode it would be given
//
// The first alone is not enough, as a disc's extras can happen to be of similar lengths, and the
// second alone is not enough, as only one episode's duration is known on a disc's first search.
//
// The tolerance is loose because this only has to reject clips plainly unlike the episodes - a
// disc's episodes can legitimately vary in length, a feature length finale most of all, and a
// scraper commonly gives no more than the broadcast slot.
bool ArePlayAllPlaylistClipsEpisodes(const ClipMap& clips,
                                     const PlaylistInformation& playlistInformation,
                                     const Episodes& episodesOnDisc,
                                     unsigned int numSpecials,
                                     std::chrono::milliseconds minEpisodeDuration)
{
  // Any short clip is an intro or credits rather than an episode (see ProcessPlaylistClips())
  std::vector<std::chrono::milliseconds> durations;
  durations.reserve(playlistInformation.clips.size());
  for (const unsigned int clip : playlistInformation.clips)
  {
    if (const auto it{clips.find(clip)};
        it != clips.end() && it->second.duration >= minEpisodeDuration)
      durations.emplace_back(it->second.duration);
  }

  if (durations.empty())
    return false;

  // Of near-equal duration
  const std::chrono::milliseconds mean{std::accumulate(durations.begin(), durations.end(), 0ms) /
                                       static_cast<int>(durations.size())};
  if (!std::ranges::all_of(durations,
                           [mean](const std::chrono::milliseconds duration) {
                             return CheckDurationsWithinTolerance(
                                 mean, duration, DURATION_TOLERANCE_SCRAPED_PERCENT);
                           }))
    return false;

  // Of a length matching the episode each would be given
  for (size_t index = 0; const std::chrono::milliseconds duration : durations)
  {
    const size_t episode{numSpecials + index++};
    if (episode >= episodesOnDisc.size())
      break;

    const std::chrono::milliseconds scrapedDuration{episodesOnDisc[episode].duration * 1000ms};
    if (scrapedDuration > 0ms && !CheckDurationsWithinTolerance(scrapedDuration, duration,
                                                                DURATION_TOLERANCE_SCRAPED_PERCENT))
      return false;
  }

  return true;
}

// The minimum duration of an episode, lowered for episodes known to be no longer than that
std::chrono::milliseconds LowerMinEpisodeDuration(const Episodes& episodesOnDisc,
                                                  std::chrono::milliseconds minEpisodeDuration)
{
  std::chrono::milliseconds lowered{minEpisodeDuration};
  for (const Episode& e : episodesOnDisc)
  {
    const std::chrono::milliseconds duration{e.duration * 1000ms};
    if (e.iSeason > 0 && duration > 0ms && duration <= minEpisodeDuration)
      lowered = std::min(lowered, duration * (100 - DURATION_TOLERANCE_PERCENT) / 100);
  }
  return lowered;
}

bool AnyEpisodeDurationKnown(const Episodes& episodesOnDisc)
{
  return std::ranges::any_of(episodesOnDisc, [](const Episode& e) { return e.duration > 0; });
}

// Whether a playlist's duration is within tolerance of any of the episode durations known for the
// disc.
//
// Episode durations are filled in as a disc is scanned, so on any given search some of them may
// still be zero. Comparing against each known duration in turn (rather than against their average)
// keeps the outcome stable as the scan progresses whereas the average can fluctuate.
bool MatchesAnyEpisodeDuration(const Episodes& episodesOnDisc,
                               std::chrono::milliseconds playlistDuration)
{
  // CheckDurationsWithinTolerance() rejects a zero episode duration, so unknown episodes are
  // ignored here
  return std::ranges::any_of(
      episodesOnDisc, [playlistDuration](const Episode& e)
      { return CheckDurationsWithinTolerance(e.duration * 1000ms, playlistDuration); });
}

// Whether each playlist matches the duration of the episode in the same position, taking the
// playlists in ascending order as the episodes are.
//
// Only the episodes scraped so far have a duration, so the rest are not checked. That keeps the
// outcome the same however far through a disc the scan has got, where a tolerance window derived
// from the durations known so far moves as more of them arrive.
bool PlaylistsMatchEpisodeDurationsInOrder(const PlaylistMap& playlists,
                                           const Episodes& episodesOnDisc)
{
  if (playlists.size() != episodesOnDisc.size())
    return false;

  for (size_t index = 0; const PlaylistInformation& playlist : std::views::values(playlists))
  {
    const std::chrono::milliseconds episodeDuration{episodesOnDisc[index].duration * 1000ms};
    if (episodeDuration > 0ms && !CheckDurationsWithinTolerance(episodeDuration, playlist.duration))
    {
      CLog::LogF(LOGDEBUG, "Playlist {} duration {} does not match episode {} duration {}",
                 playlist.playlist, static_cast<int>(playlist.duration.count() / 1000),
                 episodesOnDisc[index].iEpisode, episodesOnDisc[index].duration);
      return false;
    }
    ++index;
  }

  return true;
}

std::chrono::milliseconds GetAverageEpisodeDuration(const Episodes& episodesOnDisc)
{
  auto nonZeroEpisodes{episodesOnDisc |
                       std::views::filter([](const Episode& e) { return e.duration > 0; })};
  if (nonZeroEpisodes.empty())
    return 0ms;

  const double mean{std::accumulate(nonZeroEpisodes.begin(), nonZeroEpisodes.end(), 0.0,
                                    [](double s, const Episode& e) { return s + e.duration; }) /
                    static_cast<double>(std::ranges::distance(nonZeroEpisodes))};

  const auto [sum, count]{std::accumulate(
      nonZeroEpisodes.begin(), nonZeroEpisodes.end(), std::pair{0.0, 0},
      [=](auto acc, const Episode& e)
      {
        return std::abs(e.duration - mean) <=
                       mean * static_cast<double>(DURATION_TOLERANCE_PERCENT) / 100.0
                   ? std::pair{acc.first + e.duration, acc.second + 1}
                   : acc;
      })};

  return std::chrono::milliseconds(count ? static_cast<long long>(sum / count) : 0) * 1000;
}

// Where an episode starts within a playlist, and how long it runs for
// Zero for both means the episode is the whole playlist
using EpisodeExtent = std::pair<std::chrono::milliseconds, std::chrono::milliseconds>;

// The extent of every episode of a playlist covering several of them, in episode order
using EpisodeExtents = std::vector<EpisodeExtent>;

// Where each episode of a playlist made up of one clip per episode starts, and how long it runs
// for. Returns an empty vector when the clips do not line up with the episodes on disc.
//
// The clips are taken to be in episode order and each is checked against the duration of the
// episode in its position. Only the episodes scraped so far have a duration, so the rest are
// checked only for being long enough to be an episode at all.
EpisodeExtents DivideClipsIntoEpisodes(const PlaylistInformation& information,
                                       const ClipMap& clips,
                                       const Episodes& episodesOnDisc,
                                       std::chrono::milliseconds minEpisodeDuration)
{
  if (information.clips.size() != episodesOnDisc.size())
    return {};

  EpisodeExtents episodes;
  episodes.reserve(information.clips.size());
  std::chrono::milliseconds start{0ms};
  for (size_t index = 0; const unsigned int clip : information.clips)
  {
    const auto clipIt{clips.find(clip)};
    if (clipIt == clips.end())
    {
      CLog::LogF(LOGERROR, "Clip {} missing in clip map", clip);
      return {};
    }

    const std::chrono::milliseconds clipDuration{clipIt->second.duration};
    if (clipDuration < minEpisodeDuration)
    {
      CLog::LogF(LOGDEBUG, "Rejecting playlist {} - clip {} duration {} is too short",
                 information.playlist, clip, static_cast<int>(clipDuration.count() / 1000));
      return {};
    }

    const std::chrono::milliseconds episodeDuration{episodesOnDisc[index].duration * 1000ms};
    if (episodeDuration > 0ms && !CheckDurationsWithinTolerance(episodeDuration, clipDuration))
    {
      CLog::LogF(LOGDEBUG,
                 "Rejecting playlist {} - clip {} duration {} does not match episode {} duration "
                 "{}",
                 information.playlist, clip, static_cast<int>(clipDuration.count() / 1000),
                 episodesOnDisc[index].iEpisode, episodesOnDisc[index].duration);
      return {};
    }

    episodes.emplace_back(start, clipDuration);
    start += clipDuration;
    ++index;
  }

  return episodes;
}

// Look for the number of chapters per episode that divides the playlist into runs of near-equal
// duration, each long enough to be an episode, with too little left over at the end to be another.
// Returns an empty vector when the chapters do not divide up that way.
//
// A chapter is where it starts within the playlist, so an episode of chaptersPerEpisode chapters
// runs from the start of its first chapter to the start of the chapter that begins the next episode
// - or to the end of the playlist for the last of them.
EpisodeExtents DivideChaptersIntoEpisodes(const std::vector<std::chrono::milliseconds>& chapters,
                                          std::chrono::milliseconds playlistDuration,
                                          unsigned int numEpisodes,
                                          std::chrono::milliseconds minEpisodeDuration)
{
  if (numEpisodes < 2 || chapters.size() < numEpisodes)
    return {};

  // Where the given chapter starts within the playlist
  // An index of one past the last chapter returns the end of the playlist
  const auto chapterStart{
      [&chapters, playlistDuration](size_t chapter) -> std::chrono::milliseconds
      { return chapter < chapters.size() ? chapters[chapter] : playlistDuration; }};

  const size_t maxChaptersPerEpisode{chapters.size() / numEpisodes};
  for (size_t chaptersPerEpisode = 1; chaptersPerEpisode <= maxChaptersPerEpisode;
       ++chaptersPerEpisode)
  {
    // Derive the start and duration of each episode from the chapters
    EpisodeExtents episodes;
    episodes.reserve(numEpisodes);
    for (unsigned int episode = 0; episode < numEpisodes; ++episode)
    {
      const std::chrono::milliseconds start{chapterStart(episode * chaptersPerEpisode)};
      const std::chrono::milliseconds end{chapterStart((episode + 1) * chaptersPerEpisode)};
      episodes.emplace_back(start, end - start);
    }

    // Whatever is left over must be too short to be an episode of its own, otherwise this is not
    // the number of chapters per episode
    if (playlistDuration - chapterStart(numEpisodes * chaptersPerEpisode) >= minEpisodeDuration)
      continue;

    // Every run must be long enough to be an episode
    const auto durations{episodes | std::views::values};
    if (std::ranges::any_of(durations, [minEpisodeDuration](const std::chrono::milliseconds d)
                            { return d < minEpisodeDuration; }))
      continue;

    // The runs must be of near-equal duration
    const std::chrono::milliseconds mean{std::accumulate(durations.begin(), durations.end(), 0ms) /
                                         numEpisodes};
    if (std::ranges::all_of(durations, [mean](const std::chrono::milliseconds d)
                            { return CheckDurationsWithinTolerance(mean, d); }))
      return episodes;
  }

  return {};
}

// Where each episode of a playlist holding all of them in one clip starts, by its chapters, and how
// long it runs for (example Zentrix UK DVDs). Returns an empty vector when the chapters do not
// divide it into the episodes on disc.
//
// Unlike for DivideChaptersIntoEpisodes(), nothing else says that the playlist holds the episodes,
// so it has to divide into parts of nearly the same length. Chapters beyond the same number for
// each episode are part of the first or the last, as the disc's own opening or closing.
EpisodeExtents DivideChaptersEvenly(const PlaylistInformation& information,
                                    const Episodes& episodesOnDisc,
                                    std::chrono::milliseconds minEpisodeDuration)
{
  constexpr int TOLERANCE_PERCENT{5};
  constexpr size_t MIN_EPISODES{3}; // Some chapter is always near to half way
  const size_t numEpisodes{episodesOnDisc.size()};

  // A chapter that starts at the end of the playlist holds nothing
  std::vector<std::chrono::milliseconds> chapters;
  std::ranges::copy_if(information.chapters, std::back_inserter(chapters),
                       [&information](const std::chrono::milliseconds chapter)
                       { return chapter + 1s < information.duration; });
  if (numEpisodes < MIN_EPISODES || chapters.size() < numEpisodes)
    return {};

  // Chapters at a fixed interval divide any playlist evenly, so say nothing of where its episodes
  // are, unless there is one for each. Only a short opening and closing may be of another length
  const auto start{
      [&](size_t chapter)
      { return chapter < chapters.size() ? chapters[chapter] : information.duration; }};
  const auto length{[&start](size_t chapter) { return start(chapter + 1) - start(chapter); }};
  for (size_t first = 0, next = 0; first < chapters.size(); first = next)
  {
    const std::chrono::milliseconds interval{length(first)};
    while (next < chapters.size() && std::chrono::abs(length(next) - interval) < 1s)
      ++next;
    if (next - first > numEpisodes &&
        information.duration - (start(next) - start(first)) < interval * 2)
      return {};
  }

  const size_t chaptersPerEpisode{chapters.size() / numEpisodes};
  const size_t spareChapters{chapters.size() % numEpisodes};

  const std::chrono::milliseconds mean{information.duration / static_cast<int>(numEpisodes)};
  EpisodeExtents bestEpisodes;
  std::chrono::milliseconds leastDifference{(mean * TOLERANCE_PERCENT) / 100 + 1ms};
  for (size_t leadingChapters = 0; leadingChapters <= spareChapters; ++leadingChapters)
  {
    const auto episodeStart{[&](size_t episode)
                            {
                              if (episode == 0)
                                return 0ms;
                              return episode < numEpisodes
                                         ? chapters[leadingChapters + episode * chaptersPerEpisode]
                                         : information.duration;
                            }};
    EpisodeExtents episodes;
    std::chrono::milliseconds difference{0ms};
    for (size_t episode = 0; episode < numEpisodes; ++episode)
    {
      const std::chrono::milliseconds start{episodeStart(episode)};
      const std::chrono::milliseconds duration{episodeStart(episode + 1) - start};
      const std::chrono::milliseconds scrapedDuration{episodesOnDisc[episode].duration * 1000ms};
      if (duration < minEpisodeDuration ||
          (scrapedDuration > 0ms &&
           !CheckDurationsWithinTolerance(scrapedDuration, duration,
                                          DURATION_TOLERANCE_SCRAPED_PERCENT)))
        break;

      episodes.emplace_back(start, duration);
      difference = std::max(difference, std::chrono::abs(duration - mean));
    }
    if (episodes.size() == numEpisodes && difference < leastDifference)
    {
      leastDifference = difference;
      bestEpisodes = std::move(episodes);
    }
  }

  return bestEpisodes;
}

// Where each episode of a playlist holding all of them in one clip starts, where the episodes have
// different numbers of chapters but each ends in one of the same length, eg. closing titles or a
// preview (example The Melancholy of Haruhi Suzumiya D1 UK DVD). Returns an empty vector when no
// such chapter ends every episode on disc.
//
// Opening titles are no guide, as an episode may have a scene before them.
EpisodeExtents DivideChaptersByEndings(const PlaylistInformation& information,
                                       const Episodes& episodesOnDisc,
                                       std::chrono::milliseconds minEpisodeDuration)
{
  constexpr std::chrono::milliseconds TOLERANCE{3s};
  constexpr size_t MIN_EPISODES{3}; // Any two chapters may be of the same length
  const size_t numEpisodes{episodesOnDisc.size()};

  // Where each chapter ends. The last may hold nothing, and then ends no episode
  std::vector<std::chrono::milliseconds> ends;
  if (!information.chapters.empty())
    ends.assign(std::next(information.chapters.begin()), information.chapters.end());
  if (ends.empty() || ends.back() + 1s < information.duration)
    ends.emplace_back(information.duration);
  if (numEpisodes < MIN_EPISODES || ends.size() <= numEpisodes)
    return {};

  const auto length{[&ends](size_t i) { return i == 0 ? ends[0] : ends[i] - ends[i - 1]; }};
  const std::chrono::milliseconds ending{length(ends.size() - 1)};
  const std::chrono::milliseconds mean{information.duration / static_cast<int>(numEpisodes)};
  EpisodeExtents episodes;
  std::chrono::milliseconds start{0ms};
  for (size_t i = 0; i < ends.size(); ++i)
  {
    if (std::chrono::abs(length(i) - ending) > TOLERANCE)
      continue;
    if (episodes.size() == numEpisodes)
      return {};

    const bool isLast{i == ends.size() - 1};
    const std::chrono::milliseconds duration{(isLast ? information.duration : ends[i]) - start};
    const std::chrono::milliseconds scrapedDuration{episodesOnDisc[episodes.size()].duration *
                                                    1000ms};
    if (duration < minEpisodeDuration || !CheckDurationsWithinTolerance(mean, duration) ||
        (scrapedDuration > 0ms &&
         !CheckDurationsWithinTolerance(scrapedDuration, duration,
                                        DURATION_TOLERANCE_SCRAPED_PERCENT)))
      return {};

    episodes.emplace_back(start, duration);
    start = ends[i];
  }

  return episodes.size() == numEpisodes ? episodes : EpisodeExtents{};
}

// Divides a playlist covering more than one episode into them by its chapters, for the methods that
// map several episodes onto a single playlist. Returns an empty vector when the playlist covers
// only one episode, or when its chapters give no boundaries between them.
EpisodeExtents DivideMultipleEpisodePlaylist(const PlaylistInformation& information,
                                             int multiple,
                                             std::chrono::milliseconds minEpisodeDuration)
{
  if (multiple < 2)
    return {};

  EpisodeExtents episodes{DivideChaptersIntoEpisodes(information.chapters, information.duration,
                                                     static_cast<unsigned int>(multiple),
                                                     minEpisodeDuration)};
  if (episodes.empty())
  {
    CLog::LogF(LOGDEBUG,
               "Playlist {} covers {} episodes but its {} chapters do not divide into that many "
               "of near-equal duration",
               information.playlist, multiple, information.chapters.size());
  }

  return episodes;
}

// The extent of the offset'th episode of a playlist that has been divided into episodes, or zero
// start and duration where it has not - taken as the episode being the whole playlist.
EpisodeExtent GetEpisodeExtent(const EpisodeExtents& episodes,
                               size_t offset,
                               unsigned int playlist,
                               int numEpisodesInPlaylist)
{
  if (offset >= episodes.size())
    return {0ms, 0ms};

  const auto& [start, duration]{episodes[offset]};
  CLog::LogF(LOGDEBUG, "Episode {} of {} in playlist {} - starts at {} runs for {}", offset + 1,
             numEpisodesInPlaylist, playlist, static_cast<int>(start.count() / 1000),
             static_cast<int>(duration.count() / 1000));

  return {start, duration};
}

// Which stream a playlist starts on says nothing about what it offers, so FLAG_DEFAULT is not
// part of comparing one stream with another. Everything else about a stream is.
StreamFlags GetComparableFlags(StreamFlags flags)
{
  return static_cast<StreamFlags>(flags & ~StreamFlags::FLAG_DEFAULT);
}

// Whether candidateStream offers everything stream does.
//
// The two must have the same language, name and flags - and the candidate must then
// carry it at least as well - ie. no fewer channels and no 'poorer' a codec.
bool IsStreamCovered(const AudioStreamInfo& stream, const AudioStreamInfo& candidateStream)
{
  if (stream.language != candidateStream.language || stream.name != candidateStream.name ||
      GetComparableFlags(stream.flags) != GetComparableFlags(candidateStream.flags))
    return false;

  // A channel count of zero means unknown, so only compare them when both are known
  if (stream.channels > 0 && candidateStream.channels > 0 &&
      stream.channels > candidateStream.channels)
    return false;

  // Codecs of equal priority are equally good but not interchangeable
  const int priority{StreamUtils::GetCodecPriority(stream.codecName)};
  const int candidatePriority{StreamUtils::GetCodecPriority(candidateStream.codecName)};
  if (priority == candidatePriority)
    return stream.codecName == candidateStream.codecName;

  return priority < candidatePriority;
}

// Subtitle streams have no comparable ordering of quality, so they have to match
bool IsStreamCovered(const SubtitleStreamInfo& stream, const SubtitleStreamInfo& candidateStream)
{
  // Compared as a whole rather than field by field, so a field added to SubtitleStreamInfo is
  // taken into account here without having to be added here too
  SubtitleStreamInfo comparable{stream};
  SubtitleStreamInfo comparableCandidate{candidateStream};
  comparable.flags = GetComparableFlags(comparable.flags);
  comparableCandidate.flags = GetComparableFlags(comparableCandidate.flags);

  return comparable == comparableCandidate;
}

// Whether every stream of subset has a distinct counterpart in superset that covers it. Streams are
// matched without regard to their position in the stream number table, as a playlist may list the
// same streams in a different order, to present a particular one first.
template<typename T>
bool AreStreamsContained(const std::vector<T>& subset, const std::vector<T>& superset)
{
  if (subset.size() > superset.size())
    return false;

  // A stream can only account for one of subset's streams, so that a playlist offering the same
  // stream twice is not contained in one offering it once
  std::vector<bool> matched(superset.size(), false);
  for (const T& stream : subset)
  {
    bool found{false};
    for (size_t i = 0; i < superset.size() && !found; ++i)
    {
      if (!matched[i] && IsStreamCovered(stream, superset[i]))
      {
        matched[i] = true;
        found = true;
      }
    }

    if (!found)
      return false;
  }

  return true;
}

// Whether playlist offers no audio or subtitle stream that candidate does not also offer, ie. it is
// the same content with a reduced set of streams.
// False when the streams of candidate are unknown, as nothing can then be concluded.
bool IsStreamSubset(const PlaylistInformation& playlist, const PlaylistInformation& candidate)
{
  if (candidate.audioStreams.empty() && candidate.pgStreams.empty())
    return false;

  return AreStreamsContained(playlist.audioStreams, candidate.audioStreams) &&
         AreStreamsContained(playlist.pgStreams, candidate.pgStreams);
}

template<std::ranges::input_range R>
bool ArePlaylistsConsecutive(const R& items)
{
  auto it = std::ranges::begin(items);
  auto end = std::ranges::end(items);

  if (it == end)
    return false; // empty

  auto prev = it->playlist;
  ++it;
  for (; it != end; ++it)
  {
    if (it->playlist != prev + 1)
      return false;
    prev = it->playlist;
  }

  return true;
}
} // namespace

void CDiscDirectoryHelper::StorePlayAllPlaylist(
    unsigned int playlistNumber,
    const PlaylistInformation& playlistInformation,
    const std::map<unsigned int, std::vector<unsigned int>>& playAllPlaylistClipMap)
{
  CLog::LogF(LOGDEBUG, "Potential play all playlist {}", playlistNumber);
  m_playAllPlaylists.insert(CandidatePlaylistInformation{
      .playlist = playlistNumber,
      .duration = playlistInformation.duration,
      .chapters = static_cast<unsigned int>(playlistInformation.chapters.size()),
      .clips = playlistInformation.clips,
      .languages = playlistInformation.languages});
  m_playAllPlaylistsMap[playlistNumber] = playAllPlaylistClipMap;
}

void CDiscDirectoryHelper::FindPlayAllPlaylists(const ClipMap& clips,
                                                const PlaylistMap& playlists,
                                                const Episodes& episodesOnDisc)
{
  // Look for a potential play all playlist (gives episode order)
  //
  // Assumptions
  //   1) The playlist has one clip at least MIN_EPISODE_DURATION long per episode on disc, and any
  //      shorter clip is intro/credits filler in one of the places a play all playlist puts it
  //      (see IsPotentialPlayAllPlaylist())
  //   2) Each episode clip will be in at least one other playlist (the individual episode playlist)
  //   3) Each potential individual episode playlist containing a clip from the potential play all playlist
  //      will have at most one other clip before/after
  //   4) The clips look like the episodes (see ArePlayAllPlaylistClipsEpisodes())

  // Only look for play all playlists if enough playlists and more than one episode on disc
  if (m_numEpisodes < 2 || playlists.size() < m_numEpisodes)
    return;

  for (const auto& [playlistNumber, playlistInformation] : playlists)
  {
    if (!IsPotentialPlayAllPlaylist(clips, playlistInformation, m_numEpisodes,
                                    m_minEpisodeDuration))
      continue;

    if (!ArePlayAllPlaylistClipsEpisodes(clips, playlistInformation, episodesOnDisc, m_numSpecials,
                                         m_minEpisodeDuration))
    {
      CLog::LogF(LOGDEBUG,
                 "Rejecting potential play all playlist {} - its clips are the wrong length to be "
                 "the episodes",
                 playlistNumber);
      continue;
    }

    std::map<unsigned int, std::vector<unsigned int>> playAllPlaylistClipMap;
    if (ProcessPlaylistClips(clips, playlists, playlistNumber, m_minEpisodeDuration,
                             playlistInformation, playAllPlaylistClipMap))
      StorePlayAllPlaylist(playlistNumber, playlistInformation, playAllPlaylistClipMap);
  }

  if (m_playAllPlaylists.empty())
    CLog::LogF(LOGDEBUG, "No play all playlists found");
}

std::optional<CDiscDirectoryHelper::PartialPlayAll> CDiscDirectoryHelper::FindPartialPlayAll(
    const ClipMap& clips,
    const PlaylistMap& playlists,
    const Episodes& episodesOnDisc,
    std::chrono::milliseconds minEpisodeDuration)
{
  // Look for a playlist that is like a play all playlist (see FindPlayAllPlaylists()) but for the
  // number of episodes (example Dad's Army S6D1 UK DVD). It could also be an episode made of
  // segments, or play extras. So there have to be as many other playlists as episodes, long enough
  // to be one and too short to be two, which leaves none for it to be.
  const size_t numEpisodes{episodesOnDisc.size()};
  if (std::ranges::any_of(episodesOnDisc, [](const Episode& e) { return e.iSeason == 0; }))
    return {}; // No way of telling which playlist is the special

  for (const auto& [playlistNumber, playlistInformation] : playlists)
  {
    const std::vector<size_t> positions{
        GetEpisodeClipPositions(clips, playlistInformation, minEpisodeDuration)};
    std::map<unsigned int, std::vector<unsigned int>> clipPlaylists;
    if (positions.size() < 2 || positions.size() >= numEpisodes ||
        !IsPlayAllPlaylistFillerRegular(playlistInformation.clips, positions) ||
        !ArePlayAllPlaylistClipsEpisodes(clips, playlistInformation, {}, 0, minEpisodeDuration) ||
        !ProcessPlaylistClips(clips, playlists, playlistNumber, minEpisodeDuration,
                              playlistInformation, clipPlaylists))
      continue;

    PartialPlayAll playAll{.playlist = playlistNumber, .played = {}, .others = {}};
    std::set<unsigned int> known{playlistNumber};
    std::set<unsigned int> episodeClips;
    std::chrono::milliseconds averageDuration{0ms};
    for (const size_t position : positions)
    {
      const unsigned int clip{playlistInformation.clips[position]};
      const auto& episodePlaylists{playAll.played.emplace_back(clipPlaylists[clip])};
      known.insert(episodePlaylists.begin(), episodePlaylists.end());
      episodeClips.insert(clip);
      averageDuration += clips.at(clip).duration;
    }
    averageDuration /= static_cast<int>(positions.size());

    // Copies of one another together
    std::map<std::pair<int64_t, std::vector<unsigned int>>, std::vector<unsigned int>> others;
    for (const auto& [playlist, information] : playlists)
    {
      if (information.duration >= minEpisodeDuration && !known.contains(playlist))
        others[{information.duration.count(), information.clips}].emplace_back(playlist);
    }
    if (episodeClips.size() + others.size() != numEpisodes ||
        episodeClips.size() != positions.size() ||
        !std::ranges::all_of(others,
                             [averageDuration](const auto& other)
                             {
                               const std::chrono::milliseconds duration{other.first.first};
                               return duration * 100 >=
                                          averageDuration *
                                              (100 - DURATION_TOLERANCE_SCRAPED_PERCENT) &&
                                      duration < averageDuration * 2;
                             }))
      continue;

    CLog::LogF(LOGDEBUG, "Playlist {} plays {} of the {} episodes", playlistNumber,
               positions.size(), numEpisodes);
    std::ranges::copy(others | std::views::values, std::back_inserter(playAll.others));
    return playAll;
  }
  return {};
}

void CDiscDirectoryHelper::FindGroups(const PlaylistMap& playlists, const Episodes& episodesOnDisc)
{
  // Look for groups of playlists - consecutively numbered playlists where the number of playlists
  //   is at least the number of episodes on disc
  // First generate map of all playlists >= minEpisodeDuration and not a play all playlist
  // Then generate array of all consecutive groups of playlists

  if (m_numEpisodes < 2)
  {
    CLog::LogF(LOGDEBUG, "No group search as single episode or specials only");
    return;
  }

  // Get all playlists(s) >= minEpisodeDuration and not a play all playlist
  PlaylistMap longPlaylists;
  std::ranges::copy_if(
      playlists, std::inserter(longPlaylists, longPlaylists.end()),
      [&](const PlaylistMapEntry& p)
      {
        const auto& [playlist, playlistInformation] = p;

        const auto playAllPlaylistNumbers{
            m_playAllPlaylists | std::views::transform(&CandidatePlaylistInformation::playlist)};

        return playlistInformation.duration >= m_minEpisodeDuration &&
               std::ranges::find(playAllPlaylistNumbers, playlist) == playAllPlaylistNumbers.end();
      });

  for (const auto& [playlist, playlistInformation] : longPlaylists)
  {
    CandidatePlaylistInformation groupPlaylist{
        .playlist = playlist,
        .duration = playlistInformation.duration,
        .chapters = static_cast<unsigned int>(playlistInformation.chapters.size()),
        .clips = playlistInformation.clips,
        .languages = playlistInformation.languages};
    if (!m_groups.empty() && m_groups.back().back().playlist == playlist - 1)
      m_groups.back().emplace_back(groupPlaylist);
    else
      m_groups.emplace_back(std::vector{groupPlaylist}); // New group
  }
  m_allGroups = m_groups;

  // Remove any groups that have less than m_numEpisodes playlists
  std::erase_if(m_groups, [this](const std::vector<CandidatePlaylistInformation>& group)
                { return group.size() < m_numEpisodes; });

  // See if there are exactly numEpisode playlists and no specials, in which case make a group.
  // Assumption has to be playlists match episodes in ascending order
  if (m_groups.empty() && m_numSpecials == 0)
  {
    CLog::LogF(LOGDEBUG, "Looking exact number of non-consecutive playlists");

    // Where there are more playlists than episodes, remove those whose durations are not within
    // 20% of any of the episodes, in the hope of leaving exactly numEpisodes of them
    if (longPlaylists.size() != m_numEpisodes && AnyEpisodeDurationKnown(episodesOnDisc))
    {
      std::erase_if(longPlaylists, [&episodesOnDisc](const PlaylistMapEntry& p)
                    { return !MatchesAnyEpisodeDuration(episodesOnDisc, p.second.duration); });
    }

    // Exactly numEpisodes playlists are the episodes, provided each matches the duration of the
    // episode in its position
    if (longPlaylists.size() == m_numEpisodes &&
        PlaylistsMatchEpisodeDurationsInOrder(longPlaylists, episodesOnDisc))
    {
      std::vector<CandidatePlaylistInformation> group;
      std::ranges::transform(longPlaylists, std::back_inserter(group),
                             [](const auto& PlaylistInformation) -> CandidatePlaylistInformation
                             {
                               const auto& [playlist, playlistInformation] = PlaylistInformation;
                               return {.playlist = playlist,
                                       .duration = playlistInformation.duration,
                                       .chapters = static_cast<unsigned int>(
                                           playlistInformation.chapters.size()),
                                       .clips = playlistInformation.clips,
                                       .languages = playlistInformation.languages};
                             });
      m_groups.emplace_back(std::move(group));
    }
  }

  // Make a group of the numEpisodes longest playlists (sorted by playlist)
  // This assumes the episodes occur in ascending playlist order
  // Exclude any playlists that might be play all playlists
  // Also exclude duplicate durations (added back later if needed)
  // Don't add to m_groups yet as it is only to be used if no other groups are found
  if (playlists.size() >= m_numEpisodes)
  {
    std::set<int64_t> seenDurations;
    std::vector<CandidatePlaylistInformation> candidates;
    candidates.reserve(playlists.size());
    std::ranges::copy_if(std::views::values(playlists) |
                             std::views::transform(
                                 [](const PlaylistInformation& p)
                                 {
                                   return CandidatePlaylistInformation{
                                       .playlist = p.playlist,
                                       .duration = p.duration,
                                       .chapters = static_cast<unsigned int>(p.chapters.size()),
                                       .clips = p.clips,
                                       .languages = p.languages};
                                 }) |
                             std::views::filter([this](const CandidatePlaylistInformation& cpi)
                                                { return !m_playAllPlaylists.contains(cpi); }),
                         std::back_inserter(candidates),
                         [&seenDurations](const CandidatePlaylistInformation& c) noexcept
                         { return seenDurations.insert(c.duration.count()).second; });

    m_nthLongestPlaylists.clear();
    m_nthLongestPlaylists.resize(m_numEpisodes);
    const auto sortResult = std::ranges::partial_sort_copy(
        candidates, m_nthLongestPlaylists,
        [](const CandidatePlaylistInformation& a, const CandidatePlaylistInformation& b)
        { return a.duration > b.duration; });

    // Fewer than m_numEpisodes playlists remain after excluding play-all/duplicate playlists
    if (sortResult.out != m_nthLongestPlaylists.end())
      m_nthLongestPlaylists.clear();
    else
      std::ranges::sort(m_nthLongestPlaylists, [&](const CandidatePlaylistInformation& a,
                                                   const CandidatePlaylistInformation& b)
                        { return a.playlist < b.playlist; });
  }

  if (m_groups.empty())
    CLog::LogF(LOGDEBUG, "No playlist groups found");
  else
    for (const auto& group : m_groups)
      CLog::LogF(LOGDEBUG, "Playlist group found from {} to {}", group.front().playlist,
                 group.back().playlist);
}

void CDiscDirectoryHelper::FindRelaxedPlayAllPlaylists(const PlaylistMap& playlists)
{
  // Look for a potential play all playlist (gives episode order)
  //
  // More relaxed assumptions than FindPlayAllPlaylists. Ignores clips.
  //   1) The playall playlist will be first and the episode playlists will be sequentially numbered
  //      after it as part of a group
  //   2) There will be at most n+1 playlists longer than the minimum episode duration
  //      (the playall playlist and the n episode playlists) in the group. There may be fewer if a
  //      playlist contains more than one episode (eg. a double episode), in which case each
  //      episode playlist must be a whole multiple of the shortest episode playlist and those
  //      multiples must account for all n episodes
  //   3) The sum of the durations of the episode playlists will be within 5% of the duration
  //      of the playall playlist

  // A group of two cannot be distinguished from a pair of episodes, so require at least the
  // playall playlist and two episode playlists
  static constexpr size_t MIN_RELAXED_PLAYALL_GROUP_SIZE{3};

  // Only look for play all playlists if enough playlists and more than one episode on disc and groups found
  if (m_numEpisodes < 2 || playlists.size() < MIN_RELAXED_PLAYALL_GROUP_SIZE || m_allGroups.empty())
    return;

  for (const auto& group : m_allGroups)
  {
    // Group is at most n+1 playlists
    if (group.size() < MIN_RELAXED_PLAYALL_GROUP_SIZE || group.size() > m_numEpisodes + 1)
      continue;

    // Group is consecutively numbered
    if (!ArePlaylistsConsecutive(group))
      continue;

    const unsigned int playAllPlaylist{group.front().playlist};
    const auto playAllPlaylistDuration{
        static_cast<int>(group.front().duration.count() / 1000)}; // For logging

    // Potential episode playlists duration's sum is within 5% of the playall playlist duration
    const std::chrono::milliseconds episodesDuration{std::accumulate(
        std::ranges::next(group.begin()), group.end(), std::chrono::milliseconds{0},
        [](auto acc, const CandidatePlaylistInformation& p) { return acc + p.duration; })};
    if (!CheckDurationsWithinTolerance(episodesDuration, group.front().duration,
                                       DURATION_TOLERANCE_RELAXED_PLAYALLPLAYLIST_PERCENT))
    {
      CLog::LogF(LOGDEBUG,
                 "Rejecting potential play all playlist {} duration {} - the {} following "
                 "playlist(s) in the group total {}",
                 playAllPlaylist, playAllPlaylistDuration, group.size() - 1,
                 static_cast<int>(episodesDuration.count() / 1000));
      continue;
    }

    // Each episode playlist must be a whole multiple of the shortest and the multiples must add
    // up to the number of episodes on disc. For a group of n+1 every multiple will be one.
    std::vector<CandidatePlaylistInformation> episodePlaylists(std::ranges::next(group.begin()),
                                                               group.end());
    if (!CalculateGroupMultiples(episodePlaylists, m_numEpisodes))
    {
      // CalculateGroupMultiples() fails either because a playlist is not a whole multiple of the
      // shortest episode playlist, or because the multiples do not add up to the number of
      // episodes on disc. The multiples are assigned either way, so report which it was.
      if (const auto& notMultiple{
              std::ranges::find(episodePlaylists, 0, &CandidatePlaylistInformation::multiple)};
          notMultiple != episodePlaylists.end())
      {
        CLog::LogF(
            LOGDEBUG,
            "Rejecting potential play all playlist {} duration {} - episode playlist {} "
            "duration {} is not a whole multiple of {} (the average shortest episode "
            "playlist in the group)",
            playAllPlaylist, playAllPlaylistDuration, notMultiple->playlist,
            static_cast<int>(notMultiple->duration.count() / 1000),
            static_cast<int>(CalculateAverageOfShortEpisodes(episodePlaylists).count() / 1000));
      }
      else
      {
        const auto multiples{episodePlaylists |
                             std::views::transform(&CandidatePlaylistInformation::multiple)};
        CLog::LogF(LOGDEBUG,
                   "Rejecting potential play all playlist {} duration {} - the {} following "
                   "playlist(s) in the group account for {} episode(s), not the {} on disc",
                   playAllPlaylist, playAllPlaylistDuration, episodePlaylists.size(),
                   std::accumulate(multiples.begin(), multiples.end(), 0), m_numEpisodes);
      }
      continue;
    }

    CLog::LogF(LOGDEBUG, "Potential play all playlist {} duration {} with {} episode playlist(s)",
               playAllPlaylist, playAllPlaylistDuration, episodePlaylists.size());
    for (const auto& episodePlaylist : episodePlaylists)
      CLog::LogF(LOGDEBUG, "Episode playlist {} duration {} contains {} episode(s)",
                 episodePlaylist.playlist,
                 static_cast<int>(episodePlaylist.duration.count() / 1000),
                 episodePlaylist.multiple);

    m_playAllPlaylistEpisodeMap[playAllPlaylist] = std::move(episodePlaylists);
  }

  if (m_playAllPlaylistEpisodeMap.empty())
    CLog::LogF(LOGDEBUG, "No play all playlists found using the relaxed method");
}

void CDiscDirectoryHelper::UsePlayAllPlaylistMethod(int episodeIndex, const PlaylistMap& playlists)
{
  if (m_playAllPlaylists.empty())
    return;

  CLog::LogF(LOGDEBUG, "Using Play All playlist method");

  // Get the playlist
  const auto& playlistInformation{*m_playAllPlaylists.begin()};
  const unsigned int playAllPlaylist{playlistInformation.playlist};
  CLog::LogF(LOGDEBUG, "Using candidate play all playlist {} duration {}", playAllPlaylist,
             static_cast<int>(playlistInformation.duration.count() / 1000));

  const auto& clipMapIt{m_playAllPlaylistsMap.find(playAllPlaylist)};
  if (clipMapIt == m_playAllPlaylistsMap.end())
  {
    CLog::LogF(LOGERROR, "Play all playlist {} missing in play all playlist map", playAllPlaylist);
    return;
  }
  const auto& playAllPlaylistClipMap{clipMapIt->second};

  // Find the clip for the episode(s). Specials come before episodes in episodesOnDisc.
  const int episodeOffset{episodeIndex - static_cast<int>(m_numSpecials)};

  // Walk the episode clips, skipping the play all playlist's intro/credits filler clips - those
  // were recorded with no episode playlists of their own (see ProcessPlaylistClips())
  unsigned int i{0};
  for (const unsigned int clip : playlistInformation.clips)
  {
    const auto& it{playAllPlaylistClipMap.find(clip)};
    if (it == playAllPlaylistClipMap.end())
    {
      CLog::LogF(LOGERROR, "Clip {} missing in play all playlist map", clip);
      return;
    }

    // Playlist(s) with that clip, from the map populated earlier
    const auto& singleEpisodePlaylists{it->second};
    if (singleEpisodePlaylists.empty())
      continue; // Filler clip

    if (m_allEpisodes == AllEpisodes::ALL || std::cmp_equal(i, episodeOffset))
    {
      CLog::LogF(LOGDEBUG, "Clip is {}", clip);

      for (const auto& singleEpisodePlaylist : singleEpisodePlaylists)
      {
        if (!playlists.contains(singleEpisodePlaylist))
        {
          CLog::LogF(LOGERROR, "Single episode playlist {} missing in playlist map",
                     singleEpisodePlaylist);
          return;
        }
        // Get playlist information
        const PlaylistInformation& singleEpisodePlaylistInformation{
            playlists.find(singleEpisodePlaylist)->second};

        CLog::LogF(LOGDEBUG, "Candidate playlist {} duration {}", singleEpisodePlaylist,
                   static_cast<int>(singleEpisodePlaylistInformation.duration.count() / 1000));

        m_candidatePlaylists.try_emplace(
            singleEpisodePlaylist,
            CandidatePlaylistInformation{.playlist = singleEpisodePlaylist,
                                         .index = i + m_numSpecials,
                                         .duration = singleEpisodePlaylistInformation.duration,
                                         .chapters = static_cast<unsigned int>(
                                             singleEpisodePlaylistInformation.chapters.size()),
                                         .clips = singleEpisodePlaylistInformation.clips,
                                         .languages = singleEpisodePlaylistInformation.languages});
      }
    }
    ++i;
  }
}

void CDiscDirectoryHelper::UseRelaxedPlayAllPlaylistMethod(int episodeIndex,
                                                           const PlaylistMap& playlists)
{
  if (m_playAllPlaylistEpisodeMap.empty())
    return;

  CLog::LogF(LOGDEBUG, "Using Relaxed Play All playlist method");

  // Get the playlist
  const auto& [playAllPlaylist, episodes]{*m_playAllPlaylistEpisodeMap.begin()};

  CLog::LogF(LOGDEBUG, "Using candidate play all playlist {}", playAllPlaylist);

  // Start at numSpecials as specials (S00) are before episodes in episodesOnDisc
  unsigned int index{m_numSpecials};
  for (const auto& episodePlaylist : episodes)
  {
    const unsigned int singleEpisodePlaylist{episodePlaylist.playlist};
    if (!playlists.contains(singleEpisodePlaylist))
    {
      CLog::LogF(LOGERROR, "Single episode playlist {} missing in playlist map",
                 singleEpisodePlaylist);
      return;
    }
    // Get playlist information
    const PlaylistInformation& singleEpisodePlaylistInformation{
        playlists.find(singleEpisodePlaylist)->second};

    // Where a playlist covers more than one episode, see if its chapters give the boundaries
    // between them. Only for a single episode, as one covering them all is the whole playlist.
    const EpisodeExtents episodeExtents{
        m_allEpisodes == AllEpisodes::SINGLE
            ? DivideMultipleEpisodePlaylist(singleEpisodePlaylistInformation,
                                            episodePlaylist.multiple, m_minEpisodeDuration)
            : EpisodeExtents{}};

    // A playlist may cover more than one episode (a double/triple episode)
    for (int i = 0; i < episodePlaylist.multiple; ++i)
    {
      if (m_allEpisodes == AllEpisodes::ALL || std::cmp_equal(index, episodeIndex))
      {
        CLog::LogF(LOGDEBUG, "Candidate playlist {} duration {}", singleEpisodePlaylist,
                   static_cast<int>(singleEpisodePlaylistInformation.duration.count() / 1000));

        // The extent of this episode within the playlist, when the chapters gave it
        const auto [episodeStart, episodeDuration]{
            GetEpisodeExtent(episodeExtents, static_cast<size_t>(i), singleEpisodePlaylist,
                             episodePlaylist.multiple)};

        m_candidatePlaylists.try_emplace(
            singleEpisodePlaylist,
            CandidatePlaylistInformation{.playlist = singleEpisodePlaylist,
                                         .index = index,
                                         .duration = singleEpisodePlaylistInformation.duration,
                                         .multiple = episodePlaylist.multiple,
                                         .chapters = static_cast<unsigned int>(
                                             singleEpisodePlaylistInformation.chapters.size()),
                                         .clips = singleEpisodePlaylistInformation.clips,
                                         .languages = singleEpisodePlaylistInformation.languages,
                                         .episodeStart = episodeStart,
                                         .episodeDuration = episodeDuration});
      }
      ++index;
    }
  }
}

void CDiscDirectoryHelper::UsePartialPlayAllOrder(int episodeIndex,
                                                  const Episodes& episodesOnDisc,
                                                  const PartialPlayAll& playAll,
                                                  const PlaylistMap& playlists)
{
  // The order in which the playlist plays its episodes, which isn't always that of their numbers
  // (example Hancock's Half Hour S2-3 UK DVD). The others may be numbered in any order as well.
  //
  // Assumptions
  //   1) At most one episode is numbered before that playlist and all it plays, and comes first
  //   2) Those numbered after them all come after them. If there are more, their order is unknown
  //      (the last two in the example are swapped)
  //   3) None is numbered in between, as nothing would tell where it belongs (example Hancock's
  //      Half Hour S5D1 UK DVD, where it is the last episode)
  //   4) Where an episode's duration is known, it matches the duration of its playlist. If one does
  //      not, the order is wrong for the others too
  std::set<unsigned int> known{playAll.playlist};
  for (const unsigned int playlist : playAll.played | std::views::join)
    known.insert(playlist);
  const auto isBefore{[&known](const std::vector<unsigned int>& copies)
                      { return copies.back() < *known.begin(); }};
  const auto isAfter{[&known](const std::vector<unsigned int>& copies)
                     { return copies.front() > *known.rbegin(); }};
  const size_t before{static_cast<size_t>(std::ranges::count_if(playAll.others, isBefore))};
  const size_t after{static_cast<size_t>(std::ranges::count_if(playAll.others, isAfter))};
  if (before > 1 || before + after != playAll.others.size())
  {
    CLog::LogF(LOGDEBUG, "Playlist {} does not tell the order of all the episodes",
               playAll.playlist);
    return;
  }

  std::map<size_t, std::vector<unsigned int>> episodes;
  for (size_t index{before}; const auto& copies : playAll.played)
    episodes[index++] = copies;
  if (before == 1)
    episodes[0] = *std::ranges::find_if(playAll.others, isBefore);
  if (after == 1)
    episodes[episodesOnDisc.size() - 1] = *std::ranges::find_if(playAll.others, isAfter);

  CandidatePlaylistsMap candidates;
  for (const auto& [index, copies] : episodes)
  {
    const Episode& episode{episodesOnDisc[index]};
    for (const unsigned int playlist : copies)
    {
      const PlaylistInformation& information{playlists.at(playlist)};
      if (episode.duration > 0 &&
          !CheckDurationsWithinTolerance(episode.duration * 1000ms, information.duration,
                                         DURATION_TOLERANCE_SCRAPED_PERCENT))
      {
        CLog::LogF(LOGDEBUG, "Playlist {} does not match episode {} duration {}", playlist,
                   episode.iEpisode, episode.duration);
        return;
      }
      if (m_allEpisodes == AllEpisodes::ALL || std::cmp_equal(index, episodeIndex))
      {
        candidates.try_emplace(
            playlist, CandidatePlaylistInformation{
                          .playlist = playlist,
                          .index = static_cast<unsigned int>(index),
                          .duration = information.duration,
                          .chapters = static_cast<unsigned int>(information.chapters.size()),
                          .clips = information.clips,
                          .languages = information.languages});
      }
    }
  }
  if (candidates.empty())
    return;

  CLog::LogF(LOGDEBUG, "Using the order of partial play all playlist {}", playAll.playlist);
  m_candidatePlaylists = std::move(candidates);
  ChooseSingleBestPlaylist(episodesOnDisc);
  AddIdenticalPlaylists(playlists);
}

void CDiscDirectoryHelper::UseLongOrCommonMethodForSingleEpisode(int episodeIndex,
                                                                 const PlaylistMap& playlists)
{
  // Method 2b - Need to think about the special case of only one episode on disc

  // Sort playlists by length
  PlaylistVector playlists_length;
  playlists_length.reserve(playlists.size());
  playlists_length.assign(playlists.begin(), playlists.end());
  std::ranges::sort(playlists_length,
                    [](const PlaylistVectorEntry& i, const PlaylistVectorEntry& j)
                    {
                      const auto& [i_playlist, i_playlistInformation] = i;
                      const auto& [j_playlist, j_playlistInformation] = j;
                      if (i_playlistInformation.duration == j_playlistInformation.duration)
                        return i_playlist < j_playlist;
                      return i_playlistInformation.duration > j_playlistInformation.duration;
                    });

  // Remove duplicate lengths (each episode may have more than one playlist with different languages)
  const auto& [first, last] = std::ranges::unique(
      playlists_length, {}, [](const PlaylistVectorEntry& i) { return i.second.duration; });
  playlists_length.erase(first, last);

  // See how many unique (different length) episode length(>= minEpisodeDuration) playlists there are
  auto episodeLengthPlaylists{
      playlists_length | std::views::filter([this](const PlaylistVectorEntry& p)
                                            { return p.second.duration >= m_minEpisodeDuration; })};

  // Look for common starting playlists
  constexpr std::array<unsigned int, 5> commonStartingPlaylists = {801, 800, 1, 811, 0};
  auto playlistsView{episodeLengthPlaylists | std::views::keys};
  const auto commonPlaylist{std::ranges::find_first_of(playlistsView, commonStartingPlaylists)};

  if (std::ranges::distance(episodeLengthPlaylists) == 1)
  {
    // If only one long playlist, then assume it's that
    const auto& [playlist, playlistInformation] = *episodeLengthPlaylists.begin();
    CLog::LogF(LOGDEBUG, "Single Episode - found using single long playlist method");
    CLog::LogF(LOGDEBUG, "Candidate playlist {}", playlist);
    m_candidatePlaylists.try_emplace(
        playlist, CandidatePlaylistInformation{
                      .playlist = playlist,
                      .index = m_allEpisodes == AllEpisodes::ALL ? m_numSpecials : episodeIndex,
                      .duration = playlistInformation.duration,
                      .chapters = static_cast<unsigned int>(playlistInformation.chapters.size()),
                      .clips = playlistInformation.clips,
                      .languages = playlistInformation.languages});
  }
  else if (commonPlaylist != playlistsView.end())
  {
    // Found a common playlist, so assume it's that
    const auto& playlistInformation{playlists.at(*commonPlaylist)};
    CLog::LogF(LOGDEBUG, "Single Episode - found using common playlist method");
    CLog::LogF(LOGDEBUG, "Candidate playlist {}", *commonPlaylist);
    m_candidatePlaylists.try_emplace(
        *commonPlaylist,
        CandidatePlaylistInformation{
            .playlist = *commonPlaylist,
            .index = m_allEpisodes == AllEpisodes::ALL ? m_numSpecials : episodeIndex,
            .duration = playlistInformation.duration,
            .chapters = static_cast<unsigned int>(playlistInformation.chapters.size()),
            .clips = playlistInformation.clips,
            .languages = playlistInformation.languages});
  }
}

std::vector<std::vector<CDiscDirectoryHelper::CandidatePlaylistInformation>> CDiscDirectoryHelper::
    GetGroupsWithoutDuplicates(const std::vector<std::vector<CandidatePlaylistInformation>>& groups)
{
  std::vector<std::vector<CandidatePlaylistInformation>> uniqueGroups;
  for (const auto& playlistGroup : groups)
  {
    // A playlist is a duplicate of another in its group when it offers the same clips for the same
    // length
    std::set<std::pair<int64_t, std::vector<unsigned int>>> seenPlaylists;
    auto CandidatePlaylistInformationNotDuplicate{
        [&seenPlaylists](const CandidatePlaylistInformation& c)
        { return seenPlaylists.insert({c.duration.count(), c.clips}).second; }};

    std::ranges::copy_if(playlistGroup, std::back_inserter(uniqueGroups.emplace_back()),
                         CandidatePlaylistInformationNotDuplicate);
  }
  return uniqueGroups;
}

void CDiscDirectoryHelper::GetPlaylistsFromGroup(
    int episodeIndex, const std::vector<CandidatePlaylistInformation>& group)
{
  const int episodeOffset{episodeIndex - static_cast<int>(m_numSpecials)};
  for (unsigned int i = 0; i < m_numEpisodes; ++i)
  {
    if (m_allEpisodes != AllEpisodes::ALL &&
        std::cmp_not_equal(i, episodeOffset)) // Specials before episodes in episodesOnDisc
      continue;

    m_candidatePlaylists.try_emplace(group[i].playlist,
                                     CandidatePlaylistInformation{.playlist = group[i].playlist,
                                                                  .index = i + m_numSpecials,
                                                                  .duration = group[i].duration,
                                                                  .chapters = group[i].chapters,
                                                                  .clips = group[i].clips,
                                                                  .languages = group[i].languages});
    CLog::LogF(LOGDEBUG, "Candidate playlist {}", group[i].playlist);
  }
}

bool CDiscDirectoryHelper::CheckGroupDurations(
    const std::vector<CandidatePlaylistInformation>& group,
    const Episodes& episodesOnDisc,
    int durationTolerancePercent) const
{
  return std::ranges::all_of(std::views::iota(0u, m_numEpisodes),
                             [&](const unsigned i)
                             {
                               const auto& episode = episodesOnDisc[i + m_numSpecials];
                               return CheckDurationsWithinTolerance(episode.duration * 1000ms,
                                                                    group[i].duration,
                                                                    durationTolerancePercent);
                             });
}

bool CDiscDirectoryHelper::CheckGroupDurations(
    const std::vector<CandidatePlaylistInformation>& groupA,
    const std::vector<CandidatePlaylistInformation>& groupB,
    int durationTolerancePercent) const
{
  return std::ranges::all_of(std::views::iota(0u, m_numEpisodes),
                             [&](const unsigned i)
                             {
                               return CheckDurationsWithinTolerance(groupA[i].duration,
                                                                    groupB[i].duration,
                                                                    durationTolerancePercent);
                             });
}

// Whether each playlist of a group is of a length consistent with the episodes it would cover.
//
// A group here has fewer playlists than there are episodes, as a playlist may cover several of
// them, so the playlists cannot be compared with the episodes one for one as CheckGroupDurations()
// does. Divide each playlist's duration by the number of episodes it covers instead, and compare
// that with each of them. Only the check episodes scraped so far (no duration otherwise)
bool CDiscDirectoryHelper::CheckGroupMultipleDurations(
    const std::vector<CandidatePlaylistInformation>& group, const Episodes& episodesOnDisc) const
{
  size_t index{m_numSpecials}; // Specials (S00) are before episodes in episodesOnDisc
  for (const auto& playlist : group)
  {
    if (playlist.multiple < 1)
      return false;

    const std::chrono::milliseconds episodeFromPlaylistDuration{playlist.duration /
                                                                playlist.multiple};
    for (int i = 0; i < playlist.multiple; ++i, ++index)
    {
      if (index >= episodesOnDisc.size())
        return false;

      const std::chrono::milliseconds scrapedDuration{episodesOnDisc[index].duration * 1000ms};
      if (scrapedDuration > 0ms &&
          !CheckDurationsWithinTolerance(scrapedDuration, episodeFromPlaylistDuration,
                                         DURATION_TOLERANCE_SCRAPED_PERCENT))
      {
        CLog::LogF(LOGDEBUG,
                   "Rejecting group - playlist {} covers {} episode(s) at {} each, which does not "
                   "match episode {} duration {}",
                   playlist.playlist, playlist.multiple,
                   static_cast<int>(episodeFromPlaylistDuration.count() / 1000),
                   episodesOnDisc[index].iEpisode, episodesOnDisc[index].duration);
        return false;
      }
    }
  }

  return true;
}

// Decide if the group identified is likely to contain the episodes
// We might be in a position where we have a group of shorter playlists but the actual episode (longer)
// playlists are not in a group
bool CDiscDirectoryHelper::CheckGroup(const std::vector<CandidatePlaylistInformation>& group,
                                      const Episodes& episodesOnDisc) const
{
  // If we have episode durations in episodesOnDisc
  if (std::ranges::all_of(episodesOnDisc | std::views::drop(m_numSpecials),
                          [](const Episode& e) { return e.duration > 0; }))
  {
    // First check they are within tolerance of the durations in the group
    // This makes it likely the group represents the episodes
    if (CheckGroupDurations(group, episodesOnDisc))
      return true;

    // Now see if the durations of the longest playlists are within tolerance of the expected episodes on disc
    // If so, this probably isn't a valid group
    if (!m_nthLongestPlaylists.empty() &&
        CheckGroupDurations(m_nthLongestPlaylists, episodesOnDisc))
      return false;

    // Scraped durations can be well off. But if the longest playlists come near them, and are at
    // least three times as long as the group's, then the group is of extras (example The Penguin
    // S1D3 UK BD)
    if (!m_nthLongestPlaylists.empty() &&
        CheckGroupDurations(m_nthLongestPlaylists, episodesOnDisc,
                            DURATION_TOLERANCE_SCRAPED_PERCENT) &&
        std::ranges::all_of(std::views::iota(0u, m_numEpisodes), [&](const unsigned i)
                            { return group[i].duration * 3 <= m_nthLongestPlaylists[i].duration; }))
      return false;
  }
  else
  {
    // If we don't have all durations (often the case as they are loaded sequentially by the scraper)
    if (!m_nthLongestPlaylists.empty())
    {
      // Compare the longest playlist group to this group
      // Use a more relaxed tolerance (arbitrarily chosen)
      constexpr int RELAXED_DURATION_TOLERANCE_PERCENT = 40;
      if (!CheckGroupDurations(m_nthLongestPlaylists, group, RELAXED_DURATION_TOLERANCE_PERCENT))
        return false; // This probably isn't a valid group
    }
  }

  return true;
}

void CDiscDirectoryHelper::UseGroupMethod(int episodeIndex,
                                          const Episodes& episodesOnDisc,
                                          const PlaylistMap& playlists)
{
  // Method 2ai - More than one episode on disc

  // Use groups and find nth playlist (or all for all episodes) in group
  // Groups are already contain at least numEpisodes playlists of minimum duration
  // Firstly look just at groups that contain exactly numEpisodes playlists
  // Having removed duplicates
  CLog::LogF(LOGDEBUG, "Using group method - exact number of playlists");

  const std::vector groups{GetGroupsWithoutDuplicates(m_groups)};
  for (const auto& group : groups)
  {
    if (group.size() != m_numEpisodes)
      continue;

    if (!CheckGroup(group, episodesOnDisc))
      continue;

    GetPlaylistsFromGroup(episodeIndex, group);
  }

  if (m_candidatePlaylists.empty())
  {
    // Now look for groups that contain same/more than numEpisodes playlists (with duplicates)
    // Check that the first numEpisodes playlists have a duration within 20% of the desired episode
    // Exclude episodes with 0 duration as this will skew results
    CLog::LogF(LOGDEBUG, "Using group method - relaxed number of playlists");
    std::chrono::milliseconds episodeDuration;
    if (m_allEpisodes == AllEpisodes::ALL)
      episodeDuration = GetAverageEpisodeDuration(episodesOnDisc);
    else
      episodeDuration = episodesOnDisc[episodeIndex].duration * 1000ms;

    if (episodeDuration > 0ms)
    {
      for (const auto& group : m_groups)
      {
        if (group.size() < m_numEpisodes)
          continue;

        // Check duration
        if (!std::ranges::all_of(
                group | std::views::take(m_numEpisodes) |
                    std::views::transform(&CandidatePlaylistInformation::duration),
                [episodeDuration](const std::chrono::milliseconds playlistDuration)
                { return CheckDurationsWithinTolerance(episodeDuration, playlistDuration); }))
          continue;

        GetPlaylistsFromGroup(episodeIndex, group);
      }
    }
  }

  if (m_candidatePlaylists.empty() && !m_nthLongestPlaylists.empty())
  {
    // Now use the longest playlists
    // These should not be sequential (as they would have been handled above)
    if (std::ranges::adjacent_find(
            m_nthLongestPlaylists,
            [](const CandidatePlaylistInformation& a, const CandidatePlaylistInformation& b)
            { return b.playlist != a.playlist + 1; }) != m_nthLongestPlaylists.end())
    {
      // Now ensure there are no other playlists of similar length to the longest
      // Get the next longest playlist
      //
      // A playlist offering the same clips for the same length as one already chosen is another
      // copy of that episode rather than a rival for it, so it is left out - a disc commonly offers
      // each episode several times over, once per set of audio and subtitle streams, and those
      // copies must not be taken for other playlists of a similar length
      const auto isCopyOfChosenPlaylist{
          [this](const PlaylistInformation& p)
          {
            return std::ranges::any_of(m_nthLongestPlaylists,
                                       [&p](const CandidatePlaylistInformation& chosen)
                                       {
                                         return chosen.playlist != p.playlist &&
                                                chosen.duration == p.duration &&
                                                chosen.clips == p.clips;
                                       });
          }};

      std::vector<PlaylistInformation> tmp;
      tmp.reserve(playlists.size());
      std::ranges::copy(playlists | std::views::values |
                            std::views::filter(
                                [this, &isCopyOfChosenPlaylist](const PlaylistInformation& p) {
                                  return !m_playAllPlaylists.contains(p.playlist) &&
                                         !isCopyOfChosenPlaylist(p);
                                }),
                        std::back_inserter(tmp));

      // If there is no playlist beyond the m_nthLongestPlaylists ones, there is nothing
      // to compare against, so there cannot be a next playlist of similar length
      bool nextPlaylistIsClose{false};
      if (tmp.size() > m_nthLongestPlaylists.size())
      {
        std::ranges::nth_element(tmp,
                                 tmp.begin() + static_cast<unsigned>(m_nthLongestPlaylists.size()),
                                 [](const PlaylistInformation& a, const PlaylistInformation& b)
                                 { return a.duration > b.duration; });

        const auto lengthNext{tmp[m_nthLongestPlaylists.size()].duration};
        const auto length{std::ranges::min_element(m_nthLongestPlaylists, {},
                                                   &CandidatePlaylistInformation::duration)
                              ->duration};
        nextPlaylistIsClose = CheckDurationsWithinTolerance(length, lengthNext);
      }

      // If the next longest playlist is close to those in nthLongestPlaylists then
      // we cannot be certain the nthLongestPlaylists are the episodes
      if (!nextPlaylistIsClose)
        if (CheckGroup(m_nthLongestPlaylists, episodesOnDisc))
          GetPlaylistsFromGroup(episodeIndex, m_nthLongestPlaylists);
    }
  }

  if (m_candidatePlaylists.empty())
    CLog::LogF(LOGDEBUG, "No candidate playlists found");
}

namespace
{
// A playlist containing more than one episode is normally shorter than the individual episode
// playlists for those episodes added together, because the intro/recap/end credits that each
// single episode playlist carries appear only once. Every additional episode in the playlist
// omits another set, so the shortfall that can be tolerated grows with the number of episodes.
//
// In the other direction there is nothing to omit - a multiple episode playlist should not be
// materially longer than the individual episode playlists added together. So the upper bound is
// a fixed percentage that does not grow with the number of episodes.

// Both bounds are a percentage of the whole multiple
constexpr double MULTIPLE_UPPER_TOLERANCE_PERCENT{5.0};
constexpr double MULTIPLE_LOWER_TOLERANCE_PERCENT{15.0};

// The lower tolerance is increased by this factor for each episode in the playlist beyond the
// first (ie. 15%, 16.5%, 18.15%, ...), up to a maximum
constexpr double MULTIPLE_LOWER_TOLERANCE_GROWTH_FACTOR{1.1};
constexpr double MULTIPLE_LOWER_TOLERANCE_MAX_PERCENT{50.0};

// The range of multiples of a single episode's duration that a playlist containing the given
// number of episodes may occupy
constexpr std::pair<double, double> MultipleBounds(int episodes)
{
  double lowerTolerancePercent{MULTIPLE_LOWER_TOLERANCE_PERCENT};
  for (int episode = 1; episode < episodes; ++episode)
    lowerTolerancePercent *= MULTIPLE_LOWER_TOLERANCE_GROWTH_FACTOR;
  lowerTolerancePercent = std::min(lowerTolerancePercent, MULTIPLE_LOWER_TOLERANCE_MAX_PERCENT);

  const auto count{static_cast<double>(episodes)};
  return {count * (1.0 - lowerTolerancePercent / 100.0),
          count * (1.0 + MULTIPLE_UPPER_TOLERANCE_PERCENT / 100.0)};
}

// Returns the number of episodes that duration represents as a multiple of averageShortest, or 0
// if it does not fall within the tolerated range for any number of episodes.
// A playlist cannot hold more episodes than there are on the disc. The ranges are disjoint for
// the first few multiples but begin to overlap as the tolerated shortfall accumulates, so search
// ascending and take the fewest episodes that fit.
int CalculateMultiple(std::chrono::milliseconds duration,
                      std::chrono::milliseconds averageShortest,
                      unsigned int numEpisodes)
{
  if (averageShortest <= 0ms || duration <= 0ms)
    return 0;

  const double multiple{static_cast<double>(duration.count()) /
                        static_cast<double>(averageShortest.count())};

  for (int episodes = 1; std::cmp_less_equal(episodes, numEpisodes); ++episodes)
  {
    const auto [lower, upper]{MultipleBounds(episodes)};
    if (multiple >= lower && multiple <= upper)
      return episodes;
  }

  return 0;
}
} // namespace

std::chrono::milliseconds CDiscDirectoryHelper::CalculateAverageOfShortEpisodes(
    const std::vector<CandidatePlaylistInformation>& group)
{
  constexpr double SHORTEST_PERCENT{20.0};

  auto nonZero{group | std::views::filter([](const CandidatePlaylistInformation& p)
                                          { return p.duration > 0ms; })};
  if (nonZero.empty())
    return 0ms;

  // Find shortest playlist in group
  const std::chrono::milliseconds shortest = std::ranges::min(
      nonZero | std::views::transform(&CandidatePlaylistInformation::duration), {});

  // Then calculate the average of shortest (within 20% of the shortest) playlists
  const auto threshold = shortest * (1 + (SHORTEST_PERCENT / 100));
  std::vector<std::chrono::milliseconds> groupDurations;
  for (const auto& p : nonZero)
  {
    if (p.duration < threshold)
      groupDurations.push_back(p.duration);
  }

  if (groupDurations.empty())
    return 0ms;

  const std::chrono::milliseconds averageShortest{
      std::accumulate(groupDurations.begin(), groupDurations.end(), 0ms) /
      static_cast<long long>(groupDurations.size())};

  return averageShortest;
}

// Assign each playlist in the group the number of episodes it is likely to contain, being the
// whole multiple of the average shortest playlist in the group that its duration represents.
// Returns false unless every playlist is such a multiple and the multiples account for exactly
// numEpisodes episodes.
bool CDiscDirectoryHelper::CalculateGroupMultiples(std::vector<CandidatePlaylistInformation>& group,
                                                   unsigned int numEpisodes)
{
  const std::chrono::milliseconds averageShortest{CalculateAverageOfShortEpisodes(group)};

  for (auto& playlist : group)
    playlist.multiple = CalculateMultiple(playlist.duration, averageShortest, numEpisodes);

  // Check there are no playlists that are not a multiple
  if (std::ranges::any_of(group,
                          [](const CandidatePlaylistInformation& i) { return i.multiple == 0; }))
    return false;

  // Check that multiples add up to numEpisodes
  auto groupMultiples{group | std::views::transform(&CandidatePlaylistInformation::multiple)};
  return std::accumulate(groupMultiples.begin(), groupMultiples.end(), 0) ==
         static_cast<int>(numEpisodes);
}

void CDiscDirectoryHelper::UseGroupsWithMultiplesMethod(int episodeIndex,
                                                        const Episodes& episodesOnDisc,
                                                        const PlaylistMap& playlists)
{
  // No groups of numEpisodes length so see if there could be double episode playlists
  // Assume more than one playlist
  CLog::LogF(LOGDEBUG, "Using groups with multiples method");
  for (auto& group : GetGroupsWithoutDuplicates(m_allGroups))
  {
    if (!CalculateGroupMultiples(group, m_numEpisodes))
      continue;

    // The multiples adding up does not make the group the episodes - a run of extras can do that
    // too, so check the playlists are of a length to hold the episodes they would be given
    if (!CheckGroupMultipleDurations(group, episodesOnDisc))
      continue;

    // Save candidate episode(s)
    unsigned int index{
        m_numSpecials}; // Start at numSpecials as specials (S00) are before episodes in episodesOnDisc
    for (const auto& playlist : group)
    {
      auto playlistInformation{playlist};

      if (!playlists.contains(playlist.playlist))
      {
        CLog::LogF(LOGERROR, "Playlist {} missing in playlist map", playlist.playlist);
        return;
      }

      // Where a playlist covers more than one episode, see if its chapters give the boundaries
      // between them. Only for a single episode, as one covering them all is the whole playlist.
      const EpisodeExtents episodeExtents{
          m_allEpisodes == AllEpisodes::SINGLE
              ? DivideMultipleEpisodePlaylist(playlists.find(playlist.playlist)->second,
                                              playlist.multiple, m_minEpisodeDuration)
              : EpisodeExtents{}};

      for (int i = 0; i < playlist.multiple; ++i)
      {
        if (m_allEpisodes == AllEpisodes::ALL || std::cmp_equal(index, episodeIndex))
        {
          playlistInformation.index = index;
          std::tie(playlistInformation.episodeStart, playlistInformation.episodeDuration) =
              GetEpisodeExtent(episodeExtents, static_cast<size_t>(i), playlist.playlist,
                               playlist.multiple);
          m_candidatePlaylists.try_emplace(playlist.playlist, playlistInformation);
          CLog::LogF(LOGDEBUG, "Candidate playlist {} for episode {}", playlist.playlist,
                     episodesOnDisc[index].iEpisode);
        }
        ++index;
      }
    }
    break;
  }

  if (m_candidatePlaylists.empty())
    CLog::LogF(LOGDEBUG, "No candidate playlists found");
}

void CDiscDirectoryHelper::UseSinglePlaylistMethod(int episodeIndex,
                                                   const Episodes& episodesOnDisc,
                                                   const ClipMap& clips,
                                                   const PlaylistMap& playlists)
{
  // Method 3 - Some discs author the episodes as a single playlist made up of one clip per episode,
  //            with no individual episode playlists at all, so there is nothing for the play-all
  //            playlist or group methods to point at (example Tin Man S1D1 UK BD). On others it is
  //            one clip, and only the chapters tell the episodes apart (example Zentrix D1 UK DVD).
  //
  // Assumptions
  //   1) There is exactly one playlist at least the minimum episode duration long
  //   2) It has one clip per episode on disc, each at least the minimum episode duration long, or
  //      its chapters divide it evenly into as many parts as there are episodes on disc. Failing
  //      that, exactly one playlist is long enough for all the episodes, and has as many chapters
  //      of the length of its last one, each of which ends an episode
  //   3) Where an episode's duration is known, it matches the duration of the clip or part in its
  //      position
  //   4) The clips or parts are in episode order

  if (m_numSpecials > 0)
    return; // No way of telling which clip or part is the special

  // The only playlist of at least the given length, or none if there are more
  const auto findOnly{
      [&playlists](std::chrono::milliseconds minDuration) -> const PlaylistInformation*
      {
        const PlaylistInformation* only{nullptr};
        for (const auto& information : playlists | std::views::values)
        {
          if (information.duration < minDuration)
            continue;
          if (only)
            return nullptr;
          only = &information;
        }
        return only;
      }};

  const PlaylistInformation* playlist{findOnly(m_minEpisodeDuration)};
  const bool isClipPerEpisode{playlist && playlist->clips.size() == m_numEpisodes};
  EpisodeExtents episodeExtents;
  if (playlist)
    episodeExtents =
        isClipPerEpisode
            ? DivideClipsIntoEpisodes(*playlist, clips, episodesOnDisc, m_minEpisodeDuration)
            : DivideChaptersEvenly(*playlist, episodesOnDisc, m_minEpisodeDuration);
  if (episodeExtents.empty() && !isClipPerEpisode)
  {
    playlist = findOnly(m_minEpisodeDuration * m_numEpisodes);
    if (playlist)
      episodeExtents = DivideChaptersByEndings(*playlist, episodesOnDisc, m_minEpisodeDuration);
  }
  if (episodeExtents.empty())
    return;

  const PlaylistInformation& information{*playlist};

  CLog::LogF(LOGDEBUG, "Using single playlist with episode {} method",
             isClipPerEpisode ? "clips" : "chapters");

  // Save the candidate episode. Only one entry can be stored, as m_candidatePlaylists is keyed on
  // playlist and every episode here shares the same playlist. When all episodes are wanted, the
  // playlist is returned once, covering them all.
  const unsigned int index{
      m_allEpisodes == AllEpisodes::SINGLE ? static_cast<unsigned int>(episodeIndex) : 0u};

  CLog::LogF(LOGDEBUG, "Candidate playlist {} for episode {}", information.playlist,
             episodesOnDisc[index].iEpisode);

  const auto [episodeStart,
              episodeDuration]{m_allEpisodes == AllEpisodes::SINGLE
                                   ? GetEpisodeExtent(episodeExtents, index, information.playlist,
                                                      static_cast<int>(m_numEpisodes))
                                   : EpisodeExtent{0ms, 0ms}};

  m_candidatePlaylists.try_emplace(
      information.playlist, CandidatePlaylistInformation{
                                .playlist = information.playlist,
                                .index = index,
                                .duration = information.duration,
                                .chapters = static_cast<unsigned int>(information.chapters.size()),
                                .clips = information.clips,
                                .languages = information.languages,
                                .episodeStart = episodeStart,
                                .episodeDuration = episodeDuration});
}

void CDiscDirectoryHelper::UseShortEpisodesMethod(int episodeIndex,
                                                  const Episodes& episodesOnDisc,
                                                  const ClipMap& clips,
                                                  const PlaylistMap& playlists)
{
  // The minimum duration is there to pass over extras, and with them it passes over episodes that
  // are as short (example Paddington (1976) UK DVDs). If they are known to be, look for them with a
  // lower one.
  //
  // Assumptions
  //   1) There is a play all playlist, or there is exactly one playlist of the length of an episode
  //      for each of them, in episode order, and no other that could be one, or a single playlist
  //      holds them all. Otherwise nothing tells the episodes from extras
  //   2) There is no special, as that could be any of them
  const std::chrono::milliseconds lowered{
      LowerMinEpisodeDuration(episodesOnDisc, m_minEpisodeDuration)};
  if (m_numSpecials > 0 || lowered >= m_minEpisodeDuration)
    return;

  CLog::LogF(LOGDEBUG, "Using short episodes method with a minimum duration of {}",
             static_cast<int>(lowered.count() / 1000));
  m_minEpisodeDuration = lowered;
  FindPlayAllPlaylists(clips, playlists, episodesOnDisc);
  if (m_playAllPlaylists.size() == 1)
    UsePlayAllPlaylistMethod(episodeIndex, playlists);
  else
  {
    PlaylistMap episodePlaylists;
    std::vector<CandidatePlaylistInformation> group;
    bool isOtherPossible{false};
    std::set<std::pair<int64_t, std::vector<unsigned int>>> seenPlaylists;
    for (const auto& [playlist, information] : playlists)
    {
      if (m_playAllPlaylists.contains(playlist) ||
          !seenPlaylists.insert({information.duration.count(), information.clips}).second)
        continue;

      const bool isShort{information.duration < m_minEpisodeDuration};
      if (isShort || !MatchesAnyEpisodeDuration(episodesOnDisc, information.duration))
      {
        // It could still be an episode whose duration is well off or, unless it is as short as a
        // logo or menu, is not known yet
        isOtherPossible |= std::ranges::any_of(
            episodesOnDisc,
            [&information, isShort](const Episode& e)
            {
              return (e.duration == 0 && !isShort) ||
                     CheckDurationsWithinTolerance(e.duration * 1000ms, information.duration,
                                                   DURATION_TOLERANCE_SCRAPED_PERCENT);
            });
        continue;
      }

      episodePlaylists.try_emplace(playlist, information);
      group.emplace_back(CandidatePlaylistInformation{
          .playlist = playlist,
          .duration = information.duration,
          .chapters = static_cast<unsigned int>(information.chapters.size()),
          .clips = information.clips,
          .languages = information.languages});
    }

    if (group.empty())
      UseSinglePlaylistMethod(episodeIndex, episodesOnDisc, clips, playlists);
    else if (group.size() == m_numEpisodes && !isOtherPossible &&
             PlaylistsMatchEpisodeDurationsInOrder(episodePlaylists, episodesOnDisc))
      GetPlaylistsFromGroup(episodeIndex, group);
  }

  ChooseSingleBestPlaylist(episodesOnDisc);
  AddIdenticalPlaylists(playlists);
}

void CDiscDirectoryHelper::ChooseSingleBestPlaylist(const Episodes& episodesOnDisc)
{
  // Rebuild candidatePlaylists
  auto oldCandidatePlaylists{std::move(m_candidatePlaylists)};
  m_candidatePlaylists.clear();

  // Loop through each episode (in case of all episodes)
  // Generate set of indexes of episode entry in episodesOnDisc
  const auto indexView{oldCandidatePlaylists | std::views::values |
                       std::views::transform(&CandidatePlaylistInformation::index)};
  std::set<unsigned int> indexes(indexView.begin(), indexView.end());

  // Loop through each index (episode) and find the playlist with the closest duration
  for (unsigned int currentEpisodeIndex : indexes)
  {
    std::chrono::milliseconds duration{episodesOnDisc[currentEpisodeIndex].duration * 1000};

    // If episode length not known, ensure the longest playlist selected
    if (duration == 0ms)
      duration = std::chrono::milliseconds::max();

    auto filter{oldCandidatePlaylists |
                std::views::filter([currentEpisodeIndex](const auto& p)
                                   { return p.second.index == currentEpisodeIndex; }) |
                std::views::values};
    auto filteredCandidatePlaylists{std::vector(filter.begin(), filter.end())};

    for (auto& playlistInformation : filteredCandidatePlaylists)
      playlistInformation.durationDelta = abs(playlistInformation.duration - duration);

    // Sort descending based on number of chapters and ascending by relative difference in duration
    std::ranges::sort(
        filteredCandidatePlaylists,
        [](const CandidatePlaylistInformation& p, const CandidatePlaylistInformation& q)
        {
          if (p.chapters == q.chapters)
            return p.durationDelta < q.durationDelta;
          return p.chapters > q.chapters;
        });

    // Keep the playlist with most chapters and closest duration
    if (filteredCandidatePlaylists.empty())
    {
      CLog::LogF(LOGDEBUG, "No candidate playlists found for episode index {}",
                 currentEpisodeIndex);
      return;
    }
    const unsigned int playlist{filteredCandidatePlaylists[0].playlist};
    m_candidatePlaylists.try_emplace(playlist, filteredCandidatePlaylists[0]);

    CLog::LogF(LOGDEBUG,
               "Remaining candidate playlist (closest in duration) is {} for episode index {}",
               playlist, currentEpisodeIndex);
  }
}

void CDiscDirectoryHelper::AddIdenticalPlaylists(const PlaylistMap& playlists)
{
  // Collect the additions separately, so newly added playlists are not themselves
  // used as candidates to match against
  CandidatePlaylistsMap identicalPlaylists;

  for (const auto& [candidatePlaylist, candidatePlaylistInformation] : m_candidatePlaylists)
  {
    const auto candidate{playlists.find(candidatePlaylist)};

    // Find all other playlists of same duration with same clips
    for (const auto& [playlist, playlistInformation] : playlists)
    {
      if (playlist != candidatePlaylist &&
          candidatePlaylistInformation.duration == playlistInformation.duration &&
          candidatePlaylistInformation.languages != playlistInformation.languages &&
          candidatePlaylistInformation.clips == playlistInformation.clips)
      {
        // A playlist offering no streams the candidate does not already offer is a reduced
        // presentation of the same content rather than an alternative, so there is nothing to
        // choose between them
        if (candidate != playlists.end() && IsStreamSubset(playlistInformation, candidate->second))
        {
          CLog::LogF(LOGDEBUG,
                     "Ignoring playlist {} - its streams are a subset of those of playlist {}",
                     playlist, candidatePlaylist);
          continue;
        }

        CLog::LogF(LOGDEBUG, "Adding playlist {} as same duration and clips as playlist {}",
                   playlist, candidatePlaylist);

        // Copy the candidate but with this playlist's own number and languages
        CandidatePlaylistInformation identicalPlaylistInformation{candidatePlaylistInformation};
        identicalPlaylistInformation.playlist = playlist;
        identicalPlaylistInformation.chapters =
            static_cast<unsigned int>(playlistInformation.chapters.size());
        identicalPlaylistInformation.languages = playlistInformation.languages;
        identicalPlaylists.try_emplace(playlist, identicalPlaylistInformation);
      }
    }
  }

  m_candidatePlaylists.merge(identicalPlaylists);
}

void CDiscDirectoryHelper::FindCandidatePlaylists(const Episodes& episodesOnDisc,
                                                  int episodeIndex,
                                                  const ClipMap& clips,
                                                  const PlaylistMap& playlists)
{
  // At this stage we have a number of ways of trying to determine the correct playlist for an episode
  //
  // 1) Using a 'Play All' playlist, if present.
  //
  // 2ai) Using the longest playlists that are consecutive, using the playlist in the nth position.
  //      Taking into account that there may be multiple episodes in a single playlist.
  //
  // 2aii) If there are no consecutive playlist groups but the number of possible playlists equals the number of episodes
  //       then consider that a group even if not consecutive.
  //
  // 2b) For single episode discs, look for the longest playlist.
  //     There are some discs where there are extras that are longer than the episode itself, in this case
  //     we look for the playlist with a common starting number (eg. 1, 800 etc..)
  //
  // 3) Using a single playlist that holds every episode as a clip, or as a run of chapters, where
  //    the disc has no individual episode playlists at all.

  if (m_allEpisodes == AllEpisodes::ALL)
    CLog::LogF(LOGDEBUG, "Looking for all episodes on disc");

  m_candidatePlaylists.clear();
  m_candidateSpecials.clear();

  if (m_playAllPlaylists.size() == 1)
    UsePlayAllPlaylistMethod(episodeIndex, playlists);
  else if (m_playAllPlaylistEpisodeMap.size() == 1)
    UseRelaxedPlayAllPlaylistMethod(episodeIndex, playlists);
  else if (m_numEpisodes == 1)
    UseLongOrCommonMethodForSingleEpisode(episodeIndex, playlists);
  else if (!m_groups.empty())
    UseGroupMethod(episodeIndex, episodesOnDisc, playlists);

  if (m_candidatePlaylists.empty() && !m_allGroups.empty() && m_numEpisodes > 1)
    UseGroupsWithMultiplesMethod(episodeIndex, episodesOnDisc, playlists);

  if (m_candidatePlaylists.empty() && m_numEpisodes > 1 && m_isSpecial == IsSpecial::EPISODE)
    UseSinglePlaylistMethod(episodeIndex, episodesOnDisc, clips, playlists);

  // Now deal with the possibility there may be more than one playlist (per episode)
  // For this, see which is closest in duration to the desired episode duration (from the scraper)
  // If we are looking for a special then leave all potential episode playlists in array
  if (m_candidatePlaylists.size() > 1 && m_isSpecial == IsSpecial::EPISODE)
    ChooseSingleBestPlaylist(episodesOnDisc);

  // candidatePlaylists should now (ideally) contain one candidate title for the episode or all episodes
  // Now look at durations of found playlist and add identical (in case language options)
  if (!m_candidatePlaylists.empty())
    AddIdenticalPlaylists(playlists);
}

void CDiscDirectoryHelper::FindSpecials(const PlaylistMap& playlists)
{
  if (m_numSpecials == 0)
    return;

  // Nothing on the disc tells one special from another, so all candidates are offered
  if (m_isSpecial == IsSpecial::SPECIAL && m_numSpecials > 1)
  {
    CLog::LogF(LOGDEBUG, "Disc holds {} specials and nothing to tell them apart", m_numSpecials);
    m_multipleSpecials = true;
  }

  // Specials
  //
  // These are more difficult - as there may only be one per disc and we can't make assumptions about playlists.
  // So have to look on basis of duration alone.

  // Remove episodes and short playlists
  PlaylistVector playlistsLength;
  playlistsLength.reserve(playlists.size());
  playlistsLength.assign(playlists.begin(), playlists.end());
  std::erase_if(
      playlistsLength,
      [this](const PlaylistVectorEntry& playlist)
      {
        const auto& [playlistNumber, playlistInformation] = playlist;

        const bool isShort{playlistInformation.duration < MIN_SPECIAL_DURATION};

        const auto candidatePlaylistNumbers{m_candidatePlaylists | std::views::keys};
        const bool isEpisode{std::ranges::find(candidatePlaylistNumbers, playlistNumber) !=
                             candidatePlaylistNumbers.end()};

        const auto playAllPlaylistNumbers{
            m_playAllPlaylists | std::views::transform(&CandidatePlaylistInformation::playlist)};
        const bool isPlayAll{std::ranges::find(playAllPlaylistNumbers, playlistNumber) !=
                             playAllPlaylistNumbers.end()};

        return isShort || isEpisode || isPlayAll;
      });

  // Sort playlists by length
  std::ranges::sort(playlistsLength,
                    [](const PlaylistVectorEntry& i, const PlaylistVectorEntry& j)
                    {
                      const auto& [i_playlist, i_playlistInformation] = i;
                      const auto& [j_playlist, j_playlistInformation] = j;
                      if (i_playlistInformation.duration == j_playlistInformation.duration)
                        return i_playlist < j_playlist;
                      return i_playlistInformation.duration > j_playlistInformation.duration;
                    });

  // Take the remaining playlists as specials
  // If more than one candidate, we don't know which the special is, so include them all
  if (playlistsLength.size() >= m_numSpecials)
  {
    for (unsigned int playlist : playlistsLength | std::views::keys)
      m_candidateSpecials.emplace_back(playlist);
  }
}

namespace
{
//! \brief eg. "Title: 820", or "Title: 820 (SF_Inside_Derry_102)" where the disc names it
std::string GetProjectName(unsigned int playlist, const PlaylistNames& names)
{
  const auto it{names.find(playlist)};
  return it != names.end() && !it->second.empty() ? StringUtils::Format(" ({})", it->second)
                                                  : std::string{};
}

//! \brief What the disc calls the playlist, followed by " - ", for a description whose label
//! already gives the playlist number
std::string GetNamePrefix(unsigned int playlist, const PlaylistNames& names)
{
  const auto it{names.find(playlist)};
  return it != names.end() && !it->second.empty() ? StringUtils::Format("{} - ", it->second)
                                                  : std::string{};
}

std::string GetTitleWithName(unsigned int playlist, const PlaylistNames& names)
{
  return StringUtils::Format(
             CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(25005) /* Title */,
             playlist) +
         GetProjectName(playlist, names);
}

std::shared_ptr<CFileItem> GenerateEpisodeItem(const CURL& url,
                                               unsigned int playlist,
                                               const PlaylistInformation& information,
                                               const Episode& episode,
                                               bool isSpecial,
                                               const PlaylistNames& names,
                                               std::chrono::milliseconds episodeStart = 0ms,
                                               std::chrono::milliseconds episodeDuration = 0ms)
{
  auto& localizeStrings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  const auto item{
      std::make_shared<CFileItem>(URIUtils::GetDiscTitlePath(url.Get(), playlist), false)};

  // Get clips
  const std::chrono::milliseconds duration{episodeDuration > 0ms ? episodeDuration
                                                                 : information.duration};

  // Get languages
  const std::string langs{information.languages};

  CVideoInfoTag* itemTag{item->GetVideoInfoTag()};
  itemTag->SetDuration(static_cast<int>(duration.count() / 1000));

  // Write an episode bookmark
  if (episodeStart > 0ms)
  {
    itemTag->m_EpBookmark.timeInSeconds = static_cast<double>(episodeStart.count()) / 1000.0;
    itemTag->m_EpBookmark.totalTimeInSeconds =
        static_cast<double>(information.duration.count()) / 1000.0;
  }

  item->SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);

  // Get episode title
  const std::string& title{episode.strTitle};
  std::string buf;
  if (isSpecial)
  {
    if (title.empty())
      buf = localizeStrings.Get(21350); /* Special */
    else
      /* Special xx - title */
      buf = StringUtils::Format(localizeStrings.Get(21348), episode.iEpisode, episode.strTitle);
  }
  else
    /* Episode xx - title */
    buf = StringUtils::Format(localizeStrings.Get(21349), episode.iEpisode, episode.strTitle);
  item->SetTitle(buf);
  item->SetLabel(buf);

  item->SetLabel2(StringUtils::Format(
      "{0:s} - {1:s}: {2:s}\r\n{3:s}: {4:s}", GetTitleWithName(playlist, names),
      localizeStrings.Get(180) /* Duration */,
      StringUtils::SecondsToTimeString(static_cast<int>(duration.count() / 1000)),
      localizeStrings.Get(24026) /* Languages */, langs));
  item->SetSize(0);
  item->SetArt(KODI::ART::TYPE::ICON, KODI::ART::DEFAULT::VIDEO);

  return item;
}

// Stream details are deferred during title determination, as deriving them for every title on a
// disc is expensive.
void AddStreamDetails(const StreamDetailsProvider& getStreamDetails,
                      const CFileItemList& allTitles,
                      unsigned int playlist,
                      CFileItem& item,
                      std::chrono::milliseconds episodeDuration = 0ms)
{
  if (!getStreamDetails)
    return;

  if (!allTitles.Contains(item.GetPath()))
  {
    CLog::LogF(LOGDEBUG, "Playlist {} not found in disc titles", playlist);
    return;
  }

  getStreamDetails(playlist, item);

  if (episodeDuration > 0ms)
  {
    item.GetVideoInfoTag()->m_streamDetails.SetAllVideoDurations(
        static_cast<int>(episodeDuration.count() / 1000));
  }
}
} // namespace

void CDiscDirectoryHelper::EndEpisodePlaylistSearch()
{
  CLog::LogF(LOGDEBUG, "*** Episode Search End ***");
}

void CDiscDirectoryHelper::PopulateEpisodeFileItems(const CURL& url,
                                                    CFileItemList& items,
                                                    const CFileItemList& allTitles,
                                                    int episodeIndex,
                                                    const Episodes& episodesOnDisc,
                                                    const PlaylistMap& playlists) const
{
  // Now populate CFileItemList to return
  //
  // For singe episodes - relevant playlists are in candidatePlaylists. Show then all
  // For all episodes   - relevant playlists are in candidatePlaylists and specials in candidateSpecials
  //                    - show all episodes and specials (with latter entitled 'Special')
  // For single special - relevant playlists are in candidateSpecials.
  //                    - if there is a single playlist then label that with special's title
  //                      otherwise label all playlists as 'Special' as cannot determine which it is

  if (m_isSpecial == IsSpecial::EPISODE)
  {
    // Sort by index, number of languages and playlist
    auto filter = m_candidatePlaylists | std::views::values;
    auto sortedPlaylists = std::vector(filter.begin(), filter.end());

    std::ranges::sort(
        sortedPlaylists,
        [](const CandidatePlaylistInformation& i, const CandidatePlaylistInformation& j)
        {
          if (i.index == j.index)
          {
            if (i.languages.size() == j.languages.size())
              return i.playlist < j.playlist;
            return i.languages.size() > j.languages.size();
          }
          return i.index < j.index;
        });

    for (const auto& playlist : sortedPlaylists)
    {
      if (!playlists.contains(playlist.playlist))
      {
        CLog::LogF(LOGERROR, "Playlist {} missing in playlist map", playlist.playlist);
        continue;
      }
      if (playlist.index >= episodesOnDisc.size())
      {
        CLog::LogF(LOGERROR, "Playlist {} index out of range ({}) in episodesOnDisc ({})",
                   playlist.playlist, playlist.index, episodesOnDisc.size());
        continue;
      }
      const auto& information{playlists.find(playlist.playlist)->second};
      const auto newItem{GenerateEpisodeItem(
          url, playlist.playlist, information, episodesOnDisc[playlist.index], false, // Episode
          m_playlistNames, playlist.episodeStart, playlist.episodeDuration)};
      if (!newItem)
      {
        CLog::LogF(LOGDEBUG, "Failed to generate FileItem for playlist {}", playlist.playlist);
        continue;
      }

      AddStreamDetails(m_getStreamDetails, allTitles, playlist.playlist, *newItem,
                       playlist.episodeDuration);

      items.Add(newItem);
    }
  }

  if (m_isSpecial == IsSpecial::SPECIAL)
  {
    for (const auto& playlist : m_candidateSpecials)
    {
      if (!playlists.contains(playlist))
      {
        CLog::LogF(LOGERROR, "Playlist {} missing in playlist map", playlist);
        continue;
      }
      const auto& information{playlists.find(playlist)->second};

      Episode episode;
      if (m_isSpecial == IsSpecial::SPECIAL && m_candidateSpecials.size() == 1)
        episode = episodesOnDisc[episodeIndex];

      const auto newItem{GenerateEpisodeItem(url, playlist, information, episode, true,
                                             m_playlistNames)}; // Special
      if (!newItem)
      {
        CLog::LogF(LOGDEBUG, "Failed to generate FileItem for playlist {}", playlist);
        continue;
      }

      AddStreamDetails(m_getStreamDetails, allTitles, playlist, *newItem);

      if (m_multipleSpecials)
        newItem->SetProperty(MULTIPLE_SPECIALS_PROPERTY, true);

      items.Add(newItem);
    }
  }

  LogEpisodePlaylistSearchResult(items, episodeIndex, episodesOnDisc);
}

void CDiscDirectoryHelper::LogEpisodePlaylistSearchResult(const CFileItemList& items,
                                                          int episodeIndex,
                                                          const Episodes& episodesOnDisc) const
{
  std::vector<std::string> foundPlaylists;
  foundPlaylists.reserve(items.Size());
  for (const auto& item : items)
    foundPlaylists.emplace_back(
        item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asString());
  const std::string playlistList{foundPlaylists.empty() ? "none"
                                                        : StringUtils::Join(foundPlaylists, ",")};

  if (m_allEpisodes == AllEpisodes::ALL)
  {
    CLog::LogF(LOGDEBUG, "Episode search for all episodes on disc found playlist(s) {}",
               playlistList);
    return;
  }

  const Episode& episode{episodesOnDisc[episodeIndex]};
  CLog::LogF(LOGDEBUG, "Episode search for season {} episode {} found playlist(s) {}",
             episode.iSeason, episode.iEpisode, playlistList);
}

bool CDiscDirectoryHelper::GetEpisodePlaylists(
    const CURL& url,
    CFileItemList& items,
    const CFileItemList& allTitles, // FileItem for each playlist on the disc (no stream details)
    int episodeIndex,
    const Episodes& episodesOnDiscUnsorted,
    const ClipMap& clips,
    const PlaylistMap& playlists)
{
  items.Clear();
  Reset();

  // Checks
  if (playlists.empty() || clips.empty() || episodeIndex < -1 ||
      std::cmp_greater_equal(episodeIndex, episodesOnDiscUnsorted.size()))
    return false;

  // Sort (subsequent routines assume that specials (season 0) are before episodes)
  auto episodesOnDisc{episodesOnDiscUnsorted};
  SortEpisodes(episodesOnDisc);
  if (episodeIndex >= 0)
  {
    // Adjust index
    const auto& wantedEpisode{episodesOnDiscUnsorted[episodeIndex]};
    const auto it{std::ranges::find(episodesOnDisc, wantedEpisode)};
    episodeIndex = static_cast<int>(std::ranges::distance(episodesOnDisc.begin(), it));
  }

  const auto search{[&](int index)
                    {
                      Reset();
                      InitialiseEpisodePlaylistSearch(index, episodesOnDisc);
                      FindPlayAllPlaylists(clips, playlists, episodesOnDisc);
                      FindGroups(playlists, episodesOnDisc);
                      FindRelaxedPlayAllPlaylists(playlists); // Uses m_allGroups
                      FindCandidatePlaylists(episodesOnDisc, index, clips, playlists);
                      if (m_candidatePlaylists.empty())
                        UseShortEpisodesMethod(index, episodesOnDisc, clips, playlists);
                    }};

  // A playlist that plays some of the episodes can be taken for one of them, or keep them from
  // being found. Only then use what it tells
  const auto playAll{FindPartialPlayAll(clips, playlists, episodesOnDisc, m_minEpisodeDuration)};
  bool isPlayAllFound{false};
  bool isNoneFound{false};
  if (playAll)
  {
    search(ALL_PLAYLISTS);
    isPlayAllFound = m_candidatePlaylists.contains(playAll->playlist);
    isNoneFound = m_candidatePlaylists.empty();
  }
  search(episodeIndex);
  if (isPlayAllFound)
    m_candidatePlaylists.clear();
  if (isPlayAllFound || isNoneFound)
    UsePartialPlayAllOrder(episodeIndex, episodesOnDisc, *playAll, playlists);

  FindSpecials(playlists);
  EndEpisodePlaylistSearch();
  PopulateEpisodeFileItems(url, items, allTitles, episodeIndex, episodesOnDisc, playlists);

  ApplyPlaylistHintsToEpisodes(url, items, allTitles, episodeIndex, episodesOnDisc, playlists);

  return !items.IsEmpty();
}

namespace
{
void InitialiseAllEpisodesPlaylistSearch(std::vector<PlaylistInformation>& playlists,
                                         const PlaylistMap& playlistMap)
{
  playlists.reserve(playlistMap.size());
  std::ranges::transform(playlistMap, std::back_inserter(playlists),
                         [](const PlaylistMapEntry& pair) { return pair.second; });
}

std::shared_ptr<CFileItem> GenerateAllEpisodesItem(const CURL& url,
                                                   unsigned int playlist,
                                                   const PlaylistInformation& information,
                                                   const PlaylistNames& names)
{
  auto& localizeStrings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  const auto item{
      std::make_shared<CFileItem>(URIUtils::GetDiscTitlePath(url.Get(), playlist), false)};

  // Get clips
  const std::chrono::milliseconds duration{information.duration};

  // Get languages
  const std::string langs{information.languages};

  CVideoInfoTag* itemTag{item->GetVideoInfoTag()};
  itemTag->SetDuration(static_cast<int>(duration.count() / 1000));
  item->SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);

  // Get title
  const std::string title{StringUtils::Format(localizeStrings.Get(25005), playlist)};
  item->SetTitle(title);
  item->SetLabel(title);

  item->SetLabel2(StringUtils::Format(
      "{0:s}{1:s}: {2:s}\r\n{3:s}: {4:s}", GetNamePrefix(playlist, names),
      localizeStrings.Get(180) /* Duration */,
      StringUtils::SecondsToTimeString(static_cast<int>(duration.count() / 1000)),
      localizeStrings.Get(24026) /* Languages */, langs));
  item->SetSize(0);
  item->SetArt(KODI::ART::TYPE::ICON, KODI::ART::DEFAULT::VIDEO);

  return item;
}

void PopulateAllEpisodesFileItems(const CURL& url,
                                  CFileItemList& items,
                                  const CFileItemList& allTitles,
                                  const std::vector<PlaylistInformation>& playlists,
                                  const PlaylistMap& playlistMap,
                                  const StreamDetailsProvider& getStreamDetails,
                                  const PlaylistNames& names)
{
  // Sort by playlist
  auto sortedPlaylists = playlists;
  std::ranges::sort(sortedPlaylists, {}, &PlaylistInformation::playlist);

  for (const auto& playlist : sortedPlaylists)
  {
    if (!playlistMap.contains(playlist.playlist))
    {
      CLog::LogF(LOGERROR, "Playlist {} missing in playlist map", playlist.playlist);
      continue;
    }
    const auto& information{playlistMap.find(playlist.playlist)->second};
    const auto newItem{GenerateAllEpisodesItem(url, playlist.playlist, information, names)};
    if (!newItem)
    {
      CLog::LogF(LOGDEBUG, "Failed to generate FileItem for playlist {}", playlist.playlist);
      continue;
    }

    AddStreamDetails(getStreamDetails, allTitles, playlist.playlist, *newItem);

    items.Add(newItem);
  }
}
} // namespace

bool CDiscDirectoryHelper::FilterAllEpisodesPlaylists(std::vector<PlaylistInformation>& playlists,
                                                      GetTitle job)
{
  if (job != GetTitle::ALL)
  {
    // Remove all clips less than minEpisodeDuration or play all playlist
    std::erase_if(playlists,
                  [this](const PlaylistInformation& playlist)
                  {
                    return playlist.duration < m_minEpisodeDuration ||
                           m_playAllPlaylists.contains(playlist.playlist);
                  });
  }
  return !playlists.empty();
}

bool CDiscDirectoryHelper::GetAllEpisodePlaylists(
    const CURL& url,
    CFileItemList& items,
    const CFileItemList& allTitles, // FileItem for each playlist on the disc (no stream details)
    GetTitle job,
    const Episodes& episodesOnDiscUnsorted,
    const ClipMap& clips,
    const PlaylistMap& playlistMap)
{
  items.Clear();
  Reset();

  // Checks
  if (playlistMap.empty() || clips.empty())
    return false;

  // Sort (subsequent routines assume that specials (season 0) are before episodes)
  std::optional<PartialPlayAll> playAll;
  if (!episodesOnDiscUnsorted.empty())
  {
    auto episodesOnDisc{episodesOnDiscUnsorted};
    SortEpisodes(episodesOnDisc);

    InitialiseEpisodePlaylistSearch(ALL_PLAYLISTS, episodesOnDisc);
    FindPlayAllPlaylists(clips, playlistMap, episodesOnDisc);

    // Shorter episodes are listed as well. With their minimum duration there may be others
    if (const auto lowered{LowerMinEpisodeDuration(episodesOnDisc, m_minEpisodeDuration)};
        lowered < m_minEpisodeDuration)
    {
      m_minEpisodeDuration = lowered;
      FindPlayAllPlaylists(clips, playlistMap, episodesOnDisc);
    }
    playAll = FindPartialPlayAll(clips, playlistMap, episodesOnDisc, m_minEpisodeDuration);
  }

  std::vector<PlaylistInformation> playlists;
  InitialiseAllEpisodesPlaylistSearch(playlists, playlistMap);
  if (job != GetTitle::ALL && playAll)
    std::erase_if(playlists, [&playAll](const PlaylistInformation& playlist)
                  { return playlist.playlist == playAll->playlist; });
  if (!FilterAllEpisodesPlaylists(playlists, job))
    return false;
  EndEpisodePlaylistSearch();
  PopulateAllEpisodesFileItems(url, items, allTitles, playlists, playlistMap, m_getStreamDetails,
                               m_playlistNames);

  if (job != GetTitle::ALL)
  {
    ApplyPlaylistHintsToEpisodes(url, items, allTitles, ALL_PLAYLISTS, episodesOnDiscUnsorted,
                                 playlistMap);
  }

  return !items.IsEmpty();
}

namespace
{
std::string_view GetTitlesJobDescription(GetTitle job)
{
  switch (job)
  {
    using enum GetTitle;
    case SINGLE:
      return "single playlist";
    case MAIN:
      return "main playlist(s)";
    case EPISODES:
      return "episode playlists";
    case ALL:
      return "all playlists";
  }
  return "unknown";
}

void LogMoviePlaylist(std::string_view prefix, const PlaylistInformation& playlist)
{
  CLog::LogF(
      LOGDEBUG, "{} playlist {}, duration {}, chapters {}, clips {}, langs {}, subs {}", prefix,
      playlist.playlist,
      StringUtils::SecondsToTimeString(static_cast<int>(
          std::chrono::duration_cast<std::chrono::seconds>(playlist.duration).count())),
      playlist.chapters.size(), playlist.clips.size(), playlist.languages,
      fmt::join(playlist.pgStreams | std::views::transform([](const auto& stream)
                                                           { return stream.language.ToString(); }),
                ","));
}

void LogMoviePlaylists(std::string_view prefix, const std::vector<PlaylistInformation>& playlists)
{
  if (playlists.empty())
  {
    CLog::LogF(LOGDEBUG, "{} none", prefix);
    return;
  }
  for (const auto& playlist : playlists)
    LogMoviePlaylist(prefix, playlist);
}

//! \brief Removes the playlists matching shouldRemove, logging each removal and the reason for it
template<typename Predicate>
void RemovePlaylists(std::vector<PlaylistInformation>& playlists,
                     std::string_view reason,
                     Predicate shouldRemove)
{
  if (CServiceBroker::GetLogging().CanLogComponent(LOGBLURAY))
    for (const auto& playlist : playlists | std::views::filter(shouldRemove))
      LogMoviePlaylist(StringUtils::Format("Rejected ({}) -", reason), playlist);

  std::erase_if(playlists, shouldRemove);
}

void InitialiseMoviePlaylistSearch(std::vector<PlaylistInformation>& playlists,
                                   const PlaylistMap& playlistMap,
                                   GetTitle job,
                                   int mainPlaylist)
{
  playlists.reserve(playlistMap.size());
  std::ranges::transform(playlistMap | std::views::values, std::back_inserter(playlists),
                         [](const PlaylistInformation& information) { return information; });

  CLog::LogF(LOGDEBUG, "*** Movie Search Start ***");
  CLog::LogF(LOGDEBUG, "Looking for {} - main playlist {}", GetTitlesJobDescription(job),
             mainPlaylist >= 0 ? std::to_string(mainPlaylist) : "unknown");
  LogMoviePlaylists("Candidate -", playlists);
}

//! \brief The durations of a playlist's clips in the order it plays them, or none at all if any of
//! them is unknown.
std::vector<std::chrono::milliseconds> GetClipDurations(const PlaylistInformation& playlist,
                                                        const ClipMap& clips)
{
  std::vector<std::chrono::milliseconds> durations;
  durations.reserve(playlist.clips.size());
  for (const unsigned int clip : playlist.clips)
  {
    const auto it{clips.find(clip)};
    if (it == clips.end() || it->second.duration <= 0ms)
      return {};
    durations.emplace_back(it->second.duration);
  }
  return durations;
}

//! \brief The sorted durations of a playlist's clips, or none at all if any of them is unknown.
std::vector<std::chrono::milliseconds> GetSortedClipDurations(const PlaylistInformation& playlist,
                                                              const ClipMap& clips)
{
  std::vector<std::chrono::milliseconds> durations{GetClipDurations(playlist, clips)};
  std::ranges::sort(durations);
  return durations;
}

/*!
 * \brief Whether two playlists present the same content, whatever streams they expose.
 *
 * Playlists assembling the same content do not have to reference the same clips in the same order.
 * Discs hide the movie among copies of it, either by giving each copy its own copies of the short
 * clips joining the movie's longer ones (eg. Avatar (2009), whose playlists 800 and 801 share the
 * movie's clips but each use their own copies of the clips joining them), or by playing the same
 * clips in a different order (eg. John Wick: Chapter 3 - Parabellum (2019), whose 385 copies of the
 * movie are 385 orderings of the same 19 clips). Playlists of the same overall length, cut into the
 * same number of chapters and into clips of the same durations, therefore present the same content
 * however they reference and order those clips - provided they have a clip in common, without which
 * unrelated titles that happen to run the same length would be taken for copies of one another.
 */
bool IsSamePresentation(const PlaylistInformation& a,
                        const std::vector<std::chrono::milliseconds>& aClipDurations,
                        const PlaylistInformation& b,
                        const std::vector<std::chrono::milliseconds>& bClipDurations)
{
  if (a.duration != b.duration)
    return false;
  if (a.clips == b.clips)
    return true;
  if (aClipDurations.size() < 2 || a.chapters.size() != b.chapters.size() ||
      aClipDurations != bClipDurations)
    return false;

  const std::set<unsigned int> aClips{a.clips.begin(), a.clips.end()};
  return std::ranges::any_of(b.clips,
                             [&aClips](unsigned int clip) { return aClips.contains(clip); });
}

/*!
 * \brief Whether the playlist presents the content picture-in-picture.
 *
 * \note Kodi does not play the secondary video stream.
 */
bool IsPictureInPicturePresentation(const PlaylistInformation& playlist)
{
  return playlist.hasSecondaryVideo;
}

/*!
 * \brief The playlist presenting the movie most fully of those of (near) the longest length.
 *
 * Playlists within MOVIE_EQUAL_LENGTH_TOLERANCE of one another are the same movie presented
 * differently rather than separate editions of it, so the longest is not necessarily the best -
 * a sing along wrapping the movie in a bumper runs a second or two longer while offering fewer
 * streams. Only the streams are compared, as holding the same content in more chapters makes a
 * playlist no fuller a presentation of it.
 */
const PlaylistInformation& GetBestMoviePlaylist(const std::vector<PlaylistInformation>& playlists)
{
  const auto offersMoreStreams{[](const PlaylistInformation& a, const PlaylistInformation& b)
                               {
                                 if (a.audioStreams.size() != b.audioStreams.size())
                                   return a.audioStreams.size() > b.audioStreams.size();
                                 return a.pgStreams.size() > b.pgStreams.size();
                               }};

  // A picture-in-picture presentation is only the best a disc offers when it is all it offers
  const bool anyFeature{
      std::ranges::any_of(playlists, std::not_fn(IsPictureInPicturePresentation))};
  auto candidates{
      std::views::filter(playlists, [anyFeature](const PlaylistInformation& playlist)
                         { return !anyFeature || !IsPictureInPicturePresentation(playlist); })};

  const auto longest{std::ranges::max_element(candidates, {}, &PlaylistInformation::duration)};
  const PlaylistInformation* best{&*longest};
  for (const auto& playlist : candidates)
  {
    if (std::chrono::abs(playlist.duration - longest->duration) <= MOVIE_EQUAL_LENGTH_TOLERANCE &&
        offersMoreStreams(playlist, *best))
      best = &playlist;
  }
  return *best;
}

//! \brief Whether a presents the content more fully than b, or nothing when neither does.
std::optional<bool> IsRicherPresentation(const PlaylistInformation& a, const PlaylistInformation& b)
{
  // Streams a picture-in-picture copy adds go with the secondary video, which Kodi does not play
  if (IsPictureInPicturePresentation(a) != IsPictureInPicturePresentation(b))
    return !IsPictureInPicturePresentation(a);
  if (a.audioStreams.size() != b.audioStreams.size())
    return a.audioStreams.size() > b.audioStreams.size();
  if (a.pgStreams.size() != b.pgStreams.size())
    return a.pgStreams.size() > b.pgStreams.size();
  if (a.chapters.size() != b.chapters.size())
    return a.chapters.size() > b.chapters.size();
  if (a.hasDolbyVision != b.hasDolbyVision)
    return a.hasDolbyVision;
  return std::nullopt;
}

/*!
 * \brief How a playlist stands among the copies of the movie a disc holds.
 *
 * A disc hiding the movie among copies that play its clips in other orders (see IsSamePresentation)
 * can also hide it among copies in its own order that swap some of its clips for substitutes. The
 * timestamps of the clips tell the first from the movie (see PlaylistInformation::continuousJoins)
 * but not the second, whose substitutes are given those of the clips they replace. The substitutes
 * are used by few other copies (eg. Dirty Dancing (1987) UHD, whose movie is playlist 706 and whose
 * substitutes are each used by 4 copies, against at least 178 for the clips they replace).
 *
 * Copies all playing the clips in one order are no such decoys, even where each has its own copies
 * of some clips: they are versions of the movie (eg. Hoppers (2026), whose playlists 800 to 804
 * differ only in such clips), and how many playlists use those says nothing of which is the movie.
 */
struct CopyStanding
{
  //! Whether another copy of its presentation plays the clips in another order
  bool shuffled{false};
  //! The fewest playlists any one of its clips is used by
  size_t leastClipUse{0};
};

std::vector<CopyStanding> GetCopyStandings(
    const std::vector<PlaylistInformation>& playlists,
    const ClipMap& clips,
    const std::vector<std::vector<std::chrono::milliseconds>>& sortedClipDurations)
{
  std::vector<std::vector<std::chrono::milliseconds>> orders;
  orders.reserve(playlists.size());
  std::ranges::transform(playlists, std::back_inserter(orders),
                         [&clips](const PlaylistInformation& playlist)
                         { return GetClipDurations(playlist, clips); });

  const auto clipUse{[&clips](unsigned int clip)
                     {
                       const auto it{clips.find(clip)};
                       return it == clips.end() ? size_t{0} : it->second.playlists.size();
                     }};

  std::vector<CopyStanding> standings(playlists.size());
  for (size_t i = 0; i < playlists.size(); ++i)
  {
    if (!playlists[i].clips.empty())
      standings[i].leastClipUse =
          std::ranges::min(playlists[i].clips | std::views::transform(clipUse));

    for (size_t j = i + 1; j < playlists.size(); ++j)
    {
      if (orders[i] != orders[j] && IsSamePresentation(playlists[i], sortedClipDurations[i],
                                                       playlists[j], sortedClipDurations[j]))
      {
        standings[i].shuffled = true;
        standings[j].shuffled = true;
      }
    }
  }
  return standings;
}

/*!
 * \brief Which of two copies of the same presentation to keep, and why.
 *
 * The fuller presentation is kept. Of shuffled copies presenting the content as fully, the one with
 * more clips following on from the one before and then the one whose clips more playlists use (see
 * CopyStanding). Otherwise the lowest numbered.
 *
 * \return whether to keep a, and the reason the other copy is rejected for
 */
std::pair<bool, std::string_view> ChooseCopy(const PlaylistInformation& a,
                                             const CopyStanding& aStanding,
                                             const PlaylistInformation& b,
                                             const CopyStanding& bStanding)
{
  if (const std::optional<bool> richer{IsRicherPresentation(a, b)})
    return {*richer, "presents the same content more fully"};
  if (aStanding.shuffled || bStanding.shuffled)
  {
    if (a.continuousJoins != b.continuousJoins)
      return {a.continuousJoins > b.continuousJoins,
              "presents the same content with more clips following on from the one before"};
    if (aStanding.leastClipUse != bStanding.leastClipUse)
      return {aStanding.leastClipUse > bStanding.leastClipUse,
              "presents the same content from clips more playlists use"};
  }
  return {a.playlist < b.playlist, "presents the same content as fully"};
}

//! \brief Whether a search wants one of each presentation or every playlist the disc holds
enum class Duplicates : uint8_t
{
  KEEP,
  REMOVE
};

/*!
 * \brief Discards the copies a disc holds of the same presentation, keeping the fullest of each.
 *
 * Discs present the same content through several playlists both to expose different sets of streams
 * (eg. 28 Days Later) and to hide the movie among copies of itself (eg. John Wick: Chapter 3 -
 * Parabellum (2019), which holds 385 copies). Only one of each set of copies is a candidate, unless
 * another presents a stream it does not (eg. Superman (2025), whose playlist 801 adds a Japanese dub
 * to those of 800), as playback offers only the streams of the playlist played.
 *
 * The playlist the disc names as the main one (from disc.inf) is always the copy kept, as the rest
 * of the search identifies the movie by it.
 */
void RemoveDuplicateMoviePlaylists(std::vector<PlaylistInformation>& playlists,
                                   const ClipMap& clips,
                                   int mainPlaylist)
{
  if (playlists.size() < 2)
    return;

  // The clip durations are gathered up front, as a disc can hold hundreds of copies of the movie
  std::vector<std::vector<std::chrono::milliseconds>> clipDurations;
  clipDurations.reserve(playlists.size());
  std::ranges::transform(playlists, std::back_inserter(clipDurations),
                         [&clips](const PlaylistInformation& playlist)
                         { return GetSortedClipDurations(playlist, clips); });
  const std::vector<CopyStanding> standings{GetCopyStandings(playlists, clips, clipDurations)};

  std::unordered_set<unsigned int> duplicatePlaylists;
  for (size_t i = 0; i + 1 < playlists.size(); ++i)
  {
    if (duplicatePlaylists.contains(playlists[i].playlist))
      continue;

    for (size_t j = i + 1; j < playlists.size(); ++j)
    {
      if (duplicatePlaylists.contains(playlists[j].playlist) ||
          !IsSamePresentation(playlists[i], clipDurations[i], playlists[j], clipDurations[j]))
        continue;

      // The main playlist (from disc.inf) is the copy kept, however fully the other presents the
      // content
      const bool firstIsMain{std::cmp_equal(playlists[i].playlist, mainPlaylist)};
      const bool secondIsMain{std::cmp_equal(playlists[j].playlist, mainPlaylist)};
      const auto [keepFirst, reason] =
          firstIsMain || secondIsMain
              ? std::pair{firstIsMain, std::string_view{}}
              : ChooseCopy(playlists[i], standings[i], playlists[j], standings[j]);
      const PlaylistInformation& duplicate{keepFirst ? playlists[j] : playlists[i]};
      const PlaylistInformation& kept{keepFirst ? playlists[i] : playlists[j]};
      const bool keptIsMain{keepFirst ? firstIsMain : secondIsMain};
      if (!std::ranges::includes(kept.presentedStreams, duplicate.presentedStreams))
      {
        LogMoviePlaylist(
            StringUtils::Format("Kept (presents streams playlist {} does not) -", kept.playlist),
            duplicate);
        continue;
      }

      LogMoviePlaylist(
          keptIsMain ? StringUtils::Format(
                           "Rejected (main playlist {} presents the same content) -", kept.playlist)
                     : StringUtils::Format("Rejected (playlist {} {}) -", kept.playlist, reason),
          duplicate);
      duplicatePlaylists.emplace(duplicate.playlist);

      if (!keepFirst)
        break; // playlists[i] is itself a duplicate, so cannot stand in for the ones after it
    }
  }

  std::erase_if(playlists, [&duplicatePlaylists](const PlaylistInformation& playlist)
                { return duplicatePlaylists.contains(playlist.playlist); });
}

bool FilterMoviePlaylists(std::vector<PlaylistInformation>& playlists, GetTitle job)
{
  if (job != GetTitle::ALL)
  {
    // Remove all playlists less than MIN_MOVIE_DURATION
    RemovePlaylists(playlists, "shorter than minimum movie duration",
                    [](const PlaylistInformation& playlist)
                    { return playlist.duration < MIN_MOVIE_DURATION; });
  }
  if (playlists.empty())
    CLog::LogF(LOGDEBUG, "No playlists of at least minimum movie duration");

  return !playlists.empty();
}

//! \brief The playlist's video resolution, or 0 if not known.
int GetPlaylistHeight(const PlaylistInformation& playlist)
{
  if (playlist.videoStreams.empty())
    return 0;
  return std::ranges::max(playlist.videoStreams | std::views::transform(&VideoStreamInfo::height));
}

//!  \brief The audio languages the playlist offers, empty if not known.
std::set<std::string> GetPlaylistLanguages(const PlaylistInformation& playlist)
{
  if (playlist.languages.empty())
    return {};
  const std::vector<std::string> languages{StringUtils::Split(playlist.languages, ",")};
  return {languages.begin(), languages.end()};
}

/*!
 * \brief Discards playlists of a lower resolution than another candidate.
 *
 * The movie is always presented at the disc's highest resolution, as is every version of it,
 * whereas extras are often standard definition.
 *
 * Playlists without video stream information are neither discarded nor
 * used for comparison.
 */
void FilterMoviePlaylistsByResolution(std::vector<PlaylistInformation>& playlists,
                                      GetTitle job,
                                      int mainPlaylist)
{
  if (job == GetTitle::ALL || playlists.size() < 2)
    return;

  std::map<unsigned int, int> heights;
  for (const auto& playlist : playlists)
  {
    const int height{GetPlaylistHeight(playlist)};
    if (height > 0)
      heights[playlist.playlist] = height;
  }

  if (heights.empty())
    return;

  const int highest{std::ranges::max(heights | std::views::values)};
  CLog::LogF(LOGDEBUG, "Highest resolution of any playlist is {}", highest);

  RemovePlaylists(playlists, "lower resolution than another playlist",
                  [&heights, highest, mainPlaylist](const PlaylistInformation& playlist)
                  {
                    // Remove if not main playlist (from disc.inf) and lower resolution than another playlist
                    const auto it{heights.find(playlist.playlist)};
                    return it != heights.end() && it->second < highest &&
                           std::cmp_not_equal(playlist.playlist, mainPlaylist);
                  });
}

void GetMainMoviePlaylists(std::vector<PlaylistInformation>& playlists,
                           GetTitle job,
                           int mainPlaylist)
{
  // If any playlists have more than one chapter, discard those without
  if (job != GetTitle::ALL && std::ranges::any_of(playlists, [](const PlaylistInformation& p)
                                                  { return p.chapters.size() > 1; }))
  {
    RemovePlaylists(playlists, "single chapter",
                    [mainPlaylist](const PlaylistInformation& p) {
                      return p.chapters.size() <= 1 && std::cmp_not_equal(p.playlist, mainPlaylist);
                    });
  }

  if (playlists.empty())
    return;

  if (job == GetTitle::SINGLE && mainPlaylist >= 0)
  {
    const auto it{std::ranges::find(playlists, mainPlaylist, &PlaylistInformation::playlist)};
    if (it != playlists.end())
    {
      CLog::LogF(LOGDEBUG, "Using playlist {} from disc information (disc.inf)", mainPlaylist);
      playlists = {std::move(*it)};
      return;
    }
  }

  const auto it{std::ranges::max_element(playlists, {}, &PlaylistInformation::duration)};
  if (job == GetTitle::SINGLE)
  {
    // Single longest playlist. Where playlists are of (near) identical length they are the same
    // movie presented differently rather than another edition of it (eg. a sing along, which wraps
    // the movie in a bumper and drops the other audio tracks), so the fullest presentation is used
    const PlaylistInformation& best{GetBestMoviePlaylist(playlists)};
    LogMoviePlaylist(&best == &*it ? "Using longest -" : "Using fullest of the longest -", best);
    playlists = {best};
    return;
  }

  if (job == GetTitle::MAIN)
  {
    // All playlists with duration of at least 70% of the longest title (to allow multiple editions
    // on same disc), plus any playlist presenting the movie as fully (resolution, languages) as
    // the longest one does
    const auto minimumDuration{it->duration * MAIN_TITLE_LENGTH_PERCENT / 100};
    const auto minimumEditionDuration{it->duration * MIN_EDITION_LENGTH_PERCENT / 100};
    const std::set<std::string> longestLanguages{GetPlaylistLanguages(*it)};
    const int longestHeight{GetPlaylistHeight(*it)};
    LogMoviePlaylist("Longest -", *it);
    CLog::LogF(LOGDEBUG, "Accepting playlists of at least {}% of the longest ({})",
               MAIN_TITLE_LENGTH_PERCENT,
               StringUtils::SecondsToTimeString(static_cast<int>(
                   std::chrono::duration_cast<std::chrono::seconds>(minimumDuration).count())));
    RemovePlaylists(
        playlists, "shorter than minimum percentage of longest playlist",
        [minimumDuration, minimumEditionDuration, &longestLanguages, longestHeight,
         mainPlaylist](const PlaylistInformation& playlist)
        {
          if (playlist.duration >= minimumDuration ||
              std::cmp_equal(playlist.playlist, mainPlaylist))
            return false;

          // Another edition of the movie can be considerably shorter than the longest one (eg. a
          // theatrical cut against an extended one), but offers at least the same languages and
          // resolution. An edition may have more languages than a longer one (more dubs having
          // been made of the theatrical release), so an exact match isn't required
          if (longestLanguages.empty() || playlist.duration < minimumEditionDuration)
            return true;

          const std::set<std::string> languages{GetPlaylistLanguages(playlist)};
          const int height{GetPlaylistHeight(playlist)};
          return !std::ranges::includes(languages, longestLanguages) ||
                 (height > 0 && longestHeight > 0 && height < longestHeight);
        });
  }
}

void EndMoviePlaylistSearch(const std::vector<PlaylistInformation>& playlists)
{
  LogMoviePlaylists("Selected -", playlists);
  CLog::LogF(LOGDEBUG, "*** Movie Search End ***");
}

/*!
 * \brief The languages of the streams the disc expects a player to start with.
 *
 * The audio and presentation graphic streams the playlist flags as its defaults - audio stream
 * number 1 and presentation graphic stream number 1 of its longest play item - shown as
 * "English Audio | Japanese Subtitles". A playlist that flags no default, or whose default names
 * no language, contributes nothing.
 *
 * The flag is read rather than the first stream taken, so that this agrees with the stream
 * VideoPlayer is told is the default even where the two would otherwise differ - a playlist
 * described from its clip rather than its play item flags no default at all.
 */
std::string GetDefaultStreamLanguages(const PlaylistInformation& information)
{
  const auto isDefault{[](const auto& stream)
                       { return (stream.flags & StreamFlags::FLAG_DEFAULT) != 0; }};

  auto& localizeStrings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};

  // A person reads this to tell one playlist from another, so the languages are named rather than
  // coded. The language alone, without whatever a subtag qualifies it with, keeps the list narrow
  // enough to read.
  std::vector<std::string> languages;
  if (const auto audio{std::ranges::find_if(information.audioStreams, isDefault)};
      audio != information.audioStreams.cend() && !audio->language.IsUndetermined())
    languages.emplace_back(StringUtils::Format(localizeStrings.Get(40867) /* {} Audio */,
                                               audio->language.ToEnglishLanguageName()));

  if (const auto pg{std::ranges::find_if(information.pgStreams, isDefault)};
      pg != information.pgStreams.cend() && !pg->language.IsUndetermined())
    languages.emplace_back(StringUtils::Format(localizeStrings.Get(40868) /* {} Subtitles */,
                                               pg->language.ToEnglishLanguageName()));

  return StringUtils::Join(languages, " | ");
}

std::shared_ptr<CFileItem> GenerateMovieItem(const CURL& url,
                                             unsigned int playlist,
                                             unsigned int mainPlaylist,
                                             const PlaylistInformation& information,
                                             const PlaylistNames& names)
{
  auto& localizeStrings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  const auto item{
      std::make_shared<CFileItem>(URIUtils::GetDiscTitlePath(url.Get(), playlist), false)};

  // Get clips
  const std::chrono::milliseconds duration{information.duration};

  CVideoInfoTag* itemTag{item->GetVideoInfoTag()};
  itemTag->SetDuration(static_cast<int>(duration.count() / 1000));
  item->SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST, playlist);

  const std::string buf{StringUtils::Format(playlist == mainPlaylist
                                                ? localizeStrings.Get(25004) /* Main Title */
                                                : localizeStrings.Get(25005) /* Title */,
                                            playlist)};
  item->SetTitle(buf);
  item->SetLabel(buf);

  // What the disc calls the playlist leads the description, as the label gives its number
  std::string label2{
      GetNamePrefix(playlist, names) +
      StringUtils::Format(localizeStrings.Get(25007),
          information.chapters.size(),
          StringUtils::SecondsToTimeString(static_cast<int>(duration.count() / 1000)))};

  // The streams a playlist starts on are what tells playlists offering the same content apart
  if (const std::string languages{GetDefaultStreamLanguages(information)}; !languages.empty())
    label2 += StringUtils::Format(
        "\r\n{}: {}", localizeStrings.Get(24026) /* Languages */,
        languages);

  item->SetLabel2(label2);

  item->SetSize(0);
  item->SetArt(KODI::ART::TYPE::ICON, KODI::ART::DEFAULT::VIDEO);

  return item;
}

void PopulateMovieFileItems(
    const CURL& url,
    CFileItemList& items,
    int mainPlaylist,
    const CFileItemList& allTitles, // FileItem for each playlist on the disc (no stream details)
    const std::vector<PlaylistInformation>& playlists,
    const StreamDetailsProvider& getStreamDetails,
    const PlaylistNames& names)
{
  // Sort by duration (putting mainPlaylist first if present, and any picture-in-picture
  // presentation last however long it runs)
  auto sortedPlaylists = playlists;
  std::ranges::sort(sortedPlaylists,
                    [mainPlaylist](const PlaylistInformation& a, const PlaylistInformation& b)
                    {
                      const bool aIsMain{std::cmp_equal(a.playlist, mainPlaylist)};
                      const bool bIsMain{std::cmp_equal(b.playlist, mainPlaylist)};

                      if (aIsMain || bIsMain)
                        return aIsMain && !bIsMain;

                      const bool aIsPiP{IsPictureInPicturePresentation(a)};
                      const bool bIsPiP{IsPictureInPicturePresentation(b)};
                      if (aIsPiP != bIsPiP)
                        return bIsPiP;

                      if (a.duration != b.duration)
                        return a.duration > b.duration;

                      return a.playlist < b.playlist;
                    });

  // The first item becomes the default version, so the best playlist leads. Of playlists of (near)
  // identical length the longest is not necessarily the fullest presentation of the movie
  if (std::ranges::none_of(sortedPlaylists, [mainPlaylist](const PlaylistInformation& playlist)
                           { return std::cmp_equal(playlist.playlist, mainPlaylist); }))
  {
    const auto best{std::ranges::find(sortedPlaylists,
                                      GetBestMoviePlaylist(sortedPlaylists).playlist,
                                      &PlaylistInformation::playlist)};
    std::rotate(sortedPlaylists.begin(), best, std::next(best));
  }

  for (const auto& playlist : sortedPlaylists)
  {
    const auto newItem{GenerateMovieItem(url, playlist.playlist, mainPlaylist, playlist, names)};
    if (!newItem)
    {
      CLog::LogF(LOGDEBUG, "Failed to generate FileItem for playlist {}", playlist.playlist);
      continue;
    }

    AddStreamDetails(getStreamDetails, allTitles, playlist.playlist, *newItem);

    items.Add(newItem);
  }
}

/*!
 * \brief Run the playlists through every stage of the movie search.
 * \return the playlists that are the movie, or empty when none is
 */
std::vector<PlaylistInformation> SelectMoviePlaylists(const PlaylistMap& playlistMap,
                                                      const ClipMap& clips,
                                                      int mainPlaylist,
                                                      GetTitle job,
                                                      Duplicates duplicates)
{
  std::vector<PlaylistInformation> playlists;
  InitialiseMoviePlaylistSearch(playlists, playlistMap, job, mainPlaylist);
  if (duplicates == Duplicates::REMOVE)
    RemoveDuplicateMoviePlaylists(playlists, clips, mainPlaylist);
  if (FilterMoviePlaylists(playlists, job))
  {
    FilterMoviePlaylistsByResolution(playlists, job, mainPlaylist);
    GetMainMoviePlaylists(playlists, job, mainPlaylist);
  }
  EndMoviePlaylistSearch(playlists);
  return playlists;
}
} // namespace

namespace
{
/*! \brief The playlist numbers of a list of items as a string. */
std::string DescribePlaylists(const CFileItemList& items)
{
  std::vector<std::string> playlists;
  playlists.reserve(items.Size());
  for (const auto& item : items)
    playlists.emplace_back(
        std::to_string(item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(-1)));
  return playlists.empty() ? "nothing" : StringUtils::Join(playlists, ", ");
}

//! \brief The playlists on the disc the hints give a role, in playlist order
std::vector<unsigned int> GetHintedPlaylists(const PlaylistHintMap& hints,
                                             const PlaylistMap& playlists,
                                             PlaylistRole role)
{
  std::vector<unsigned int> hinted;
  for (const auto& [playlist, hint] : hints)
  {
    if (hint.role == role && playlists.contains(playlist))
      hinted.push_back(playlist);
  }
  return hinted;
}

//! \brief The playlists hinted as specials, with what they hold, in playlist order
std::vector<std::pair<unsigned int, std::string>> GetHintedSpecials(const PlaylistHintMap& hints,
                                                                    const PlaylistMap& playlists)
{
  std::vector<std::pair<unsigned int, std::string>> specials;
  for (const auto& [playlist, hint] : hints)
  {
    if (hint.role == PlaylistRole::SPECIAL && playlists.contains(playlist))
      specials.emplace_back(playlist, hint.title.empty() ? hint.name : hint.title);
  }
  return specials;
}

/*!
 \brief The playlists hinted as episodes, grouped by the disc's numbering of them
 An episode can be presented more than once, eg. audio described or dubbed
 */
std::map<unsigned int, std::vector<unsigned int>> GetHintedEpisodePlaylists(
    const PlaylistHintMap& hints, const PlaylistMap& playlists)
{
  // False sorts first, so the plain presentation leads once each group is sorted
  std::map<unsigned int, std::vector<std::pair<bool, unsigned int>>> numbered;
  for (const auto& [playlist, hint] : hints)
  {
    // A disc numbering its episodes some other way cannot be matched to them, so it is left out
    if (hint.role != PlaylistRole::EPISODE || !hint.ordinal || !playlists.contains(playlist))
      continue;

    numbered[*hint.ordinal].emplace_back(!hint.basePresentation, playlist);
  }

  // The plain presentation is first. Where a disc offers more than one they are the same episode
  // from the same clip with the same audio, differing only in how many subtitle tracks their
  // stream tables expose.
  std::map<unsigned int, std::vector<unsigned int>> byEpisode;
  for (auto& [ordinal, group] : numbered)
  {
    std::ranges::sort(group,
                      [&playlists](const auto& a, const auto& b)
                      {
                        if (a.first != b.first)
                          return !a.first;

                        const PlaylistInformation& x{playlists.at(a.second)};
                        const PlaylistInformation& y{playlists.at(b.second)};
                        if (x.audioStreams.size() != y.audioStreams.size())
                          return x.audioStreams.size() > y.audioStreams.size();
                        if (x.pgStreams.size() != y.pgStreams.size())
                          return x.pgStreams.size() > y.pgStreams.size();
                        return a.second < b.second;
                      });

    for (const auto& playlist : group | std::views::values)
      byEpisode[ordinal].push_back(playlist);
  }
  return byEpisode;
}

//! \brief Simplify a number
std::optional<std::string> SimplifyNumbers(std::string_view name)
{
  const auto digit{[](char c) { return c >= '0' && c <= '9'; }};

  std::string rewritten;
  rewritten.reserve(name.size());
  bool changed{false};

  for (size_t i = 0; i < name.size();)
  {
    if (!digit(name[i]))
    {
      rewritten += name[i++];
      continue;
    }

    size_t end{i};
    while (end < name.size() && digit(name[end]))
      ++end;
    const std::string_view number{name.substr(i, end - i)};
    i = end;

    // Three digits are a season and an episode run together (unless starts with 0 or
    // ends in 00)
    std::string_view plain{number};
    if (number.size() == 3 && number.front() != '0' && number.substr(1) != "00")
      plain = number.substr(1);

    // Leading zeros are padding either way, but a number of nothing but zeros keeps one
    const size_t start{plain.find_first_not_of('0')};
    plain = start == std::string_view::npos ? plain.substr(plain.size() - 1) : plain.substr(start);

    changed = changed || plain != number;
    rewritten += plain;
  }

  return changed ? std::optional<std::string>{std::move(rewritten)} : std::nullopt;
}

// Dropped in the second pass only
constexpr std::array RELAXED_NOISE_WORDS{"extended"};

//! \brief Simplify a name. Remove punctuation and then drop noise words.
std::string SimplifyName(std::string_view name)
{
  std::string letters;
  letters.reserve(name.size());
  for (const char c : name)
    letters += (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? c : ' ';

  std::vector<std::string> words{StringUtils::Split(letters, " ")};
  std::erase_if(words,
                [](const std::string& word)
                {
                  return word.empty() ||
                         std::ranges::find(RELAXED_NOISE_WORDS, word) != RELAXED_NOISE_WORDS.end();
                });
  return StringUtils::Join(words, " ");
}

// First round match needs to be nearly exact.
constexpr double MIN_SPECIAL_TITLE_SCORE = 0.92;

// Once the confident pairings are done run a relaxed pass
constexpr double MIN_SPECIAL_TITLE_SCORE_REMAINING = 0.6;

std::vector<std::string> NumbersIn(std::string_view name)
{
  std::vector<std::string> numbers;
  for (size_t i = 0; i < name.size();)
  {
    if (name[i] < '0' || name[i] > '9')
    {
      ++i;
      continue;
    }
    size_t end{i};
    while (end < name.size() && name[end] >= '0' && name[end] <= '9')
      ++end;

    // Leading zeros are padding, and one side of a comparison can be padded where the other is not
    const std::string_view number{name.substr(i, end - i)};
    const size_t start{number.find_first_not_of('0')};
    numbers.emplace_back(start == std::string_view::npos ? "0" : number.substr(start));
    i = end;
  }
  return numbers;
}

/*!
 \brief Whether two titles differ by number

 Titles differing only in a trailing number score above even the confident threshold - "deleted
 scene 1" against "deleted scene 2" is 0.95 - so similarity alone pairs the wrong two whenever the
 correct counterpart has not been scraped yet.
 */
bool NumbersDisagree(std::string_view a, std::string_view b)
{
  const std::vector<std::string> left{NumbersIn(a)};
  const std::vector<std::string> right{NumbersIn(b)};
  return !left.empty() && !right.empty() && left != right;
}

/*!
 \brief Match each special using the scraped titles and the titles the disc gives its specials
 \return a playlist per special, by its index in episodesOnDisc
 */
std::map<size_t, unsigned int> MatchSpecialsByTitle(
    const std::vector<std::pair<unsigned int, std::string>>& specials,
    const Episodes& episodesOnDisc,
    const std::vector<size_t>& extras)
{
  std::vector<std::string> names;
  std::vector<size_t> owner;
  for (size_t i = 0; i < specials.size(); ++i)
  {
    std::string plain{specials[i].second};
    StringUtils::ToLower(plain);
    if (std::optional<std::string> rewritten{SimplifyNumbers(plain)})
    {
      names.emplace_back(std::move(*rewritten));
      owner.push_back(i);
    }
    names.emplace_back(plain);
    owner.push_back(i);
  }

  struct Candidate
  {
    double score{0.0};
    size_t extra{0};
    size_t special{0};
    size_t name{0};
  };

  const auto compare{
      [](std::string_view a, std::string_view b)
      {
        const size_t longest{std::max(a.size(), b.size())};
        return longest == 0 ? 0.0 : StringUtils::CompareFuzzy(a, b) / static_cast<double>(longest);
      }};

  std::vector<Candidate> candidates;
  std::vector<Candidate> relaxed;
  for (const size_t extra : extras)
  {
    std::string wanted{episodesOnDisc[extra].strTitle};
    if (wanted.empty())
      continue;
    StringUtils::ToLower(wanted);
    const std::string simplified{SimplifyName(wanted)};

    for (size_t i = 0; i < names.size(); ++i)
    {
      if (NumbersDisagree(wanted, names[i]))
        continue;

      candidates.push_back(
          {.score = compare(wanted, names[i]), .extra = extra, .special = owner[i], .name = i});
      relaxed.push_back({.score = compare(simplified, SimplifyName(names[i])),
                         .extra = extra,
                         .special = owner[i],
                         .name = i});
    }
  }

  std::ranges::sort(candidates, std::ranges::greater{}, &Candidate::score);
  std::ranges::sort(relaxed, std::ranges::greater{}, &Candidate::score);

  std::map<size_t, unsigned int> matched;
  std::set<unsigned int> taken;
  const auto assign{[&](const std::vector<Candidate>& from, double threshold, std::string_view how)
                    {
                      for (const Candidate& candidate : from)
                      {
                        const unsigned int playlist{specials[candidate.special].first};
                        if (candidate.score < threshold || matched.contains(candidate.extra) ||
                            taken.contains(playlist))
                          continue;

                        matched.emplace(candidate.extra, playlist);
                        taken.insert(playlist);
                        CLog::LogF(LOGDEBUG, "Playlist {} ({}) matches \"{}\" at {:.2f}{}",
                                   playlist, specials[candidate.special].second,
                                   episodesOnDisc[candidate.extra].strTitle, candidate.score, how);
                      }
                    }};

  // The surest pairings first
  assign(candidates, MIN_SPECIAL_TITLE_SCORE, "");

  // Then whatever is left over against whatever is still free - but only once every special is
  // named. A library is filled an episode at a time, and until the rest have been scanned there
  // is no telling which of them the free playlists belong to
  if (std::ranges::all_of(extras, [&episodesOnDisc](size_t extra)
                          { return !episodesOnDisc[extra].strTitle.empty(); }))
    assign(relaxed, MIN_SPECIAL_TITLE_SCORE_REMAINING, " of what was left");
  else if (matched.size() < extras.size())
    CLog::LogF(LOGDEBUG,
               "Not every special on the disc is named yet, so the {} still unmatched are left to "
               "a later pass rather than given what happens to be free",
               extras.size() - matched.size());

  // Say how close the nearest was
  for (const size_t extra : extras)
  {
    if (matched.contains(extra) || episodesOnDisc[extra].strTitle.empty())
      continue;

    std::string wanted{episodesOnDisc[extra].strTitle};
    StringUtils::ToLower(wanted);
    double closest{0.0};
    const int best{StringUtils::FindBestMatch(wanted, names, closest)};
    CLog::LogF(
        LOGDEBUG, "Nothing the disc names resembles \"{}\"{}", episodesOnDisc[extra].strTitle,
        best < 0 ? ""
                 : StringUtils::Format(" - closest is \"{}\" at {:.2f}", names[best], closest));
  }

  return matched;
}

/*!
 \brief Match the episodes the disc names to those on the disc
 \return A group of playlists per episode, ordered as in episodesOnDisc, or empty when they cannot
 be matched
 */
std::vector<std::vector<unsigned int>> MatchHintedEpisodes(
    const std::map<unsigned int, std::vector<unsigned int>>& byEpisode,
    const std::vector<std::pair<unsigned int, std::string>>& specials,
    const Episodes& episodesOnDisc)
{
  // A special is not one of the numbered episodes and the disc does not number it either
  std::vector<size_t> numbered;
  std::vector<size_t> extras;
  for (size_t i = 0; i < episodesOnDisc.size(); ++i)
    (episodesOnDisc[i].iSeason == 0 ? extras : numbered).push_back(i);

  std::vector<std::vector<unsigned int>> matched(episodesOnDisc.size());

  // The disc's numbering need not relate to actual episode or season numbers, so the episodes can
  // only be taken in order and only where the disc names as many as are on it. A special is named
  // outright and does not depend on that.
  if (byEpisode.size() == numbered.size())
  {
    // episodesOnDisc comes from the file name and need not be in order
    std::ranges::sort(numbered,
                      [&episodesOnDisc](size_t a, size_t b)
                      {
                        const Episode& x{episodesOnDisc[a]};
                        const Episode& y{episodesOnDisc[b]};
                        if (x.iSeason != y.iSeason)
                          return x.iSeason < y.iSeason;
                        return x.iEpisode < y.iEpisode;
                      });

    // The map is keyed by ordinal, so iterating it walks the episodes in the order they play
    size_t i{0};
    for (const auto& group : byEpisode | std::views::values)
      matched[numbered[i++]] = group;
  }

  // The scraper names the special and the disc names the extras, so the two can be compared
  // directly. Where they cannot - no title yet, or nothing resembling it - a disc holding a single
  // special still leaves only one thing the disc could mean.
  const std::map<size_t, unsigned int> byTitle{
      MatchSpecialsByTitle(specials, episodesOnDisc, extras)};
  for (const size_t extra : extras)
  {
    if (const auto it{byTitle.find(extra)}; it != byTitle.end())
      matched[extra] = {it->second};
    else if (extras.size() == 1 && specials.size() == 1)
      matched[extra] = {specials.front().first};
  }

  if (std::ranges::all_of(matched,
                          [](const std::vector<unsigned int>& group) { return group.empty(); }))
    return {};

  return matched;
}

//! \brief Put items in the order of the given playlists
void GetOrderedItems(CFileItemList& items, const std::vector<unsigned int>& wanted)
{
  CFileItemList ordered;
  for (unsigned int playlist : wanted)
  {
    for (const auto& item : items)
    {
      if (item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(-1) ==
          static_cast<int>(playlist))
      {
        ordered.Add(item);
        break;
      }
    }
  }

  // Only reorder where every item was accounted for, so nothing can be dropped here
  if (ordered.Size() == items.Size())
    items.Assign(ordered);
}
} // namespace

void CDiscDirectoryHelper::SetPlaylistHints(std::shared_ptr<const IPlaylistHints> hints)
{
  m_hints = std::move(hints);

  m_playlistNames.clear();
  if (m_hints)
  {
    for (const auto& [playlist, hint] : m_hints->GetHints())
      m_playlistNames.emplace(playlist, hint.name);
  }
}

void CDiscDirectoryHelper::ApplyPlaylistHintsToMovie(const CURL& url,
                                                     CFileItemList& items,
                                                     const CFileItemList& allTitles,
                                                     int mainPlaylist,
                                                     GetTitle job,
                                                     const ClipMap& clips,
                                                     const PlaylistMap& playlistMap) const
{
  // All titles requested, or the disc says nothing
  if (job == GetTitle::ALL || !m_hints || !m_hints->HasHints())
    return;

  // disc.inf names the main title, which the heuristics keep and the project does not override
  const auto mainItem{std::ranges::find_if(
      items,
      [mainPlaylist](const auto& item)
      {
        return std::cmp_equal(item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger(),
                              mainPlaylist);
      })};
  const bool haveMain{mainPlaylist >= 0 && mainItem != items.end()};
  if (haveMain && job == GetTitle::SINGLE)
  {
    CLog::LogF(LOGDEBUG, "Keeping playlist {} from disc information (disc.inf)", mainPlaylist);
    return;
  }

  const std::vector<unsigned int> features{
      GetHintedPlaylists(m_hints->GetHints(), playlistMap, PlaylistRole::FEATURE)};
  if (features.empty())
  {
    CLog::LogF(LOGDEBUG,
               "Disc names no movie playlists - keeping playlist(s) {} from the heuristics",
               DescribePlaylists(items));
    return;
  }

  // The named playlists go through the same filtering as every other, restricted to themselves
  const auto select{[&](const std::vector<unsigned int>& playlists)
                    {
                      PlaylistMap featurePlaylists;
                      for (unsigned int playlist : playlists)
                        featurePlaylists.emplace(playlist, playlistMap.at(playlist));
                      return SelectMoviePlaylists(featurePlaylists, clips, mainPlaylist,
                                                  GetTitle::ALL, Duplicates::REMOVE);
                    }};

  // A single title is the plain feature, where one survives, rather than an extended, described or
  // dubbed presentation of it that the ordering could otherwise put first
  std::vector<PlaylistInformation> selected;
  if (job == GetTitle::SINGLE)
  {
    // The plain feature is of comparable length to the longest the disc names, not a seconds-long
    // segment it also calls SEG_MainFeature
    const PlaylistHintMap& hints{m_hints->GetHints()};
    const auto longest{std::ranges::max(
        features | std::views::transform([&playlistMap](unsigned int playlist)
                                         { return playlistMap.at(playlist).duration; }))};
    std::vector<unsigned int> base{features};
    std::erase_if(base,
                  [&hints, &playlistMap, longest](unsigned int playlist)
                  {
                    return !hints.at(playlist).basePresentation ||
                           playlistMap.at(playlist).duration <
                               longest * MAIN_TITLE_LENGTH_PERCENT / 100;
                  });
    if (!base.empty())
      selected = select(base);

    // Where the heuristics chose another named copy of that presentation, theirs is the fullest -
    // eg. FPL_MainFeature_eng, whose pictures carry the translation FPL_MainFeature leaves out
    if (!selected.empty() && !items.IsEmpty())
    {
      const unsigned int heuristic{
          items[0]->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asUnsignedInteger32()};
      if (std::ranges::find(features, heuristic) != features.end())
      {
        const PlaylistInformation& information{playlistMap.at(heuristic)};
        const std::vector<std::chrono::milliseconds> clipDurations{
            GetSortedClipDurations(information, clips)};
        if (std::ranges::any_of(selected,
                                [&](const PlaylistInformation& playlist)
                                {
                                  return IsSamePresentation(playlist,
                                                            GetSortedClipDurations(playlist, clips),
                                                            information, clipDurations);
                                }))
          selected = {information};
      }
    }
  }
  if (selected.empty())
    selected = select(features);

  // Selected as for all titles, so a short film the disc names is kept, but versions must still
  // be of comparable length - a disc can name a seconds-long segment SEG_MainFeature
  if (job == GetTitle::MAIN)
    GetMainMoviePlaylists(selected, GetTitle::MAIN, mainPlaylist);
  if (selected.empty())
  {
    CLog::LogF(LOGDEBUG,
               "Disc names playlist(s) {} as the movie, but none of them survived filtering - "
               "keeping playlist(s) {} from the heuristics",
               fmt::join(features, ", "), DescribePlaylists(items));
    return;
  }

  // Describing the streams of each candidate means reading its m2ts, so that is left until the
  // ones that are not wanted have gone. The ordering puts the best presentation first, which is
  // the one a single title wants.
  CFileItemList chosen;
  PopulateMovieFileItems(url, chosen, mainPlaylist, allTitles, selected, {}, m_playlistNames);
  while (job == GetTitle::SINGLE && chosen.Size() > 1)
    chosen.Remove(chosen.Size() - 1);

  for (const auto& item : chosen)
  {
    AddStreamDetails(m_getStreamDetails, allTitles,
                     item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asUnsignedInteger32(),
                     *item);
  }

  const std::string heuristic{DescribePlaylists(items)};
  const std::string named{DescribePlaylists(chosen)};

  // Every version wanted: the disc may hold an edition under a name the convention does not
  // recognise, so what the heuristics found follows what the disc names. Not what the disc says
  // is something else, as an extra can be long enough to pass for a version, and not another
  // copy of a presentation the disc has named, which the named one stands for unless the copy
  // presents a stream it does not. Those items already carry their stream details.
  if (job == GetTitle::MAIN)
  {
    const PlaylistHintMap& hints{m_hints->GetHints()};

    std::vector<std::vector<std::chrono::milliseconds>> selectedClipDurations;
    selectedClipDurations.reserve(selected.size());
    for (const PlaylistInformation& playlist : selected)
      selectedClipDurations.push_back(GetSortedClipDurations(playlist, clips));

    for (const auto& item : items)
    {
      const unsigned int playlist{
          item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asUnsignedInteger32()};
      const PlaylistInformation& information{playlistMap.at(playlist)};

      // A sing-along is named as an extra, but is the feature presented differently
      if (const auto hint{hints.find(playlist)};
          hint != hints.end() && hint->second.role != PlaylistRole::FEATURE &&
          hint->second.role != PlaylistRole::UNKNOWN &&
          (hint->second.role != PlaylistRole::SPECIAL ||
           std::ranges::none_of(selected,
                                [&information](const PlaylistInformation& feature)
                                {
                                  return std::chrono::abs(feature.duration -
                                                          information.duration) <=
                                         MOVIE_EQUAL_LENGTH_TOLERANCE;
                                })))
        continue;

      const std::vector<std::chrono::milliseconds> clipDurations{
          GetSortedClipDurations(information, clips)};
      bool named{false};
      for (size_t i = 0; i < selected.size() && !named; ++i)
      {
        named = selected[i].playlist == playlist ||
                (IsSamePresentation(selected[i], selectedClipDurations[i], information,
                                    clipDurations) &&
                 std::ranges::includes(selected[i].presentedStreams, information.presentedStreams));
      }
      if (!named)
        chosen.Add(item);
    }

    // The disc.inf main title leads, in place of any other copy of its presentation presenting
    // only streams it does
    if (haveMain)
    {
      const PlaylistInformation& mainInformation{
          playlistMap.at(static_cast<unsigned int>(mainPlaylist))};
      const std::vector<std::chrono::milliseconds> mainClipDurations{
          GetSortedClipDurations(mainInformation, clips)};
      for (int i = chosen.Size() - 1; i >= 0; --i)
      {
        const PlaylistInformation& information{playlistMap.at(
            chosen[i]->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asUnsignedInteger32())};
        if (information.playlist == mainInformation.playlist ||
            (IsSamePresentation(mainInformation, mainClipDurations, information,
                                GetSortedClipDurations(information, clips)) &&
             std::ranges::includes(mainInformation.presentedStreams, information.presentedStreams)))
          chosen.Remove(i);
      }
      chosen.AddFront(*mainItem, 0);
    }
  }

  if (heuristic == named)
    CLog::LogF(LOGDEBUG, "Disc and heuristics agree on playlist(s) {}", named);
  else
    CLog::LogF(LOGDEBUG,
               "Disc names playlist(s) {} as the movie, where the heuristics chose {} - offering "
               "{}",
               named, heuristic, DescribePlaylists(chosen));

  items.Assign(chosen);
}

void CDiscDirectoryHelper::ApplyPlaylistHintsToEpisodes(const CURL& url,
                                                        CFileItemList& items,
                                                        const CFileItemList& allTitles,
                                                        int episodeIndex,
                                                        const Episodes& episodesOnDisc,
                                                        const PlaylistMap& playlists) const
{
  if (!m_hints || !m_hints->HasHints() || episodesOnDisc.empty())
    return;

  const PlaylistHintMap& hints{m_hints->GetHints()};
  const std::map<unsigned int, std::vector<unsigned int>> byEpisode{
      GetHintedEpisodePlaylists(hints, playlists)};
  const std::vector<std::pair<unsigned int, std::string>> specials{
      GetHintedSpecials(hints, playlists)};
  if (byEpisode.empty() && specials.empty())
  {
    CLog::LogF(LOGDEBUG,
               "Disc names no episode playlists - keeping playlist(s) {} from the heuristics",
               DescribePlaylists(items));
    return;
  }

  const std::vector<std::vector<unsigned int>> matched{
      MatchHintedEpisodes(byEpisode, specials, episodesOnDisc)};
  if (matched.empty())
  {
    CLog::LogF(LOGDEBUG,
               "Disc names {} episode(s) for the {} on the disc - they cannot be matched, so "
               "keeping playlist(s) {} from the heuristics",
               byEpisode.size(), episodesOnDisc.size(), DescribePlaylists(items));
    return;
  }

  // ALL_PLAYLISTS asks for every episode rather than one of them
  std::vector<unsigned int> wanted;
  if (episodeIndex == ALL_PLAYLISTS)
  {
    if (std::ranges::any_of(matched,
                            [](const std::vector<unsigned int>& group) { return group.empty(); }))
    {
      CLog::LogF(LOGDEBUG,
                 "Disc does not name every episode on it - keeping playlist(s) {} from the "
                 "heuristics",
                 DescribePlaylists(items));
      return;
    }

    for (const std::vector<unsigned int>& group : matched)
      wanted.insert(wanted.end(), group.begin(), group.end());
  }
  else if (std::cmp_less(episodeIndex, matched.size()))
    wanted = matched[episodeIndex];
  else
    return;

  // A special the disc named nothing for
  if (wanted.empty())
    return;

  // The named playlists become items as the all-episodes listing would build them
  std::vector<PlaylistInformation> wantedPlaylists;
  wantedPlaylists.reserve(wanted.size());
  for (unsigned int playlist : wanted)
    wantedPlaylists.push_back(playlists.at(playlist));

  CFileItemList chosen;
  PopulateAllEpisodesFileItems(url, chosen, allTitles, wantedPlaylists, playlists,
                               m_getStreamDetails, m_playlistNames);
  if (chosen.IsEmpty())
  {
    CLog::LogF(LOGDEBUG,
               "Disc names playlist(s) {} as the episode(s), but no items could be made of them - "
               "keeping playlist(s) {} from the heuristics",
               fmt::join(wanted, ", "), DescribePlaylists(items));
    return;
  }

  GetOrderedItems(chosen, wanted);

  const std::string heuristic{DescribePlaylists(items)};
  const std::string named{DescribePlaylists(chosen)};
  if (heuristic == named)
    CLog::LogF(LOGDEBUG, "Disc and heuristics agree on episode playlist(s) {}", named);
  else
    CLog::LogF(LOGDEBUG,
               "Disc names playlist(s) {} as the episode(s), where the heuristics chose {} - "
               "using the disc",
               named, heuristic);

  items.Assign(chosen);
}

bool CDiscDirectoryHelper::GetMoviePlaylists(const CURL& url,
                                             CFileItemList& items,
                                             const CFileItemList& allTitles,
                                             int mainPlaylist,
                                             GetTitle job,
                                             const ClipMap& clips,
                                             const PlaylistMap& playlistMap)
{
  items.Clear();
  Reset();

  // Checks
  if (playlistMap.empty() || clips.empty())
    return false;

  const std::vector<PlaylistInformation> playlists{
      SelectMoviePlaylists(playlistMap, clips, mainPlaylist, job,
                           job == GetTitle::ALL ? Duplicates::KEEP : Duplicates::REMOVE)};

  // The disc may name a movie the heuristics rejected - a short film is below the minimum they
  // will accept - so what it says is asked for even when they found nothing
  if (!playlists.empty())
    PopulateMovieFileItems(url, items, mainPlaylist, allTitles, playlists, m_getStreamDetails,
                           m_playlistNames);
  ApplyPlaylistHintsToMovie(url, items, allTitles, mainPlaylist, job, clips, playlistMap);

  return !items.IsEmpty();
}

namespace
{
struct MovieExtra
{
  unsigned int playlist;
  const PlaylistHint* hint;
  const PlaylistInformation* information;
};

//! \brief What an extra of a kind is called ("Deleted scene: {0:s}"), or what one playing all of
//! that kind plays ("Deleted scenes"). 0 for an extra of no particular kind.
uint32_t GetExtraGroupStringId(ExtraGroup group, bool playAll)
{
  struct GroupStrings
  {
    ExtraGroup group;
    uint32_t extra;
    uint32_t playAll;
  };
  static constexpr std::array<GroupStrings, 8> STRINGS{{
      {ExtraGroup::DELETED_SCENES, 40700, 40500},
      {ExtraGroup::MUSIC_VIDEOS, 40701, 40501},
      {ExtraGroup::SING_ALONGS, 40702, 40502},
      {ExtraGroup::TRAILERS, 40703, 40503},
      {ExtraGroup::COMMERCIALS, 40704, 40504},
      {ExtraGroup::PROMOS, 40705, 40505},
      {ExtraGroup::BEHIND_THE_SCENES, 40706, 40506},
      {ExtraGroup::CAST, 40707, 40507},
  }};

  const auto strings{std::ranges::find(STRINGS, group, &GroupStrings::group)};
  if (strings == STRINGS.end())
    return 0;
  return playAll ? strings->playAll : strings->extra;
}

//! \brief What to call an extra - "Deleted scene: Terry Attack", "Making Of (play all)"
std::string GetExtraTitle(const PlaylistHint& hint)
{
  const CLocalizeStrings& strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};
  const uint32_t group{GetExtraGroupStringId(hint.extraGroup, hint.playAll)};
  if (hint.playAll)
  {
    const std::string what{group != 0 ? strings.Get(group) : hint.extraTitle};
    return what.empty() ? strings.Get(40508) : StringUtils::Format(strings.Get(40708), what);
  }
  if (group == 0)
    return hint.extraTitle;

  // A name that is nothing but its group (eg. SF_BTS) is known by the group
  if (hint.extraTitle.empty())
    return strings.Get(GetExtraGroupStringId(hint.extraGroup, true));
  return StringUtils::Format(strings.Get(group), hint.extraTitle);
}

//! \brief Whether every clip of a playlist is played by another. Two playlists may play different
//! parts of a clip, so one longer than the other is not played by it.
bool IsPlayedBy(const PlaylistInformation& playlist, const PlaylistInformation& other)
{
  return playlist.duration <= other.duration &&
         std::ranges::all_of(playlist.clips, [&other](unsigned int clip)
                             { return std::ranges::find(other.clips, clip) != other.clips.end(); });
}
} // namespace

bool CDiscDirectoryHelper::MoviePresentations::IsMovie(std::chrono::milliseconds duration) const
{
  return std::ranges::any_of(
      movieDurations, [duration](std::chrono::milliseconds movieDuration)
      { return std::chrono::abs(movieDuration - duration) <= MOVIE_EQUAL_LENGTH_TOLERANCE; });
}

CDiscDirectoryHelper::MoviePresentations CDiscDirectoryHelper::GetMoviePresentations(
    const CURL& url,
    const CFileItemList& allTitles,
    int mainPlaylist,
    const ClipMap& clips,
    const PlaylistMap& playlistMap)
{
  // What is offered as the movie, or a version of it, is not also an extra of it. Nor is the
  // movie presented differently (eg. Mufasa (2024), whose sing-along the heuristics took for a
  // copy of the feature), which runs as long as it. A bonus disc can name a seconds-long
  // placeholder as its feature, which is no movie for an extra to be a presentation of.
  CFileItemList versions;
  // Which playlists they are is all that is wanted, not their streams
  StreamDetailsProvider getStreamDetails{std::exchange(m_getStreamDetails, {})};
  GetMoviePlaylists(url, versions, allTitles, mainPlaylist, GetTitle::MAIN, clips, playlistMap);
  m_getStreamDetails = std::move(getStreamDetails);
  // With no feature named, the heuristics can take a long extra the disc names for the movie
  const bool featureNamed{
      !m_hints ||
      !GetHintedPlaylists(m_hints->GetHints(), playlistMap, PlaylistRole::FEATURE).empty()};
  MoviePresentations movie;
  for (const auto& version : versions)
  {
    const unsigned int playlist{
        version->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asUnsignedInteger32()};
    if (!featureNamed && m_hints->GetHints().contains(playlist) &&
        m_hints->GetHints().at(playlist).role == PlaylistRole::SPECIAL)
      continue;
    movie.versions.emplace(playlist);
    if (const auto information{playlistMap.find(playlist)};
        information != playlistMap.end() && information->second.duration >= MIN_MOVIE_DURATION)
      movie.movieDurations.emplace_back(information->second.duration);
  }
  return movie;
}

bool CDiscDirectoryHelper::GetMovieTitleExtraPlaylists(
    const CURL& url,
    CFileItemList& items,
    const CFileItemList& allTitles,
    int mainPlaylist,
    const ClipMap& clips,
    const PlaylistMap& playlistMap,
    const std::vector<unsigned int>& titlePlaylists)
{
  items.Clear();

  if (titlePlaylists.empty() || playlistMap.empty())
    return false;

  const MoviePresentations movie{
      GetMoviePresentations(url, allTitles, mainPlaylist, clips, playlistMap)};

  std::vector<const PlaylistInformation*> extras;
  for (const unsigned int playlist : titlePlaylists)
  {
    const auto information{playlistMap.find(playlist)};
    if (information == playlistMap.end() || movie.versions.contains(playlist) ||
        movie.IsMovie(information->second.duration) ||
        information->second.duration < MIN_EXTRA_DURATION)
      continue;

    // Every extra a disc's project names has speech in a known language, while most of its logos,
    // menus and slideshows have none
    if (std::ranges::all_of(information->second.audioStreams, [](const AudioStreamInfo& stream)
                            { return stream.language.IsUndetermined(); }))
      continue;

    // Titles can lead to the same content, each through a playlist of its own
    if (std::ranges::any_of(extras,
                            [&information](const PlaylistInformation* extra)
                            {
                              return extra->duration == information->second.duration &&
                                     extra->clips == information->second.clips;
                            }))
      continue;

    extras.emplace_back(&information->second);
  }

  for (const PlaylistInformation* extra : extras)
  {
    const auto item{GenerateMovieItem(url, extra->playlist, mainPlaylist, *extra, {})};
    AddStreamDetails(m_getStreamDetails, allTitles, extra->playlist, *item);
    items.Add(item);
  }
  return !items.IsEmpty();
}

bool CDiscDirectoryHelper::GetMovieExtraPlaylists(const CURL& url,
                                                  CFileItemList& items,
                                                  const CFileItemList& allTitles,
                                                  int mainPlaylist,
                                                  const ClipMap& clips,
                                                  const PlaylistMap& playlistMap)
{
  items.Clear();

  if (playlistMap.empty() || !m_hints || !m_hints->HasHints())
    return false;

  const MoviePresentations movie{
      GetMoviePresentations(url, allTitles, mainPlaylist, clips, playlistMap)};

  std::vector<MovieExtra> candidates;
  for (const auto& [playlist, hint] : m_hints->GetHints())
  {
    const auto information{playlistMap.find(playlist)};
    if (hint.role != PlaylistRole::SPECIAL || information == playlistMap.end())
      continue;

    if (movie.versions.contains(playlist))
      CLog::LogF(LOGDEBUG, "Playlist {} ({}) is not an extra - it is a version of the movie",
                 playlist, hint.name);
    else if (movie.IsMovie(information->second.duration))
      CLog::LogF(LOGDEBUG, "Playlist {} ({}) is not an extra - it is the movie", playlist,
                 hint.name);
    else if (information->second.duration < MIN_EXTRA_DURATION)
      CLog::LogF(LOGDEBUG, "Playlist {} ({}) is not an extra - it is too short", playlist,
                 hint.name);
    else
      candidates.push_back({playlist, &hint, &information->second});
  }

  // Of an extra and its copies, the plain presentation is the one kept
  std::ranges::stable_sort(candidates, std::greater{},
                           [](const MovieExtra& extra) { return extra.hint->basePresentation; });

  std::vector<MovieExtra> extras;
  for (const MovieExtra& candidate : candidates)
  {
    const auto original{std::ranges::find_if(
        extras,
        [&candidate](const MovieExtra& extra)
        {
          return !candidate.hint->basePresentation &&
                 extra.hint->extraIdentity == candidate.hint->extraIdentity &&
                 extra.hint->extraTitle == candidate.hint->extraTitle &&
                 extra.hint->extraGroup == candidate.hint->extraGroup &&
                 extra.hint->playAll == candidate.hint->playAll &&
                 std::chrono::abs(extra.information->duration - candidate.information->duration) <=
                     EXTRA_COPY_TOLERANCE;
        })};
    if (original != extras.end())
      CLog::LogF(LOGDEBUG, "Playlist {} ({}) is not an extra - it is a copy of playlist {} ({})",
                 candidate.playlist, candidate.hint->name, original->playlist,
                 original->hint->name);
    else
      extras.emplace_back(candidate);
  }

  // A segment or slate another extra plays is part of that extra rather than one in its own right
  std::vector<MovieExtra> wholeExtras;
  for (const MovieExtra& extra : extras)
  {
    const auto whole{std::ranges::find_if(
        extras,
        [&extra](const MovieExtra& other)
        {
          return !extra.hint->basePresentation && other.hint->basePresentation &&
                 !other.hint->playAll && IsPlayedBy(*extra.information, *other.information);
        })};
    if (whole != extras.end())
      CLog::LogF(LOGDEBUG, "Playlist {} ({}) is not an extra - it is part of playlist {} ({})",
                 extra.playlist, extra.hint->name, whole->playlist, whole->hint->name);
    else
      wholeExtras.emplace_back(extra);
  }

  std::ranges::sort(wholeExtras, {}, &MovieExtra::playlist);

  PlaylistNames titles;
  for (const MovieExtra& extra : wholeExtras)
    titles.emplace(extra.playlist, GetExtraTitle(*extra.hint));

  for (const MovieExtra& extra : wholeExtras)
  {
    const auto item{
        GenerateMovieItem(url, extra.playlist, mainPlaylist, *extra.information, titles)};
    item->SetProperty(EXTRA_TITLE_PROPERTY, titles.at(extra.playlist));
    AddStreamDetails(m_getStreamDetails, allTitles, extra.playlist, *item);
    items.Add(item);

    CLog::LogF(LOGDEBUG, "Playlist {} ({}) is the extra \"{}\"", extra.playlist, extra.hint->name,
               titles.at(extra.playlist));
  }

  return !items.IsEmpty();
}

void CDiscDirectoryHelper::AddRootOptions(const CURL& url,
                                          CFileItemList& items,
                                          AllTitles allTitlesType,
                                          AddMenuAndAllTitlesOptions addMenuAndAllTitlesOptions)
{
  if (addMenuAndAllTitlesOptions & AddMenuAndAllTitlesOptions::ADD_ALL_TITLES)
  {
    CURL path{url};
    if (allTitlesType == AllTitles::MOVIES)
      path.SetFileName(URIUtils::AddFileToFolder("root", "titles", "all"));
    else if (allTitlesType == AllTitles::EPISODES)
      path.SetFileName(URIUtils::AddFileToFolder("root", "titles", "episodes", "all"));

    auto item{std::make_shared<CFileItem>(path.Get(), true)};
    item->SetLabel(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(25002) /* All titles */);
    item->SetSpecialSort(SortSpecial::BOTTOM); // below the playlists, however they are sorted
    item->SetArt(KODI::ART::TYPE::ICON, KODI::ART::DEFAULT::VIDEO_PLAYLISTS);
    items.Add(item);
  }

  if (addMenuAndAllTitlesOptions & AddMenuAndAllTitlesOptions::ADD_MENU)
  {
    CURL path{url};
    path.SetFileName("menu");
    auto item{std::make_shared<CFileItem>(path.Get(), false)};
    item->SetLabel(
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(25026) /* Menu */);
    item->SetSpecialSort(SortSpecial::BOTTOM);
    item->SetArt(KODI::ART::TYPE::ICON, KODI::ART::DEFAULT::PROGRAM);
    items.Add(item);
  }
}

std::vector<CVideoInfoTag> CDiscDirectoryHelper::GetEpisodesOnDisc(const CURL& url)
{
  std::vector<CVideoInfoTag> episodesOnDisc;
  KODI::VIDEO::LIBRARY::GetEpisodesByDiscPath(url.Get(), episodesOnDisc);
  std::ranges::sort(episodesOnDisc,
                    [](const CVideoInfoTag& i, const CVideoInfoTag& j)
                    {
                      if (i.m_iSeason == j.m_iSeason)
                        return i.m_iEpisode < j.m_iEpisode;
                      return i.m_iSeason < j.m_iSeason;
                    });
  return episodesOnDisc;
}

namespace
{
//! \brief Show which playlists are already allocated (and to what)
void LabelUsedPlaylists(CFileItemList& items,
                        const std::vector<KODI::VIDEO::DiscPlaylist>& usedPlaylists)
{
  for (const auto& item : items)
  {
    const int playlist{item->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(-1)};
    if (playlist < 0)
      continue;

    // Several episodes can share one playlist, and choosing it detaches all of them, so all of
    // them are named
    auto owners{usedPlaylists | std::views::filter([playlist](const KODI::VIDEO::DiscPlaylist& used)
                                                   { return used.playlist == playlist; })};
    if (std::ranges::distance(owners) == 0)
      continue;

    const CLocalizeStrings& strings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};

    // An episode names itself, where a movie's asset is one of a known few and is named here so
    // that it can be translated as a whole phrase
    std::string label;
    if (const KODI::VIDEO::DiscPlaylist& first{*owners.begin()};
        first.mediaType == VideoDbContentType::MOVIES)
    {
      if (first.itemType == VideoAssetType::EXTRA)
        label = strings.Get(25023);
      else
        label = strings.Get(25022);
    }
    else
    {
      std::vector<std::string> titles;
      for (const KODI::VIDEO::DiscPlaylist& owner : owners)
        titles.emplace_back(owner.title);
      std::ranges::sort(titles);
      label = StringUtils::Format(strings.Get(25021), StringUtils::Join(titles, ", "));
    }

    const std::string& existing{item->GetLabel()};
    item->SetLabel(existing.empty() ? label : StringUtils::Format("{} ({})", existing, label));
  }
}

// A <playlist> element in an nfo names the playlist the details belong to, which need not be the
// one already stored
int PlaylistFromNfo(const CFileItem& item, int storedPlaylist)
{
  const int playlist{item.GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(-1)};
  return playlist > -1 ? playlist : storedPlaylist;
}

// A removable disc may not be in the drive, and reading its playlists would mean waiting on it
bool IsRemovableDisc(const std::string& path)
{
  return URIUtils::IsRemovableDiscPath(path);
}

// Whether the playlist's duration is known to be the item's own. It is not when an episode could
// not be matched against the disc, as the playlist may hold other episodes too.
enum class PlaylistDuration : bool
{
  WHOLE_PLAYLIST,
  ITEM
};

void ApplyPlaylistDetails(CFileItem& item,
                          const CFileItem& playlistItem,
                          PlaylistDuration playlistDuration = PlaylistDuration::ITEM)
{
  item.SetDynPath(playlistItem.GetDynPath());
  const auto tag{item.GetVideoInfoTag()};
  tag->SetFileNameAndPath(playlistItem.GetDynPath());
  if (playlistItem.HasVideoInfoTag())
  {
    const CVideoInfoTag* playlistTag{playlistItem.GetVideoInfoTag()};

    // The duration of the playlist, or of the episode's part of it where several share one, is
    // measured from the disc and so is preferred over the scraper's.
    // Loose sanity check that the scraper and found durations are similar, to avoid a
    // mis-identified playlist from overwriting the episode's duration and affecting future
    // playlist identification.
    static constexpr int SCRAPED_DURATION_TOLERANCE_PERCENT{50};
    const unsigned int scrapedDuration{tag->GetStaticDuration()};
    const unsigned int discDuration{playlistTag->GetDuration()};
    const bool discDurationDescribesItem{
        discDuration > 0 &&
        (scrapedDuration == 0
             // With nothing to compare against, the disc is trusted only where it is already known
             // to describe the item
             ? playlistDuration == PlaylistDuration::ITEM
             : CheckDurationsWithinTolerance(scrapedDuration * 1000ms, discDuration * 1000ms,
                                             SCRAPED_DURATION_TOLERANCE_PERCENT))};

    // Don't overwrite streamdetails that came from an nfo
    if (playlistTag->HasStreamDetails() && !tag->HasNFOStreamDetails())
    {
      tag->m_streamDetails = playlistTag->m_streamDetails;

      // An unmatched episode may be one of several in the playlist. CVideoInfoTag::GetDuration()
      // prefers the streamdetails duration, so a playlist duration that cannot be the episode's
      // has to be replaced there too, not just left out of the one set below.
      if (playlistDuration == PlaylistDuration::WHOLE_PLAYLIST && !discDurationDescribesItem)
        tag->m_streamDetails.SetAllVideoDurations(static_cast<int>(scrapedDuration));
    }

    // Episode bookmarks. One already set was given explicitly - by an nfo, or by the user - where
    // this one is derived from the disc, so only an absent one is filled in. CBookmark records no
    // source of its own, unlike the streamdetails above.
    if (playlistTag->HasEpisodeBookmark() && !tag->HasEpisodeBookmark())
      tag->m_EpBookmark = playlistTag->m_EpBookmark;

    if (discDurationDescribesItem)
      tag->SetDuration(static_cast<int>(discDuration));
  }

  if (tag->GetAssetInfo().GetTitle().empty())
  {
    // An extra the disc does not name is left for whoever adds it to name
    if (tag->GetAssetInfo().GetType() == VideoAssetType::EXTRA)
      tag->GetAssetInfo().SetTitle(playlistItem.GetProperty(EXTRA_TITLE_PROPERTY).asString());
    else
      tag->GetAssetInfo().SetTitle(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
          VIDEO_VERSION_ID_DEFAULT));
  }
  if (playlistItem.HasProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST))
    item.SetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST,
                     playlistItem.GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST));
}
} // unnamed namespace

bool CDiscDirectoryHelper::GetOrShowPlaylistSelection(const CFileItem& item,
                                                      CFileItemList& items,
                                                      MenuDecision playback,
                                                      bool forPlayback)
{
  const bool silent{playback == MenuDecision::SILENT};
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto action = static_cast<SimilarVideoScanAction>(
      settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_SIMILARVIDEOACTION));
  const bool isExtra{item.HasVideoInfoTag() &&
                     item.GetVideoInfoTag()->GetAssetInfo().GetType() == VideoAssetType::EXTRA};

#if defined(HAS_UDFREAD)
  // An image is probed, as its path doesn't tell which disc it holds. It then stays mounted for its
  // titles to be read.
  std::optional<CUDFKeep> udfKeep{std::in_place, item.GetDynPath()};
#endif
  const std::string disc{UTILS::DISCS::GetDiscUrl(item.GetDynPath())};

  // Every extra on a disc is wanted, whether or not versions are
  //! @todo Return the versions on a DVD too
  const bool returnMultipleItems{
      silent && (isExtra || (action != SimilarVideoScanAction::NONE &&
                             item.GetVideoContentType() == VideoDbContentType::MOVIES &&
                             !URIUtils::IsProtocol(disc, "dvd")))};

  const std::string directory{
      [&item, &disc, &playback, &returnMultipleItems, isExtra]
      {
        if (disc.empty())
          return std::string{};

        const bool forceSelection{
            item.GetProperty(KODI::ITEM::PROPERTY::FORCE_PLAYLIST_SELECTION).asBoolean(false)};

        // Single episode
        if (item.GetVideoContentType() == VideoDbContentType::EPISODES && !forceSelection)
        {
          const CVideoInfoTag* tag{item.GetVideoInfoTag()};
          return URIUtils::GetDiscEpisodePath(disc, tag->m_iSeason, tag->m_iEpisode);
        }

        using enum MenuDecision;
        using enum VideoDbContentType;
        if (isExtra && (playback == SILENT || playback == SHOW_SIMPLE_MENU))
          return URIUtils::GetDiscExtrasPath(disc);

        // Playlists > 70% longest
        if (playback == SHOW_SIMPLE_MENU)
        {
          if (item.GetVideoContentType() == EPISODES || item.GetVideoContentType() == TVSHOWS)
            return URIUtils::GetDiscTitlesPath(disc, URIUtils::GetAllTitles::LONG,
                                               URIUtils::AllTitlesOptions::EPISODES);
          else
            return URIUtils::GetDiscTitlesPath(disc, URIUtils::GetAllTitles::LONG,
                                               URIUtils::AllTitlesOptions::MOVIES);
        }

        if (item.GetVideoContentType() == EPISODES || item.GetVideoContentType() == TVSHOWS ||
            forceSelection)
          // Single main title
          return URIUtils::GetDiscMainTitlePath(disc);
        else if (returnMultipleItems)
          // Versions
          return URIUtils::GetDiscMainTitlePath(disc, URIUtils::GetAllTitles::ALL);
        else
          // Single main title
          return URIUtils::GetDiscMainTitlePath(disc);
      }()};
  if (directory.empty())
  {
    CLog::LogF(LOGERROR, "Unable to derive a disc path from {}",
               CURL::GetRedacted(item.GetDynPath()));
    return false;
  }

  // Get playlists that are already used (to avoid duplicates in file table)
  std::vector<KODI::VIDEO::DiscPlaylist> usedPlaylists{};

  // Add what the scraper knows to the disc url, as the disc's directory needs it to work out
  // which playlist an episode is. The duration narrows the candidates; the title is the only
  // thing that could tell one special from another.
  std::string directoryDuration{directory};
  if (item.HasVideoInfoTag() && item.GetVideoContentType() == VideoDbContentType::EPISODES)
  {
    const CVideoInfoTag& tag{*item.GetVideoInfoTag()};
    CURL dirUrl(directory);
    if (tag.GetDuration() > 0)
      dirUrl.SetOption("duration", std::to_string(tag.GetDuration()));
    if (!tag.GetTitle().empty())
      dirUrl.SetOption("title", tag.GetTitle());
    directoryDuration = dirUrl.Get();
  }

  // Get items. A disc naming no extras is no failure, so is not logged as one. To choose from, the
  // playlists its titles play are offered instead.
  CFileItemList sourceItems;
  const bool listingExtras{isExtra && directory == URIUtils::GetDiscExtrasPath(disc)};
  const auto getExtras{[&sourceItems, silent](const std::string& path)
                       {
                         return GetDirectoryItems(path, sourceItems, CDirectory::CHints(),
                                                  silent) &&
                                !sourceItems.IsEmpty();
                       }};
  if (listingExtras ? !getExtras(directoryDuration) &&
                          (silent || !getExtras(URIUtils::GetDiscExtraTitlesPath(disc)))
                    : !GetItems(sourceItems, directoryDuration, silent))
  {
    // No main movie or episode playlist found
    if (silent)
      return false;

    // Not silent so fallback to all titles
    const std::string fallbackDirectory{
        item.GetVideoContentType() == VideoDbContentType::EPISODES ||
                item.GetVideoContentType() == VideoDbContentType::TVSHOWS
            ? URIUtils::GetDiscTitlesPath(disc, URIUtils::GetAllTitles::ALL,
                                          URIUtils::AllTitlesOptions::EPISODES)
            : URIUtils::GetDiscTitlesPath(disc, URIUtils::GetAllTitles::ALL,
                                          URIUtils::AllTitlesOptions::MOVIES)};
    if (!GetItems(sourceItems, fallbackDirectory, silent))
    {
      // A DVD whose titles can't be read still plays through its own menus
      if (forPlayback && URIUtils::IsProtocol(disc, "dvd"))
      {
        items.Add(std::make_shared<CFileItem>(item));
        return true;
      }

      CGUIDialogOK::ShowAndGetInput(
          CVariant{257},
          CVariant{item.GetVideoContentType() == VideoDbContentType::EPISODES ? 25017 : 25016});
      return false;
    }
  }
  else if (isExtra && !silent)
  {
    // The disc may hold an extra it does not name
    AddRootOptions(CURL{directory}, sourceItems, AllTitles::MOVIES,
                   AddMenuAndAllTitlesOptions::ADD_ALL_TITLES);
  }

#if defined(HAS_UDFREAD)
  udfKeep.reset(); // Not while the user chooses
#endif

  // Select item
  CFileItem selectedItem;
  if (!silent)
  {
    if (playback == MenuDecision::SHOW_SIMPLE_MENU)
    {
      // Playlists used by other items are only of interest if this choice will be saved, as
      // choosing one of them reassigns the item it belongs to. The version manager saves its
      // (version typed) items itself, but only when it asked for the selection.
      std::vector<KODI::VIDEO::DiscPlaylist> reusablePlaylists;
      if (KODI::VIDEO::UTILS::CanSaveDiscPlaylist(item) ||
          (item.HasVideoInfoTag() &&
           item.GetVideoInfoTag()->GetMediaType() == KODI::MEDIA::TYPE::VIDEO_VERSION &&
           item.GetProperty(KODI::ITEM::PROPERTY::FORCE_PLAYLIST_SELECTION).asBoolean(false)))
      {
        usedPlaylists = KODI::VIDEO::LIBRARY::GetPlaylistsByPath(URIUtils::GetDiscTitlePath(disc));

        // The playlist this item already uses is labelled like any other, but choosing it again
        // is no change and must not go through the reassignment
        reusablePlaylists = usedPlaylists;
        if (const int playlist{URIUtils::GetDiscTitleFromPath(item.GetDynPath())}; playlist != -1)
        {
          std::erase_if(reusablePlaylists, [&playlist](const KODI::VIDEO::DiscPlaylist& p)
                        { return p.playlist == playlist; });
        }
      }

      // Use simple menu dialog to select playlist
      bool offerMenu{forPlayback};
      while (true)
      {
        // Episodes are shown by duration descending
        if (item.GetVideoContentType() == VideoDbContentType::EPISODES ||
            item.GetVideoContentType() == VideoDbContentType::TVSHOWS)
          sourceItems.Sort(SortBy::TIME, SortOrder::DESCENDING);

        if (!offerMenu)
        {
          for (int i = sourceItems.Size() - 1; i >= 0; --i)
          {
            if (URIUtils::IsDiscMenuPath(sourceItems[i]->GetDynPath()))
              sourceItems.Remove(i);
          }
        }

        LabelUsedPlaylists(sourceItems, usedPlaylists);

        if (!CGUIDialogSimpleMenu::ShowPlaylistSelection(item, selectedItem, sourceItems,
                                                         reusablePlaylists))
          return false;

        // If a non-folder item is selected, we're done
        if (!selectedItem.IsFolder())
          break;

        // Folder selected - retrieve all titles within it
        if (!GetItems(sourceItems, selectedItem.GetDynPath(), silent))
          return false;

        // The disc's menu is offered in the first list only
        offerMenu = false;
      }
    }
  }
  else
  {
    // Silent
    // The All titles and Menu options are not playlists
    const auto playlistCount{std::ranges::count_if(
        sourceItems, [](const auto& sourceItem)
        { return sourceItem->HasProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST); })};

    // A scan must not store a guess, or later playback would use it without asking
    if (sourceItems[0]->GetProperty(MULTIPLE_SPECIALS_PROPERTY).asBoolean(false))
    {
      CLog::LogF(LOGDEBUG, "Not choosing between the {} specials offered for {}", playlistCount,
                 CURL::GetRedacted(directory));
      return false;
    }

    if (playlistCount > 1 && !returnMultipleItems)
    {
      CLog::LogF(LOGDEBUG, "Automatically selected playlist {} of the {} offered for {}",
                 sourceItems[0]->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger32(0),
                 playlistCount, CURL::GetRedacted(directory));
    }
  }

  auto GenerateItem{[](const CFileItem& originalItem, const CFileItem& selectedItem)
                    {
                      auto newItem{std::make_shared<CFileItem>(originalItem)};
                      ApplyPlaylistDetails(*newItem, selectedItem);
                      newItem->SetProperty(KODI::ITEM::PROPERTY::UNRESOLVED_PATH,
                                           originalItem.GetDynPath());
                      return newItem;
                    }};

  items.Clear();
  if (!selectedItem.GetPath().empty())
  {
    // If SelectedItem is not empty then we have a user selected playlist, so return it
    items.Add(GenerateItem(item, selectedItem));
  }
  else if (!returnMultipleItems)
    // Return single item
    items.Add(GenerateItem(item, *sourceItems[0]));
  else
  {
    // Return all items
    for (const auto& sourceItem : sourceItems)
      items.Add(GenerateItem(item, *sourceItem));
  }

  return true;
}

bool CDiscDirectoryHelper::ReadResolvedPlaylist(CFileItem& item)
{
  const std::string path{item.GetDynPath()};
  const int playlist{URIUtils::GetDiscTitleFromPath(path)};
  if (playlist < 0 || IsRemovableDisc(path))
    return false;

  // The nfo's choice wins over the stored path. Reading the stored playlist first would overwrite
  // the nfo's with its own and leave nothing for AddVideo() to redirect.
  const int wanted{PlaylistFromNfo(item, playlist)};
  const std::string wantedPath{wanted == playlist ? path
                                                  : URIUtils::GetDiscTitlePath(path, wanted)};

  CFileItemList playlistItems;
  if (!GetItems(playlistItems, wantedPath, true))
    return false;

  ApplyPlaylistDetails(item, *playlistItems[0]);
  CLog::LogF(LOGDEBUG, "Read the details of playlist {} for {}", wanted,
             CURL::GetRedacted(wantedPath));
  return true;
}

bool CDiscDirectoryHelper::ReadEpisodePlaylist(CFileItem& item)
{
  const std::string path{item.GetDynPath()};
  const int playlist{URIUtils::GetDiscTitleFromPath(path)};
  if (playlist < 0 || IsRemovableDisc(path))
    return false;

  const CVideoInfoTag* tag{item.GetVideoInfoTag()};
  const int season{tag->m_iSeason};
  const int episode{tag->m_iEpisode};
  std::string directory{URIUtils::GetDiscEpisodePath(path, season, episode)};
  if (!directory.empty())
  {
    // The disc's directory needs the duration to tell apart episodes sharing a playlist
    if (const unsigned int duration{tag->GetDuration()}; duration > 0)
    {
      CURL url{directory};
      url.SetOption("duration", std::to_string(duration));
      directory = url.Get();
    }

    // An episode can be found on more than one playlist (eg. alternative language variants), so
    // the assigned one is looked for among them all before the match is rejected
    CFileItemList episodeItems;
    if (GetItems(episodeItems, directory, true))
    {
      const CFileItem* matched{nullptr};
      for (const auto& candidate : episodeItems)
      {
        if (URIUtils::GetDiscTitleFromPath(candidate->GetDynPath()) == playlist)
        {
          matched = candidate.get();
          break;
        }
      }

      if (matched)
      {
        ApplyPlaylistDetails(item, *matched);
        CLog::LogF(LOGDEBUG, "Season {} episode {} matched playlist {} again", season, episode,
                   playlist);
        return true;
      }

      CLog::LogF(LOGDEBUG,
                 "Season {} episode {} matched {} other playlist(s), so assigned playlist {} is "
                 "kept",
                 season, episode, episodeItems.Size(), playlist);
    }
  }

  CFileItemList playlistItems;
  if (!GetItems(playlistItems, path, true))
    return false;

  ApplyPlaylistDetails(item, *playlistItems[0], PlaylistDuration::WHOLE_PLAYLIST);
  CLog::LogF(
      LOGDEBUG,
      "Season {} episode {} was not matched on the disc, so the details of assigned playlist "
      "{} are used, its duration only if it could be the episode's",
      season, episode, playlist);
  return true;
}

bool CDiscDirectoryHelper::GetItems(CFileItemList& items, const std::string& directory, bool silent)
{
  items.Clear();
  if (!GetDirectoryItems(directory, items, CDirectory::CHints(), silent))
  {
    CLog::LogF(LOGERROR, "Failed to get play directory for {}", directory);
    return false;
  }

  if (items.IsEmpty())
  {
    CLog::LogF(LOGERROR, "Failed to get any items in {}", directory);
    return false;
  }

  return true;
}

bool CDiscDirectoryHelper::GetDirectoryItems(const std::string& path,
                                             CFileItemList& items,
                                             const CDirectory::CHints& hints,
                                             bool silent)
{
  if (silent)
  {
    // Non-interactive path so skip the busy dialog
    return CDirectory::GetDirectory(path, items, hints);
  }

  CGetDirectoryItems getItems(path, items, hints);
  if (!CGUIDialogBusy::Wait(&getItems, 100, true))
  {
    return false;
  }
  return getItems.m_result;
}
