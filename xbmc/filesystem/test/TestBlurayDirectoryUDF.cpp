/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/BlurayDirectory.h"
#include "filesystem/File.h"
#include "filesystem/UDFContext.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"

#include <string>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
std::string Image()
{
  return XBMC_REF_FILE_PATH(
      "xbmc/video/test/testdata/moviestack_blurayiso/Movie_(2001)/Movie_(2001)_part1.iso");
}
} // namespace

// A disc image's volume isn't mounted for the disc to be listed, as the disc cache may answer the
// listing, but once read from it stays mounted for as long as the disc is in use
TEST(TestBlurayDirectoryUDF, AnImagesVolumeIsMountedOnceReadFromAndKeptWhileTheDiscIsInUse)
{
  const std::string root{CURL{URIUtils::GetBlurayAllEpisodesPath(Image())}.GetHostName()};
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
