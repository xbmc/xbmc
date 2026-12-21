/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/UDFContext.h"
#include "test/TestUtils.h"
#include "utils/DiscsUtils.h"

#include <string>

#include <gtest/gtest.h>

using namespace XFILE;
using ::UTILS::DISCS::DiscType;
using ::UTILS::DISCS::GetDiscImageType;

namespace
{
std::string BlurayImage()
{
  return XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso");
}

std::string DVDImage()
{
  return XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_dvdiso/Movie_(2001)/Movie_(2001)_dvd1.iso");
}
} // namespace

TEST(TestDiscsUtils, GetDiscImageType)
{
  EXPECT_EQ(DiscType::BLURAY, GetDiscImageType(BlurayImage()));
  EXPECT_EQ(DiscType::DVD, GetDiscImageType(DVDImage()));

  // Only an image is probed
  EXPECT_EQ(DiscType::UNKNOWN, GetDiscImageType("/somepath/path/BDMV/index.bdmv"));
  EXPECT_EQ(DiscType::UNKNOWN, GetDiscImageType("/somepath/path/VIDEO_TS/VIDEO_TS.IFO"));
  EXPECT_EQ(DiscType::UNKNOWN, GetDiscImageType("/somepath/path/movie.mkv"));
}

// An image is probed for a bluray first, so a dvd's is probed for every file a disc may have
TEST(TestDiscsUtils, ADvdImageIsMountedOnceToBeProbed)
{
  const std::string image{DVDImage()};
  g_directoryCache.Clear();
  const size_t before{CUDFContext::Mounts()};

  EXPECT_FALSE(::UTILS::DISCS::IsBlurayDiscImage(image));
  EXPECT_EQ(before + 1, CUDFContext::Mounts());
}

TEST(TestDiscsUtils, AnImageThatCantBeMountedIsOfUnknownType)
{
  CFile* file{XBMC_CREATETEMPFILE(".iso")};
  ASSERT_NE(nullptr, file);
  const std::string image{XBMC_TEMPFILEPATH(file)};
  file->Close();

  EXPECT_EQ(DiscType::UNKNOWN, GetDiscImageType(image));
  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}
