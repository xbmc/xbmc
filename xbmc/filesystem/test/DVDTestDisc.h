/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

//! Builds the information files of a DVD byte by byte, for a test to read as a disc

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/URIUtils.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace XFILE::DVD::TEST
{
using Bytes = std::vector<uint8_t>;

constexpr size_t SECTOR{2048};

inline void Put8(Bytes& bytes, size_t offset, unsigned int value)
{
  if (bytes.size() < offset + 1)
    bytes.resize(offset + 1);
  bytes[offset] = static_cast<uint8_t>(value);
}

inline void Put16(Bytes& bytes, size_t offset, unsigned int value)
{
  Put8(bytes, offset, value >> 8);
  Put8(bytes, offset + 1, value);
}

inline void Put32(Bytes& bytes, size_t offset, uint32_t value)
{
  Put16(bytes, offset, value >> 16);
  Put16(bytes, offset + 2, value);
}

inline void PutText(Bytes& bytes, size_t offset, std::string_view text)
{
  for (const char c : text)
    Put8(bytes, offset++, static_cast<uint8_t>(c));
}

//! A time in binary coded decimal, at 25 frames a second
inline uint32_t Time(unsigned int hours,
                     unsigned int minutes,
                     unsigned int seconds,
                     unsigned int frames)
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
inline Bytes VideoManagerIfo(unsigned int titleSets, const std::vector<TitleEntry>& titles)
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

//! A chain of one cell, playing the title set's first audio stream and first sub-picture stream
inline ChainEntry OneCell(unsigned int title, unsigned int vobId, uint32_t time)
{
  return {.title = title,
          .entry = true,
          .time = time,
          .programs = {1},
          .cells = {{.time = time, .vobId = vobId, .cellId = 1}},
          .audio = {0x8000},
          .subpictures = {0x80000000}};
}

//! A chain of these cells, each a chapter of its own, playing the same streams
inline ChainEntry EachCell(unsigned int title, const std::vector<CellEntry>& cells, uint32_t time)
{
  ChainEntry chain{OneCell(title, 0, time)};
  chain.programs.clear();
  chain.cells = cells;
  for (unsigned int cell = 1; cell <= cells.size(); ++cell)
    chain.programs.emplace_back(cell);
  return chain;
}

//! A program chain, its program map, cell playback and cell position tables following it
inline Bytes ProgramChainBytes(const ChainEntry& chain)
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
inline Bytes TitleSetIfo(
    const std::vector<std::vector<std::pair<unsigned int, unsigned int>>>& chapters,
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

//! Add the time maps of the program chains, each an interval in seconds and its entries, and where
//! the title set's units start
inline void PutSeekTables(
    Bytes& ifo,
    const std::vector<std::pair<unsigned int, std::vector<uint32_t>>>& timeMaps,
    const std::vector<uint32_t>& units)
{
  ifo.resize((ifo.size() + SECTOR - 1) / SECTOR * SECTOR);
  const size_t maps{ifo.size()};
  Put32(ifo, 212, static_cast<uint32_t>(maps / SECTOR));
  Put16(ifo, maps, static_cast<unsigned int>(timeMaps.size()));
  size_t offset{8 + timeMaps.size() * 4};
  for (size_t i = 0; i < timeMaps.size(); ++i)
  {
    const auto& [interval, entries]{timeMaps[i]};
    Put32(ifo, maps + 8 + i * 4, static_cast<uint32_t>(offset));
    Put8(ifo, maps + offset, interval);
    Put16(ifo, maps + offset + 2, static_cast<unsigned int>(entries.size()));
    for (size_t j = 0; j < entries.size(); ++j)
      Put32(ifo, maps + offset + 4 + j * 4, entries[j]);
    offset += 4 + entries.size() * 4;
  }
  Put32(ifo, maps + 4, static_cast<uint32_t>(offset - 1));

  ifo.resize((ifo.size() + SECTOR - 1) / SECTOR * SECTOR);
  const size_t map{ifo.size()};
  Put32(ifo, 228, static_cast<uint32_t>(map / SECTOR));
  Put32(ifo, map, static_cast<uint32_t>(4 + units.size() * 4 - 1));
  for (size_t i = 0; i < units.size(); ++i)
    Put32(ifo, map + 4 + i * 4, units[i]);
}

inline void Write(const std::string& path, const Bytes& bytes)
{
  CFile file;
  ASSERT_TRUE(file.OpenForWrite(path, true));
  ASSERT_EQ(file.Write(bytes.data(), bytes.size()), static_cast<ssize_t>(bytes.size()));
  file.Close();
}

//! Information files on a disc are whole sectors
inline Bytes Padded(Bytes bytes)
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
inline std::string WriteDisc(const std::vector<std::pair<std::string, Bytes>>& files,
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
} // namespace XFILE::DVD::TEST
