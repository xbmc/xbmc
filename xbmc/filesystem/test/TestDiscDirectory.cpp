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
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "filesystem/DiscCache.h"
#include "filesystem/DiscDirectory.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "language/LanguageTag.h"
#include "utils/DiscsUtils.h"
#include "utils/URIUtils.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;
using KODI::LANGUAGE::CLanguageTag;
using ::UTILS::DISCS::DiscType;

class TestDiscDirectory : public ::testing::Test
{
protected:
  static bool FilterPlaylists(std::vector<PlaylistInformation>& playlists)
  {
    return CDiscDirectory::FilterPlaylists(playlists);
  }

  static void ProcessPlaylist(PlaylistMap& playlists,
                              PlaylistInformation& titleInfo,
                              ClipMap& clips)
  {
    CDiscDirectory::ProcessPlaylist(playlists, titleInfo, clips);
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
TEST_F(TestDiscDirectory, FilterPlaylists_NoPlaylists)
{
  std::vector<PlaylistInformation> playlists;

  EXPECT_FALSE(FilterPlaylists(playlists));
  EXPECT_TRUE(playlists.empty());
}

// No valid playlists
TEST_F(TestDiscDirectory, FilterPlaylists_EveryPlaylistDiscarded)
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
TEST_F(TestDiscDirectory, FilterPlaylists_SinglePlaylistIsKept)
{
  std::vector<PlaylistInformation> playlists{MakePlaylist(800u, 2h, {1u})};

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{800u});
}

TEST_F(TestDiscDirectory, FilterPlaylists_RemovesPlaylistsWithoutClips)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {}),
      MakePlaylist(801u, 2h, {1u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

TEST_F(TestDiscDirectory, FilterPlaylists_RemovesPlaylistsShorterThanASecond)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 999ms, {1u}),
      MakePlaylist(801u, 1s, {2u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), std::vector<unsigned int>{801u});
}

// A playlist playing nothing but the same clip over and over is a loop (eg. a menu background)
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesLoopingPlaylists)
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
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsRevisitingAClip)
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
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesDuplicatesKeepingTheLowestNumbered)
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
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByClips)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u, 2u}),
      MakePlaylist(801u, 2h, {3u, 4u}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByChapters)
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
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByDuration)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}, {1min, 2min}),
      MakePlaylist(801u, 2h + 3min, {1u}, {1min, 2min}),
  };

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// Streams alike in language and coding are distinct all the same (eg. a commentary and the main
// mix), so playlists presenting different ones are distinct titles
TEST_F(TestDiscDirectory, FilterPlaylists_KeepsPlaylistsDifferingByPresentedStreams)
{
  std::vector<PlaylistInformation> playlists{
      MakePlaylist(800u, 2h, {1u}),
      MakePlaylist(801u, 2h, {1u}),
  };
  playlists[0].presentedStreams = {0x1100};
  playlists[1].presentedStreams = {0x1101};

  EXPECT_TRUE(FilterPlaylists(playlists));
  EXPECT_EQ(PlaylistNumbers(playlists), (std::vector<unsigned int>{800u, 801u}));
}

// A picture-in-picture copy is the one removed, even when numbered first
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesAPictureInPictureCopyKeepingThePlainOne)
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
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesDuplicatesKeepingTheDolbyVisionOne)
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
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesAPictureInPictureCopyEvenWithDolbyVision)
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
TEST_F(TestDiscDirectory, FilterPlaylists_RemovesAllCopiesOfADuplicate)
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
TEST_F(TestDiscDirectory, ProcessPlaylist_CarriesThePlaylistThrough)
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
