/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/dvd/IFOReader.h"
#include "utils/URIUtils.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace XFILE::DVD;
using namespace std::chrono_literals;

namespace
{
using Bytes = std::vector<uint8_t>;

constexpr size_t SECTOR{2048};

void Put8(Bytes& bytes, size_t offset, unsigned int value)
{
  if (bytes.size() < offset + 1)
    bytes.resize(offset + 1);
  bytes[offset] = static_cast<uint8_t>(value);
}

void Put16(Bytes& bytes, size_t offset, unsigned int value)
{
  Put8(bytes, offset, value >> 8);
  Put8(bytes, offset + 1, value);
}

void Put32(Bytes& bytes, size_t offset, uint32_t value)
{
  Put16(bytes, offset, value >> 16);
  Put16(bytes, offset + 2, value);
}

void PutText(Bytes& bytes, size_t offset, std::string_view text)
{
  for (const char c : text)
    Put8(bytes, offset++, static_cast<uint8_t>(c));
}

//! A time in binary coded decimal, at 25 frames a second
uint32_t Time(unsigned int hours, unsigned int minutes, unsigned int seconds, unsigned int frames)
{
  const auto bcd = [](unsigned int value) { return (value / 10) << 4 | (value % 10); };
  return bcd(hours) << 24 | bcd(minutes) << 16 | bcd(seconds) << 8 | 0x40 | bcd(frames);
}

struct TitleEntry
{
  unsigned int titleSet;
  unsigned int titleSetTitle;
  unsigned int chapters{1};
  unsigned int angles{1};
};

//! VIDEO_TS.IFO with its title table in the second sector
Bytes VideoManagerIfo(unsigned int titleSets, const std::vector<TitleEntry>& titles)
{
  Bytes ifo;
  PutText(ifo, 0, "DVDVIDEO-VMG");
  Put16(ifo, 62, titleSets);
  Put32(ifo, 196, 1);

  Put16(ifo, SECTOR, static_cast<unsigned int>(titles.size()));
  Put32(ifo, SECTOR + 4, static_cast<uint32_t>(8 + titles.size() * 12 - 1));
  size_t offset{SECTOR + 8};
  for (const TitleEntry& title : titles)
  {
    Put8(ifo, offset + 1, title.angles);
    Put16(ifo, offset + 2, title.chapters);
    Put8(ifo, offset + 6, title.titleSet);
    Put8(ifo, offset + 7, title.titleSetTitle);
    Put32(ifo, offset + 8, 0);
    offset += 12;
  }
  return ifo;
}

struct CellEntry
{
  uint32_t time;
  unsigned int vobId;
  unsigned int cellId;
  //! The block mode, in an angle block where not 0
  unsigned int angleBlockMode{0};
};

struct ChainEntry
{
  unsigned int title;
  bool entry;
  uint32_t time;
  std::vector<unsigned int> programs{};
  std::vector<CellEntry> cells{};
  //! The audio control words, by stream of the title set
  std::vector<unsigned int> audio{};
  std::vector<uint32_t> subpictures{};
  //! Where not 0, the chain is said to start there instead
  uint32_t badStart{0};
};

//! A program chain, its program map, cell playback and cell position tables following it
Bytes ProgramChainBytes(const ChainEntry& chain)
{
  Bytes bytes;
  Put8(bytes, 2, static_cast<unsigned int>(chain.programs.size()));
  Put8(bytes, 3, static_cast<unsigned int>(chain.cells.size()));
  Put32(bytes, 4, chain.time);
  for (size_t i = 0; i < chain.audio.size(); ++i)
    Put16(bytes, 12 + i * 2, chain.audio[i]);
  for (size_t i = 0; i < chain.subpictures.size(); ++i)
    Put32(bytes, 28 + i * 4, chain.subpictures[i]);
  Put16(bytes, 156, 0);

  const size_t programMap{236};
  const size_t playback{programMap + chain.programs.size()};
  const size_t position{playback + chain.cells.size() * 24};
  Put16(bytes, 230, chain.cells.empty() ? 0 : static_cast<unsigned int>(programMap));
  Put16(bytes, 232, chain.cells.empty() ? 0 : static_cast<unsigned int>(playback));
  Put16(bytes, 234, chain.cells.empty() ? 0 : static_cast<unsigned int>(position));
  for (size_t i = 0; i < chain.programs.size(); ++i)
    Put8(bytes, programMap + i, chain.programs[i]);
  for (size_t i = 0; i < chain.cells.size(); ++i)
  {
    const CellEntry& cell{chain.cells[i]};
    if (cell.angleBlockMode)
      Put8(bytes, playback + i * 24, cell.angleBlockMode << 6 | 1 << 4);
    Put32(bytes, playback + i * 24 + 4, cell.time);
    Put32(bytes, playback + i * 24 + 8, static_cast<uint32_t>(i * 100));
    Put32(bytes, playback + i * 24 + 20, static_cast<uint32_t>(i * 100 + 99));
    Put16(bytes, position + i * 4, cell.vobId);
    Put8(bytes, position + i * 4 + 3, cell.cellId);
  }
  bytes.resize(position + chain.cells.size() * 4);
  return bytes;
}

//! VTS_nn_0.IFO with its chapter table in the second sector and program chains in the third
Bytes TitleSetIfo(const std::vector<std::vector<std::pair<unsigned int, unsigned int>>>& chapters,
                  const std::vector<ChainEntry>& chains)
{
  Bytes ifo;
  PutText(ifo, 0, "DVDVIDEO-VTS");
  Put32(ifo, 200, 1);
  Put32(ifo, 204, 2);

  // PAL 16:9, MPEG-2, 720x576
  Put8(ifo, 512, 0x40 | 0x10 | 0x0C);
  Put8(ifo, 513, 0);
  // English AC-3 5.1 and German DTS 5.1, for the visually impaired
  Put8(ifo, 515, 2);
  Put8(ifo, 516, 0x00 | 0x04);
  Put8(ifo, 517, 5);
  PutText(ifo, 518, "en");
  Put8(ifo, 524, 0xC0 | 0x04);
  Put8(ifo, 525, 5);
  PutText(ifo, 526, "DE");
  Put8(ifo, 529, 2);
  // French sub-pictures, and some with no language
  Put8(ifo, 597, 2);
  Put8(ifo, 598, 0x01);
  PutText(ifo, 600, "fr");
  Put8(ifo, 604, 0x00);
  PutText(ifo, 606, "xx");
  ifo.resize(SECTOR);

  size_t offset{SECTOR + 8 + chapters.size() * 4};
  Put16(ifo, SECTOR, static_cast<unsigned int>(chapters.size()));
  for (size_t i = 0; i < chapters.size(); ++i)
  {
    Put32(ifo, SECTOR + 8 + i * 4, static_cast<uint32_t>(offset - SECTOR));
    for (const auto& [programChain, program] : chapters[i])
    {
      Put16(ifo, offset, programChain);
      Put16(ifo, offset + 2, program);
      offset += 4;
    }
  }
  Put32(ifo, SECTOR + 4, static_cast<uint32_t>(offset - SECTOR - 1));
  ifo.resize(2 * SECTOR);

  const size_t table{2 * SECTOR};
  Put16(ifo, table, static_cast<unsigned int>(chains.size()));
  offset = 8 + chains.size() * 8;
  for (size_t i = 0; i < chains.size(); ++i)
  {
    const ChainEntry& chain{chains[i]};
    Put8(ifo, table + 8 + i * 8, (chain.entry ? 0x80 : 0) | chain.title);
    Put32(ifo, table + 8 + i * 8 + 4,
          chain.badStart ? chain.badStart : static_cast<uint32_t>(offset));
    const Bytes bytes{ProgramChainBytes(chain)};
    ifo.resize(table + offset);
    ifo.insert(ifo.end(), bytes.begin(), bytes.end());
    offset += bytes.size();
  }
  Put32(ifo, table + 4, static_cast<uint32_t>(offset - 1));
  return ifo;
}

void Write(const std::string& path, const Bytes& bytes)
{
  CFile file;
  ASSERT_TRUE(file.OpenForWrite(path, true));
  ASSERT_EQ(file.Write(bytes.data(), bytes.size()), static_cast<ssize_t>(bytes.size()));
  file.Close();
}

//! Information files on a disc are whole sectors
Bytes Padded(Bytes bytes)
{
  bytes.resize((bytes.size() + SECTOR - 1) / SECTOR * SECTOR);
  return bytes;
}

enum class Padding
{
  //! As on a disc
  WHOLE_SECTORS,
  //! As left by a copy cut short
  NONE,
};

//! A disc in special://temp/IFOReader/ with these information files, by name
std::string WriteDisc(const std::vector<std::pair<std::string, Bytes>>& files,
                      Padding padding = Padding::WHOLE_SECTORS)
{
  const std::string disc{CSpecialProtocol::TranslatePath("special://temp/IFOReader/")};
  const std::string videoTs{URIUtils::AddFileToFolder(disc, "VIDEO_TS")};
  CDirectory::RemoveRecursive(disc);
  EXPECT_TRUE(CDirectory::Create(disc));
  EXPECT_TRUE(CDirectory::Create(videoTs));
  for (const auto& [name, bytes] : files)
    Write(URIUtils::AddFileToFolder(videoTs, name),
          padding == Padding::WHOLE_SECTORS ? Padded(bytes) : bytes);
  return disc;
}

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
