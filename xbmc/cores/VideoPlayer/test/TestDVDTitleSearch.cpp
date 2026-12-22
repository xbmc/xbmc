/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/DVDTitleSearch.h"
#include "filesystem/dvd/IFOReader.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE::DVD;
using namespace std::chrono_literals;

namespace
{
//! What dvdnav_time_search() plays from: the cell, from 1, and the first sector of the unit
using Found = std::pair<unsigned int, uint32_t>;

/*!
 \param longer how much more libdvdnav makes of each cell, whose length it has in frames
 */
Found Search(const TitleSet& titleSet, std::chrono::milliseconds time, int64_t longer = 0)
{
  int64_t target{GetSearchTime(titleSet, 1, time)};
  const std::vector<Cell>& cells{titleSet.programChains[0].cells};
  for (unsigned int i = 0; i < cells.size(); ++i)
  {
    if (cells[i].angle > 1)
      continue;
    const int64_t length{cells[i].duration.count() * 90 + longer};
    if (target >= length)
    {
      target -= length;
      continue;
    }
    const auto sector{static_cast<uint32_t>(
        target * (cells[i].lastSector - cells[i].firstSector + 1) / length + cells[i].firstSector)};
    return {i + 1, *std::prev(std::ranges::upper_bound(titleSet.units, sector))};
  }
  return {};
}

Cell MakeCell(std::chrono::milliseconds duration,
              uint32_t firstSector,
              uint32_t lastSector,
              unsigned int angle = 0)
{
  Cell cell;
  cell.duration = duration;
  cell.firstSector = firstSector;
  cell.lastSector = lastSector;
  cell.angle = angle;
  return cell;
}

/*!
 \brief A chain of two cells of ten seconds and one of five, the second stored after the others.

 Units play for a second. Those of the second cell get ever longer.
 */
TitleSet MakeTitleSet()
{
  TitleSet titleSet;
  titleSet.programChains.emplace_back().cells = {MakeCell(10s, 0, 999), MakeCell(10s, 1500, 7499),
                                                 MakeCell(5s, 1000, 1499)};
  for (uint32_t sector = 0; sector < 1500; sector += 100)
    titleSet.units.emplace_back(sector);
  for (const uint32_t sector : {1500, 1600, 1800, 2100, 2500, 3000, 3600, 4300, 5100, 6000})
    titleSet.units.emplace_back(sector);
  return titleSet;
}
} // namespace

TEST(TestDVDTitleSearch, ACellIsPlayedFromItsStart)
{
  const TitleSet titleSet{MakeTitleSet()};
  EXPECT_EQ(Found(1, 0), Search(titleSet, 0s));
  EXPECT_EQ(Found(2, 1500), Search(titleSet, 10s));
  EXPECT_EQ(Found(3, 1000), Search(titleSet, 20s));
}

TEST(TestDVDTitleSearch, TheUnitThatPlaysThenIsFoundWhateverItsBitrate)
{
  const TitleSet titleSet{MakeTitleSet()};
  EXPECT_EQ(Found(1, 500), Search(titleSet, 5s));
  EXPECT_EQ(Found(2, 2500), Search(titleSet, 14500ms));
  EXPECT_EQ(Found(2, 5100), Search(titleSet, 18s));
  EXPECT_EQ(Found(3, 1200), Search(titleSet, 22999ms));
}

TEST(TestDVDTitleSearch, TheEndOfACellIsNotTheNextCell)
{
  const TitleSet titleSet{MakeTitleSet()};
  EXPECT_EQ(Found(1, 900), Search(titleSet, 9999ms));
  EXPECT_EQ(Found(2, 6000), Search(titleSet, 19999ms));
  EXPECT_EQ(Found(3, 1400), Search(titleSet, 25s));
}

// A cell's length in milliseconds can be up to one less than libdvdnav's
TEST(TestDVDTitleSearch, RoundingDoesNotFindAnother)
{
  TitleSet titleSet;
  std::vector<Cell>& cells{titleSet.programChains.emplace_back().cells};
  for (uint32_t cell = 0; cell < 200; ++cell)
  {
    cells.emplace_back(MakeCell(1s, cell * 200, cell * 200 + 199));
    titleSet.units.emplace_back(cell * 200);
    titleSet.units.emplace_back(cell * 200 + 100);
  }
  for (unsigned int cell = 0; cell < 200; ++cell)
  {
    EXPECT_EQ(Found(cell + 1, cell * 200), Search(titleSet, cell * 1s, 89));
    EXPECT_EQ(Found(cell + 1, cell * 200 + 100), Search(titleSet, cell * 1s + 500ms, 89));
  }
}

// Of the second cell's units, the first eight play in its first two seconds
TEST(TestDVDTitleSearch, TheTimeMapIsGoneByWhereThereIsOne)
{
  TitleSet titleSet{MakeTitleSet()};
  ProgramChain& chain{titleSet.programChains[0]};
  chain.timeMapInterval = 6s;
  chain.timeMap = {600, 5100, 6000, 1400};

  EXPECT_EQ(Found(1, 300), Search(titleSet, 3s));
  EXPECT_EQ(Found(1, 600), Search(titleSet, 6s));
  EXPECT_EQ(Found(2, 3000), Search(titleSet, 11300ms));
  EXPECT_EQ(Found(2, 5100), Search(titleSet, 12s));
  EXPECT_EQ(Found(2, 6000), Search(titleSet, 18s));
  EXPECT_EQ(Found(3, 1000), Search(titleSet, 20s));
  EXPECT_EQ(Found(3, 1400), Search(titleSet, 24s));
}

// Such as one of a chain whose cells were left out of it
TEST(TestDVDTitleSearch, ATimeMapThatDoesNotFitTheCellIsNotGoneBy)
{
  TitleSet titleSet{MakeTitleSet()};
  titleSet.programChains[0].timeMapInterval = 5s;
  titleSet.programChains[0].timeMap = {7000, 1000, 100, 100, 9000};
  EXPECT_EQ(Found(1, 700), Search(titleSet, 7s));
  EXPECT_EQ(Found(2, 1500), Search(titleSet, 10s));
  EXPECT_EQ(Found(2, 4300), Search(titleSet, 17s));
}

TEST(TestDVDTitleSearch, OnlyTheFirstAngleIsSearched)
{
  TitleSet titleSet;
  titleSet.programChains.emplace_back().cells = {MakeCell(2s, 0, 199), MakeCell(2s, 200, 399, 1),
                                                 MakeCell(2s, 400, 599, 2), MakeCell(2s, 600, 799)};
  titleSet.units = {0, 100, 200, 300, 400, 500, 600, 700};
  EXPECT_EQ(Found(2, 300), Search(titleSet, 3s));
  EXPECT_EQ(Found(4, 600), Search(titleSet, 4s));
}

// Such lengths are only named by a damaged disc
TEST(TestDVDTitleSearch, ATimeInAVeryLargeCellIsStillInIt)
{
  TitleSet titleSet;
  titleSet.programChains.emplace_back().cells = {MakeCell(10h, 0, 0xFFFFFFFE)};
  titleSet.units = {0, 0xF0000000};
  const int64_t found{GetSearchTime(titleSet, 1, 9h)};
  EXPECT_GT(found, std::chrono::milliseconds{9h}.count() * 90);
  EXPECT_LT(found, std::chrono::milliseconds{10h}.count() * 90);
}

TEST(TestDVDTitleSearch, ATimeIsLeftAsItIsWhereNothingIsKnown)
{
  TitleSet titleSet{MakeTitleSet()};
  EXPECT_EQ(7000 * 90, GetSearchTime(titleSet, 2, 7s));
  titleSet.units.clear();
  EXPECT_EQ(7000 * 90, GetSearchTime(titleSet, 1, 7s));
  titleSet.programChains[0].cells.clear();
  EXPECT_EQ(7000 * 90, GetSearchTime(titleSet, 1, 7s));
}
