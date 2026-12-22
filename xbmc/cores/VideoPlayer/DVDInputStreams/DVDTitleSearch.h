/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cstdint>

namespace XFILE::DVD
{
struct TitleSet;
}

/*!
 \brief The time to give dvdnav_time_search() for a program chain to play from another.

 libdvdnav looks in a cell as if all of it had the same bitrate, which can be half a minute out. Its
 other search, dvdnav_jump_to_sector_by_time(), is minutes out where cells aren't stored in the order
 they play, as in many a title that plays all of a disc's episodes, and near a cell's end finds the
 next cell but takes it for the same one. So where to play from is worked out here, and the time is
 the one that libdvdnav makes that of.

 \param programChain the number of the program chain in the title set
 \param time the time to play from, counted from the start of the program chain
 \return the time to search for, in ticks of a 90 kHz clock
 */
int64_t GetSearchTime(const XFILE::DVD::TitleSet& titleSet,
                      unsigned int programChain,
                      std::chrono::milliseconds time);
