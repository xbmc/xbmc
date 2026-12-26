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

// As the threads of a library scan do, each looking for its video's subtitles
TEST(TestZipManager, ZipsAreListedOnSeveralThreadsAtOnce)
{
  // The end record of a zip that holds nothing, after the header a zip begins with
  std::string zip{"PK"
                  "\3\4"};
  zip.append(26, '\0');
  zip += "PK"
         "\5\6";
  zip.append(18, '\0');
  constexpr size_t THREADS{8};
  constexpr size_t ZIPS{40};
  std::vector<XFILE::CFile*> files;
  std::vector<CURL> urls;
  for (size_t i = 0; i < ZIPS; ++i)
  {
    XFILE::CFile* const file{XBMC_CREATETEMPFILE(".zip")};
    ASSERT_NE(nullptr, file);
    file->Close();
    ASSERT_TRUE(file->OpenForWrite(XBMC_TEMPFILEPATH(file), true));
    ASSERT_EQ(static_cast<ssize_t>(zip.size()), file->Write(zip.data(), zip.size()));
    file->Close();
    files.push_back(file);
    urls.push_back(URIUtils::CreateArchivePath("zip", CURL(XBMC_TEMPFILEPATH(file)), ""));
  }

  std::atomic<size_t> listed{0};
  {
    std::vector<std::thread> threads;
    for (size_t t = 0; t < THREADS; ++t)
      threads.emplace_back(
          [&urls, &listed]
          {
            for (const CURL& url : urls)
            {
              std::vector<SZipEntry> items;
              SZipEntry entry;
              if (g_ZipManager.GetZipList(url, items) && !g_ZipManager.GetZipEntry(url, entry))
                ++listed;
              g_ZipManager.release(url.Get());
            }
          });
    for (std::thread& thread : threads)
      thread.join();
  }
  EXPECT_EQ(THREADS * ZIPS, listed);

  for (XFILE::CFile* const file : files)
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
