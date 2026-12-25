/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIUserMessages.h"
#include "PlayListPlayer.h"
#include "guilib/GUIMessage.h"
#include "music/MusicFileItemClassify.h"
#include "music/tags/MusicInfoTag.h"
#include "playlists/PlayList.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"

#include <memory>

#include <gtest/gtest.h>

using namespace KODI;

namespace
{

class TestablePlayListPlayer : public PLAYLIST::CPlayListPlayer
{
public:
  bool IsRepeatedOne(PLAYLIST::Id playlistId) const { return RepeatedOne(playlistId); }

  bool PlaybackStarted() const { return m_bPlaybackStarted; }

  using CPlayListPlayer::ForgetVideoPlaybackOfAudio;
};

// An add-on address as JSON-RPC builds it once the files table has a row for it: a video tag
// holding playback state and nothing that says what the item is.
CFileItem PlayedAddonItem()
{
  CFileItem item("plugin://plugin.example/?play=1", false);
  CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  tag.m_iFileId = 42;
  tag.SetPlayCount(3);
  tag.SetResumePoint(120.0, 1800.0, "");
  return item;
}

} // namespace

class TestPlayListPlayer : public ::testing::Test
{
protected:
  // Two items, so an index of 0 or 1 is in range and -1 is unambiguously "no current item".
  static void FillWithTwoItems(TestablePlayListPlayer& player, PLAYLIST::Id playlistId)
  {
    PLAYLIST::CPlayList& playlist = player.GetPlaylist(playlistId);
    playlist.Add(std::make_shared<CFileItem>("/video/first.mkv", false));
    playlist.Add(std::make_shared<CFileItem>("/video/second.mkv", false));
    ASSERT_EQ(2, playlist.size());
  }
};

// A playlist that has been cleared leaves the current index at -1, and items queued afterwards
// have to be reachable. GetNextItemIdx() is what PlayNext() asks, so -1 in has to give the
// first item out.
TEST_F(TestPlayListPlayer, GetNextItemIdxFromNoCurrentItemGivesTheFirstItem)
{
  TestablePlayListPlayer player;
  player.SetCurrentPlaylist(PLAYLIST::Id::TYPE_VIDEO);
  FillWithTwoItems(player, PLAYLIST::Id::TYPE_VIDEO);

  player.SetCurrentItemIdx(-1);
  ASSERT_EQ(-1, player.GetCurrentItemIdx()) << "the no-current-item state under test was not set";

  EXPECT_EQ(0, player.GetNextItemIdx(1));
}

TEST_F(TestPlayListPlayer, GetNextItemIdxFromNoCurrentItemGivesTheFirstItemWithRepeatOne)
{
  TestablePlayListPlayer player;
  player.SetCurrentPlaylist(PLAYLIST::Id::TYPE_VIDEO);
  FillWithTwoItems(player, PLAYLIST::Id::TYPE_VIDEO);

  player.SetCurrentItemIdx(-1);
  ASSERT_EQ(-1, player.GetCurrentItemIdx()) << "the no-current-item state under test was not set";

  player.SetRepeat(PLAYLIST::Id::TYPE_VIDEO, PLAYLIST::RepeatState::ONE);
  ASSERT_TRUE(player.IsRepeatedOne(PLAYLIST::Id::TYPE_VIDEO)) << "repeat one was not set";

  // Without the fix this answers -1: the repeat-one branch returns the current index unchanged,
  // and PlayNext() treats a negative index as nothing to play.
  EXPECT_EQ(0, player.GetNextItemIdx(1));
}

// Repeat One still repeats, once there is a current item to repeat.
TEST_F(TestPlayListPlayer, GetNextItemIdxWithRepeatOneRepeatsTheCurrentItem)
{
  TestablePlayListPlayer player;
  player.SetCurrentPlaylist(PLAYLIST::Id::TYPE_VIDEO);
  FillWithTwoItems(player, PLAYLIST::Id::TYPE_VIDEO);

  player.SetCurrentItemIdx(1);
  ASSERT_EQ(1, player.GetCurrentItemIdx()) << "the current item under test was not set";

  player.SetRepeat(PLAYLIST::Id::TYPE_VIDEO, PLAYLIST::RepeatState::ONE);
  ASSERT_TRUE(player.IsRepeatedOne(PLAYLIST::Id::TYPE_VIDEO)) << "repeat one was not set";

  EXPECT_EQ(1, player.GetNextItemIdx(1));
}

// Clearing the playlist the playing item came from does not end playback. The item keeps playing,
// and the stop that eventually ends it cleans up only if the playback-started state survived the
// clear, so clearing drops the position and nothing else.
TEST_F(TestPlayListPlayer, ClearingTheCurrentPlaylistKeepsThePlaybackStartedState)
{
  TestablePlayListPlayer player;
  player.SetCurrentPlaylist(PLAYLIST::Id::TYPE_VIDEO);
  FillWithTwoItems(player, PLAYLIST::Id::TYPE_VIDEO);
  player.SetCurrentItemIdx(0);

  CGUIMessage started(GUI_MSG_PLAYBACK_STARTED, 0, 0);
  player.OnMessage(started);
  ASSERT_TRUE(player.PlaybackStarted()) << "the playing state under test was not set";

  player.ClearPlaylist(PLAYLIST::Id::TYPE_VIDEO);

  EXPECT_EQ(-1, player.GetCurrentItemIdx());
  EXPECT_TRUE(player.PlaybackStarted());
  EXPECT_EQ(PLAYLIST::Id::TYPE_VIDEO, player.GetCurrentPlaylist());
}

// The application opens a file that waited for the playing one to close as it handles the stop of
// that one, and only then does the playlist player get to it
TEST_F(TestPlayListPlayer, TheStopOfAReplacedFileDoesNotEndThePlaylist)
{
  TestablePlayListPlayer player;
  player.SetCurrentPlaylist(PLAYLIST::Id::TYPE_VIDEO);
  FillWithTwoItems(player, PLAYLIST::Id::TYPE_VIDEO);
  player.SetCurrentItemIdx(1);

  CGUIMessage started(GUI_MSG_PLAYBACK_STARTED, 0, 0);
  player.OnMessage(started);
  ASSERT_TRUE(player.PlaybackStarted()) << "the playing state under test was not set";

  player.ResetPlaybackStarted();
  CGUIMessage stopped(GUI_MSG_PLAYBACK_STOPPED, 0, 0);
  player.OnMessage(stopped);

  EXPECT_EQ(PLAYLIST::Id::TYPE_VIDEO, player.GetCurrentPlaylist());
  EXPECT_EQ(1, player.GetCurrentItemIdx());
}

// Player.Open on a radio station the video player has played once: the add-on describes it as
// music, and an item left both audio and video is refused by Play().
TEST(TestPlayListPlayerResolvedAddonItem, AStationPlayedAsVideoIsAudioAgain)
{
  CFileItem item{PlayedAddonItem()};
  item.GetMusicInfoTag()->SetTitle("Station");

  TestablePlayListPlayer::ForgetVideoPlaybackOfAudio(item);

  EXPECT_FALSE(item.HasVideoInfoTag());
  EXPECT_TRUE(MUSIC::IsAudio(item));
  EXPECT_FALSE(VIDEO::IsVideo(item));
}

TEST(TestPlayListPlayerResolvedAddonItem, AnAudioMimeTypeSaysItIsAudioToo)
{
  CFileItem item{PlayedAddonItem()};
  item.SetMimeType("audio/aacp");

  TestablePlayListPlayer::ForgetVideoPlaybackOfAudio(item);

  EXPECT_FALSE(item.HasVideoInfoTag());
}

// The row is all that makes these videos, and being a video is what makes them resume.
TEST(TestPlayListPlayerResolvedAddonItem, AVideoResolvedWithoutATagStaysAVideo)
{
  for (const char* mimeType : {"", "application/dash+xml", "application/mp4", "video/mp4"})
  {
    CFileItem item{PlayedAddonItem()};
    item.SetMimeType(mimeType);

    TestablePlayListPlayer::ForgetVideoPlaybackOfAudio(item);

    ASSERT_TRUE(item.HasVideoInfoTag()) << mimeType;
    EXPECT_TRUE(item.GetVideoInfoTag()->GetResumePoint().IsSet()) << mimeType;
    EXPECT_TRUE(VIDEO::IsVideo(item)) << mimeType;
    EXPECT_FALSE(MUSIC::IsAudio(item)) << mimeType;
  }
}

TEST(TestPlayListPlayerResolvedAddonItem, ATagThatDescribesTheItemStays)
{
  CFileItem titled{PlayedAddonItem()};
  titled.GetVideoInfoTag()->m_strTitle = "Concert";
  CFileItem typed{PlayedAddonItem()};
  typed.GetVideoInfoTag()->m_type = "musicvideo";
  CFileItem inLibrary{PlayedAddonItem()};
  inLibrary.GetVideoInfoTag()->m_iDbId = 7;

  for (CFileItem* item : {&titled, &typed, &inLibrary})
  {
    item->GetMusicInfoTag()->SetTitle("Concert");

    TestablePlayListPlayer::ForgetVideoPlaybackOfAudio(*item);

    EXPECT_TRUE(item->HasVideoInfoTag());
  }
}

TEST(TestPlayListPlayerResolvedAddonItem, AnItemWithoutAVideoTagIsLeftAlone)
{
  CFileItem item("plugin://plugin.example/?play=1", false);
  item.GetMusicInfoTag()->SetTitle("Station");

  TestablePlayListPlayer::ForgetVideoPlaybackOfAudio(item);

  EXPECT_FALSE(item.HasVideoInfoTag());
  EXPECT_TRUE(item.HasMusicInfoTag());
}
