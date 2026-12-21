/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "URL.h"
#include "filesystem/FileDirectoryFactory.h"
#include "test/TestUtils.h"

#include <string>

#include <gtest/gtest.h>

using namespace XFILE;

TEST(TestFileDirectoryFactory, AnArchiveLeavesTheItemAsItIs)
{
  const std::string zipFile{XBMC_REF_FILE_PATH("xbmc/filesystem/test/reffile.txt.zip")};
  const CFileItem item{zipFile, false};

  const auto [directory, archive]{CFileDirectoryFactory::Create(item.GetURL(), item)};

  EXPECT_EQ(zipFile, item.GetPath());
  EXPECT_FALSE(item.IsFolder());
  ASSERT_NE(nullptr, archive);
  EXPECT_TRUE(CURL{archive->GetPath()}.IsProtocol("zip"));
}
