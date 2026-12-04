/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/BlurayDirectory.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/UDFContext.h"
#include "test/TestUtils.h"
#include "utils/DiscsUtils.h"
#include "utils/URIUtils.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
std::string Image()
{
  return XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso");
}
} // namespace

// A disc image's volume isn't mounted for the disc to be listed, as the disc cache may answer the
// listing, but once read from it stays mounted for as long as the disc is in use
TEST(TestBlurayDirectoryUDF, AnImagesVolumeIsMountedOnceReadFromAndKeptWhileTheDiscIsInUse)
{
  const std::string root{CURL{URIUtils::GetBlurayAllEpisodesPath(Image())}.GetHostName()};
  const std::string index{URIUtils::AddFileToFolder(root, "BDMV", "index.bdmv")};
  const size_t before{CUDFContext::Mounts()};
  {
    CBlurayDirectory directory;
    directory.SetRealPath(root);
    EXPECT_EQ(before, CUDFContext::Mounts());

    EXPECT_TRUE(CFile::Exists(index));
    EXPECT_TRUE(CFile::Exists(index));
    EXPECT_EQ(before + 1, CUDFContext::Mounts());
  }
  EXPECT_TRUE(CFile::Exists(index));
  EXPECT_EQ(before + 2, CUDFContext::Mounts());
}

// A scan asks whether a disc image is a bluray for each episode on it. Once the disc's playlists are
// cached that is answered without mounting the image again, though the listing that answered it
// without a mount is gone from the directory cache - unless the image has been replaced since.
TEST(TestBlurayDirectoryUDF, AnImageWhosePlaylistsAreCachedIsABlurayWithoutBeingMounted)
{
  const auto cache{std::make_shared<CBlurayDiscCache>()};
  const auto previousCache{CServiceBroker::GetBlurayDiscCache()};
  CServiceBroker::RegisterBlurayDiscCache(cache);

  const std::string image{Image()};
  g_directoryCache.Clear();
  const size_t before{CUDFContext::Mounts()};
  const bool probed{::UTILS::DISCS::IsBlurayDiscImage(image)};
  const size_t afterProbe{CUDFContext::Mounts()};

  // Cached as a listing of the disc caches its playlists, by its bluray:// path's host (the image
  // has none of its own to list), after checking which image it is
  const std::string disc{CURL{URIUtils::GetBlurayTitlesPath(image)}.GetHostName()};
  cache->CheckDisc(disc, CBlurayDiscCache::GetFingerprint(image));
  cache->SetMaps(disc, {}, {}, {});
  g_directoryCache.Clear();
  const bool known{::UTILS::DISCS::IsBlurayDiscImage(image)};
  const size_t afterKnown{CUDFContext::Mounts()};

  // Playlists read from another image at the same path don't tell what this one is
  cache->CheckDisc(disc, "1:1");
  cache->SetMaps(disc, {}, {}, {});
  g_directoryCache.Clear();
  const bool replaced{::UTILS::DISCS::IsBlurayDiscImage(image)};
  const size_t afterReplaced{CUDFContext::Mounts()};

  if (previousCache)
    CServiceBroker::RegisterBlurayDiscCache(previousCache);
  else
    CServiceBroker::UnregisterBlurayDiscCache();

  // One not read yet is probed, which mounts it
  EXPECT_TRUE(probed);
  EXPECT_EQ(before + 1, afterProbe);
  EXPECT_TRUE(known);
  EXPECT_EQ(afterProbe, afterKnown);
  EXPECT_TRUE(replaced);
  EXPECT_EQ(afterKnown + 1, afterReplaced);
}
