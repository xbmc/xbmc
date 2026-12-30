/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/IDirectory.h"
#include "filesystem/NFSFile.h"
#include "network/DNSNameCache.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <errno.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <nfsc/libnfs.h>

using ::testing::Test;
using ::testing::WithParamInterface;
using ::testing::ValuesIn;

using namespace std::chrono_literals;

struct SplitPath
{
  std::string url;
  std::string exportPath;
  std::string relativePath;
  bool expectedResultExport;
  bool expectedResultPath;
} g_TestData[] = {
                   {"nfs://192.168.0.1:2049/srv/test/tvmedia/foo.txt", "/srv/test", "//tvmedia/foo.txt", true, true},
                   {"nfs://192.168.0.1/srv/test/tv/media/foo.txt", "/srv/test/tv", "//media/foo.txt", true, true},
                   {"nfs://192.168.0.1:2049/srv/test/tvmedia", "/srv/test", "//tvmedia", true, true},
                   {"nfs://192.168.0.1:2049/srv/test/tvmedia/", "/srv/test", "//tvmedia/", true, true},
                   {"nfs://192.168.0.1:2049/srv/test/tv/media", "/srv/test/tv", "//media", true, true},
                   {"nfs://192.168.0.1:2049/srv/test/tv/media/", "/srv/test/tv", "//media/", true, true},
                   {"nfs://192.168.0.1:2049/srv/test/tv", "/srv/test/tv", "//", true, true},
                   {"nfs://192.168.0.1:2049/srv/test/", "/srv/test", "//", true, true},
                   {"nfs://192.168.0.1:2049/", "/", "//", true, true},
                   {"nfs://192.168.0.1:2049/notexported/foo.txt", "/", "//notexported/foo.txt", true, true},

                   {"nfs://192.168.0.1:2049/notexported/foo.txt", "/notexported", "//foo.txt", false, false},
                 };

class TestNfs : public Test,
                public WithParamInterface<SplitPath>
{
};

class ExportList
{
  public:
    std::list<std::string> data;

    ExportList()
    {
      data.emplace_back("/srv/test");
      data.emplace_back("/srv/test/tv");
      data.emplace_back("/");
      data.sort();
      data.reverse();
    }
};

static ExportList exportList;

TEST_P(TestNfs, splitUrlIntoExportAndPath)
{
  CURL url(GetParam().url);
  std::string exportPath;
  std::string relativePath;
  gNfsConnection.splitUrlIntoExportAndPath(url, exportPath, relativePath, exportList.data);

  if (GetParam().expectedResultExport)
    EXPECT_STREQ(GetParam().exportPath.c_str(), exportPath.c_str());
  else
    EXPECT_STRNE(GetParam().exportPath.c_str(), exportPath.c_str());

  if (GetParam().expectedResultPath)
    EXPECT_STREQ(GetParam().relativePath.c_str(), relativePath.c_str());
  else
    EXPECT_STRNE(GetParam().relativePath.c_str(), relativePath.c_str());
}

INSTANTIATE_TEST_SUITE_P(NfsFile, TestNfs, ValuesIn(g_TestData));

namespace
{
//! Each 8 bytes of a test file hold their own offset
char ByteAt(uint64_t offset)
{
  return static_cast<char>(((offset & ~UINT64_C(7)) >> (8 * (offset & 7))) & 0xff);
}

class CNFSFileUnderTest : public XFILE::CNFSFile
{
public:
  //! The calls on the file's context that wait for an answer
  int InFlight() { return nfs_queue_length(m_pNfsContext); }
  int GetTimeout() { return nfs_get_timeout(m_pNfsContext); }
  void SetTimeout(int milliseconds) { nfs_set_timeout(m_pNfsContext, milliseconds); }
};
} // namespace

/*!
 A folder on an NFS export, read through NFS and written through another protocol that reaches the
 same folder, from KODI_TEST_NFS_ROOT and KODI_TEST_NFS_WRITE_ROOT, eg.
   KODI_TEST_NFS_ROOT=nfs://192.168.1.25/volume1/Media/KodiTest/
   KODI_TEST_NFS_WRITE_ROOT=smb://MediaMaster/Media/KodiTest/
 Each test works in a folder of its own below them, removed once it is done.
 */
class TestNfsRead : public Test
{
protected:
  void SetUp() override
  {
#if !defined(LIBNFS_API_V2) && !defined(KODI_LIBNFS_TIMEOUT_FIX)
    GTEST_SKIP() << "nothing is read ahead with this libnfs";
#endif
    const char* const nfs{std::getenv("KODI_TEST_NFS_ROOT")};
    const char* const write{std::getenv("KODI_TEST_NFS_WRITE_ROOT")};
    if (!nfs || !write)
      GTEST_SKIP() << "set KODI_TEST_NFS_ROOT and KODI_TEST_NFS_WRITE_ROOT to run against an NFS "
                      "export";

    CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());

    const std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    m_nfs = URIUtils::AddFileToFolder(nfs, name);
    URIUtils::AddSlashAtEnd(m_nfs);
    m_write = URIUtils::AddFileToFolder(write, name);
    URIUtils::AddSlashAtEnd(m_write);
    RemoveTree(m_write);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_write));
  }

  void TearDown() override
  {
    if (!m_write.empty())
      RemoveTree(m_write);
    // the next test gets a context without this one's timeout, or the calls that timed out, which
    // libnfs before 6.0 goes on counting
    gNfsConnection.Deinit();
    CServiceBroker::UnregisterDNSNameCache();
  }

  //! Removes a folder and all it holds, which CDirectory::RemoveRecursive() doesn't over every
  //! protocol
  static void RemoveTree(const std::string& folder)
  {
    CFileItemList items;
    if (XFILE::CDirectory::GetDirectory(folder, items, "",
                                        XFILE::DIR_FLAG_NO_FILE_DIRS | XFILE::DIR_FLAG_GET_HIDDEN |
                                            XFILE::DIR_FLAG_BYPASS_CACHE))
    {
      for (const auto& item : items)
      {
        if (item->IsFolder())
          RemoveTree(item->GetPath());
        else
          XFILE::CFile::Delete(item->GetPath());
      }
    }
    XFILE::CDirectory::Remove(folder);
  }

  //! The test file's bytes from \p from to \p to
  static std::vector<char> Bytes(uint64_t from, uint64_t to)
  {
    std::vector<char> data(to - from);
    for (uint64_t offset = from; offset < to; ++offset)
      data[offset - from] = ByteAt(offset);
    return data;
  }

  //! Writes a test file of \p size bytes, returns its URL over NFS
  std::string WriteFile(const std::string& name, uint64_t size)
  {
    const std::vector<char> data{Bytes(0, size)};
    XFILE::CFile file;
    if (!file.OpenForWrite(URIUtils::AddFileToFolder(m_write, name), true) ||
        file.Write(data.data(), data.size()) != static_cast<ssize_t>(data.size()))
      return {};
    file.Close();
    return URIUtils::AddFileToFolder(m_nfs, name);
  }

  //! Reads \p size bytes, or to the end of the file, and checks them against their offsets
  static ::testing::AssertionResult ReadAndCheck(XFILE::CNFSFile& file, size_t size)
  {
    const int64_t position{file.GetPosition()};
    std::vector<char> data(size);
    const ssize_t read{file.Read(data.data(), size)};
    if (read < 0)
      return ::testing::AssertionFailure() << "read failed with " << read;
    const int64_t expected{std::min<int64_t>(size, file.GetLength() - position)};
    if (read != expected)
      return ::testing::AssertionFailure() << "read " << read << " bytes at " << position
                                           << " where " << expected << " were expected";
    for (ssize_t i = 0; i < read; ++i)
    {
      if (data[i] != ByteAt(position + i))
        return ::testing::AssertionFailure() << "wrong byte at " << position + i;
    }
    if (file.GetPosition() != position + read)
      return ::testing::AssertionFailure() << "position " << file.GetPosition() << " after reading "
                                           << read << " bytes at " << position;
    return ::testing::AssertionSuccess();
  }

  // leaves reads to send ahead after the first reads of ReadsInWholeChunksKeepReadsInFlight, with
  // chunks of up to 1 MiB
  static constexpr uint64_t FILE_SIZE{6 * 1024 * 1024 + 1234};

  //! The test's folder through NFS, which is read, and through the protocol that writes to it
  std::string m_nfs;
  std::string m_write;
};

TEST_F(TestNfsRead, ReadsInWholeChunksKeepReadsInFlight)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  CNFSFileUnderTest file;
  ASSERT_TRUE(file.Open(CURL(url)));
  const size_t chunk{static_cast<size_t>(file.GetChunkSize())};

  // one chunk, as a tag reader reads before it seeks, isn't read ahead
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  EXPECT_EQ(0, file.InFlight());
  ASSERT_EQ(static_cast<int64_t>(2 * chunk), file.Seek(2 * chunk, SEEK_SET));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  EXPECT_EQ(0, file.InFlight());

  ASSERT_TRUE(ReadAndCheck(file, chunk));
  EXPECT_GT(file.InFlight(), 0);

  while (file.GetPosition() < file.GetLength())
    ASSERT_TRUE(ReadAndCheck(file, chunk));
  std::vector<char> data(chunk);
  EXPECT_EQ(0, file.Read(data.data(), chunk));
  EXPECT_EQ(0, file.InFlight());
}

// As when playback is paused for longer than the NFS timeout
TEST_F(TestNfsRead, ReadsGoOnAfterReadsInFlightTimedOut)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  CNFSFileUnderTest file;
  ASSERT_TRUE(file.Open(CURL(url)));
  const size_t chunk{static_cast<size_t>(file.GetChunkSize())};
  ASSERT_TRUE(ReadAndCheck(file, chunk));

  const int timeout{file.GetTimeout()};
  file.SetTimeout(1000);
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_GT(file.InFlight(), 0);
  // libnfs's clock can have a resolution of a second, for which it adds one to the timeout
  std::this_thread::sleep_for(2500ms);
  file.SetTimeout(timeout);

  while (file.GetPosition() < file.GetLength())
    ASSERT_TRUE(ReadAndCheck(file, chunk));
}

TEST_F(TestNfsRead, SmallReadsAreNotReadAhead)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  CNFSFileUnderTest file;
  ASSERT_TRUE(file.Open(CURL(url)));

  ASSERT_TRUE(ReadAndCheck(file, static_cast<size_t>(file.GetChunkSize())));
  ASSERT_TRUE(ReadAndCheck(file, 100));
  ASSERT_TRUE(ReadAndCheck(file, 100));
  EXPECT_EQ(0, file.InFlight());
}

TEST_F(TestNfsRead, SeeksAndReadsOfAnySizeGiveTheFilesBytes)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  CNFSFileUnderTest file;
  ASSERT_TRUE(file.Open(CURL(url)));
  const size_t chunk{static_cast<size_t>(file.GetChunkSize())};

  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_TRUE(ReadAndCheck(file, chunk / 2));
  ASSERT_TRUE(ReadAndCheck(file, chunk * 3 / 2));
  ASSERT_TRUE(ReadAndCheck(file, 100));
  ASSERT_TRUE(ReadAndCheck(file, chunk * 4));

  ASSERT_EQ(1000, file.Seek(1000, SEEK_SET));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_EQ(static_cast<int64_t>(FILE_SIZE - 10), file.Seek(FILE_SIZE - 10, SEEK_SET));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_EQ(static_cast<int64_t>(FILE_SIZE / 2), file.Seek(FILE_SIZE / 2, SEEK_SET));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_EQ(static_cast<int64_t>(FILE_SIZE / 2 + 2 * chunk + 1), file.Seek(1, SEEK_CUR));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
}

// The settings dialog doesn't offer 0, but JSON-RPC and guisettings.xml can set it
TEST_F(TestNfsRead, AChunkSizeOfZeroIsReadWithoutReadAhead)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int chunkSize{settings->GetInt("nfs.chunksize")};
  gNfsConnection.Deinit(); // a context reads the setting when it is mounted
  ASSERT_TRUE(settings->SetInt("nfs.chunksize", 0));
  CNFSFileUnderTest file;
  const bool opened{file.Open(CURL(url))};
  ASSERT_TRUE(settings->SetInt("nfs.chunksize", chunkSize));
  ASSERT_TRUE(opened);

  ASSERT_EQ(0, file.GetChunkSize());
  ASSERT_TRUE(ReadAndCheck(file, 65536));
  ASSERT_TRUE(ReadAndCheck(file, 65536));
  EXPECT_EQ(0, file.InFlight());
}

// A file still being written, as a recording, is read past the size it had when it was opened
TEST_F(TestNfsRead, ReadsGoOnPastTheSizeTheFileWasOpenedWith)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  CNFSFileUnderTest file;
  ASSERT_TRUE(file.Open(CURL(url)));
  const size_t chunk{static_cast<size_t>(file.GetChunkSize())};
  ASSERT_TRUE(ReadAndCheck(file, chunk));

  const uint64_t grown{FILE_SIZE + 2 * chunk};
  const std::vector<char> added{Bytes(FILE_SIZE, grown)};
  XFILE::CFile writer;
  ASSERT_TRUE(writer.OpenForWrite(URIUtils::AddFileToFolder(m_write, "file.bin"), false));
  ASSERT_EQ(static_cast<int64_t>(FILE_SIZE), writer.Seek(0, SEEK_END));
  ASSERT_EQ(static_cast<ssize_t>(added.size()), writer.Write(added.data(), added.size()));
  writer.Close();

  std::vector<char> data(chunk);
  uint64_t offset{static_cast<uint64_t>(file.GetPosition())};
  while (offset < grown)
  {
    const ssize_t read{file.Read(data.data(), chunk)};
    ASSERT_GT(read, 0) << "at " << offset;
    for (ssize_t i = 0; i < read; ++i)
      ASSERT_EQ(ByteAt(offset + i), data[i]) << "at " << offset + i;
    offset += read;
  }
  EXPECT_EQ(0, file.Read(data.data(), chunk));
}

// The connection's chunk size is 0 after that
TEST_F(TestNfsRead, ReadsGoOnAfterAnotherServerCouldntBeMounted)
{
  const std::string url{WriteFile("file.bin", FILE_SIZE)};
  ASSERT_FALSE(url.empty());
  CNFSFileUnderTest file;
  ASSERT_TRUE(file.Open(CURL(url)));
  const size_t chunk{static_cast<size_t>(file.GetChunkSize())};
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_TRUE(ReadAndCheck(file, chunk));
  ASSERT_GT(file.InFlight(), 0);

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int version{settings->GetInt("nfs.version")};
  ASSERT_TRUE(settings->SetInt("nfs.version", 4)); // is mounted without asking for its exports
  const bool exists{XFILE::CFile::Exists("nfs://127.0.0.3/folder/file")};
  ASSERT_TRUE(settings->SetInt("nfs.version", version));
  ASSERT_FALSE(exists);
  if (gNfsConnection.GetMaxReadChunkSize() != 0)
    GTEST_SKIP() << "there is an NFS server on 127.0.0.3";

  std::vector<char> data(chunk);
  for (uint64_t offset = 2 * chunk; offset < FILE_SIZE;)
  {
    const ssize_t read{file.Read(data.data(), chunk)};
    ASSERT_GT(read, 0) << "at " << offset;
    for (ssize_t i = 0; i < read; ++i)
      ASSERT_EQ(ByteAt(offset + i), data[i]) << "at " << offset + i;
    offset += read;
  }
}
