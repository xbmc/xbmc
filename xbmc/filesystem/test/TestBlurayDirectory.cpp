/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/BlurayDirectory.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/DiscCache.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/ZipManager.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;
using namespace std::chrono_literals;

class TestBlurayDirectory : public ::testing::Test
{
protected:
  static bool ReadPlaylists(const CURL& url, std::vector<PlaylistInformation>& playlists)
  {
    CBlurayDirectory directory;
    directory.m_url = url;
    return directory.ReadPlaylists(playlists);
  }

  //! Opens \p disc with libbluray, as a listing of it that needs libbluray does
  static bool Open(const std::string& disc)
  {
    CBlurayDirectory directory;
    directory.SetRealPath(disc);
    return directory.EnsureBlurayOpen();
  }
};

// A disc folder can hold other files named after a playlist, eg. a checksum of each file
TEST_F(TestBlurayDirectory, ReadPlaylists_IgnoresOtherFilesNamedAfterAPlaylist)
{
  const auto previousCache{CServiceBroker::GetDiscCache()};
  CServiceBroker::RegisterDiscCache(std::make_shared<CDiscCache>());

  const std::string disc{CSpecialProtocol::TranslatePath("special://temp/TestBlurayDirectory/")};
  const std::string playlistFolder{URIUtils::AddFileToFolder(disc, "BDMV", "PLAYLIST")};
  ASSERT_TRUE(CDirectory::Create(disc));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(playlistFolder));
  ASSERT_TRUE(
      CFile::Copy(XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/BDMV/PLAYLIST/00888.mpls"),
                  URIUtils::AddFileToFolder(playlistFolder, "00888.mpls")));
  {
    CFile hash;
    ASSERT_TRUE(
        hash.OpenForWrite(URIUtils::AddFileToFolder(playlistFolder, "00888.mpls.hash"), true));
    const std::string content{"d41d8cd98f00b204e9800998ecf8427e"};
    ASSERT_EQ(hash.Write(content.data(), content.size()), static_cast<ssize_t>(content.size()));
  }

  CURL url;
  url.SetProtocol("bluray");
  url.SetHostName(disc);
  std::vector<PlaylistInformation> playlists;
  const bool found{ReadPlaylists(url, playlists)};

  CDirectory::RemoveRecursive(disc);
  if (previousCache)
    CServiceBroker::RegisterDiscCache(previousCache);
  else
    CServiceBroker::UnregisterDiscCache();

  EXPECT_TRUE(found);
  ASSERT_EQ(playlists.size(), 1U);
  EXPECT_EQ(playlists[0].playlist, 888U);
}

// libbluray looks in folders a disc needn't have: one missing is opened as no folder, and one there
// is listed
TEST(TestBlurayCallback, AFolderADiscDoesNotHaveIsNoFolder)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback/Disc/")};
  CDirectory::RemoveRecursive(disc);
  const std::string library{URIUtils::AddFileToFolder(disc, "BDMV", "META", "DL")};
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV", "META")));
  ASSERT_TRUE(CDirectory::Create(library));
  {
    CFile file;
    ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(library, "bdmt_eng.xml"), true));
  }

  std::string base{disc};
  BD_DIR_H* const listed{CBlurayCallback::dir_open(&base, "BDMV/META/DL")};
  BD_DIR_H* const missing{CBlurayCallback::dir_open(&base, "BDMV/META/TN")};
  std::string name;
  if (listed)
  {
    BD_DIRENT entry;
    if (listed->read(listed, &entry) == 0)
      name = entry.d_name;
    listed->close(listed);
  }
  CDirectory::RemoveRecursive(disc);

  ASSERT_NE(nullptr, listed);
  EXPECT_EQ("bdmt_eng.xml", name);
  EXPECT_EQ(nullptr, missing);
}

// A folder made after the directory cache took its parent's listing is looked for on the disc
TEST(TestBlurayCallback, AFolderMadeAfterItsParentWasListedIsListed)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback/Later/")};
  CDirectory::RemoveRecursive(disc);
  const std::string meta{URIUtils::AddFileToFolder(disc, "BDMV", "META")};
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(meta));
  CFileItemList before;
  ASSERT_TRUE(CDirectory::GetDirectory(meta, before, "", DIR_FLAG_DEFAULTS));
  const std::string library{URIUtils::AddFileToFolder(meta, "DL")};
  ASSERT_TRUE(CDirectory::Create(library));
  {
    CFile file;
    ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(library, "bdmt_eng.xml"), true));
  }

  std::string base{disc};
  BD_DIR_H* const listed{CBlurayCallback::dir_open(&base, "BDMV/META/DL")};
  std::string name;
  if (listed)
  {
    BD_DIRENT entry;
    if (listed->read(listed, &entry) == 0)
      name = entry.d_name;
    listed->close(listed);
  }
  CDirectory::RemoveRecursive(disc);
  g_directoryCache.Clear();

  ASSERT_NE(nullptr, listed);
  EXPECT_EQ("bdmt_eng.xml", name);
}

// A folder in a zip says that it is there only once the directory cache holds its parent's listing,
// so one a disc needn't have, in a zip, is listed without asking
TEST(TestBlurayCallback, AFolderOfADiscInAZipIsListed)
{
  //! A zip holding a disc's BDMV/META/DL/bdmt_eng.xml, empty, stored
  constexpr unsigned char DISC_ZIP[] = {
      0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x5c, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00,
      0x42, 0x44, 0x4d, 0x56, 0x2f, 0x4d, 0x45, 0x54, 0x41, 0x2f, 0x44, 0x4c, 0x2f, 0x62, 0x64,
      0x6d, 0x74, 0x5f, 0x65, 0x6e, 0x67, 0x2e, 0x78, 0x6d, 0x6c, 0x50, 0x4b, 0x01, 0x02, 0x14,
      0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x5c, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x19, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x42, 0x44, 0x4d, 0x56,
      0x2f, 0x4d, 0x45, 0x54, 0x41, 0x2f, 0x44, 0x4c, 0x2f, 0x62, 0x64, 0x6d, 0x74, 0x5f, 0x65,
      0x6e, 0x67, 0x2e, 0x78, 0x6d, 0x6c, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x01,
      0x00, 0x01, 0x00, 0x47, 0x00, 0x00, 0x00, 0x37, 0x00, 0x00, 0x00, 0x00, 0x00};
  const std::string zip{CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback.zip")};
  {
    CFile file;
    ASSERT_TRUE(file.OpenForWrite(zip, true));
    ASSERT_EQ(static_cast<ssize_t>(sizeof(DISC_ZIP)), file.Write(DISC_ZIP, sizeof(DISC_ZIP)));
  }
  std::string base{URIUtils::CreateArchivePath("zip", CURL{zip}).Get()};
  g_directoryCache.Clear();

  BD_DIR_H* const listed{CBlurayCallback::dir_open(&base, "BDMV/META/DL")};
  std::string name;
  if (listed)
  {
    BD_DIRENT entry;
    if (listed->read(listed, &entry) == 0)
      name = entry.d_name;
    listed->close(listed);
  }
  g_ZipManager.release(base);
  CFile::Delete(zip);

  ASSERT_NE(nullptr, listed);
  EXPECT_EQ("bdmt_eng.xml", name);
}

// libbluray opens the clip of a playlist naming it FMTS as NNNNN.fmts
TEST(TestBlurayCallback, AnFmtsClipTheDiscDoesNotHaveIsOpenedAsM2ts)
{
  const std::string disc{
      CSpecialProtocol::TranslatePath("special://temp/TestBlurayCallback/Fmts/")};
  CDirectory::RemoveRecursive(disc);
  const std::string stream{URIUtils::AddFileToFolder(disc, "BDMV", "STREAM")};
  ASSERT_TRUE(CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(CDirectory::Create(stream));
  // Each clip holds its own name
  const auto put{[&stream](const std::string& name)
                 {
                   CFile file;
                   return file.OpenForWrite(URIUtils::AddFileToFolder(stream, name), true) &&
                          file.Write(name.data(), name.size()) == static_cast<ssize_t>(name.size());
                 }};
  std::string base{disc};
  const auto read{
      [&base]
      {
        BD_FILE_H* const file{CBlurayCallback::file_open(&base, "BDMV/STREAM/00001.fmts")};
        if (!file)
          return std::string{};
        std::string name(10, '\0');
        const int64_t size{file->read(file, reinterpret_cast<uint8_t*>(name.data()), 10)};
        file->close(file);
        name.resize(size > 0 ? static_cast<size_t>(size) : 0);
        return name;
      }};

  ASSERT_TRUE(put("00001.m2ts"));
  const std::string backup{read()};
  ASSERT_TRUE(put("00001.fmts"));
  const std::string retail{read()};
  CDirectory::RemoveRecursive(disc);

  EXPECT_EQ("00001.m2ts", backup);
  EXPECT_EQ("00001.fmts", retail);
}

// See CBlurayCallback::OpenLock()
TEST_F(TestBlurayDirectory, ADiscWaitsToBeOpenedWhileAnotherIs)
{
  const std::string disc{XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/")};
  // Once, so that what libbluray loads the first time isn't timed
  static_cast<void>(Open(disc));
  std::atomic<bool> released{false};
  std::promise<void> starting;
  std::future<void> started{starting.get_future()};
  std::unique_lock opening(CBlurayCallback::OpenLock());
  std::future<bool> open{std::async(std::launch::async,
                                    [&disc, &released, &starting]
                                    {
                                      starting.set_value();
                                      static_cast<void>(Open(disc));
                                      return released.load();
                                    })};

  // Timed from the open's start, and long enough for it to end, were it not waiting
  started.wait();
  const bool waiting{open.wait_for(1s) == std::future_status::timeout};
  released = true;
  opening.unlock();

  ASSERT_EQ(std::future_status::ready, open.wait_for(5s));
  EXPECT_TRUE(waiting);
  EXPECT_TRUE(open.get());
}
