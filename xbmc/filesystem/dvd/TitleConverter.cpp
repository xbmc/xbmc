/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TitleConverter.h"

#include "IFOReader.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "language/LanguageTag.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>

using namespace KODI::LANGUAGE;
using namespace std::chrono_literals;

namespace XFILE::DVD
{
namespace
{
//! A cell of a title set, by its video object and its number in that
using CellKey = std::pair<unsigned int, unsigned int>;

CellKey KeyOf(const Cell& cell)
{
  return {cell.vobId, cell.cellId};
}

struct Clip
{
  unsigned int id{0};
  std::chrono::milliseconds duration{0};
};

//! The clips of each program chain of a title set, by the chain's number
using ChainClips = std::map<unsigned int, std::vector<Clip>>;

bool IsPlayed(const Cell& cell)
{
  return cell.angle <= 1;
}

const ProgramChain* GetProgramChain(const TitleSet& titleSet, unsigned int number)
{
  return number >= 1 && number <= titleSet.programChains.size()
             ? &titleSet.programChains[number - 1]
             : nullptr;
}

const std::vector<PartOfTitle>& GetChapters(const TitleSet& titleSet, const Title& title)
{
  static const std::vector<PartOfTitle> none;
  return title.titleSetTitle >= 1 && title.titleSetTitle <= titleSet.titles.size()
             ? titleSet.titles[title.titleSetTitle - 1]
             : none;
}

/*!
 \brief Divide the cells of a title set's program chains into clips.
 \param chains the chains that titles play
 \param nextClip the number to give the next clip, which is its own on the disc
 */
ChainClips GetClips(const TitleSet& titleSet,
                    const std::vector<unsigned int>& chains,
                    unsigned int& nextClip)
{
  // What comes before and after each cell in the chains, or nothing at an end of one
  struct Neighbours
  {
    std::set<std::optional<CellKey>> before;
    std::set<std::optional<CellKey>> after;
  };
  std::map<CellKey, Neighbours> neighbours;
  std::map<unsigned int, std::vector<Cell>> played;
  for (const unsigned int number : chains)
  {
    const auto [it, isNew]{played.try_emplace(number)};
    if (!isNew)
      continue;

    std::vector<Cell>& cells{it->second};
    std::ranges::copy_if(GetProgramChain(titleSet, number)->cells, std::back_inserter(cells),
                         IsPlayed);
    for (size_t i = 0; i < cells.size(); ++i)
    {
      Neighbours& cell{neighbours[KeyOf(cells[i])]};
      cell.before.emplace(i > 0 ? std::optional{KeyOf(cells[i - 1])} : std::nullopt);
      cell.after.emplace(i + 1 < cells.size() ? std::optional{KeyOf(cells[i + 1])} : std::nullopt);
    }
  }

  // Whether nothing plays either of two consecutive cells without the other
  const auto areInseparable = [&neighbours](const Cell& first, const Cell& second)
  {
    return first.vobId == second.vobId && KeyOf(first) != KeyOf(second) &&
           neighbours[KeyOf(first)].after.size() == 1 &&
           neighbours[KeyOf(second)].before.size() == 1;
  };

  // A clip always starts with the same cell, so is known by that
  std::map<CellKey, unsigned int> ids;
  ChainClips clips;
  for (const unsigned int number : chains)
  {
    const auto [it, isNew]{clips.try_emplace(number)};
    if (!isNew)
      continue;

    const std::vector<Cell>& cells{played[number]};
    for (size_t i = 0; i < cells.size(); ++i)
    {
      if (i == 0 || !areInseparable(cells[i - 1], cells[i]))
      {
        const auto [id, isNewClip]{ids.try_emplace(KeyOf(cells[i]), nextClip)};
        if (isNewClip)
          ++nextClip;
        it->second.emplace_back(Clip{.id = id->second});
      }
      it->second.back().duration += cells[i].duration;
    }
  }
  return clips;
}

VideoStreamInfo ToVideoStream(const VideoAttributes& attributes, const Title& title)
{
  VideoStreamInfo video;
  video.valid = true;
  video.codecName = attributes.mpegVersion == 1 ? "mpeg1" : "mpeg2";
  video.width = static_cast<int>(attributes.width);
  video.height = static_cast<int>(attributes.height);
  video.angles = static_cast<int>(title.angles);
  if (attributes.aspectRatio == AspectRatio::RATIO_4_3)
    video.videoAspectRatio = 4.0f / 3.0f;
  else if (attributes.aspectRatio == AspectRatio::RATIO_16_9)
    video.videoAspectRatio = 16.0f / 9.0f;
  return video;
}

// The streams are described as CDVDInputStreamNavigator describes them, so that a title scanned and
// one played agree

AudioStreamInfo ToAudioStream(const AudioAttributes& attributes)
{
  AudioStreamInfo audio;
  audio.valid = true;
  switch (attributes.format)
  {
    using enum AudioFormat;
    case AC3:
      audio.codecName = "ac3";
      break;
    case MPEG1:
      audio.codecName = "mp1";
      break;
    case MPEG2:
      audio.codecName = "mp2";
      break;
    case LPCM:
      audio.codecName = "pcm";
      break;
    case DTS:
      audio.codecName = "dts";
      break;
    case UNKNOWN:
      break;
  }
  audio.channels = static_cast<int>(attributes.channels);
  audio.language = CLanguageTag::Parse(attributes.language);
  if (attributes.codeExtension == 2)
    audio.flags = StreamFlags::FLAG_VISUAL_IMPAIRED;
  return audio;
}

SubtitleStreamInfo ToSubtitleStream(const SubpictureAttributes& attributes)
{
  SubtitleStreamInfo subtitle;
  subtitle.valid = true;
  subtitle.codecName = "dvd_subtitle";
  subtitle.language = CLanguageTag::Parse(attributes.language);
  switch (attributes.codeExtension)
  {
    case 1: // Captions
    case 2: // Large captions
    case 5: // Closed captions
    case 6: // Large closed captions
    case 7: // Children's closed captions
      subtitle.flags = StreamFlags::FLAG_HEARING_IMPAIRED;
      break;
    case 9:
      subtitle.flags = StreamFlags::FLAG_FORCED;
      break;
    default:
      break;
  }
  return subtitle;
}

//! The identifier of an audio stream in the program stream, by the stream's coding
unsigned int GetAudioStreamId(AudioFormat format, unsigned int stream)
{
  switch (format)
  {
    using enum AudioFormat;
    case AC3:
      return 0x80 + stream;
    case DTS:
      return 0x88 + stream;
    case LPCM:
      return 0xA0 + stream;
    case MPEG1:
    case MPEG2:
      return 0xC0 + stream;
    default:
      return 0x90 + stream; // SDDS
  }
}

unsigned int GetSubpictureStreamId(const SubpictureStreams& streams, AspectRatio aspectRatio)
{
  return 0x20 + (aspectRatio == AspectRatio::RATIO_16_9 ? streams.wide : streams.standard);
}

PlaylistInformation ConvertTitle(const TitleSet& titleSet,
                                 const Title& title,
                                 const std::vector<unsigned int>& chains,
                                 const ChainClips& clips)
{
  PlaylistInformation information;
  information.playlist = title.number;

  std::set<unsigned int> audioStreams;
  std::set<unsigned int> subpictureStreams;
  for (const unsigned int number : chains)
  {
    for (const Clip& clip : clips.at(number))
    {
      information.clips.emplace_back(clip.id);
      information.clipDuration.emplace(clip.id, clip.duration);
    }

    // The title set's streams that the chain offers
    const ProgramChain& chain{*GetProgramChain(titleSet, number)};
    for (unsigned int i = 0; i < titleSet.audioStreams.size(); ++i)
    {
      if (!chain.audioStreams[i])
        continue;
      audioStreams.emplace(i);
      information.presentedStreams.emplace(
          GetAudioStreamId(titleSet.audioStreams[i].format, *chain.audioStreams[i]));
    }
    for (unsigned int i = 0; i < titleSet.subpictureStreams.size(); ++i)
    {
      if (!chain.subpictureStreams[i])
        continue;
      subpictureStreams.emplace(i);
      information.presentedStreams.emplace(
          GetSubpictureStreamId(*chain.subpictureStreams[i], titleSet.video.aspectRatio));
    }
  }

  const CTitleTimeline timeline{titleSet, title};
  information.duration = timeline.GetDuration();
  for (const auto& [number, start] : timeline.GetChapters())
    information.chapters.emplace_back(start);

  information.videoStreams.emplace_back(ToVideoStream(titleSet.video, title));
  for (const unsigned int stream : audioStreams)
    information.audioStreams.emplace_back(ToAudioStream(titleSet.audioStreams[stream]));
  for (const unsigned int stream : subpictureStreams)
    information.pgStreams.emplace_back(ToSubtitleStream(titleSet.subpictureStreams[stream]));
  return information;
}

//! What a title is made of, so that a disc whose titles are misjudged can be described from its log
void LogTitle(const TitleSet& titleSet,
              const Title& title,
              const std::vector<unsigned int>& chains,
              const PlaylistInformation& information)
{
  if (!CServiceBroker::GetLogging().CanLogComponent(LOGBLURAY))
    return;

  std::vector<int64_t> chapters;
  for (const std::chrono::milliseconds chapter : information.chapters)
    chapters.emplace_back(chapter.count());
  CLog::LogF(LOGDEBUG,
             "Title {} is title {} of title set {}, duration {} ms, {} angle(s), chapters {}",
             title.number, title.titleSetTitle, title.titleSet, information.duration.count(),
             title.angles, fmt::join(chapters, ","));

  for (const unsigned int number : chains)
  {
    std::vector<std::string> cells;
    for (const Cell& cell : GetProgramChain(titleSet, number)->cells)
      cells.emplace_back(fmt::format("{}/{}{} {}", cell.vobId, cell.cellId,
                                     cell.angle > 0 ? fmt::format(" angle {}", cell.angle) : "",
                                     cell.duration.count()));
    CLog::LogF(LOGDEBUG, "Title {} program chain {} - VOB/cell duration(ms) {}", title.number,
               number, fmt::join(cells, ", "));
  }
}

bool IsAspectCopy(const PlaylistInformation& copy, const PlaylistInformation& original)
{
  const auto areClose = [](std::chrono::milliseconds a, std::chrono::milliseconds b)
  { return std::chrono::abs(a - b) <= MOVIE_EQUAL_LENGTH_TOLERANCE; };
  // Streams compare equal whatever their channels
  const auto areAlike = [](const AudioStreamInfo& a, const AudioStreamInfo& b)
  { return a == b && a.channels == b.channels; };

  const float copyAspectRatio{copy.videoStreams.front().videoAspectRatio};
  return copyAspectRatio > 0.0f &&
         copyAspectRatio < original.videoStreams.front().videoAspectRatio &&
         copy.duration >= MIN_MOVIE_DURATION && areClose(copy.duration, original.duration) &&
         std::ranges::equal(copy.audioStreams, original.audioStreams, areAlike) &&
         copy.pgStreams == original.pgStreams &&
         // A title of a single chapter has nothing to tell it apart from another as long
         copy.chapters.size() > 1 && std::ranges::equal(copy.chapters, original.chapters, areClose);
}

// More than any disc has room to make of a movie. A copy protection adds dozens of titles.
constexpr size_t MAX_VERSIONS{5};

//! The clips of a title that another plays too, in the order played. One shorter than a second is
//! filler, which titles having nothing else in common can share.
std::vector<unsigned int> GetSharedClips(const PlaylistInformation& title,
                                         const PlaylistInformation& other,
                                         const ClipMap& clips)
{
  std::vector<unsigned int> shared;
  std::ranges::copy_if(title.clips, std::back_inserter(shared),
                       [&other, &clips](unsigned int clip)
                       {
                         return clips.at(clip).duration >= 1s &&
                                std::ranges::find(other.clips, clip) != other.clips.end();
                       });
  return shared;
}

bool IsVersion(const PlaylistInformation& title,
               const PlaylistInformation& movie,
               const ClipMap& clips)
{
  const std::vector<unsigned int> shared{GetSharedClips(movie, title, clips)};
  if (shared != GetSharedClips(title, movie, clips))
    return false;

  std::chrono::milliseconds duration{0};
  for (const unsigned int clip : shared)
    duration += clips.at(clip).duration;
  return duration >= movie.duration * MAIN_TITLE_LENGTH_PERCENT / 100;
}
} // namespace

std::vector<unsigned int> GetProgramChains(const TitleSet& titleSet, const Title& title)
{
  std::vector<unsigned int> chains;
  for (const PartOfTitle& chapter : GetChapters(titleSet, title))
  {
    if (GetProgramChain(titleSet, chapter.programChain) &&
        std::ranges::find(chains, chapter.programChain) == chains.end())
      chains.emplace_back(chapter.programChain);
  }

  if (chains.empty())
  {
    const auto entry{
        std::ranges::find_if(titleSet.programChains, [&title](const ProgramChain& chain)
                             { return chain.entry && chain.title == title.titleSetTitle; })};
    if (entry != titleSet.programChains.end())
      chains.emplace_back(static_cast<unsigned int>(entry - titleSet.programChains.begin()) + 1);
  }
  return chains;
}

CTitleTimeline::CTitleTimeline(const TitleSet& titleSet, const Title& title)
{
  for (const unsigned int number : GetProgramChains(titleSet, title))
  {
    Chain& chain{m_chains.emplace_back(Chain{.number = number, .start = m_duration})};
    for (const Cell& cell : GetProgramChain(titleSet, number)->cells)
    {
      if (IsPlayed(cell))
      {
        chain.cells.emplace_back(m_duration);
        m_duration += cell.duration;
      }
      else // Another angle of the cell before
        chain.cells.emplace_back(chain.cells.empty() ? m_duration : chain.cells.back());
    }
  }

  const std::vector<PartOfTitle>& chapters{DVD::GetChapters(titleSet, title)};
  for (unsigned int i = 0; i < chapters.size(); ++i)
  {
    const PartOfTitle& chapter{chapters[i]};
    const ProgramChain* chain{GetProgramChain(titleSet, chapter.programChain)};
    if (!chain || chapter.program == 0 || chapter.program > chain->programs.size())
      continue;
    if (const auto start{GetCellStart(chapter.programChain, chain->programs[chapter.program - 1])})
      m_chapters.emplace(i + 1, *start);
  }
}

unsigned int CTitleTimeline::GetChapter(std::chrono::milliseconds time) const
{
  unsigned int playing{0};
  for (const auto& [number, start] : m_chapters)
  {
    if (start <= time && (playing == 0 || start >= m_chapters.at(playing)))
      playing = number;
  }
  return playing;
}

std::optional<std::chrono::milliseconds> CTitleTimeline::GetCellStart(unsigned int programChain,
                                                                      unsigned int cell) const
{
  const auto chain{std::ranges::find(m_chains, programChain, &Chain::number)};
  if (chain == m_chains.end() || cell == 0 || cell > chain->cells.size())
    return std::nullopt;
  return chain->cells[cell - 1];
}

std::optional<CTitleTimeline::Position> CTitleTimeline::GetPosition(
    std::chrono::milliseconds time) const
{
  if (time > m_duration)
    return std::nullopt;

  // The last to have started, passing over a chain that plays nothing
  const auto chain{
      std::ranges::find_if(m_chains.rbegin(), m_chains.rend(), [time](const Chain& candidate)
                           { return !candidate.cells.empty() && candidate.start <= time; })};
  if (chain == m_chains.rend())
    return std::nullopt;
  return Position{.programChain = chain->number, .time = time - chain->start};
}

std::vector<PlaylistInformation> ConvertTitles(const DiscInformation& disc)
{
  // The clips of a title depend on what the other titles of its title set play
  std::map<unsigned int, std::vector<unsigned int>> titleChains;
  std::map<unsigned int, std::vector<unsigned int>> titleSetChains;
  for (const Title& title : disc.titles)
  {
    const auto titleSet{disc.titleSets.find(title.titleSet)};
    if (titleSet == disc.titleSets.end())
      continue;
    const std::vector<unsigned int> chains{GetProgramChains(titleSet->second, title)};
    titleSetChains[title.titleSet].insert(titleSetChains[title.titleSet].end(), chains.begin(),
                                          chains.end());
    titleChains.emplace(title.number, chains);
  }

  unsigned int nextClip{1};
  std::map<unsigned int, ChainClips> clips;
  for (const auto& [number, chains] : titleSetChains)
    clips.emplace(number, GetClips(disc.titleSets.at(number), chains, nextClip));

  std::vector<PlaylistInformation> titles;
  for (const Title& title : disc.titles)
  {
    const auto chains{titleChains.find(title.number)};
    if (chains == titleChains.end())
      continue;

    const TitleSet& titleSet{disc.titleSets.at(title.titleSet)};
    titles.emplace_back(ConvertTitle(titleSet, title, chains->second, clips.at(title.titleSet)));
    LogTitle(titleSet, title, chains->second, titles.back());
  }
  return titles;
}

void RemoveAspectCopies(std::vector<PlaylistInformation>& titles)
{
  std::set<unsigned int> copies;
  for (const PlaylistInformation& title : titles)
  {
    const auto original{std::ranges::find_if(titles, [&title](const PlaylistInformation& other)
                                             { return IsAspectCopy(title, other); })};
    if (original == titles.end())
      continue;
    CLog::LogF(LOGDEBUG, "Discarding title {} - the 4:3 copy of title {}", title.playlist,
               original->playlist);
    copies.emplace(title.playlist);
  }
  std::erase_if(titles, [&copies](const PlaylistInformation& title)
                { return copies.contains(title.playlist); });
}

std::vector<unsigned int> GetVersions(
    const std::vector<unsigned int>& titles,
    const std::map<unsigned int, PlaylistInformation>& information,
    const std::map<unsigned int, ClipInfo>& clips)
{
  std::vector<unsigned int> versions;
  for (const unsigned int number : titles)
  {
    const PlaylistInformation& title{information.at(number)};
    if (!versions.empty() && !IsVersion(title, information.at(versions.front()), clips))
    {
      CLog::LogF(LOGDEBUG,
                 "Title {} doesn't play enough of title {} in order to be a version of it", number,
                 versions.front());
      continue;
    }

    // With no more than a logo between them, only a stream the other lacks makes it worth having
    const auto same{std::ranges::find_if(
        versions,
        [&title, &information](unsigned int version)
        {
          const PlaylistInformation& other{information.at(version)};
          return std::chrono::abs(title.duration - other.duration) <=
                     MOVIE_EQUAL_LENGTH_TOLERANCE &&
                 std::ranges::includes(other.presentedStreams, title.presentedStreams);
        })};
    if (same != versions.end())
    {
      CLog::LogF(LOGDEBUG, "Title {} is title {} again", number, *same);
      continue;
    }
    versions.emplace_back(number);
  }

  if (versions.size() > MAX_VERSIONS)
  {
    CLog::LogF(LOGDEBUG, "Titles {} are too many to be versions, so only the first is taken",
               fmt::join(versions, ", "));
    versions.resize(1);
  }
  return versions;
}
} // namespace XFILE::DVD
