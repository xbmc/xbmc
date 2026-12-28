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
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <errno.h>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <nfsc/libnfs.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "PlatformDefs.h"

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
  CNfsContextLease Checkout(const std::string& key = KEY,
                            unsigned int maxContexts = MAX_CONTEXTS,
                            CNfsContextPool::TimePoint now = std::chrono::steady_clock::now())
  {
    return m_pool.Checkout(
        key, maxContexts,
        [this, &key]
        {
          m_created++;
          return std::make_shared<CNfsContext>(key, "server", "/export", nullptr);
        },
        now);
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

// As on a dead connection, which calls go on failing on
TEST_F(TestNfsContextPool, ContextInConstantUseIsReplacedWithoutReads)
{
  const auto now = std::chrono::steady_clock::now();
  for (auto elapsed = 0s; elapsed <= 50s; elapsed += 10s)
    Checkout(KEY, MAX_CONTEXTS, now + elapsed);
  EXPECT_EQ(1u, m_created);

  Checkout(KEY, MAX_CONTEXTS, now + 70s);
  EXPECT_EQ(2u, m_created);
}

// As when the file cache or the keep alive goes on trying to read on a lost connection
TEST_F(TestNfsContextPool, OnlyReadsThatSucceedKeepAContext)
{
  const auto now = std::chrono::steady_clock::now();
  CNfsContextLease file = Checkout(KEY, 1, now);
  file->resetKeepAlive(nullptr, now + 50s, now + 50s);
  file->resetKeepAlive(nullptr, now + 40s, now + 90s); // read ahead before a pause
  file->resetKeepAlive(nullptr, {}, now + 100s); // failed
  file.Reset();

  Checkout(KEY, 1, now + 105s);
  EXPECT_EQ(1u, m_created);
  Checkout(KEY, 1, now + 115s);
  EXPECT_EQ(2u, m_created);
}

TEST_F(TestNfsContextPool, AKeepAliveComesSoonerAfterOneThatFailed)
{
  const auto now = std::chrono::steady_clock::now();
  const CNfsContextLease file = Checkout(KEY, 1, now);
  file->resetKeepAlive(nullptr, now, now);
  EXPECT_TRUE(m_pool.GetKeepAlivesDue(now + 40s).empty());
  file->resetKeepAlive(nullptr, {}, now + 50s);
  EXPECT_EQ(1u, m_pool.GetKeepAlivesDue(now + 70s).size());
}

TEST_F(TestNfsContextPool, StaleContextWithUsersIsKept)
{
  const auto now = std::chrono::steady_clock::now();
  const CNfsContextLease file = Checkout(KEY, 1, now);
  const CNfsContextLease lease = Checkout(KEY, 1, now + 70s);
  EXPECT_EQ(&*file, &*lease);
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

// The server, on libnfs's fixed port, lets NFSv4.0 clients mount, but knows none of them in later
// calls, as after a restart.
TEST(TestNfsRestart, AnOpenGetsANewContextOnceTheServerHasLostTheClients)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int version{settings->GetInt("nfs.version")};
  const SOCKET listener{socket(AF_INET, SOCK_STREAM, 0)};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
  address.sin_port = htons(2049);
  if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
      listen(listener, 8) != 0)
  {
    closesocket(listener);
    GTEST_SKIP() << "127.0.0.2:2049 isn't available";
  }

  ASSERT_TRUE(settings->SetInt("nfs.version", 4));

  std::atomic<int> mounts{0};
  const auto serve = [&](SOCKET client)
  {
    uint32_t marker{};
    while (recv(client, reinterpret_cast<char*>(&marker), sizeof(marker), MSG_WAITALL) ==
           sizeof(marker))
    {
      std::vector<uint32_t> call((ntohl(marker) & 0x7fffffff) / 4);
      const int size{static_cast<int>(call.size() * 4)};
      if (recv(client, reinterpret_cast<char*>(call.data()), size, MSG_WAITALL) != size)
        break;
      for (uint32_t& word : call)
        word = ntohl(word);

      std::vector<uint32_t> reply{0, call[0], 1, 0, 0, 0, 0};
      if (call[5] != 0) // libnfs starts with a NULL call, which has no results
      {
        // the operations are after the credential, the verifier, the tag and the minor version
        size_t pos{6};
        pos += 2 + call[pos + 1] / 4;
        pos += 2 + call[pos + 1] / 4;
        pos += 2 + call[pos] / 4;
        const uint32_t count{call[pos]};
        const uint32_t first{call[pos + 1]};

        // the operation that libnfs needs the result of, NFS4_OK and the fields after it
        std::vector<uint32_t> result;
        if (first == 35) // SETCLIENTID
        {
          result = {35, 0, 0, 1, 0, 1};
          ++mounts;
        }
        else if (first == 36) // SETCLIENTID_CONFIRM
        {
          result = {36, 0};
        }
        else if (first == 24) // PUTROOTFH, for a GETFH
        {
          result = {10, 0, 4, 1};
        }
        else if (count == 2) // PUTFH and GETATTR
        {
          // the read and write limits, and since libnfs 8.1 the lease time
          const uint32_t attributes{call.back()};
          if (attributes & (1 << 10))
            result = {9, 0, 1, attributes, 20, 90, 0, 32768, 0, 32768};
          else
            result = {9, 0, 1, attributes, 16, 0, 32768, 0, 32768};
        }

        if (result.empty())
          reply.insert(reply.end(), {10022, 0, 0}); // NFS4ERR_STALE_CLIENTID
        else
        {
          reply.insert(reply.end(), {0, 0, 1});
          reply.insert(reply.end(), result.begin(), result.end());
        }
      }
      reply[0] = 0x80000000 | static_cast<uint32_t>((reply.size() - 1) * 4);
      for (uint32_t& word : reply)
        word = htonl(word);
      send(client, reinterpret_cast<const char*>(reply.data()), static_cast<int>(reply.size() * 4),
           0);
    }
    closesocket(client);
  };

  std::atomic<bool> stop{false};
  std::thread server(
      [&]
      {
        std::vector<std::thread> connections;
        while (!stop)
        {
          fd_set readable;
          FD_ZERO(&readable);
          FD_SET(listener, &readable);
          timeval wait{0, 50000};
          if (select(static_cast<int>(listener) + 1, &readable, nullptr, nullptr, &wait) == 1)
            connections.emplace_back(serve, accept(listener, nullptr, nullptr));
        }
        for (std::thread& connection : connections)
          connection.join();
      });

  CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());
  const CURL url("nfs://127.0.0.2/folder/file");
  for (const bool write : {false, true})
  {
    {
      std::string path;
      const CNfsContextLease first = gNfsConnection.GetContext(url, path);
      const CNfsContextLease second = gNfsConnection.GetContext(url, path);
      EXPECT_TRUE(first && second);
    }
    const int lost{mounts};
    XFILE::CNFSFile file;
    EXPECT_FALSE(write ? file.OpenForWrite(url, true) : file.Open(url));
    EXPECT_EQ(lost + 1, mounts); // not the other one in the pool, which is lost too
    gNfsConnection.Deinit();
  }

  stop = true;
  server.join();
  closesocket(listener);
  EXPECT_TRUE(settings->SetInt("nfs.version", version));
  CServiceBroker::UnregisterDNSNameCache();
}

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
  int GetTimeout() { return nfs_get_timeout(m_context->GetNfsContext()); }
  void SetTimeout(int milliseconds) { nfs_set_timeout(m_context->GetNfsContext(), milliseconds); }
};
} // namespace

//! Files written and read as in TestNfsListing
class TestNfsRead : public TestNfsListing
{
protected:
  void TearDown() override
  {
    TestNfsListing::TearDown();
    // the next test gets a context without this one's timeout, or the calls that timed out, which
    // libnfs before 6.0 goes on counting
    gNfsConnection.Deinit();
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
