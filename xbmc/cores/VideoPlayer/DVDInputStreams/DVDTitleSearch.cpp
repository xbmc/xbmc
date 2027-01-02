/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDTitleSearch.h"

#include "filesystem/dvd/IFOReader.h"

#include <algorithm>
#include <iterator>

using namespace std::chrono_literals;
using namespace XFILE::DVD;

namespace
{
constexpr int64_t TICKS_PER_MS{90};

//! A sector known to play at a time
struct Mark
{
  std::chrono::milliseconds time{0};
  uint32_t sector{0};
};
} // namespace

int64_t GetSearchTime(const TitleSet& titleSet,
                      unsigned int programChain,
                      std::chrono::milliseconds time)
{
  const int64_t unchanged{time.count() * TICKS_PER_MS};
  if (programChain == 0 || programChain > titleSet.programChains.size())
    return unchanged;
  const ProgramChain& chain{titleSet.programChains[programChain - 1]};

  // The cell that plays then, or else the last
  const Cell* cell{nullptr};
  std::chrono::milliseconds start{0};
  for (const Cell& next : chain.cells)
  {
    if (next.angle > 1 || next.duration <= 0ms || next.lastSector < next.firstSector)
      continue;
    if (cell)
      start += cell->duration;
    cell = &next;
    if (time < start + next.duration)
      break;
  }
  if (!cell)
    return unchanged;

  // The nearest marks on either side, of the cell's ends and the time map's entries
  Mark before{.time = start, .sector = cell->firstSector};
  Mark after{.time = start + cell->duration, .sector = cell->lastSector + 1};
  if (chain.timeMapInterval > 0s)
  {
    const auto entry = [&chain, cell, start, &after](int64_t number) -> const uint32_t*
    {
      const std::chrono::milliseconds entryTime{chain.timeMapInterval * number};
      if (number < 1 || number > std::ssize(chain.timeMap) || entryTime < start ||
          entryTime >= after.time)
        return nullptr;
      const uint32_t* sector{&chain.timeMap[number - 1]};
      return *sector >= cell->firstSector && *sector <= cell->lastSector ? sector : nullptr;
    };
    const int64_t passed{time / chain.timeMapInterval};
    if (const uint32_t* sector{entry(passed)})
      before = {.time = chain.timeMapInterval * passed, .sector = *sector};
    if (const uint32_t* sector{entry(passed + 1)}; sector && *sector > before.sector)
      after = {.time = chain.timeMapInterval * (passed + 1), .sector = *sector};
  }

  // Units are of much the same length, unlike the sectors played in a time
  const auto first{std::ranges::upper_bound(titleSet.units, before.sector)};
  const auto end{std::ranges::lower_bound(titleSet.units, after.sector)};
  if (first == titleSet.units.begin() || std::prev(first) >= end)
    return unchanged;
  const int64_t count{std::distance(std::prev(first), end)};
  const int64_t index{
      std::clamp<int64_t>(count * (time - before.time) / (after.time - before.time), 0, count - 1)};
  const auto unit{std::prev(first) + index};

  // Its middle, so that libdvdnav's rounding doesn't make it another
  const int64_t unitEnd{std::next(unit) == titleSet.units.end()
                            ? cell->lastSector + 1
                            : std::min(*std::next(unit), cell->lastSector + 1)};
  const int64_t sector{std::max<int64_t>((*unit + unitEnd) / 2 - cell->firstSector, 0)};
  const int64_t sectors{static_cast<int64_t>(cell->lastSector) - cell->firstSector + 1};
  // Divided before it is scaled, as the product can be too large on a damaged disc
  const int64_t played{sector * cell->duration.count()};
  return (start.count() + played / sectors) * TICKS_PER_MS +
         played % sectors * TICKS_PER_MS / sectors;
}
