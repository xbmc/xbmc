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

/*!
 \brief Describe the titles of a disc as CDiscDirectoryHelper takes the playlists of one, a title
 being the playlist of its number.

 A clip is a run of cells that every title plays whole and in the same order, so that titles playing
 the same video share its clips. It keeps to one program chain and to one video object (VOB), as an
 episode is usually one of its own. Of an angle block only the first angle is taken.

 A title whose title set could not be read is left out.
 */
std::vector<PlaylistInformation> ConvertTitles(const DiscInformation& disc);
} // namespace DVD
} // namespace XFILE
