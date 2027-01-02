/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/DVDTitleFollower.h"

#include <gtest/gtest.h>

// A title of title set 2 that plays its program chains 3 and 5

TEST(TestDVDTitleFollower, ATitlePlaysItsProgramChainsThrough)
{
  CDVDTitleFollower title{2, {3, 5}};
  EXPECT_TRUE(title.OnTitleSet(2, false));
  EXPECT_TRUE(title.OnCell(3, 1));
  EXPECT_TRUE(title.OnCell(3, 2));
  EXPECT_TRUE(title.OnCell(5, 1));
  EXPECT_TRUE(title.OnCell(5, 2));
}

TEST(TestDVDTitleFollower, ATitleEndsWhereAMenuOrAnotherTitlePlays)
{
  CDVDTitleFollower title{2, {3, 5}};
  EXPECT_TRUE(title.OnCell(5, 4));
  // The disc's menu or the title set's, a title of another title set, and one of the same
  EXPECT_FALSE(title.OnTitleSet(0, true));
  EXPECT_FALSE(title.OnTitleSet(2, true));
  EXPECT_FALSE(title.OnTitleSet(1, false));
  EXPECT_FALSE(title.OnCell(4, 1));
}

// Such as an episode or logo whose last command is to play it again
TEST(TestDVDTitleFollower, ATitleEndsWhereItStartsOver)
{
  CDVDTitleFollower one{2, {3}};
  EXPECT_TRUE(one.OnCell(3, 1));
  EXPECT_FALSE(one.OnCell(3, 1));

  CDVDTitleFollower two{2, {3, 5}};
  EXPECT_TRUE(two.OnCell(3, 1));
  EXPECT_TRUE(two.OnCell(5, 1));
  EXPECT_FALSE(two.OnCell(3, 1));
}

TEST(TestDVDTitleFollower, ATitleCanBeSoughtBackIn)
{
  CDVDTitleFollower title{2, {3, 5}};
  EXPECT_TRUE(title.OnCell(3, 1));
  EXPECT_TRUE(title.OnCell(5, 1));
  title.OnMoved();
  EXPECT_TRUE(title.OnCell(3, 1));
  EXPECT_TRUE(title.OnCell(5, 1));
  title.OnMoved();
  EXPECT_TRUE(title.OnCell(5, 1));
  EXPECT_FALSE(title.OnCell(5, 1));
}
