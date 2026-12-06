/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScannerLookups.h"

#include "FileItem.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "filesystem/IFileTypes.h"
#include "scan/ScanLookups.h"
#include "utils/StreamDetails.h"
#include "utils/URIUtils.h"
#include "video/Episode.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <string>
#include <vector>

namespace KODI::VIDEO
{
bool CScanProbe::GetFileStreamDetails(CFileItem* item,
                                      int listingFlags /* = 0 */,
                                      CStreamDetails* probed /* = nullptr */,
                                      CFolderListings* listings /* = nullptr */)
{
  if (!item)
    return false;

  std::string path{item->HasVideoInfoTag() ? item->GetVideoInfoTag()->m_strFileNameAndPath : ""};
  if (path.empty())
    path = item->GetDynPath();

  return SCAN::CScanProbes::Run(path,
                                [&]
                                {
                                  return CDVDFileInfo::GetFileStreamDetails(
                                      item, listingFlags, probed, XFILE::READ_NO_CACHE, listings);
                                });
}

bool CScanProbe::GetFileDuration(const std::string& path, int& duration)
{
  return SCAN::CScanProbes::Run(
      path, [&] { return CDVDFileInfo::GetFileDuration(path, duration, XFILE::READ_NO_CACHE); });
}

bool IsDiscByName(const std::string& path)
{
  return URIUtils::IsDiscImage(path) || URIUtils::IsBDFile(path);
}

std::vector<std::string> EpisodeDiscs(const std::vector<const EPISODE*>& files)
{
  std::vector<std::string> discs;
  for (const EPISODE* file : files)
  {
    if (IsDiscByName(file->strPath) && std::ranges::find(discs, file->strPath) == discs.end())
      discs.push_back(file->strPath);
  }
  return discs;
}
} // namespace KODI::VIDEO
