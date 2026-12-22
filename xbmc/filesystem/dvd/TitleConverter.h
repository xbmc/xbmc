/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <vector>

namespace XFILE
{
struct PlaylistInformation;

namespace DVD
{
struct DiscInformation;
struct Title;
struct TitleSet;

/*!
 \brief The numbers of the program chains a title plays, in order, which are those its chapters are
 in. The chain that one names as next isn't taken, as it may only be where skipping past the last
 chapter leads (example The Famous Five (1978) DVD, where that chain has the episode's cells again,
 but leaves before playing them).
 */
std::vector<unsigned int> GetProgramChains(const TitleSet& titleSet, const Title& title);

/*!
 \brief Describe the titles of a disc as CDiscDirectoryHelper takes the playlists of one, a title
 being the playlist of its number.

 A clip is a run of cells that every title plays whole and in the same order, so that titles playing
 the same video share its clips. It keeps to one program chain and to one video object (VOB), as an
 episode is usually one of its own. Of an angle block only the first angle is taken.

 A title whose title set could not be read is left out.
 */
std::vector<PlaylistInformation> ConvertTitles(const DiscInformation& disc);

/*!
 \brief Remove the 4:3 copy of a movie the disc also has in 16:9, as they are one presentation of it
 rather than two versions. Titles are taken to be copies only where they are long enough to be a
 movie, offer the same streams, and have the same chapters starting at about the same times.
 */
void RemoveAspectCopies(std::vector<PlaylistInformation>& titles);
} // namespace DVD
} // namespace XFILE
