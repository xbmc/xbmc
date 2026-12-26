/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/IDirectory.h"
#include "filesystem/NFSFile.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <errno.h>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <nfsc/libnfs.h>

#ifndef TARGET_WINDOWS
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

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
constexpr unsigned int MAX_CONTEXTS = 4;
constexpr auto KEY = "server/export";

class TestNfsContextPool : public Test
{
protected:
  CNfsContextLease Checkout(const std::string& key = KEY, unsigned int maxContexts = MAX_CONTEXTS)
  {
    return m_pool.Checkout(key, maxContexts,
                           [this, &key]
                           {
                             m_created++;
                             return std::make_shared<CNfsContext>(key, "server", "/export",
                                                                  nullptr);
                           });
  }

  // Checks out a context on each of count threads at once, and holds them all.
  std::vector<CNfsContextLease> CheckoutConcurrently(unsigned int count)
  {
    std::vector<CNfsContextLease> leases(count);
    std::vector<std::thread> threads;
    for (unsigned int i = 0; i < count; ++i)
      threads.emplace_back([this, &leases, i] { leases[i] = Checkout(); });
    for (auto& thread : threads)
      thread.join();
    return leases;
  }

  static std::map<CNfsContext*, unsigned int> CountUsers(
      const std::vector<CNfsContextLease>& leases)
  {
    std::map<CNfsContext*, unsigned int> users;
    for (const auto& lease : leases)
      users[&*lease]++;
    return users;
  }

  CNfsContextPool m_pool;
  std::atomic<unsigned int> m_created{0};
};
} // namespace

TEST_F(TestNfsContextPool, ReusesContextWithoutUsers)
{
  CNfsContext* first = nullptr;
  {
    const CNfsContextLease lease = Checkout();
    first = &*lease;
  }
  const CNfsContextLease lease = Checkout();
  EXPECT_EQ(first, &*lease);
  EXPECT_EQ(1u, m_created);
}

TEST_F(TestNfsContextPool, ConcurrentCheckoutsTakeDistinctContexts)
{
  for (int round = 0; round < 100; ++round)
  {
    const auto leases = CheckoutConcurrently(MAX_CONTEXTS);
    EXPECT_EQ(MAX_CONTEXTS, CountUsers(leases).size());
  }
  EXPECT_EQ(MAX_CONTEXTS, m_created);
}

TEST_F(TestNfsContextPool, SaturatedPoolSharesContextsEvenly)
{
  const auto leases = CheckoutConcurrently(MAX_CONTEXTS * 3);
  const auto users = CountUsers(leases);
  EXPECT_EQ(MAX_CONTEXTS, users.size());
  for (const auto& [context, count] : users)
    EXPECT_EQ(3u, count);
  EXPECT_EQ(MAX_CONTEXTS, m_created);
}

TEST_F(TestNfsContextPool, ExportsHaveSeparateContexts)
{
  const CNfsContextLease first = Checkout("server/one", 1);
  const CNfsContextLease second = Checkout("server/two", 1);
  EXPECT_NE(&*first, &*second);
  EXPECT_EQ(2u, m_created);
}

TEST_F(TestNfsContextPool, RetiredContextIsNotHandedOut)
{
  std::vector<CNfsContextLease> leases;
  for (unsigned int i = 0; i < MAX_CONTEXTS; ++i)
    leases.push_back(Checkout());

  // held throughout, as by a file still open on it
  const CNfsContextLease retired = std::move(leases.front());
  m_pool.Retire(*retired);
  leases.clear();

  for (unsigned int i = 0; i < MAX_CONTEXTS * 2; ++i)
    leases.push_back(Checkout());
  const auto users = CountUsers(leases);
  EXPECT_EQ(MAX_CONTEXTS, users.size());
  EXPECT_FALSE(users.contains(&*retired));
  EXPECT_EQ(MAX_CONTEXTS + 1, m_created);
}

TEST_F(TestNfsContextPool, RetiringAnExportSparesItsLaterContexts)
{
  const CNfsContextLease retired = Checkout();
  Checkout().Reset(); // another one, without users
  m_pool.RetireExport(*retired);

  CNfsContextLease later = Checkout();
  EXPECT_NE(&*retired, &*later);
  EXPECT_EQ(3u, m_created);

  // as by another user of the retired context
  m_pool.RetireExport(*retired);
  const CNfsContext* const laterContext = &*later;
  later.Reset();
  EXPECT_EQ(laterContext, &*Checkout());
  EXPECT_EQ(3u, m_created);
}

TEST_F(TestNfsContextPool, FailedCreationTakesNoPlace)
{
  const CNfsContextLease failed =
      m_pool.Checkout(KEY, 1, [] { return std::shared_ptr<CNfsContext>(); });
  EXPECT_FALSE(failed);

  const CNfsContextLease lease = Checkout(KEY, 1);
  EXPECT_TRUE(lease);
  EXPECT_EQ(1u, m_created);
}

TEST_F(TestNfsContextPool, ExtraContextsCloseBeforeTheFirst)
{
  CNfsContextLease first = Checkout();
  CNfsContextLease extra = Checkout();
  CNfsContext* const firstContext = &*first;
  CNfsContext* const extraContext = &*extra;
  first.Reset();
  extra.Reset();

  const auto now = std::chrono::steady_clock::now();
  const auto idle = m_pool.TakeUnused(now + 45s, false);
  ASSERT_EQ(1u, idle.size());
  EXPECT_EQ(extraContext, idle.front().get());

  const auto expired = m_pool.TakeUnused(now + 61s, false);
  ASSERT_EQ(1u, expired.size());
  EXPECT_EQ(firstContext, expired.front().get());
}

TEST_F(TestNfsContextPool, TakingAllUnusedLeavesContextsInUse)
{
  CNfsContextLease inUse = Checkout();
  CNfsContext* const usedContext = &*inUse;
  CNfsContext* unusedContext = nullptr;
  {
    const CNfsContextLease lease = Checkout();
    unusedContext = &*lease;
  }

  const auto now = std::chrono::steady_clock::now();
  const auto unused = m_pool.TakeUnused(now, true);
  ASSERT_EQ(1u, unused.size());
  EXPECT_EQ(unusedContext, unused.front().get());

  inUse.Reset();
  const auto released = m_pool.TakeUnused(now, true);
  ASSERT_EQ(1u, released.size());
  EXPECT_EQ(usedContext, released.front().get());
}

TEST_F(TestNfsContextPool, RetiredContextIsDestroyedWithItsLastLease)
{
  std::weak_ptr<CNfsContext> created;
  const auto create = [&created]
  {
    auto context = std::make_shared<CNfsContext>(KEY, "server", "/export", nullptr);
    created = context;
    return context;
  };

  CNfsContextLease first = m_pool.Checkout(KEY, 1, create);
  CNfsContextLease second = m_pool.Checkout(KEY, 1, create);
  m_pool.Retire(*first);

  first.Reset();
  EXPECT_FALSE(created.expired());
  second.Reset();
  EXPECT_TRUE(created.expired());
}

#if defined(LIBNFS_FEATURE_NFS4_2) && !defined(TARGET_WINDOWS)
class TestNfsMount : public Test
{
protected:
  // NFSv4 errors, by their numbers in RFC 7530
  static constexpr uint32_t ACCESS_DENIED{13};
  static constexpr uint32_t MINOR_VERS_MISMATCH{10021};

  // Mounts from a server that answers every NFSv4 call with error, on libnfs's fixed port, and gives
  // the minor versions that it was called with
  void Mount(uint32_t error, std::vector<uint32_t>& minorVersions);
};

void TestNfsMount::Mount(uint32_t error, std::vector<uint32_t>& minorVersions)
{
  struct nfs_context* const context{nfs_init_context()};
  ASSERT_NE(nullptr, context);
  const bool supported{nfs_set_version(context, NFS_V4_2) == 0};
  nfs_destroy_context(context);
  if (!supported)
    GTEST_SKIP() << "libnfs was built without NFSv4.2";

  const int listener{socket(AF_INET, SOCK_STREAM, 0)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
  address.sin_port = htons(2049);
  if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(listener, 2) != 0)
  {
    close(listener);
    GTEST_SKIP() << "127.0.0.2:2049 isn't available";
  }

  std::atomic<bool> stop{false};
  std::thread server(
      [&]
      {
        while (!stop)
        {
          fd_set readable;
          FD_ZERO(&readable);
          FD_SET(listener, &readable);
          timeval wait{0, 50000};
          if (select(listener + 1, &readable, nullptr, nullptr, &wait) != 1)
            continue;

          const int client{accept(listener, nullptr, nullptr)};
          uint32_t marker{};
          while (recv(client, &marker, sizeof(marker), MSG_WAITALL) == sizeof(marker))
          {
            const size_t bytes{ntohl(marker) & 0x7fffffff};
            std::vector<uint32_t> call(bytes / 4);
            if (recv(client, call.data(), bytes, MSG_WAITALL) != static_cast<ssize_t>(bytes))
              break;
            // Accepts the NULL call libnfs starts with. The answer to a COMPOUND goes on with
            // the error, an empty tag and no results.
            const bool compound{call[5] != 0};
            const uint32_t size{compound ? 36U : 24U};
            const uint32_t reply[]{
                htonl(0x80000000 | size), call[0], htonl(1), 0, 0, 0, 0, htonl(error), 0, 0};
            if (compound)
            {
              // the minor version is after the credential, the verifier and the tag
              size_t pos{6};
              pos += 2 + ntohl(call[pos + 1]) / 4;
              pos += 2 + ntohl(call[pos + 1]) / 4;
              pos += 1 + ntohl(call[pos]) / 4;
              minorVersions.push_back(ntohl(call[pos]));
            }
            send(client, reinterpret_cast<const char*>(reply), 4 + size, 0);
          }
          close(client);
        }
      });

  std::string path;
  EXPECT_FALSE(gNfsConnection.GetContext(CURL("nfs://127.0.0.2/"), path));
  stop = true;
  server.join();
  close(listener);
}

TEST_F(TestNfsMount, ARefusedMinorVersionIsFollowedByTheOther)
{
  std::vector<uint32_t> minorVersions;
  Mount(MINOR_VERS_MISMATCH, minorVersions);
  if (!IsSkipped())
    EXPECT_EQ((std::vector<uint32_t>{0, 2}), minorVersions);
}

TEST_F(TestNfsMount, AnotherErrorIsNot)
{
  std::vector<uint32_t> minorVersions;
  Mount(ACCESS_DENIED, minorVersions);
  if (!IsSkipped())
    EXPECT_EQ((std::vector<uint32_t>{0}), minorVersions);
}
#endif

/*!
 A folder on an NFS export, listed through NFS and written through another protocol that reaches the
 same folder, from KODI_TEST_NFS_ROOT and KODI_TEST_NFS_WRITE_ROOT, eg.
   KODI_TEST_NFS_ROOT=nfs://192.168.1.25/volume1/Media/KodiTest/
   KODI_TEST_NFS_WRITE_ROOT=smb://MediaMaster/Media/KodiTest/
 Each test works in a folder of its own below them, removed once it is done.
 */
class TestNfsListing : public Test
{
protected:
  void SetUp() override
  {
    const char* const nfs{std::getenv("KODI_TEST_NFS_ROOT")};
    const char* const write{std::getenv("KODI_TEST_NFS_WRITE_ROOT")};
    if (!nfs || !write)
      GTEST_SKIP() << "set KODI_TEST_NFS_ROOT and KODI_TEST_NFS_WRITE_ROOT to run against an NFS "
                      "export";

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

  //! The modified time a listing of the test's folder over NFS gives \p name, 0 where it gives none
  int64_t ListedTime(const std::string& name) const
  {
    CFileItemList items;
    if (!XFILE::CDirectory::GetDirectory(
            m_nfs, items, "", XFILE::DIR_FLAG_NO_FILE_DIRS | XFILE::DIR_FLAG_BYPASS_CACHE))
      return 0;
    for (const auto& item : items)
    {
      if (item->GetLabel() == name)
        return item->GetProperty(XFILE::DIR_PROPERTY_STAT_MTIME).asInteger(0);
    }
    return 0;
  }

  //! The test's folder through NFS, which is listed, and through the protocol that writes to it
  std::string m_nfs;
  std::string m_write;
};

// A file added to a subfolder moves the subfolder's time in its parent's next listing, though the
// parent's own time doesn't move. libnfs would give that listing from its cache, with the
// subfolder's old time, where its directory cache is on.
TEST_F(TestNfsListing, AListingGivesASubfoldersTimeAsTheServerHasItNow)
{
  ASSERT_TRUE(XFILE::CDirectory::Create(URIUtils::AddFileToFolder(m_write, "Folder/")));
  const int64_t before{ListedTime("Folder")};
  ASSERT_NE(0, before);

  // The time listed has a second's resolution
  std::this_thread::sleep_for(1100ms);
  XFILE::CFile file;
  ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(m_write, "Folder/added.txt"), true));
  file.Close();

  EXPECT_GT(ListedTime("Folder"), before);
}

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
  int InFlight() { return nfs_queue_length(m_context->GetNfsContext()); }
};
} // namespace

//! Files written and read as in TestNfsListing
class TestNfsRead : public TestNfsListing
{
protected:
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
