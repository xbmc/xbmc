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
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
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

UTILS::DISCS::DiscType UTILS::DISCS::GetDiscImageType(const std::string& path)
{
  if (!URIUtils::IsDiscImage(path))
    return DiscType::UNKNOWN;

  // A disc's index is almost always in its BDMV folder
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
    return DiscType::BLURAY;
#endif

  // A disc whose titles the disc cache holds was read as the type they are held as, so it isn't
  // mounted again to be probed while the image is the one they were read from.
  const std::shared_ptr<XFILE::CDiscCache> cache{CServiceBroker::GetDiscCache()};
  DiscType type{DiscType::UNKNOWN};
  std::string fingerprint;
  if (cache && cache->HasMaps(disc, type, fingerprint) && type != DiscType::UNKNOWN &&
      !fingerprint.empty() && fingerprint == XFILE::CDiscCache::GetFingerprint(path))
    return type;

#if defined(HAS_UDFREAD)
  // Held so that the probes share one mount
  const std::shared_ptr<XFILE::CUDFContext> volume{XFILE::CUDFContext::Get(path)};
  if (!volume)
    return DiscType::UNKNOWN;
#endif

  const auto exists{[&url](std::string_view file)
                    {
                      url.SetFileName(std::string(file));
                      return XFILE::CFile::Exists(url.Get());
                    }};
  if (std::ranges::any_of(blurayFiles, exists))
    return DiscType::BLURAY;
  if (exists("VIDEO_TS/VIDEO_TS.IFO"))
    return DiscType::DVD;
  return DiscType::UNKNOWN;
}

std::string UTILS::DISCS::GetDiscTitleUrl(const std::string& path, int title)
{
  const std::string disc{GetDiscUrl(path)};
  if (disc.empty() || title < 0)
    return {};

  const std::string url{URIUtils::GetDiscTitlePath(disc, title)};
  return URIUtils::GetDiscTitleFromPath(url) == title ? url : std::string{};
}

std::string UTILS::DISCS::GetDiscUrl(const std::string& path)
{
  if (!URIUtils::IsDiscImage(path))
    return URIUtils::GetDiscPath(path);

  switch (GetDiscImageType(path))
  {
    case DiscType::BLURAY:
      return URIUtils::GetDiscPath(path, URIUtils::ImageDisc::BLURAY);
    case DiscType::DVD:
      return URIUtils::GetDiscPath(path, URIUtils::ImageDisc::DVD);
    default:
      return {};
  }
}

bool UTILS::DISCS::IsBlurayDiscImage(const CFileItem& item)
{
  return IsBlurayDiscImage(item.GetDynPath());
}

bool UTILS::DISCS::IsBlurayDiscImage(const std::string& path)
{
  return GetDiscImageType(path) == DiscType::BLURAY;
}
