/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/File.h"
#include "filesystem/ZipManager.h"
#include "test/TestUtils.h"
#include "utils/RegExp.h"
#include "utils/URIUtils.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

TEST(TestZipManager, TruncatedFileRejected)
{
  XFILE::CFile* file{XBMC_CREATETEMPFILE(".zip")};
  ASSERT_NE(nullptr, file);
  file->Close();
  ASSERT_TRUE(file->OpenForWrite(XBMC_TEMPFILEPATH(file), true));
  const char contents[ECDREC_SIZE - 1]{'P', 'K', 3, 4};
  ASSERT_EQ(static_cast<ssize_t>(sizeof(contents)),
            file->Write(contents, sizeof(contents)));
  file->Close();

  const CURL zipUrl{URIUtils::CreateArchivePath("zip", CURL(XBMC_TEMPFILEPATH(file)), "")};
  std::vector<SZipEntry> items;
  EXPECT_FALSE(g_ZipManager.GetZipList(zipUrl, items));

  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}

TEST(TestZipManager, FileInUnreadableZipIsNotFound)
{
  XFILE::CFile source;
  std::vector<uint8_t> zip;
  ASSERT_GT(source.LoadFile(XBMC_REF_FILE_PATH("xbmc/filesystem/test/reffile.txt.zip"), zip), 0);
  // Makes the central directory longer than its only entry
  ++zip[zip.size() - ECDREC_SIZE + 12];

  XFILE::CFile* file{XBMC_CREATETEMPFILE(".zip")};
  ASSERT_NE(nullptr, file);
  file->Close();
  ASSERT_TRUE(file->OpenForWrite(XBMC_TEMPFILEPATH(file), true));
  ASSERT_EQ(static_cast<ssize_t>(zip.size()), file->Write(zip.data(), zip.size()));
  file->Close();

  SZipEntry entry;
  EXPECT_FALSE(g_ZipManager.GetZipEntry(
      URIUtils::CreateArchivePath("zip", CURL(XBMC_TEMPFILEPATH(file)), "reffile.txt"), entry));

  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}

TEST(TestZipManager, PathTraversal)
{
  CRegExp pathTraversal;
  pathTraversal.RegComp(PATH_TRAVERSAL);

  ASSERT_TRUE(pathTraversal.RegFind("..") >= 0);
  ASSERT_TRUE(pathTraversal.RegFind("../test.txt") >= 0);
  ASSERT_TRUE(pathTraversal.RegFind("..\\test.txt") >= 0);
  ASSERT_TRUE(pathTraversal.RegFind("test/../test.txt") >= 0);
  ASSERT_TRUE(pathTraversal.RegFind("test\\../test.txt") >= 0);
  ASSERT_TRUE(pathTraversal.RegFind("test\\..\\test.txt") >= 0);

  ASSERT_FALSE(pathTraversal.RegFind("...") >= 0);
  ASSERT_FALSE(pathTraversal.RegFind("..test.txt") >= 0);
  ASSERT_FALSE(pathTraversal.RegFind("test.txt..") >= 0);
  ASSERT_FALSE(pathTraversal.RegFind("test..test.txt") >= 0);
}

TEST(TestZipManager, IsSafeToUseFromSeveralThreads)
{
  const CURL file{URIUtils::CreateArchivePath(
      "zip", CURL(XBMC_REF_FILE_PATH("xbmc/filesystem/test/reffile.txt.zip")), "reffile.txt")};
  const CURL other{URIUtils::CreateArchivePath(
      "zip", CURL(XBMC_REF_FILE_PATH("xbmc/filesystem/test/extendedlocalheader.zip")), "")};

  // Files of one zip are looked up, as an add-on install does, while its listing
  // and that of another come and go
  std::atomic<int> missed{0};
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i)
  {
    threads.emplace_back(
        [&, i]
        {
          while (std::chrono::steady_clock::now() < end)
          {
            std::vector<SZipEntry> entries;
            if (!g_ZipManager.GetZipList(i < 2 ? file : other, entries))
              ++missed;
            g_ZipManager.release(i < 2 ? file.Get() : other.Get());
          }
        });
  }
  for (int i = 0; i < 4; ++i)
  {
    threads.emplace_back(
        [&]
        {
          while (std::chrono::steady_clock::now() < end)
          {
            SZipEntry entry;
            if (!g_ZipManager.GetZipEntry(file, entry) || std::string(entry.name) != "reffile.txt")
              ++missed;
          }
        });
  }
  for (std::thread& thread : threads)
    thread.join();

  EXPECT_EQ(missed, 0);
}
