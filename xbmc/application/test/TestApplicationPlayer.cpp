/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "application/ApplicationPlayer.h"
#include "playlists/PlayListTypes.h"
#include "web/WebTypes.h"

#include <optional>

#include <gtest/gtest.h>

using KODI::PLAYLIST::Id;
using KODI::WEB::WebMediaState;
using Key = CApplicationPlayer::WebPageKey;

TEST(TestApplicationPlayer, PrefersTheVideoPlaylistThenTheMusicPlaylist)
{
  EXPECT_EQ(Id::TYPE_VIDEO, CApplicationPlayer::PreferredPlaylistOf(true, false));
  EXPECT_EQ(Id::TYPE_VIDEO, CApplicationPlayer::PreferredPlaylistOf(true, true));
  EXPECT_EQ(Id::TYPE_MUSIC, CApplicationPlayer::PreferredPlaylistOf(false, true));
  EXPECT_EQ(Id::TYPE_NONE, CApplicationPlayer::PreferredPlaylistOf(false, false));
}

TEST(TestApplicationPlayer, TogglesAPageOnlyTowardsTheRequestedPlay)
{
  constexpr WebMediaState PLAYING{true, true, true};
  constexpr WebMediaState PAUSED{true, true, false};
  constexpr WebMediaState NO_MEDIA{false, false, false};

  EXPECT_EQ(Key::SENT, CApplicationPlayer::WebPageKeyFor(PAUSED, true));
  EXPECT_EQ(Key::SENT, CApplicationPlayer::WebPageKeyFor(NO_MEDIA, true));
  EXPECT_EQ(Key::KEPT, CApplicationPlayer::WebPageKeyFor(PLAYING, true));
  EXPECT_EQ(Key::SENT, CApplicationPlayer::WebPageKeyFor(PLAYING, false));
  EXPECT_EQ(Key::KEPT, CApplicationPlayer::WebPageKeyFor(PAUSED, false));
  EXPECT_EQ(Key::KEPT, CApplicationPlayer::WebPageKeyFor(NO_MEDIA, false));
}

TEST(TestApplicationPlayer, SendsNothingWithoutAPage)
{
  EXPECT_EQ(Key::NONE, CApplicationPlayer::WebPageKeyFor(std::nullopt, true));
  EXPECT_EQ(Key::NONE, CApplicationPlayer::WebPageKeyFor(std::nullopt, false));
}
