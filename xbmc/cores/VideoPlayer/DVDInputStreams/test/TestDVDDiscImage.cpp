/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/DVDDiscImage.h"

#include <gtest/gtest.h>

using KODI::VIDEO::DVD::GetDiscImageOfRoot;

TEST(TestDVDDiscImage, RootOfImageIsImage)
{
  EXPECT_EQ("smb://host/share/movie.iso",
            GetDiscImageOfRoot("udf://smb%3a%2f%2fhost%2fshare%2fmovie.iso/"));
  EXPECT_EQ("/videos/movie.iso", GetDiscImageOfRoot("iso9660://%2fvideos%2fmovie.iso/"));
}

TEST(TestDVDDiscImage, FolderInsideImageIsNotImage)
{
  EXPECT_EQ("", GetDiscImageOfRoot("udf://smb%3a%2f%2fhost%2fshare%2fmovie.iso/Disc1"));
}

TEST(TestDVDDiscImage, RootOfServerIsNotImage)
{
  EXPECT_EQ("", GetDiscImageOfRoot("nfs://host/"));
}
