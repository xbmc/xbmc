/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "cores/DllLoader/exports/emu_msvcrt.h"
#include "test/TestUtils.h"

#include <atomic>
#include <cstddef>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace
{
//! The names a library finds in a folder that isn't local, and so is listed through the VFS
std::set<std::string> List(const std::string& folder)
{
  std::set<std::string> names;
  if (DIR* dir{dll_opendir(folder.c_str())}; dir)
  {
    while (const dirent* entry{dll_readdir(dir)})
      names.emplace(entry->d_name);
    dll_closedir(dir);
  }
  return names;
}

std::string InZip(const std::string& name)
{
  CURL url{"zip://"};
  url.SetHostName(XBMC_REF_FILE_PATH("xbmc/filesystem/test/" + name));
  return url.Get();
}
} // namespace

// Each folder open has an entry in a table that all threads share
TEST(TestEmuDirectory, FoldersOpenedByThreadsAtOnceAreListedApart)
{
  const std::vector<std::string> folders{InZip("reffile.txt.zip"),
                                         InZip("extendedlocalheader.zip")};
  std::vector<std::set<std::string>> expected;
  for (const std::string& folder : folders)
    expected.emplace_back(List(folder));
  ASSERT_GT(expected[0].size(), 2U); // More than . and ..
  ASSERT_GT(expected[1].size(), 2U);
  ASSERT_NE(expected[0], expected[1]);

  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  for (size_t i = 0; i < 4; ++i)
  {
    threads.emplace_back(
        [&folders, &expected, &wrong, i]
        {
          for (size_t j = 0; j < 100; ++j)
          {
            const size_t folder{(i + j) % folders.size()};
            if (List(folders[folder]) != expected[folder])
              ++wrong;
          }
        });
  }
  for (std::thread& thread : threads)
    thread.join();
  EXPECT_EQ(0, wrong);
}
