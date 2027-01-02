/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TextureCacheJob.h"

#include <gtest/gtest.h>

TEST(TestTextureCacheJob, MayBeAnImage)
{
  EXPECT_TRUE(CTextureCacheJob::MayBeAnImage("image/jpeg"));
  EXPECT_TRUE(CTextureCacheJob::MayBeAnImage("image/png"));
  EXPECT_TRUE(CTextureCacheJob::MayBeAnImage("IMAGE/JPEG"));

  // What a source says when it doesn't know, which an image still has to be tried against
  EXPECT_TRUE(CTextureCacheJob::MayBeAnImage("application/octet-stream"));

  EXPECT_FALSE(CTextureCacheJob::MayBeAnImage("text/html"));
  EXPECT_FALSE(CTextureCacheJob::MayBeAnImage("text/asp"));
  EXPECT_FALSE(CTextureCacheJob::MayBeAnImage("video/mp4"));

  // Nothing has said what it is, so there is nothing here to rule it in either
  EXPECT_FALSE(CTextureCacheJob::MayBeAnImage(""));
}

TEST(TestTextureCacheJob, IsCheckedForChanges)
{
  EXPECT_TRUE(CTextureCacheJob::IsCheckedForChanges("/movies/poster.jpg"));
  EXPECT_TRUE(CTextureCacheJob::IsCheckedForChanges("smb://server/movies/poster.jpg"));
  EXPECT_TRUE(CTextureCacheJob::IsCheckedForChanges("image://%2fmovies%2fposter.jpg/?flipped"));
  EXPECT_TRUE(CTextureCacheJob::IsCheckedForChanges("image://pvrchannel_tv@%2flogos%2flogo.png/"));

  EXPECT_FALSE(CTextureCacheJob::IsCheckedForChanges("http://server/poster.jpg"));
  EXPECT_FALSE(CTextureCacheJob::IsCheckedForChanges("https://server/poster.jpg"));
  EXPECT_FALSE(CTextureCacheJob::IsCheckedForChanges("image://video@%2fmovies%2fmovie.mkv/"));
}
