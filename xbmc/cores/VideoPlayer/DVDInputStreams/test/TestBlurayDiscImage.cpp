/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/BlurayDiscImage.h"

#include <gtest/gtest.h>

namespace
{
// A bluray:// path whose host is a udf:// URL of an image on an SMB share, as the library stores it
constexpr auto kImageRoot{"udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fmovie.iso%2f"};
} // namespace

TEST(TestBlurayDiscImage, MenuOfImageIsImage)
{
  const std::string root{
      KODI::VIDEO::BLURAY::GetDiscImageRoot(std::string{"bluray://"} + kImageRoot + "/menu")};

  EXPECT_NE(root.find("movie.iso"), std::string::npos);
  EXPECT_NE(root.find("udf:"), 0u);
}

TEST(TestBlurayDiscImage, PlaylistOfImageIsImage)
{
  const std::string root{KODI::VIDEO::BLURAY::GetDiscImageRoot(
      std::string{"bluray://"} + kImageRoot + "/BDMV/PLAYLIST/01743.mpls")};

  EXPECT_NE(root.find("movie.iso"), std::string::npos);
  EXPECT_NE(root.find("udf:"), 0u);
}

TEST(TestBlurayDiscImage, FolderInsideImageIsNotImage)
{
  const std::string path{"bluray://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fmovie.iso"
                         "%2fDisc1%2f/BDMV/PLAYLIST/00800.mpls"};

  EXPECT_EQ(KODI::VIDEO::BLURAY::GetDiscImageRoot(path), "");
}

TEST(TestBlurayDiscImage, FolderOnShareIsNotImage)
{
  const std::string path{"bluray://udf%3a%2f%2fsmb%253a%252f%252fhost%252fshare%252fDisc%2f"
                         "/BDMV/PLAYLIST/00800.mpls"};

  EXPECT_EQ(KODI::VIDEO::BLURAY::GetDiscImageRoot(path), "");
}

TEST(TestBlurayDiscImage, PlainImagePathIsImage)
{
  const std::string root{KODI::VIDEO::BLURAY::GetDiscImageRoot(
      "bluray://smb%3a%2f%2fhost%2fshare%2fmovie.iso/BDMV/PLAYLIST/00800.mpls")};

  EXPECT_NE(root.find("movie.iso"), std::string::npos);
}

TEST(TestBlurayDiscImage, NonBlurayPathIsNotImage)
{
  EXPECT_EQ(KODI::VIDEO::BLURAY::GetDiscImageRoot("smb://host/share/movie.iso"), "");
}
