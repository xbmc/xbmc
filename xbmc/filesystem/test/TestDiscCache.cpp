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
#include "filesystem/Directory.h"
#include "filesystem/DiscCache.h"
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
TEST(TestDiscCache, GetStreamClipFiles_NamesTheLongestClipAndAStereoClip)
{
  const std::string part{GetStreamClipFiles(Playlist({{848, 10min}}))};
  EXPECT_EQ(part, GetStreamClipFiles(Playlist({{847, 1min}, {848, 30min}})));
  EXPECT_NE(part, GetStreamClipFiles(Playlist({{848, 10min}}, 849)));
  EXPECT_NE(part, GetStreamClipFiles(Playlist({{855, 10min}})));
  EXPECT_EQ("", GetStreamClipFiles(BlurayPlaylistInformation{}));
}

// The streams read for one playlist serve each playlist playing the same clip files, as the
// playlists of a disc's extras often play parts of one clip, and go with the disc
TEST(TestDiscCache, ClipStreamInfo_ServesEachPlaylistPlayingTheSameFiles)
{
  CDiscCache cache;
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
TEST(TestDiscCache, ProbeDisc_DropsWhatAReplacedDiscCached)
{
  const auto previousCache{CServiceBroker::GetDiscCache()};
  const auto cache{std::make_shared<CDiscCache>()};
  CServiceBroker::RegisterDiscCache(cache);

  const std::string disc{CSpecialProtocol::TranslatePath("special://temp/TestDiscCache/")};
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
    CServiceBroker::RegisterDiscCache(previousCache);
  else
    CServiceBroker::UnregisterDiscCache();
}

// A disc is held once anything is cached for it, but only one whose playlists were read is known to
// have them, and from which disc they were read
TEST(TestDiscCache, HasMaps_OnlyOnceTheDiscsPlaylistsAreRead)
{
  CDiscCache cache;
  cache.CheckDisc(DISC, "1:1");
  cache.SetMenuSupport(DISC, true);
  ::UTILS::DISCS::DiscType type{};
  std::string fingerprint;
  EXPECT_FALSE(cache.HasMaps(DISC, type, fingerprint));

  cache.SetMaps(DISC, ::UTILS::DISCS::DiscType::BLURAY, {}, {}, {});
  EXPECT_TRUE(cache.HasMaps(DISC, type, fingerprint));
  EXPECT_EQ(::UTILS::DISCS::DiscType::BLURAY, type);
  EXPECT_EQ("1:1", fingerprint);
  EXPECT_FALSE(cache.HasMaps("D:\\Movies\\Other\\", type, fingerprint));
}

// A disc is told from one replaced at its path by its index's or image's time and size, which a
// file that isn't there has none of
TEST(TestDiscCache, GetFingerprint_OnlyOfAFileThatIsThere)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestDiscCacheFingerprint/")};
  ASSERT_TRUE(CDirectory::Create(disc));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  WriteIndex(disc, "a disc");
  const std::string index{URIUtils::AddFileToFolder(disc, "BDMV", "index.bdmv")};
  const std::string fingerprint{CDiscCache::GetFingerprint(index)};
  CDirectory::RemoveRecursive(disc);

  EXPECT_TRUE(fingerprint.ends_with(":6")) << fingerprint;
  EXPECT_TRUE(CDiscCache::GetFingerprint(index).empty());
}

TEST(TestDiscCache, CheckDisc_KeepsTheSameDisc)
{
  CDiscCache cache;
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
TEST(TestDiscCache, CheckDisc_DropsPlaylistsReadBeforeTheDiscWasKnown)
{
  CDiscCache cache;
  cache.SetDiscTitle(DISC, "Movie");
  cache.SetPlaylistInfo(DISC, 800, Playlist({{848, 10min}}));
  const std::string clipFiles{GetStreamClipFiles(Playlist({{848, 10min}}))};
  StreamMap streams;
  streams.emplace(0x1011, std::make_shared<TSVideoStreamInfo>());
  cache.SetClipStreamInfo(DISC, clipFiles, streams);
  cache.SetMaps(DISC, ::UTILS::DISCS::DiscType::BLURAY, {}, {}, {});

  cache.CheckDisc(DISC, "1:100");

  ::UTILS::DISCS::DiscType type{};
  std::string fingerprint;
  EXPECT_FALSE(cache.HasMaps(DISC, type, fingerprint));
  PlaylistMap playlists;
  ClipMap clips;
  CFileItemList items;
  EXPECT_FALSE(cache.GetMaps(DISC, ::UTILS::DISCS::DiscType::BLURAY, playlists, clips, items));
  BlurayPlaylistInformation playlist;
  EXPECT_FALSE(cache.GetPlaylistInfo(DISC, 800, playlist));
  StreamMap found;
  EXPECT_FALSE(cache.GetClipStreamInfo(DISC, clipFiles, found));
  std::string title;
  EXPECT_TRUE(cache.GetDiscTitle(DISC, title));
  EXPECT_EQ(title, "Movie");

  // Read again, they are the known disc's
  cache.SetMaps(DISC, ::UTILS::DISCS::DiscType::BLURAY, {}, {}, {});
  cache.CheckDisc(DISC, "1:100");
  EXPECT_TRUE(cache.HasMaps(DISC, type, fingerprint));
  EXPECT_EQ("1:100", fingerprint);

  // But not another type of disc's
  EXPECT_TRUE(cache.GetMaps(DISC, ::UTILS::DISCS::DiscType::BLURAY, playlists, clips, items));
  EXPECT_FALSE(cache.GetMaps(DISC, ::UTILS::DISCS::DiscType::DVD, playlists, clips, items));
}

TEST(TestDiscCache, CheckDisc_DropsAReplacedDisc)
{
  CDiscCache cache;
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
