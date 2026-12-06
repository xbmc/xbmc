/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <vector>

class CFileItem;
class CStreamDetails;
class CFolderListings;

namespace KODI::VIDEO
{
/*!
 \brief The probes a scan makes of a video's file. A probe reads the start of a file, and its index
 where that is elsewhere, so it opens the file without the file cache, whose thread would read on
 ahead of that into buffers of its own for as long as the file is open. Each runs in its turn, among
 no more of the scan's probes than SCAN::CScanProbes::ProbesAtOnce().
 */
class CScanProbe
{
public:
  //! CDVDFileInfo::GetFileStreamDetails(), as a scan probes
  static bool GetFileStreamDetails(CFileItem* item,
                                   int listingFlags = 0,
                                   CStreamDetails* probed = nullptr,
                                   CFolderListings* listings = nullptr);
  //! CDVDFileInfo::GetFileDuration(), as a scan probes
  static bool GetFileDuration(const std::string& path, int& duration);
};

//! \brief Whether a file is a disc, by its name alone, as telling a bluray image from another mounts it
bool IsDiscByName(const std::string& path);

struct EPISODE;

/*!
 \brief The discs among a show's episode files, each once, in the order the scan comes to them
 */
std::vector<std::string> EpisodeDiscs(const std::vector<const EPISODE*>& files);
} // namespace KODI::VIDEO
