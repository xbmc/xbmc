/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDTestDisc.h"
#include "filesystem/Directory.h"
#include "filesystem/dvd/IFOReader.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace XFILE::DVD;
using namespace XFILE::DVD::TEST;
using namespace std::chrono_literals;

namespace
{
DiscInformation ReadDisc(const std::string& disc)
{
  DiscInformation information;
  EXPECT_TRUE(CIFOReader::ReadDisc(disc, information));
  EXPECT_TRUE(CDirectory::RemoveRecursive(disc));
  return information;
}
} // namespace

TEST(TestIFOReader, TitlesAreTakenFromTheTitleTable)
{
  const DiscInformation information{ReadDisc(WriteDisc(
      {{"VIDEO_TS.IFO", VideoManagerIfo(2, {{.titleSet = 1, .titleSetTitle = 1, .chapters = 12},
                                            {.titleSet = 0, .titleSetTitle = 1},
                                            {.titleSet = 2, .titleSetTitle = 3, .angles = 2},
                                            {.titleSet = 3, .titleSetTitle = 1}})}}))};

  // A title with no title set, or one beyond those the disc has, is left out
  ASSERT_EQ(information.titles.size(), 2u);
  EXPECT_EQ(information.titles[0].number, 1u);
  EXPECT_EQ(information.titles[0].chapters, 12u);
  EXPECT_EQ(information.titles[0].titleSet, 1u);
  EXPECT_EQ(information.titles[1].number, 3u);
  EXPECT_EQ(information.titles[1].angles, 2u);
  EXPECT_EQ(information.titles[1].titleSet, 2u);
  EXPECT_EQ(information.titles[1].titleSetTitle, 3u);
  // Neither title set has an information file
  EXPECT_TRUE(information.titleSets.empty());
}

TEST(TestIFOReader, ADiscWithoutATitleTableIsNotRead)
{
  Bytes ifo{VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1}})};
  PutText(ifo, 0, "DVDVIDEO-VTS");
  const std::string disc{WriteDisc({{"VIDEO_TS.IFO", ifo}})};

  DiscInformation information;
  EXPECT_FALSE(CIFOReader::ReadDisc(disc, information));
  EXPECT_TRUE(information.titles.empty());
  EXPECT_TRUE(CDirectory::RemoveRecursive(disc));
}

TEST(TestIFOReader, ATitleSetGivesItsStreamsChaptersAndCells)
{
  const DiscInformation information{ReadDisc(WriteDisc(
      {{"VIDEO_TS.IFO", VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1, .chapters = 2}})},
       {"VTS_01_0.IFO",
        TitleSetIfo({{{1, 1}, {1, 2}}}, {{.title = 1,
                                          .entry = true,
                                          .time = Time(1, 30, 0, 12),
                                          .programs = {1, 3},
                                          .cells = {{Time(0, 40, 0, 0), 1, 1},
                                                    {Time(0, 20, 0, 0), 1, 2},
                                                    {Time(0, 30, 0, 12), 2, 1}},
                                          .audio = {0x8000 | 0x0100, 0x0000},
                                          .subpictures = {0x80000000 | 0x00 << 24 | 0x01 << 16 |
                                                          0x02 << 8 | 0x03}}})}}))};

  ASSERT_TRUE(information.titleSets.contains(1));
  const TitleSet& titleSet{information.titleSets.at(1)};
  EXPECT_EQ(titleSet.video.mpegVersion, 2u);
  EXPECT_EQ(titleSet.video.standard, VideoStandard::PAL);
  EXPECT_EQ(titleSet.video.aspectRatio, AspectRatio::RATIO_16_9);
  EXPECT_EQ(titleSet.video.width, 720u);
  EXPECT_EQ(titleSet.video.height, 576u);

  ASSERT_EQ(titleSet.audioStreams.size(), 2u);
  EXPECT_EQ(titleSet.audioStreams[0].format, AudioFormat::AC3);
  EXPECT_EQ(titleSet.audioStreams[0].channels, 6u);
  EXPECT_EQ(titleSet.audioStreams[0].language, "en");
  EXPECT_EQ(titleSet.audioStreams[1].format, AudioFormat::DTS);
  EXPECT_EQ(titleSet.audioStreams[1].language, "de");
  EXPECT_EQ(titleSet.audioStreams[1].codeExtension, 2u);

  // A language the disc says is not one is not taken
  ASSERT_EQ(titleSet.subpictureStreams.size(), 2u);
  EXPECT_EQ(titleSet.subpictureStreams[0].language, "fr");
  EXPECT_EQ(titleSet.subpictureStreams[1].language, "");

  ASSERT_EQ(titleSet.titles.size(), 1u);
  ASSERT_EQ(titleSet.titles[0].size(), 2u);
  EXPECT_EQ(titleSet.titles[0][1].programChain, 1u);
  EXPECT_EQ(titleSet.titles[0][1].program, 2u);

  ASSERT_EQ(titleSet.programChains.size(), 1u);
  const ProgramChain& chain{titleSet.programChains[0]};
  EXPECT_TRUE(chain.read);
  EXPECT_TRUE(chain.entry);
  EXPECT_EQ(chain.title, 1u);
  EXPECT_EQ(chain.duration, 1h + 30min + 480ms);
  EXPECT_EQ(chain.programs, (std::vector<unsigned int>{1, 3}));
  ASSERT_EQ(chain.cells.size(), 3u);
  EXPECT_EQ(chain.cells[0].duration, 40min);
  EXPECT_EQ(chain.cells[2].vobId, 2u);
  EXPECT_EQ(chain.cells[2].cellId, 1u);
  EXPECT_EQ(chain.cells[2].firstSector, 200u);
  EXPECT_EQ(chain.cells[2].lastSector, 299u);

  // The second audio stream is not offered in this chain
  ASSERT_TRUE(chain.audioStreams[0].has_value());
  EXPECT_EQ(*chain.audioStreams[0], 1u);
  EXPECT_FALSE(chain.audioStreams[1].has_value());
  ASSERT_TRUE(chain.subpictureStreams[0].has_value());
  EXPECT_EQ(chain.subpictureStreams[0]->wide, 1u);
  EXPECT_EQ(chain.subpictureStreams[0]->panScan, 3u);
  EXPECT_FALSE(chain.subpictureStreams[1].has_value());
}

TEST(TestIFOReader, ATitleSetGivesWhatIsNeededToSeek)
{
  const ChainEntry chain{.title = 1,
                         .entry = true,
                         .time = Time(0, 1, 0, 0),
                         .programs = {1},
                         .cells = {{Time(0, 1, 0, 0), 1, 1}}};
  Bytes ifo{TitleSetIfo({{{1, 1}}}, {chain, chain})};
  // An entry's highest bit isn't of the sector, and a unit can be out of place
  PutSeekTables(ifo, {{4, {100, 0x80000000 | 200, 300}}, {0, {}}}, {0, 100, 300, 200});
  const DiscInformation information{ReadDisc(
      WriteDisc({{"VIDEO_TS.IFO", VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1}})},
                 {"VTS_01_0.IFO", ifo}}))};

  ASSERT_TRUE(information.titleSets.contains(1));
  const TitleSet& titleSet{information.titleSets.at(1)};
  ASSERT_EQ(titleSet.programChains.size(), 2u);
  EXPECT_EQ(titleSet.programChains[0].timeMapInterval, 4s);
  EXPECT_EQ(titleSet.programChains[0].timeMap, (std::vector<uint32_t>{100, 200, 300}));
  EXPECT_EQ(titleSet.programChains[1].timeMapInterval, 0s);
  EXPECT_TRUE(titleSet.programChains[1].timeMap.empty());
  EXPECT_EQ(titleSet.units, (std::vector<uint32_t>{0, 100, 200, 300}));
}

TEST(TestIFOReader, TheCellsOfAnAngleBlockAreNumberedByAngle)
{
  const DiscInformation information{ReadDisc(WriteDisc(
      {{"VIDEO_TS.IFO", VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1, .angles = 3}})},
       {"VTS_01_0.IFO", TitleSetIfo({{{1, 1}}}, {{.title = 1,
                                                  .entry = true,
                                                  .time = Time(0, 4, 0, 0),
                                                  .programs = {1},
                                                  .cells = {{Time(0, 1, 0, 0), 1, 1},
                                                            {Time(0, 1, 0, 0), 1, 2, 1},
                                                            {Time(0, 1, 0, 0), 1, 3, 2},
                                                            {Time(0, 1, 0, 0), 1, 4, 3},
                                                            {Time(0, 1, 0, 0), 1, 5}}}})}}))};

  ASSERT_TRUE(information.titleSets.contains(1));
  ASSERT_EQ(information.titleSets.at(1).programChains.size(), 1u);
  std::vector<unsigned int> angles;
  for (const Cell& cell : information.titleSets.at(1).programChains[0].cells)
    angles.emplace_back(cell.angle);
  EXPECT_EQ(angles, (std::vector<unsigned int>{0, 1, 2, 3, 0}));
}

// Titles can share a program chain, which libdvdread reads once. It crashed where that one couldn't
// be read.
TEST(TestIFOReader, AProgramChainThatCannotBeReadCanBeShared)
{
  const DiscInformation information{ReadDisc(WriteDisc(
      {{"VIDEO_TS.IFO", VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1},
                                            {.titleSet = 1, .titleSetTitle = 2}})},
       {"VTS_01_0.IFO",
        TitleSetIfo(
            {{{1, 1}}, {{2, 1}}},
            {{.title = 1, .entry = true, .time = Time(0, 1, 0, 0), .badStart = 0x7FFFFFFF},
             {.title = 2, .entry = true, .time = Time(0, 1, 0, 0), .badStart = 0x7FFFFFFF}})}}))};

  ASSERT_EQ(1, information.titleSets.size());
  const auto& chains{information.titleSets.begin()->second.programChains};
  ASSERT_EQ(2, chains.size());
  EXPECT_TRUE(chains[0].cells.empty());
  EXPECT_TRUE(chains[1].cells.empty());
}

TEST(TestIFOReader, AProgramChainThatCannotBeReadKeepsItsPlace)
{
  const DiscInformation information{ReadDisc(WriteDisc(
      {{"VIDEO_TS.IFO", VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1},
                                            {.titleSet = 1, .titleSetTitle = 2},
                                            {.titleSet = 1, .titleSetTitle = 3}})},
       {"VTS_01_0.IFO",
        TitleSetIfo({{{1, 1}}, {{2, 1}}, {{3, 1}}},
                    {// Said to start beyond its table
                     {.title = 1, .entry = true, .time = Time(0, 1, 0, 0), .badStart = 0x7FFFFFFF},
                     {.title = 2,
                      .entry = true,
                      .time = Time(0, 2, 0, 0),
                      .programs = {1},
                      .cells = {{Time(0, 2, 0, 0), 1, 1}}},
                     // Its program map names a cell it does not have
                     {.title = 3,
                      .entry = true,
                      .time = Time(0, 2, 0, 0),
                      .programs = {2},
                      .cells = {{Time(0, 2, 0, 0), 2, 1}}}})}}))};

  ASSERT_TRUE(information.titleSets.contains(1));
  const std::vector<ProgramChain>& chains{information.titleSets.at(1).programChains};
  ASSERT_EQ(chains.size(), 3u);
  EXPECT_FALSE(chains[0].read);
  EXPECT_EQ(chains[0].title, 1u);
  EXPECT_TRUE(chains[1].read);
  EXPECT_EQ(chains[1].duration, 2min);
  EXPECT_FALSE(chains[2].read);
  EXPECT_TRUE(chains[2].cells.empty());
}

TEST(TestIFOReader, ADamagedTitleSetIsReadFromItsBackup)
{
  const Bytes titleSet{TitleSetIfo({{{1, 1}}}, {{.title = 1,
                                                 .entry = true,
                                                 .time = Time(0, 2, 0, 0),
                                                 .programs = {1},
                                                 .cells = {{Time(0, 2, 0, 0), 1, 1}}}})};
  // Title set 1 is damaged and read from its backup, title set 2 has neither
  const DiscInformation information{ReadDisc(
      WriteDisc({{"VIDEO_TS.IFO", VideoManagerIfo(2, {{.titleSet = 1, .titleSetTitle = 1},
                                                      {.titleSet = 2, .titleSetTitle = 1}})},
                 {"VTS_01_0.IFO", Bytes(SECTOR)},
                 {"VTS_01_0.BUP", titleSet}}))};

  EXPECT_EQ(information.titles.size(), 2u);
  ASSERT_EQ(information.titleSets.size(), 1u);
  ASSERT_TRUE(information.titleSets.contains(1));
  EXPECT_EQ(information.titleSets.at(1).programChains.size(), 1u);
}

TEST(TestIFOReader, ATruncatedTitleTableIsNotRead)
{
  // The file ends within the title table. libdvdread once freed the table twice here.
  const std::string disc{
      WriteDisc({{"VIDEO_TS.IFO", VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1}})}},
                Padding::NONE)};

  DiscInformation information;
  EXPECT_FALSE(CIFOReader::ReadDisc(disc, information));
  EXPECT_TRUE(CDirectory::RemoveRecursive(disc));
}

TEST(TestIFOReader, ATruncatedTitleSetIsLeftOut)
{
  const std::string disc{WriteDisc(
      {{"VIDEO_TS.IFO", Padded(VideoManagerIfo(1, {{.titleSet = 1, .titleSetTitle = 1}}))},
       {"VTS_01_0.IFO", TitleSetIfo({{{1, 1}}}, {{.title = 1,
                                                  .entry = true,
                                                  .time = Time(0, 2, 0, 0),
                                                  .programs = {1},
                                                  .cells = {{Time(0, 2, 0, 0), 1, 1}}}})}},
      Padding::NONE)};

  DiscInformation information;
  EXPECT_TRUE(CIFOReader::ReadDisc(disc, information));
  EXPECT_EQ(information.titles.size(), 1u);
  EXPECT_TRUE(information.titleSets.empty());
  EXPECT_TRUE(CDirectory::RemoveRecursive(disc));
}
