/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItemList.h"
#include "ServiceBroker.h"
#include "filesystem/BlurayDirectory.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/bluray/M2TSParser.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "utils/URIUtils.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
const std::string DISC{"D:\\Movies\\Movie\\"};

void WriteIndex(const std::string& disc, const std::string& content)
{
  CFile file;
  ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(disc, "BDMV", "index.bdmv"), true));
  ASSERT_EQ(file.Write(content.data(), content.size()), static_cast<ssize_t>(content.size()));
}

//! A playlist playing each clip for as long as given, in turn, and a 3D one's stereo clip
BlurayPlaylistInformation Playlist(
    const std::vector<std::pair<unsigned int, std::chrono::milliseconds>>& clips,
    std::optional<unsigned int> stereoClip = {})
{
  BlurayPlaylistInformation playlist;
  std::chrono::milliseconds time{0};
  for (const auto& [clip, duration] : clips)
  {
    PlayItemInformation playItem;
    playItem.inTime = time;
    playItem.outTime = time + duration;
    time += duration;
    playItem.angleClips.emplace_back(clip, "M2TS");
    playlist.playItems.push_back(std::move(playItem));
  }
  if (stereoClip)
  {
    SubPlayItemInformation subPlayItem;
    subPlayItem.clips.emplace_back(*stereoClip, "M2TS");
    playlist.extensionSubPlayItems.push_back(std::move(subPlayItem));
  }
  return playlist;
}
} // namespace

using namespace std::chrono_literals;

// A playlist's streams are named by the clip files they are read from: its longest clip, and a 3D
// playlist's stereo clip too
TEST(TestBlurayDiscCache, GetStreamClipFiles_NamesTheLongestClipAndAStereoClip)
{
  const std::string part{GetStreamClipFiles(Playlist({{848, 10min}}))};
  EXPECT_EQ(part, GetStreamClipFiles(Playlist({{847, 1min}, {848, 30min}})));
  EXPECT_NE(part, GetStreamClipFiles(Playlist({{848, 10min}}, 849)));
  EXPECT_NE(part, GetStreamClipFiles(Playlist({{855, 10min}})));
  EXPECT_EQ("", GetStreamClipFiles(BlurayPlaylistInformation{}));
}

// The streams read for one playlist serve each playlist playing the same clip files, as the
// playlists of a disc's extras often play parts of one clip, and go with the disc
TEST(TestBlurayDiscCache, ClipStreamInfo_ServesEachPlaylistPlayingTheSameFiles)
{
  CBlurayDiscCache cache;
  StreamMap streams;
  streams.emplace(0x1011, std::make_shared<TSVideoStreamInfo>());
  cache.SetClipStreamInfo(DISC, GetStreamClipFiles(Playlist({{848, 10min}})), streams);

  StreamMap found;
  EXPECT_TRUE(cache.GetClipStreamInfo(
      DISC, GetStreamClipFiles(Playlist({{847, 1min}, {848, 30min}})), found));
  EXPECT_EQ(1U, found.size());
  EXPECT_FALSE(
      cache.GetClipStreamInfo(DISC, GetStreamClipFiles(Playlist({{848, 10min}}, 849)), found));

  cache.ClearDisc(DISC);
  EXPECT_FALSE(cache.GetClipStreamInfo(DISC, GetStreamClipFiles(Playlist({{848, 10min}})), found));
}

// A disc in a drive is probed for its name before it is ever listed, so the probe records which
// disc its name came from too. Eg. a removable drive holding a disc folder, replaced by another
// under the same drive letter.
TEST(TestBlurayDiscCache, ProbeDisc_DropsWhatAReplacedDiscCached)
{
  const auto previousCache{CServiceBroker::GetBlurayDiscCache()};
  const auto cache{std::make_shared<CBlurayDiscCache>()};
  CServiceBroker::RegisterBlurayDiscCache(cache);

  const std::string disc{CSpecialProtocol::TranslatePath("special://temp/TestBlurayDiscCache/")};
  ASSERT_TRUE(CDirectory::Create(disc));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  WriteIndex(disc, "first disc");

  // Not a real disc, so the probe finds no name - but the disc it probed is recorded
  CBlurayDirectory::ProbeDisc(disc);

  // As a probe of a real disc would have cached it
  cache->SetDiscTitle(disc, "First Disc");
  EXPECT_EQ(CBlurayDirectory::ProbeDisc(disc).name, "First Disc");

  WriteIndex(disc, "a different disc");
  EXPECT_TRUE(CBlurayDirectory::ProbeDisc(disc).name.empty());

  CDirectory::RemoveRecursive(disc);
  if (previousCache)
    CServiceBroker::RegisterBlurayDiscCache(previousCache);
  else
    CServiceBroker::UnregisterBlurayDiscCache();
}

namespace
{
//! How many discs the cache holds of those not kept (MAX_CACHED_DISCS)
constexpr size_t CACHED_DISCS{10};

std::string DiscPath(size_t disc)
{
  return "/movies/movie " + std::to_string(disc) + "/";
}

bool IsCached(const CBlurayDiscCache& cache, size_t disc)
{
  std::string title;
  return cache.GetDiscTitle(DiscPath(disc), title);
}
} // namespace

// As the discs read ahead of a scan are, until it is done with them
TEST(TestBlurayDiscCache, DiscsKeptStayPastTheLimitForAsLongAsTheirKeepLives)
{
  CBlurayDiscCache cache;
  cache.SetDiscTitle(DiscPath(0), "Cached before");
  auto keep{std::make_unique<CBlurayDiscKeep>()};
  {
    // Each disc the thread uses while it collects for the keep, whether written or read
    const CBlurayDiscKeep::CCollect collect{*keep};
    EXPECT_TRUE(IsCached(cache, 0));
    cache.SetDiscTitle(DiscPath(1), "Read ahead");
    cache.SetDiscTitle(DiscPath(2), "Read ahead");
  }

  // but not those used since
  for (size_t disc = 3; disc < 3 + 2 * CACHED_DISCS; ++disc)
    cache.SetDiscTitle(DiscPath(disc), "Other");
  for (size_t disc = 0; disc < 3; ++disc)
    EXPECT_TRUE(IsCached(cache, disc)) << disc;
  // of which the most recent fill the rest of the cache
  for (size_t disc = 3; disc < 3 + 2 * CACHED_DISCS; ++disc)
    EXPECT_EQ(IsCached(cache, disc), disc >= 3 + 2 * CACHED_DISCS - (CACHED_DISCS - 3)) << disc;

  // Once the keep goes, they are dropped as any other
  keep.reset();
  for (size_t disc = 100; disc < 100 + CACHED_DISCS; ++disc)
    cache.SetDiscTitle(DiscPath(disc), "New");
  for (size_t disc = 0; disc < 3; ++disc)
    EXPECT_FALSE(IsCached(cache, disc)) << disc;
}

TEST(TestBlurayDiscCache, ADiscAddedIsNotDroppedThoughEveryOtherIsKept)
{
  CBlurayDiscCache cache;
  CBlurayDiscKeep keep;
  {
    const CBlurayDiscKeep::CCollect collect{keep};
    for (size_t disc = 0; disc < CACHED_DISCS + 2; ++disc)
      cache.SetDiscTitle(DiscPath(disc), "Kept");
  }

  cache.SetDiscTitle(DiscPath(50), "Not kept");
  EXPECT_TRUE(IsCached(cache, 50));

  // until another is added
  cache.SetDiscTitle(DiscPath(51), "Not kept");
  EXPECT_FALSE(IsCached(cache, 50));
  EXPECT_TRUE(IsCached(cache, 51));
  for (size_t disc = 0; disc < CACHED_DISCS + 2; ++disc)
    EXPECT_TRUE(IsCached(cache, disc)) << disc;
}

// A disc is held once anything is cached for it, but only one whose playlists were read is known to
// have them, and from which disc they were read
TEST(TestBlurayDiscCache, HasMaps_OnlyOnceTheDiscsPlaylistsAreRead)
{
  CBlurayDiscCache cache;
  cache.CheckDisc(DISC, "1:1");
  cache.SetMenuSupport(DISC, true);
  std::string fingerprint;
  EXPECT_FALSE(cache.HasMaps(DISC, fingerprint));

  cache.SetMaps(DISC, {}, {}, {});
  EXPECT_TRUE(cache.HasMaps(DISC, fingerprint));
  EXPECT_EQ("1:1", fingerprint);
  EXPECT_FALSE(cache.HasMaps("D:\\Movies\\Other\\", fingerprint));
}

// A disc is told from one replaced at its path by its index's or image's time and size, which a
// file that isn't there has none of
TEST(TestBlurayDiscCache, GetFingerprint_OnlyOfAFileThatIsThere)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestBlurayDiscCacheFingerprint/")};
  ASSERT_TRUE(CDirectory::Create(disc));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  WriteIndex(disc, "a disc");
  const std::string index{URIUtils::AddFileToFolder(disc, "BDMV", "index.bdmv")};
  const std::string fingerprint{CBlurayDiscCache::GetFingerprint(index)};
  CDirectory::RemoveRecursive(disc);

  EXPECT_TRUE(fingerprint.ends_with(":6")) << fingerprint;
  EXPECT_TRUE(CBlurayDiscCache::GetFingerprint(index).empty());
}

TEST(TestBlurayDiscCache, CheckDisc_KeepsTheSameDisc)
{
  CBlurayDiscCache cache;
  cache.CheckDisc(DISC, "1:100");
  cache.SetDiscTitle(DISC, "Movie");

  cache.CheckDisc(DISC, "1:100");

  std::string title;
  EXPECT_TRUE(cache.GetDiscTitle(DISC, title));
  EXPECT_EQ(title, "Movie");
}

// Playlists and their streams read while the disc couldn't be told apart, as when its index or
// image couldn't be stat-ed, may be another disc's once it can be, so they are read again - the
// maps a listing makes as well as the playlists it makes them from. Its name is kept.
TEST(TestBlurayDiscCache, CheckDisc_DropsPlaylistsReadBeforeTheDiscWasKnown)
{
  CBlurayDiscCache cache;
  cache.SetDiscTitle(DISC, "Movie");
  cache.SetPlaylistInfo(DISC, 800, Playlist({{848, 10min}}));
  const std::string clipFiles{GetStreamClipFiles(Playlist({{848, 10min}}))};
  StreamMap streams;
  streams.emplace(0x1011, std::make_shared<TSVideoStreamInfo>());
  cache.SetClipStreamInfo(DISC, clipFiles, streams);
  cache.SetMaps(DISC, {}, {}, {});

  cache.CheckDisc(DISC, "1:100");

  std::string fingerprint;
  EXPECT_FALSE(cache.HasMaps(DISC, fingerprint));
  PlaylistMap playlists;
  ClipMap clips;
  CFileItemList items;
  EXPECT_FALSE(cache.GetMaps(DISC, playlists, clips, items));
  BlurayPlaylistInformation playlist;
  EXPECT_FALSE(cache.GetPlaylistInfo(DISC, 800, playlist));
  StreamMap found;
  EXPECT_FALSE(cache.GetClipStreamInfo(DISC, clipFiles, found));
  std::string title;
  EXPECT_TRUE(cache.GetDiscTitle(DISC, title));
  EXPECT_EQ(title, "Movie");

  // Read again, they are the known disc's
  cache.SetMaps(DISC, {}, {}, {});
  cache.CheckDisc(DISC, "1:100");
  EXPECT_TRUE(cache.HasMaps(DISC, fingerprint));
  EXPECT_EQ("1:100", fingerprint);
}

TEST(TestBlurayDiscCache, CheckDisc_DropsAReplacedDisc)
{
  CBlurayDiscCache cache;
  cache.CheckDisc(DISC, "1:100");
  cache.SetDiscTitle(DISC, "Movie");

  cache.CheckDisc(DISC, "2:100");

  std::string title;
  EXPECT_FALSE(cache.GetDiscTitle(DISC, title));

  // The replacement is now the disc held
  cache.SetDiscTitle(DISC, "Other");
  cache.CheckDisc(DISC, "2:100");
  EXPECT_TRUE(cache.GetDiscTitle(DISC, title));
  EXPECT_EQ(title, "Other");
}
