/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "application/ApplicationPlayer.h"
#include "playlists/PlayListTypes.h"

#include <gtest/gtest.h>

using KODI::PLAYLIST::Id;

TEST(TestApplicationPlayer, PrefersTheVideoPlaylistThenTheMusicPlaylist)
{
  EXPECT_EQ(Id::TYPE_VIDEO, CApplicationPlayer::PreferredPlaylistOf(true, false));
  EXPECT_EQ(Id::TYPE_VIDEO, CApplicationPlayer::PreferredPlaylistOf(true, true));
  EXPECT_EQ(Id::TYPE_MUSIC, CApplicationPlayer::PreferredPlaylistOf(false, true));
  EXPECT_EQ(Id::TYPE_NONE, CApplicationPlayer::PreferredPlaylistOf(false, false));
}
