/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/BlurayDirectory.h"
#include "filesystem/BlurayDiscCache.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif
#include "filesystem/ZipManager.h"
#include "language/LanguageTag.h"
#include "test/TestUtils.h"
#include "utils/DiscsUtils.h"
#include "utils/ItemProperties.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"

#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;
using KODI::LANGUAGE::CLanguageTag;

class TestBlurayDirectory : public ::testing::Test
{
protected:
  static bool FilterPlaylists(std::vector<PlaylistInformation>& playlists)
  {
    return CBlurayDirectory::FilterPlaylists(playlists);
  }

  static void ProcessPlaylist(PlaylistMap& playlists,
                              PlaylistInformation& titleInfo,
                              ClipMap& clips)
  {
    CBlurayDirectory::ProcessPlaylist(playlists, titleInfo, clips);
  }

  static bool GetPlaylists(const CURL& url, CFileItemList& items)
  {
    std::map<unsigned int, ClipInformation> clipCache;
    return CBlurayDirectory::GetPlaylists(url, "", 0, ALL_PLAYLISTS, items, clipCache);
  }

  //! Opens \p disc with libbluray, as a listing of it that needs libbluray does
  static bool Open(const std::string& disc)
  {
    CBlurayDirectory directory;
    directory.SetRealPath(disc);
    return directory.EnsureBlurayOpen();
  }
};

namespace
{
PlaylistInformation MakePlaylist(unsigned int playlist,
                                 std::chrono::milliseconds duration,
                                 std::vector<unsigned int> clips,
                                 std::vector<std::chrono::milliseconds> chapters = {1min})
{
  PlaylistInformation info;
  info.playlist = playlist;
  info.duration = duration;
  info.clips = std::move(clips);
  info.chapters = std::move(chapters);
  return info;
}

std::vector<unsigned int> PlaylistNumbers(const std::vector<PlaylistInformation>& playlists)
{
  std::vector<unsigned int> numbers;
  numbers.reserve(playlists.size());
  for (const PlaylistInformation& playlist : playlists)
    numbers.emplace_back(playlist.playlist);
  return numbers;
}
} // namespace

//
// ---- FilterPlaylists -------------------------------------------------------
//

// No playlists at all
TEST_F(TestBlurayDirectory, FilterPlaylists_NoPlaylists)
{
  std::vector<PlaylistInformation> playlists;

  EXPECT_FALSE(FilterPlaylists(playlists));
  EXPECT_TRUE(playlists.empty());
}

// No valid playlists
TEST_F(TestBlurayDirectory, FilterPlaylists_EveryPlaylistDiscarded)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 0ms, {}), // No clips
      MakePlaylist(801u, 500ms, {1u}), // Under a second
      MakePlaylist(802u, 2h, {1u, 1u}), // Repeated clip
  };

  EXPECT_FALSE(FilterPlaylists(playlists));
  EXPECT_TRUE(playlists.empty());
}

// A single playlist means the duplicate comparison has no pair to consider
TEST_F(TestBlurayDirectory, FilterPlaylists_SinglePlaylistIsKept)
{
  std::vector<PlaylistInformation> playlists{MakePlaylist(800u, 2h, {1u})};

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});
}

TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesPlaylistsWithoutClips)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {}),
      MakePlaylist(801u, 2h, {1u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesPlaylistsShorterThanASecond)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 999ms, {1u}),
      MakePlaylist(801u, 1s, {2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A playlist playing nothing but the same clip over and over is a loop (eg. a menu background)
TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesLoopingPlaylists)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 1u, 1u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});

  // A reel assembled from a few clips played over and over is a loop too
  // (Example: Fast X, where playlist 149 plays 3 clips 251 times)
  std::vector<unsigned int> reel;
  for (int i = 0; i < 30; i++)
    reel.insert(reel.end(), {1u, 2u, 3u});

  playlists = {
      MakePlaylist(800u, 2h, reel),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A movie can revisit a clip, so a playlist that isn't looping over its clips is kept.
// (Example: Blackhat, where the feature is clips 0,4,4 and the disc holds nothing else)
TEST_F(TestBlurayDirectory, FilterPlaylists_KeepsPlaylistsRevisitingAClip)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {0u, 4u, 4u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// Duplicates are matched on clips, chapters, audio and subtitle streams.
// The lowest numbered playlist is the one kept, whatever order the disc lists them in.
TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesDuplicatesKeepingTheLowestNumbered)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 2u}),
      MakePlaylist(801u, 2h, {1u, 2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});

  playlists = {
      MakePlaylist(801u, 2h, {1u, 2u}),
      MakePlaylist(799u, 2h, {1u, 2u}),
      MakePlaylist(800u, 2h, {1u, 2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{799u});
}

// Differing in any compared field is enough to be a distinct title
TEST_F(TestBlurayDirectory, FilterPlaylists_KeepsPlaylistsDifferingByClips)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 2u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

TEST_F(TestBlurayDirectory, FilterPlaylists_KeepsPlaylistsDifferingByChapters)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}, {1min}),
      MakePlaylist(801u, 2h, {1u}, {1min, 2min}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// Playlists can play the same clips from the same chapter starts but to different out times,
// making them distinct cuts rather than copies
TEST_F(TestBlurayDirectory, FilterPlaylists_KeepsPlaylistsDifferingByDuration)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}, {1min, 2min}),
      MakePlaylist(801u, 2h + 3min, {1u}, {1min, 2min}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// A picture-in-picture copy is the one removed, even when numbered first
TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesAPictureInPictureCopyKeepingThePlainOne)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[0].hasSecondaryVideo = true;

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A copy with a Dolby Vision enhancement layer is the one kept, even when numbered second
TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesDuplicatesKeepingTheDolbyVisionOne)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[1].hasDolbyVision = true;

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// Being picture-in-picture outweighs carrying Dolby Vision, as such a copy never leads
TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesAPictureInPictureCopyEvenWithDolbyVision)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[1].hasSecondaryVideo = true;
  playlists[1].hasDolbyVision = true;

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});
}

// Three copies must all collapse to one, not just the adjacent pair
TEST_F(TestBlurayDirectory, FilterPlaylists_RemovesAllCopiesOfADuplicate)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
      MakePlaylist(802u, 2h, {1u}),
      MakePlaylist(803u, 2h, {2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 803u}));
}

// What a playlist offers has to survive being recorded, or the movie and episode searches decide
// on a playlist described differently to the one the disc holds
TEST_F(TestBlurayDirectory, ProcessPlaylist_CarriesThePlaylistThrough)
{
  PlaylistInformation titleInfo{MakePlaylist(801u, 2h, {1u, 2u}, {1min, 2min})};
  titleInfo.clipDuration = {{1u, 1h}, {2u, 1h}};
  titleInfo.hasSecondaryVideo = true;

  AudioStreamInfo audio;
  audio.language = CLanguageTag::Parse("eng");
  titleInfo.audioStreams.emplace_back(audio);

  SubtitleStreamInfo subtitle;
  subtitle.language = CLanguageTag::Parse("fra");
  titleInfo.pgStreams.emplace_back(subtitle);

  PlaylistMap playlists;
  ClipMap clips;
  ProcessPlaylist(playlists, titleInfo, clips);

  ASSERT_TRUE(playlists.contains(801u));
  const PlaylistInformation& recorded{playlists[801u]};
  EXPECT_EQ(recorded.playlist, 801u);
  EXPECT_EQ(recorded.duration, 2h);
  EXPECT_EQ(recorded.clips, (std::vector<unsigned int>{1u, 2u}));
  EXPECT_EQ(recorded.chapters.size(), titleInfo.chapters.size());
  EXPECT_EQ(recorded.audioStreams.size(), 1U);
  EXPECT_EQ(recorded.pgStreams.size(), 1U);
  EXPECT_EQ(recorded.languages, "en");
  EXPECT_TRUE(recorded.hasSecondaryVideo);

  // The clips are recorded once, in the clip map, along with which playlists reference them
  EXPECT_TRUE(recorded.clipDuration.empty());
  ASSERT_TRUE(clips.contains(1u));
  EXPECT_EQ(clips[1u].duration, 1h);
  EXPECT_EQ(clips[1u].playlists, (std::vector<unsigned int>{801u}));
}

// A disc folder can hold other files named after a playlist, eg. a checksum of each file
TEST_F(TestBlurayDirectory, GetPlaylists_IgnoresOtherFilesNamedAfterAPlaylist)
{
  const auto previousCache{CServiceBroker::GetBlurayDiscCache()};
  CServiceBroker::RegisterBlurayDiscCache(std::make_shared<CBlurayDiscCache>());

  const std::string disc{CSpecialProtocol::TranslatePath("special://temp/TestBlurayDirectory/")};
  const std::string playlistFolder{URIUtils::AddFileToFolder(disc, "BDMV", "PLAYLIST")};
  ASSERT_TRUE(CDirectory::Create(disc));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(playlistFolder));
  ASSERT_TRUE(
      CFile::Copy(XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/BDMV/PLAYLIST/00888.mpls"),
                  URIUtils::AddFileToFolder(playlistFolder, "00888.mpls")));
  {
    CFile hash;
    ASSERT_TRUE(
        hash.OpenForWrite(URIUtils::AddFileToFolder(playlistFolder, "00888.mpls.hash"), true));
    const std::string content{"d41d8cd98f00b204e9800998ecf8427e"};
    ASSERT_EQ(hash.Write(content.data(), content.size()), static_cast<ssize_t>(content.size()));
  }

  CURL url;
  url.SetProtocol("bluray");
  url.SetHostName(disc);
  CFileItemList items;
  const bool found{GetPlaylists(url, items)};

  CDirectory::RemoveRecursive(disc);
  if (previousCache)
    CServiceBroker::RegisterBlurayDiscCache(previousCache);
  else
    CServiceBroker::UnregisterBlurayDiscCache();

  EXPECT_TRUE(found);
  ASSERT_EQ(items.Size(), 1);
  EXPECT_EQ(items[0]->GetProperty(KODI::ITEM::PROPERTY::BLURAY_PLAYLIST).asInteger(), 888);
}

// libbluray looks in folders a disc needn't have: one missing is opened as no folder, and one there
// is listed
TEST(TestBlurayCallback, AFolderADiscDoesNotHaveIsNoFolder)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback/Disc/")};
  CDirectory::RemoveRecursive(disc);
  const std::string library{URIUtils::AddFileToFolder(disc, "BDMV", "META", "DL")};
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV", "META")));
  ASSERT_TRUE(CDirectory::Create(library));
  {
    CFile file;
    ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(library, "bdmt_eng.xml"), true));
  }

  std::string base{disc};
  BD_DIR_H* const listed{CBlurayCallback::dir_open(&base, "BDMV/META/DL")};
  BD_DIR_H* const missing{CBlurayCallback::dir_open(&base, "BDMV/META/TN")};
  std::string name;
  if (listed)
  {
    BD_DIRENT entry;
    if (listed->read(listed, &entry) == 0)
      name = entry.d_name;
    listed->close(listed);
  }
  CDirectory::RemoveRecursive(disc);

  ASSERT_NE(nullptr, listed);
  EXPECT_EQ("bdmt_eng.xml", name);
  EXPECT_EQ(nullptr, missing);
}

// A folder made after the directory cache took its parent's listing is looked for on the disc
TEST(TestBlurayCallback, AFolderMadeAfterItsParentWasListedIsListed)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback/Later/")};
  CDirectory::RemoveRecursive(disc);
  const std::string meta{URIUtils::AddFileToFolder(disc, "BDMV", "META")};
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(meta));
  CFileItemList before;
  ASSERT_TRUE(CDirectory::GetDirectory(meta, before, "", DIR_FLAG_DEFAULTS));
  const std::string library{URIUtils::AddFileToFolder(meta, "DL")};
  ASSERT_TRUE(CDirectory::Create(library));
  {
    CFile file;
    ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(library, "bdmt_eng.xml"), true));
  }

  std::string base{disc};
  BD_DIR_H* const listed{CBlurayCallback::dir_open(&base, "BDMV/META/DL")};
  std::string name;
  if (listed)
  {
    BD_DIRENT entry;
    if (listed->read(listed, &entry) == 0)
      name = entry.d_name;
    listed->close(listed);
  }
  CDirectory::RemoveRecursive(disc);
  g_directoryCache.Clear();

  ASSERT_NE(nullptr, listed);
  EXPECT_EQ("bdmt_eng.xml", name);
}

// A folder in a zip says that it is there only once the directory cache holds its parent's listing,
// so one a disc needn't have, in a zip, is listed without asking
TEST(TestBlurayCallback, AFolderOfADiscInAZipIsListed)
{
  //! A zip holding a disc's BDMV/META/DL/bdmt_eng.xml, empty, stored
  constexpr unsigned char DISC_ZIP[] = {
      0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x5c, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00,
      0x42, 0x44, 0x4d, 0x56, 0x2f, 0x4d, 0x45, 0x54, 0x41, 0x2f, 0x44, 0x4c, 0x2f, 0x62, 0x64,
      0x6d, 0x74, 0x5f, 0x65, 0x6e, 0x67, 0x2e, 0x78, 0x6d, 0x6c, 0x50, 0x4b, 0x01, 0x02, 0x14,
      0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x5c, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x42, 0x44, 0x4d, 0x56,
      0x2f, 0x4d, 0x45, 0x54, 0x41, 0x2f, 0x44, 0x4c, 0x2f, 0x62, 0x64, 0x6d, 0x74, 0x5f, 0x65,
      0x6e, 0x67, 0x2e, 0x78, 0x6d, 0x6c, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x01,
      0x00, 0x01, 0x00, 0x47, 0x00, 0x00, 0x00, 0x37, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string zip{CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback.zip")};
  {
    CFile file;
    ASSERT_TRUE(file.OpenForWrite(zip, true));
    ASSERT_EQ(static_cast<ssize_t>(sizeof(DISC_ZIP)), file.Write(DISC_ZIP, sizeof(DISC_ZIP)));
  }
  std::string base{URIUtils::CreateArchivePath("zip", CURL{zip}).Get()};
  g_directoryCache.Clear();

  BD_DIR_H* const listed{CBlurayCallback::dir_open(&base, "BDMV/META/DL")};
  std::string name;
  if (listed)
  {
    BD_DIRENT entry;
    if (listed->read(listed, &entry) == 0)
      name = entry.d_name;
    listed->close(listed);
  }
  g_ZipManager.release(base);
  CFile::Delete(zip);

  ASSERT_NE(nullptr, listed);
  EXPECT_EQ("bdmt_eng.xml", name);
}

// See CBlurayCallback::OpenLock()
TEST_F(TestBlurayDirectory, ADiscWaitsToBeOpenedWhileAnotherIs)
{
  const std::string disc{XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/")};
  // Once, so that what libbluray loads the first time isn't timed
  static_cast<void>(Open(disc));
  std::atomic<bool> released{false};
  std::promise<void> starting;
  std::future<void> started{starting.get_future()};
  std::unique_lock opening(CBlurayCallback::OpenLock());
  std::future<bool> open{std::async(std::launch::async,
                                    [&disc, &released, &starting]
                                    {
                                      starting.set_value();
                                      static_cast<void>(Open(disc));
                                      return released.load();
                                    })};

  // Timed from the open's start, and long enough for it to end, were it not waiting
  started.wait();
  const bool waiting{open.wait_for(1s) == std::future_status::timeout};
  released = true;
  opening.unlock();

  ASSERT_EQ(std::future_status::ready, open.wait_for(5s));
  EXPECT_TRUE(waiting);
  EXPECT_TRUE(open.get());
}

#if defined(HAS_UDFREAD)
// A disc image's volume isn't mounted for the disc to be listed, as the disc cache may answer the
// listing, but once read from it stays mounted for as long as the disc is in use
TEST_F(TestBlurayDirectory, AnImagesVolumeIsMountedOnceReadFromAndKeptWhileTheDiscIsInUse)
{
  const std::string image{XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso")};
  const std::string root{CURL{URIUtils::GetBlurayAllEpisodesPath(image)}.GetHostName()};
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
// without a mount is gone from the directory cache.
TEST_F(TestBlurayDirectory, AnImageWhosePlaylistsAreCachedIsABlurayWithoutBeingMounted)
{
  const auto cache{std::make_shared<CBlurayDiscCache>()};
  const auto previousCache{CServiceBroker::GetBlurayDiscCache()};
  CServiceBroker::RegisterBlurayDiscCache(cache);

  const std::string image{XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso")};
  g_directoryCache.Clear();
  const size_t before{CUDFContext::Mounts()};
  const bool probed{::UTILS::DISCS::IsBlurayDiscImage(image)};
  const size_t afterProbe{CUDFContext::Mounts()};

  // Cached as a listing of the disc caches its playlists, by its bluray:// path's host (the image
  // has none of its own to list)
  cache->SetMaps(CURL{URIUtils::GetBlurayTitlesPath(image)}.GetHostName(), {}, {}, {});
  g_directoryCache.Clear();
  const bool known{::UTILS::DISCS::IsBlurayDiscImage(image)};
  const size_t afterKnown{CUDFContext::Mounts()};

  if (previousCache)
    CServiceBroker::RegisterBlurayDiscCache(previousCache);
  else
    CServiceBroker::UnregisterBlurayDiscCache();

  // One not read yet is probed, which mounts it
  EXPECT_TRUE(probed);
  EXPECT_EQ(before + 1, afterProbe);
  EXPECT_TRUE(known);
  EXPECT_EQ(afterProbe, afterKnown);
}
#endif
