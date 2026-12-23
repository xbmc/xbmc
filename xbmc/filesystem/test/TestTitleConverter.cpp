/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/dvd/IFOReader.h"
#include "filesystem/dvd/TitleConverter.h"

#include <chrono>
#include <map>
#include <set>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace XFILE::DVD;
using namespace std::chrono_literals;

namespace
{
using Clips = std::vector<unsigned int>;
using Times = std::vector<std::chrono::milliseconds>;

Cell MakeCell(unsigned int vobId,
              unsigned int cellId,
              std::chrono::milliseconds duration,
              unsigned int angle = 0)
{
  Cell cell;
  cell.vobId = vobId;
  cell.cellId = cellId;
  cell.duration = duration;
  cell.angle = angle;
  return cell;
}

//! A chain of a title with a program for each of its cells
ProgramChain MakeChain(unsigned int title, const std::vector<Cell>& cells)
{
  ProgramChain chain;
  chain.read = true;
  chain.entry = true;
  chain.title = title;
  chain.cells = cells;
  for (unsigned int i = 1; i <= cells.size(); ++i)
    chain.programs.emplace_back(i);
  return chain;
}

//! A disc of one title set, a title of which has its chapters
DiscInformation MakeDisc(const std::vector<ProgramChain>& chains,
                         const std::vector<std::vector<PartOfTitle>>& titles)
{
  DiscInformation disc;
  TitleSet& titleSet{disc.titleSets[1]};
  titleSet.programChains = chains;
  titleSet.titles = titles;
  for (unsigned int i = 1; i <= titles.size(); ++i)
  {
    Title title;
    title.number = i;
    title.angles = 1;
    title.titleSet = 1;
    title.titleSetTitle = i;
    disc.titles.emplace_back(title);
  }
  return disc;
}
} // namespace

TEST(TestTitleConverter, ATitlesChaptersStartWhereItsCellsDo)
{
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(1, 1, 10s), MakeCell(1, 2, 20s), MakeCell(1, 3, 30s)})},
               {{{.programChain = 1, .program = 1}, {.programChain = 1, .program = 3}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  ASSERT_EQ(1U, titles.size());
  EXPECT_EQ(1U, titles[0].playlist);
  EXPECT_EQ(60s, titles[0].duration);
  EXPECT_EQ(Times({0s, 30s}), titles[0].chapters);
  EXPECT_EQ(Clips({1}), titles[0].clips);
  EXPECT_EQ(60s, titles[0].clipDuration.at(1));
}

// Episodes and a title playing them all, as a disc of a tv show has
TEST(TestTitleConverter, TitlesPlayingTheSameCellsShareTheirClips)
{
  const std::vector<Cell> first{MakeCell(1, 1, 10min), MakeCell(1, 2, 12min)};
  const std::vector<Cell> second{MakeCell(2, 1, 11min), MakeCell(2, 2, 13min)};
  std::vector<Cell> both{first};
  both.insert(both.end(), second.begin(), second.end());
  const DiscInformation disc{
      MakeDisc({MakeChain(1, both), MakeChain(2, first), MakeChain(3, second)},
               {{{.programChain = 1, .program = 1}},
                {{.programChain = 2, .program = 1}},
                {{.programChain = 3, .program = 1}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  ASSERT_EQ(3U, titles.size());
  EXPECT_EQ(Clips({1, 2}), titles[0].clips);
  EXPECT_EQ(Clips({1}), titles[1].clips);
  EXPECT_EQ(Clips({2}), titles[2].clips);
  EXPECT_EQ(22min, titles[0].clipDuration.at(1));
  EXPECT_EQ(24min, titles[0].clipDuration.at(2));
}

TEST(TestTitleConverter, AVideoObjectIsAClipOfItsOwn)
{
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(1, 1, 22min), MakeCell(2, 1, 1min), MakeCell(2, 2, 21min)})},
               {{{.programChain = 1, .program = 1}}})};

  EXPECT_EQ(Clips({1, 2}), ConvertTitles(disc)[0].clips);
}

// One title plays the last two of another's cells, so those are a clip and the first is one
TEST(TestTitleConverter, AVideoObjectIsDividedWhereATitlePlaysPartOfIt)
{
  const Cell first{MakeCell(1, 1, 1min)};
  const Cell second{MakeCell(1, 2, 2min)};
  const Cell third{MakeCell(1, 3, 3min)};
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {first, second, third}), MakeChain(2, {second, third})},
               {{{.programChain = 1, .program = 1}}, {{.programChain = 2, .program = 1}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  EXPECT_EQ(Clips({1, 2}), titles[0].clips);
  EXPECT_EQ(Clips({2}), titles[1].clips);
  EXPECT_EQ(1min, titles[0].clipDuration.at(1));
  EXPECT_EQ(5min, titles[0].clipDuration.at(2));
}

// A cell played over and over is a clip each time, so the title is seen to loop
TEST(TestTitleConverter, ARepeatedCellIsAClipEachTime)
{
  const Cell cell{MakeCell(1, 1, 5s)};
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {cell, cell, cell})}, {{{.programChain = 1, .program = 1}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  EXPECT_EQ(Clips({1, 1, 1}), titles[0].clips);
  EXPECT_EQ(15s, titles[0].duration);
  EXPECT_EQ(5s, titles[0].clipDuration.at(1));
}

TEST(TestTitleConverter, OnlyTheFirstAngleIsTaken)
{
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(1, 1, 10s), MakeCell(2, 1, 60s, 1), MakeCell(3, 1, 60s, 2),
                              MakeCell(4, 1, 60s, 3), MakeCell(5, 1, 20s)})},
               {{{.programChain = 1, .program = 1}, {.programChain = 1, .program = 5}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  EXPECT_EQ(90s, titles[0].duration);
  EXPECT_EQ(3U, titles[0].clips.size());
  EXPECT_EQ(Times({0s, 70s}), titles[0].chapters);
}

TEST(TestTitleConverter, ATitlePlaysTheChainsItsChaptersAreIn)
{
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(1, 1, 10s)}), MakeChain(1, {MakeCell(2, 1, 20s)}),
                MakeChain(1, {MakeCell(3, 1, 30s)})},
               {{{.programChain = 1, .program = 1}, {.programChain = 3, .program = 1}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  EXPECT_EQ(40s, titles[0].duration);
  EXPECT_EQ(Clips({1, 2}), titles[0].clips);
  EXPECT_EQ(Times({0s, 10s}), titles[0].chapters);
}

// The next chain has the same cells again, but leaves before playing them. It is where skipping past
// the last chapter leads (example The Famous Five (1978) DVD).
TEST(TestTitleConverter, AChainThatNoChapterIsInIsNotPlayed)
{
  const std::vector<Cell> cells{MakeCell(1, 1, 10min), MakeCell(1, 2, 14min)};
  const DiscInformation disc{
      MakeDisc({MakeChain(1, cells), MakeChain(1, cells)},
               {{{.programChain = 1, .program = 1}, {.programChain = 1, .program = 2}}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  EXPECT_EQ(24min, titles[0].duration);
  EXPECT_EQ(Clips({1}), titles[0].clips);
}

TEST(TestTitleConverter, ATitleWithoutChaptersPlaysItsFirstChain)
{
  const DiscInformation disc{
      MakeDisc({MakeChain(2, {MakeCell(1, 1, 10s)}), MakeChain(1, {MakeCell(2, 1, 20s)})}, {{}})};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  EXPECT_EQ(20s, titles[0].duration);
  EXPECT_TRUE(titles[0].chapters.empty());
}

TEST(TestTitleConverter, AChapterThatIsNotInItsChainIsLeftOut)
{
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(1, 1, 10s)})}, {{{.programChain = 1, .program = 1},
                                                        {.programChain = 1, .program = 2},
                                                        {.programChain = 7, .program = 1}}})};

  EXPECT_EQ(Times({0s}), ConvertTitles(disc)[0].chapters);
}

namespace
{
//! Has a title play its third chain and then its first, three chapters and two
CTitleTimeline MakeTimelineOfTwoChains()
{
  const DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(3, 1, 30s), MakeCell(3, 2, 40s)}),
                MakeChain(1, {MakeCell(2, 1, 5min)}),
                MakeChain(1, {MakeCell(1, 1, 10s), MakeCell(1, 2, 0s), MakeCell(1, 3, 20s)})},
               {{{.programChain = 3, .program = 1},
                 {.programChain = 3, .program = 3},
                 {.programChain = 9, .program = 1},
                 {.programChain = 1, .program = 1},
                 {.programChain = 1, .program = 2}}})};
  return {disc.titleSets.at(1), disc.titles[0]};
}
} // namespace

TEST(TestTitleTimeline, TheTimeRunsOnFromOneChainToTheNext)
{
  const CTitleTimeline timeline{MakeTimelineOfTwoChains()};
  EXPECT_EQ(100s, timeline.GetDuration());
  EXPECT_EQ(0s, timeline.GetCellStart(3, 1));
  EXPECT_EQ(10s, timeline.GetCellStart(3, 3));
  EXPECT_EQ(30s, timeline.GetCellStart(1, 1));
  EXPECT_EQ(60s, timeline.GetCellStart(1, 2));

  EXPECT_FALSE(timeline.GetCellStart(2, 1)); // Of no chapter
  EXPECT_FALSE(timeline.GetCellStart(1, 0));
  EXPECT_FALSE(timeline.GetCellStart(1, 3));
}

// So that they are the numbers the disc plays them by
TEST(TestTitleTimeline, ChaptersKeepTheirNumbersWhereOneCannotBePlayed)
{
  const CTitleTimeline timeline{MakeTimelineOfTwoChains()};
  const std::map<unsigned int, std::chrono::milliseconds> chapters{
      {1, 0s}, {2, 10s}, {4, 30s}, {5, 60s}};
  EXPECT_EQ(chapters, timeline.GetChapters());

  EXPECT_EQ(1U, timeline.GetChapter(0s));
  EXPECT_EQ(1U, timeline.GetChapter(9999ms));
  EXPECT_EQ(2U, timeline.GetChapter(10s));
  EXPECT_EQ(4U, timeline.GetChapter(30s));
  EXPECT_EQ(5U, timeline.GetChapter(100s));
}

TEST(TestTitleTimeline, ATimeIsFoundInTheChainThatPlaysThen)
{
  const CTitleTimeline timeline{MakeTimelineOfTwoChains()};
  const auto expectAt = [&timeline](std::chrono::milliseconds time, unsigned int programChain,
                                    std::chrono::milliseconds chainTime)
  {
    SCOPED_TRACE(time.count());
    const auto position{timeline.GetPosition(time)};
    ASSERT_TRUE(position);
    EXPECT_EQ(programChain, position->programChain);
    EXPECT_EQ(chainTime, position->time);
  };
  expectAt(0s, 3, 0s);
  expectAt(29999ms, 3, 29999ms);
  expectAt(30s, 1, 0s);
  expectAt(75s, 1, 45s);
  expectAt(100s, 1, 70s);
  EXPECT_FALSE(timeline.GetPosition(100001ms));
}

TEST(TestTitleTimeline, AnglesPlayAtTheSameTime)
{
  const DiscInformation disc{MakeDisc({MakeChain(1, {MakeCell(1, 1, 10s), MakeCell(2, 1, 60s, 1),
                                                     MakeCell(3, 1, 60s, 2), MakeCell(5, 1, 20s)})},
                                      {{{.programChain = 1, .program = 1}}})};
  const CTitleTimeline timeline{disc.titleSets.at(1), disc.titles[0]};
  EXPECT_EQ(90s, timeline.GetDuration());
  EXPECT_EQ(10s, timeline.GetCellStart(1, 2));
  EXPECT_EQ(10s, timeline.GetCellStart(1, 3));
  EXPECT_EQ(70s, timeline.GetCellStart(1, 4));
}

TEST(TestTitleTimeline, ATitleThatPlaysNothingHasNoTimes)
{
  const DiscInformation disc{MakeDisc({}, {{}})};
  const CTitleTimeline timeline{disc.titleSets.at(1), disc.titles[0]};
  EXPECT_EQ(0s, timeline.GetDuration());
  EXPECT_EQ(0U, timeline.GetChapter(0s));
  EXPECT_FALSE(timeline.GetPosition(0s));
}

TEST(TestTitleConverter, OnlyTheStreamsATitleOffersAreItsOwn)
{
  ProgramChain feature{MakeChain(1, {MakeCell(1, 1, 90min)})};
  feature.audioStreams[0] = 0;
  feature.audioStreams[2] = 1;
  feature.subpictureStreams[1] = SubpictureStreams{.standard = 4, .wide = 5};
  ProgramChain extra{MakeChain(2, {MakeCell(2, 1, 5min)})};
  extra.audioStreams[0] = 0;

  DiscInformation disc{MakeDisc({feature, extra}, {{{.programChain = 1, .program = 1}},
                                                   {{.programChain = 2, .program = 1}}})};
  disc.titles[0].angles = 3;
  TitleSet& titleSet{disc.titleSets[1]};
  titleSet.video = {.mpegVersion = 2,
                    .standard = VideoStandard::PAL,
                    .aspectRatio = AspectRatio::RATIO_16_9,
                    .width = 720,
                    .height = 576};
  titleSet.audioStreams = {
      {.format = AudioFormat::AC3, .channels = 6, .language = "en"},
      {.format = AudioFormat::AC3, .channels = 2, .language = "fr"},
      {.format = AudioFormat::DTS, .channels = 6, .language = "de", .codeExtension = 2}};
  titleSet.subpictureStreams = {{.language = "en"}, {.language = "fr", .codeExtension = 9}};

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  const PlaylistInformation& movie{titles[0]};
  ASSERT_EQ(1U, movie.videoStreams.size());
  EXPECT_EQ("mpeg2", movie.videoStreams[0].codecName);
  EXPECT_EQ(720, movie.videoStreams[0].width);
  EXPECT_EQ(576, movie.videoStreams[0].height);
  EXPECT_EQ(3, movie.videoStreams[0].angles);
  EXPECT_FLOAT_EQ(16.0f / 9.0f, movie.videoStreams[0].videoAspectRatio);

  ASSERT_EQ(2U, movie.audioStreams.size());
  EXPECT_EQ("ac3", movie.audioStreams[0].codecName);
  EXPECT_EQ(6, movie.audioStreams[0].channels);
  EXPECT_EQ("en", movie.audioStreams[0].language.ToString());
  EXPECT_EQ("dts", movie.audioStreams[1].codecName);
  EXPECT_EQ(StreamFlags::FLAG_VISUAL_IMPAIRED, movie.audioStreams[1].flags);

  ASSERT_EQ(1U, movie.pgStreams.size());
  EXPECT_EQ("fr", movie.pgStreams[0].language.ToString());
  EXPECT_EQ(StreamFlags::FLAG_FORCED, movie.pgStreams[0].flags);

  // The first AC-3 stream, the second DTS one, and the sub-pictures shown on a wide screen
  EXPECT_EQ(std::set<unsigned int>({0x80, 0x89, 0x25}), movie.presentedStreams);

  EXPECT_EQ(1U, titles[1].audioStreams.size());
  EXPECT_TRUE(titles[1].pgStreams.empty());
  EXPECT_EQ(std::set<unsigned int>({0x80}), titles[1].presentedStreams);
}

// Title sets number their video objects each from 1, and one that couldn't be read has no titles
TEST(TestTitleConverter, AClipIsOfOneTitleSet)
{
  DiscInformation disc{
      MakeDisc({MakeChain(1, {MakeCell(1, 1, 10s)})}, {{{.programChain = 1, .program = 1}}})};
  disc.titleSets[3] = disc.titleSets[1];
  Title second{disc.titles[0]};
  second.number = 2;
  second.titleSet = 2;
  Title third{disc.titles[0]};
  third.number = 3;
  third.titleSet = 3;
  disc.titles.insert(disc.titles.end(), {second, third});

  const std::vector<PlaylistInformation> titles{ConvertTitles(disc)};
  ASSERT_EQ(2U, titles.size());
  EXPECT_EQ(Clips({1}), titles[0].clips);
  EXPECT_EQ(3U, titles[1].playlist);
  EXPECT_EQ(Clips({2}), titles[1].clips);
}

namespace
{
//! A movie of three chapters
PlaylistInformation MakeMovie(unsigned int playlist, float aspectRatio)
{
  PlaylistInformation movie;
  movie.playlist = playlist;
  movie.duration = 90min;
  movie.chapters = {0min, 30min, 60min};
  movie.videoStreams.emplace_back().videoAspectRatio = aspectRatio;
  movie.audioStreams.emplace_back().codecName = "ac3";
  movie.pgStreams.emplace_back().codecName = "dvd_subtitle";
  return movie;
}

//! The titles left of these two once the aspect copies are removed
std::vector<unsigned int> TitlesLeft(const PlaylistInformation& first,
                                     const PlaylistInformation& second)
{
  std::vector<PlaylistInformation> titles{first, second};
  RemoveAspectCopies(titles);
  std::vector<unsigned int> left;
  for (const PlaylistInformation& title : titles)
    left.emplace_back(title.playlist);
  return left;
}
} // namespace

TEST(TestTitleConverter, TheFourByThreeCopyOfAMovieIsRemoved)
{
  const PlaylistInformation wide{MakeMovie(1, 16.0f / 9.0f)};
  PlaylistInformation narrow{MakeMovie(2, 4.0f / 3.0f)};
  EXPECT_EQ(Clips({1}), TitlesLeft(wide, narrow));
  EXPECT_EQ(Clips({1}), TitlesLeft(narrow, wide));

  // The copies are encoded apart, so aren't of quite the same length
  narrow.duration += 5s;
  narrow.chapters[2] -= 5s;
  EXPECT_EQ(Clips({1}), TitlesLeft(wide, narrow));
}

TEST(TestTitleConverter, ATitleDifferingInMoreThanItsAspectIsKept)
{
  const PlaylistInformation wide{MakeMovie(1, 16.0f / 9.0f)};
  const PlaylistInformation narrow{MakeMovie(2, 4.0f / 3.0f)};
  const Clips both{1, 2};

  EXPECT_EQ(both, TitlesLeft(wide, MakeMovie(2, 16.0f / 9.0f)));
  EXPECT_EQ(both, TitlesLeft(wide, MakeMovie(2, 0.0f))); // Of no known aspect

  PlaylistInformation other{narrow};
  other.duration += 1min;
  EXPECT_EQ(both, TitlesLeft(wide, other));

  other = narrow;
  other.chapters[1] += 1min;
  EXPECT_EQ(both, TitlesLeft(wide, other));

  other = narrow;
  other.chapters.pop_back();
  EXPECT_EQ(both, TitlesLeft(wide, other));

  other = narrow;
  other.audioStreams[0].channels = 2;
  EXPECT_EQ(both, TitlesLeft(wide, other));

  other = narrow;
  other.pgStreams.clear();
  EXPECT_EQ(both, TitlesLeft(wide, other));
}

// Trailers or episodes may well be as long as each other
TEST(TestTitleConverter, ShortTitlesAndThoseOfOneChapterAreNotTakenForCopies)
{
  PlaylistInformation wide{MakeMovie(1, 16.0f / 9.0f)};
  PlaylistInformation narrow{MakeMovie(2, 4.0f / 3.0f)};
  wide.chapters = narrow.chapters = {0min};
  EXPECT_EQ(Clips({1, 2}), TitlesLeft(wide, narrow));

  wide.chapters = narrow.chapters = {0min, 1min};
  wide.duration = narrow.duration = 2min;
  EXPECT_EQ(Clips({1, 2}), TitlesLeft(wide, narrow));
}

namespace
{
//! Titles made of clips, given as the clip's number and its length in seconds
using TitleClips = std::vector<std::pair<unsigned int, int>>;

//! The titles taken for versions of the first, of titles numbered from 1 that play these clips, all
//! with the same streams
std::vector<unsigned int> Versions(
    const std::vector<TitleClips>& titles,
    const std::map<unsigned int, std::set<unsigned int>>& streams = {})
{
  PlaylistMap information;
  ClipMap clipMap;
  std::vector<unsigned int> numbers;
  for (const TitleClips& clips : titles)
  {
    const unsigned int number{numbers.emplace_back(static_cast<unsigned int>(numbers.size() + 1))};
    PlaylistInformation& title{information[number]};
    title.playlist = number;
    title.presentedStreams = streams.contains(number) ? streams.at(number) : std::set{0x80u};
    for (const auto& [clip, seconds] : clips)
    {
      title.clips.emplace_back(clip);
      clipMap[clip].duration = std::chrono::seconds{seconds};
      title.duration += std::chrono::seconds{seconds};
    }
  }
  return GetVersions(numbers, information, clipMap);
}
} // namespace

// The scenes the cuts differ in are cells of their own, and the rest are played by both
TEST(TestTitleConverter, TheCutsOfAMovieAreVersions)
{
  // Each scene added to the shorter cut
  EXPECT_EQ(Clips({1, 2}), Versions({{{1, 2400}, {2, 180}, {3, 2400}, {4, 90}, {5, 1200}},
                                     {{1, 2400}, {3, 2400}, {5, 1200}}}));

  // An ending of their own
  EXPECT_EQ(Clips({1, 2}), Versions({{{1, 5400}, {2, 600}}, {{1, 5400}, {3, 480}}}));
}

// Example The Great War - Air, Land and Sea Technology UK DVD, of three programmes about as long
TEST(TestTitleConverter, AnotherProgrammeAsLongIsNoVersion)
{
  EXPECT_EQ(Clips({1}), Versions({{{4, 2919}, {2, 0}}, {{3, 2880}, {2, 0}}, {{1, 2774}, {2, 0}}}));
}

// Example Dad's Army S00 UK DVD, with a title playing two of the others
TEST(TestTitleConverter, APartOfAMovieIsNoVersion)
{
  EXPECT_EQ(Clips({1}),
            Versions({{{4, 2358}, {6, 1801}, {5, 0}}, {{4, 2358}, {5, 0}}, {{6, 1801}, {5, 0}}}));
}

TEST(TestTitleConverter, AMoviePlayedInDisorderIsNoVersion)
{
  EXPECT_EQ(Clips({1}), Versions({{{1, 1800}, {2, 1800}, {3, 1800}},
                                  {{2, 1800}, {1, 1800}, {3, 1800}},
                                  {{1, 1800}, {2, 1800}, {3, 1800}, {2, 1800}}}));
}

TEST(TestTitleConverter, AMovieWithAnotherLogoIsAVersionOnlyForItsStreams)
{
  const std::vector<TitleClips> titles{{{1, 8}, {2, 5400}}, {{2, 5400}}};
  EXPECT_EQ(Clips({1}), Versions(titles));
  EXPECT_EQ(Clips({1}), Versions(titles, {{1, {0x80, 0x81}}, {2, {0x81}}}));
  EXPECT_EQ(Clips({1, 2}), Versions(titles, {{1, {0x80}}, {2, {0x81}}}));
}

TEST(TestTitleConverter, DozensOfVersionsAreNone)
{
  std::vector<TitleClips> titles;
  for (unsigned int title = 0; title < 5; ++title)
    titles.push_back({{1, 5400}, {title + 2, 600 - 60 * static_cast<int>(title)}});
  EXPECT_EQ(Clips({1, 2, 3, 4, 5}), Versions(titles));

  titles.push_back({{1, 5400}, {7, 300}});
  EXPECT_EQ(Clips({1}), Versions(titles));
}
