/*
 *  Copyright (C) 2022 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscsUtils.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "URIUtils.h"
#include "URL.h"

//! @todo it's wrong to include videoplayer scoped files, refactor
// dvd inputstream so they can be used by other components. Or just use libdvdnav directly.
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamNavigator.h"
#include "filesystem/DiscCache.h"
#include "filesystem/File.h"
#if defined(HAVE_LIBBLURAY)
#include "filesystem/DirectoryCache.h"
#endif

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <string_view>

UTILS::DISCS::DiscInfo UTILS::DISCS::ProbeDVDDiscInfo(const std::string& mediaPath)
{
  DiscInfo info;
  CFileItem item{mediaPath, false};
  CDVDInputStreamNavigator dvdNavigator{nullptr, item};
  if (dvdNavigator.Open())
  {
    info.type = DiscType::DVD;
    info.name = dvdNavigator.GetDVDTitleString();
    // fallback to DVD volume id
    if (info.name.empty())
    {
      info.name = dvdNavigator.GetDVDVolIdString();
    }
    info.serial = dvdNavigator.GetDVDSerialString();
  }
  return info;
}

bool UTILS::DISCS::IsBlurayDiscImage(const CFileItem& item)
{
  return IsBlurayDiscImage(item.GetDynPath());
}

bool UTILS::DISCS::IsBlurayDiscImage(const std::string& path)
{
  if (!URIUtils::IsDiscImage(path))
    return false;

  // A disc's index is almost always in its BDMV folder, and each probe mounts the image
  static constexpr std::array<std::string_view, 4> blurayFiles = {
      "BDMV/index.bdmv",
      "BDMV/INDEX.BDM",
      "index.bdmv",
      "INDEX.BDM",
  };
  CURL url("udf://");
  url.SetHostName(path);

  const std::string disc{url.Get()};

#if defined(HAVE_LIBBLURAY)
  // The directory cache answers the probe from memory while it holds the disc's listing, so it is
  // asked first, as a stat of the image is a round trip. It doesn't hold a listing for long while
  // other discs are read, though, and a scan asks once for each episode on a disc.
  const auto isListed{[&url](std::string_view file)
                      {
                        url.SetFileName(std::string(file));
                        bool inCache{false};
                        return g_directoryCache.FileExists(URIUtils::SubstitutePath(url), inCache);
                      }};
  if (std::ranges::any_of(blurayFiles, isListed))
    return true;
#endif

  // A disc whose playlists the disc cache holds as a bluray's was read as one, so it isn't mounted
  // again to be probed while the image is the one they were read from.
  const std::shared_ptr<XFILE::CDiscCache> cache{CServiceBroker::GetDiscCache()};
  DiscType type{DiscType::UNKNOWN};
  std::string fingerprint;
  if (cache && cache->HasMaps(disc, type, fingerprint) && type == DiscType::BLURAY &&
      !fingerprint.empty() && fingerprint == XFILE::CDiscCache::GetFingerprint(path))
    return true;

  return std::ranges::any_of(blurayFiles,
                             [&url](std::string_view file)
                             {
                               url.SetFileName(std::string(file));
                               return XFILE::CFile::Exists(url.Get());
                             });
}
