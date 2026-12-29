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
#include "dbwrappers/test/DatabaseTestUtils.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/IDirectory.h"
#include "filesystem/NFSDirectory.h"
#include "filesystem/NFSFile.h"
#include "filesystem/WaitForServer.h"
#include "music/MusicDatabase.h"
#include "music/jobs/MusicLibraryJob.h"
#include "network/DNSNameCache.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"
#include "video/VideoDatabase.h"
#include "video/jobs/VideoLibraryJob.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <errno.h>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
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

#ifndef TARGET_WINDOWS
#include <poll.h>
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
class TestNfsServer : public Test
{
protected:
  void SetUp() override
  {
    m_listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK + 1);
    address.sin_port = htons(2049);
    if (bind(m_listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(m_listener, 8) != 0)
      GTEST_SKIP() << "127.0.0.2:2049 isn't available";

    m_server = std::thread(&TestNfsServer::Run, this);
    CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>());
  }

  void TearDown() override
  {
    gNfsConnection.Deinit();
    m_stop = true;
    if (m_server.joinable())
      m_server.join();
    closesocket(m_listener);
    CServiceBroker::UnregisterDNSNameCache();
  }

  //! Mounts the server, with an NFS timeout of a second, and has it answer nothing for \p duration
  void MountAndGoSilent(std::chrono::seconds duration)
  {
    gNfsConnection.Deinit();
    m_silentUntil = std::chrono::steady_clock::time_point{};
    const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
    const uint32_t timeout{settings->m_nfsTimeout};
    settings->m_nfsTimeout = 1;
    std::string path;
    const bool mounted{gNfsConnection.GetContext(m_url, path)};
    settings->m_nfsTimeout = timeout;
    ASSERT_TRUE(mounted);
    m_silentUntil = std::chrono::steady_clock::now() + duration;
  }

  const CURL m_url{"nfs://127.0.0.2/folder/file"};
  std::atomic<int> m_connections{0};
  std::atomic<int> m_mounts{0};
  std::atomic<std::chrono::steady_clock::time_point> m_silentUntil{};

private:
  void Serve(SOCKET client)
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
          ++m_mounts;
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
      while (std::chrono::steady_clock::now() < m_silentUntil.load() && !m_stop)
        std::this_thread::sleep_for(50ms);
      send(client, reinterpret_cast<const char*>(reply.data()), static_cast<int>(reply.size() * 4),
           0);
    }
    closesocket(client);
  }

  void Run()
  {
    std::vector<std::thread> connections;
    while (!m_stop)
    {
      fd_set readable;
      FD_ZERO(&readable);
      FD_SET(m_listener, &readable);
      timeval wait{0, 50000};
      if (select(static_cast<int>(m_listener) + 1, &readable, nullptr, nullptr, &wait) == 1)
      {
        connections.emplace_back(&TestNfsServer::Serve, this, accept(m_listener, nullptr, nullptr));
        ++m_connections;
      }
    }
    for (std::thread& connection : connections)
      connection.join();
  }

  SOCKET m_listener{};
  std::atomic<bool> m_stop{false};
  std::thread m_server;
};

TEST_F(TestNfsServer, AnOpenGetsANewContextOnceTheServerHasLostTheClients)
{
  for (const bool write : {false, true})
  {
    {
      std::string path;
      const CNfsContextLease first = gNfsConnection.GetContext(m_url, path);
      const CNfsContextLease second = gNfsConnection.GetContext(m_url, path);
      EXPECT_TRUE(first && second);
    }
    const int lost{m_mounts};
    XFILE::CNFSFile file;
    EXPECT_FALSE(write ? file.OpenForWrite(m_url, true) : file.Open(m_url));
    EXPECT_EQ(lost + 1, m_mounts); // not the other one in the pool, which is lost too
    gNfsConnection.Deinit();
  }
}

// libnfs 6.0 and later can go on sending a call again until it is answered
TEST_F(TestNfsServer, ACallFailsAtTheTimeout)
{
  ASSERT_NO_FATAL_FAILURE(MountAndGoSilent(8s));
  nfs_stat_64 stat{};
  EXPECT_LT(gNfsConnection.stat(m_url, &stat), 0);
  EXPECT_LT(std::chrono::steady_clock::now(), m_silentUntil.load());

#ifdef LIBNFS_API_V2
  // the connection could be dead, so the next call gets a new one
  for (int wait = 0; wait < 40 && m_connections < 2; ++wait)
    std::this_thread::sleep_for(50ms);
  EXPECT_EQ(2, m_connections);
#endif
}

#ifdef LIBNFS_API_V2
TEST_F(TestNfsServer, ACallWaitsForTheServerWithACWaitForServer)
{
  const XFILE::CWaitForServer wait;
  XFILE::CNFSFile file;
  CFileItemList items;
  const std::function<void()> calls[]{
      [&] { file.Open(m_url); }, [&] { file.Exists(m_url); },
      [&] { XFILE::CDirectory::GetDirectory("nfs://127.0.0.2/folder/", items, "", 0); }};
  for (const auto& call : calls)
  {
    ASSERT_NO_FATAL_FAILURE(MountAndGoSilent(3s));
    call();
    EXPECT_GE(std::chrono::steady_clock::now(), m_silentUntil.load());
  }
}

TEST_F(TestNfsServer, LibraryJobsWaitForTheServer)
{
  struct CVideoJob : CVideoLibraryJob
  {
    explicit CVideoJob(const CURL& url) : m_url(url) {}
    bool Work(CVideoDatabase&) override { return XFILE::CFile::Exists(m_url); }
    CURL m_url;
  };
  struct CMusicJob : CMusicLibraryJob
  {
    explicit CMusicJob(const CURL& url) : m_url(url) {}
    bool Work(CMusicDatabase&) override { return XFILE::CFile::Exists(m_url); }
    CURL m_url;
  };
  CScopedTestDatabase<CVideoDatabase> video{&CAdvancedSettings::m_databaseVideo, "TestNfsVideo"};
  CScopedTestDatabase<CMusicDatabase> music{&CAdvancedSettings::m_databaseMusic, "TestNfsMusic"};
  CVideoJob videoJob{m_url};
  CMusicJob musicJob{m_url};
  for (CJob* job : std::initializer_list<CJob*>{&videoJob, &musicJob})
  {
    ASSERT_NO_FATAL_FAILURE(MountAndGoSilent(3s));
    job->DoWork();
    EXPECT_GE(std::chrono::steady_clock::now(), m_silentUntil.load());
  }
  EXPECT_FALSE(XFILE::CWaitForServer::IsActive());
}
#endif

#if defined(LIBNFS_FEATURE_NFS4_2) && !defined(TARGET_WINDOWS)
class TestNfsMount : public Test
{
protected:
  // NFSv4 errors, by their numbers in RFC 7530 and RFC 8881
  static constexpr uint32_t IO_ERROR{5};
  static constexpr uint32_t ACCESS_DENIED{13};
  static constexpr uint32_t DELAY{10008};
  static constexpr uint32_t MINOR_VERS_MISMATCH{10021};
  static constexpr uint32_t BAD_SESSION{10052};
  static constexpr uint32_t SEQ_MISORDERED{10063};
  static constexpr uint32_t RETRY_UNCACHED_REP{10068};
  static constexpr uint32_t OP_NOT_IN_SESSION{10071};

  void SetUp() override { CServiceBroker::RegisterDNSNameCache(std::make_shared<CDNSNameCache>()); }

  void TearDown() override { CServiceBroker::UnregisterDNSNameCache(); }

  // Runs use with a server on libnfs's fixed port that answers every NFSv4 call with error, and
  // gives the minor versions that it was called with. If mountable is set, mounts with that minor
  // version succeed and aren't in the list, and the others are refused. The first refusedSlots calls
  // get SEQ_MISORDERED instead of error.
  void Serve(uint32_t error,
             std::optional<uint32_t> mountable,
             const std::function<void()>& use,
             std::vector<uint32_t>& minorVersions,
             size_t refusedSlots = 0);

  void Mount(uint32_t error, std::vector<uint32_t>& minorVersions)
  {
    std::string path;
    Serve(
        error, {}, [&] { EXPECT_FALSE(gNfsConnection.GetContext(CURL("nfs://127.0.0.2/"), path)); },
        minorVersions);
  }

  std::atomic<std::chrono::steady_clock::time_point> m_silentUntil{};
};

void TestNfsMount::Serve(uint32_t error,
                         std::optional<uint32_t> mountable,
                         const std::function<void()>& use,
                         std::vector<uint32_t>& minorVersions,
                         size_t refusedSlots)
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
      listen(listener, 8) != 0)
  {
    close(listener);
    GTEST_SKIP() << "127.0.0.2:2049 isn't available";
  }

  // The results of a mount's calls, each as its operation, NFS4_OK and the fields after it
  const std::vector<uint32_t> getFh{10, 0, 4, 1};
  const std::vector<uint32_t> getAttr{9, 0, 1}; // completed for the attributes asked for
  const std::map<uint32_t, std::vector<std::vector<uint32_t>>> mounts{
      {0, {{35, 0, 0, 1, 0, 1}, {36, 0}, getFh, getAttr}},
      {2,
       {{42, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0},
        {43, 0, 0, 0, 0, 1, 1, 0, 0, 65536, 65536, 0, 16, 8, 0, 0, 65536, 65536, 0, 16, 8, 0},
        {58, 0},
        getFh,
        getAttr}}};

  std::atomic<bool> stop{false};
  std::thread server(
      [&]
      {
        std::vector<pollfd> sockets{{listener, POLLIN, 0}};
        std::vector<size_t> mountCalls{0}; // answered so far, by socket
        while (!stop)
        {
          if (poll(sockets.data(), sockets.size(), 50) <= 0)
            continue;
          if (sockets[0].revents)
          {
            sockets.push_back({accept(listener, nullptr, nullptr), POLLIN, 0});
            mountCalls.push_back(0);
          }
          for (size_t i = 1; i < sockets.size(); ++i)
          {
            if (!sockets[i].revents)
              continue;
            uint32_t marker{};
            std::vector<uint32_t> call;
            if (recv(sockets[i].fd, &marker, sizeof(marker), MSG_WAITALL) == sizeof(marker))
              call.resize((ntohl(marker) & 0x7fffffff) / 4);
            if (call.empty() || recv(sockets[i].fd, call.data(), call.size() * 4, MSG_WAITALL) !=
                                    static_cast<ssize_t>(call.size() * 4))
            {
              close(sockets[i].fd);
              sockets[i].fd = -1; // skipped by poll()
              continue;
            }
            // Accepts the NULL call libnfs starts with. The answer to a COMPOUND goes on with its
            // status, an empty tag and its results.
            std::vector<uint32_t> reply{0, ntohl(call[0]), 1, 0, 0, 0, 0};
            if (call[5] != 0)
            {
              // the minor version is after the credential, the verifier and the tag
              size_t pos{6};
              pos += 2 + ntohl(call[pos + 1]) / 4;
              pos += 2 + ntohl(call[pos + 1]) / 4;
              pos += 1 + ntohl(call[pos]) / 4;
              const uint32_t minorVersion{ntohl(call[pos])};
              if (minorVersion == mountable && mountCalls[i] < mounts.at(minorVersion).size())
              {
                std::vector<uint32_t> result{mounts.at(minorVersion)[mountCalls[i]++]};
                if (result == getAttr)
                {
                  // the read and write limits, and since libnfs 8.1 the lease time
                  const uint32_t attributes{ntohl(call.back())};
                  if (attributes & (1 << 10))
                    result.insert(result.end(), {attributes, 20, 90, 0, 32768, 0, 32768});
                  else
                    result.insert(result.end(), {attributes, 16, 0, 32768, 0, 32768});
                }
                reply.insert(reply.end(), {0, 0, 1});
                reply.insert(reply.end(), result.begin(), result.end());
              }
              else
              {
                uint32_t status{error};
                if (mountable && minorVersion != mountable)
                  status = MINOR_VERS_MISMATCH;
                else if (refusedSlots > 0)
                {
                  status = SEQ_MISORDERED;
                  --refusedSlots;
                }
                reply.insert(reply.end(), {status, 0, 0});
                minorVersions.push_back(minorVersion);
              }
            }
            reply[0] = 0x80000000 | static_cast<uint32_t>((reply.size() - 1) * 4);
            for (uint32_t& word : reply)
              word = htonl(word);
            std::this_thread::sleep_until(m_silentUntil.load());
            send(sockets[i].fd, reply.data(), reply.size() * 4, 0);
          }
        }
        for (const pollfd& entry : sockets)
          close(entry.fd);
      });

  use();
  gNfsConnection.Deinit();
  stop = true;
  server.join();
}

TEST_F(TestNfsMount, ARefusedMinorVersionIsFollowedByTheOther)
{
  std::vector<uint32_t> minorVersions;
  Mount(MINOR_VERS_MISMATCH, minorVersions);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0, 2}), minorVersions);
}

TEST_F(TestNfsMount, AnotherErrorIsNot)
{
  std::vector<uint32_t> minorVersions;
  Mount(ACCESS_DENIED, minorVersions);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0}), minorVersions);
}

TEST_F(TestNfsMount, ACallIsRepeatedOnlyIfItCanRunTwice)
{
  const CURL url("nfs://127.0.0.2/folder/file");
  const std::vector<std::pair<std::function<void()>, size_t>> calls{
      {[&] { XFILE::CNFSFile().Exists(url); }, 2},
      {[&] { XFILE::CNFSFile().OpenForWrite(url, false); }, 2},
      {[&] { XFILE::CNFSFile().OpenForWrite(url, true); }, 1},
      {[&] { XFILE::CNFSFile().Delete(url); }, 1},
      {[&] { XFILE::CNFSDirectory().Remove(url); }, 1},
      {[&] { XFILE::CNFSFile().Rename(url, CURL("nfs://127.0.0.2/folder/other")); }, 1}};
  for (const uint32_t error : {RETRY_UNCACHED_REP, DELAY})
  {
    for (size_t i = 0; i < calls.size(); ++i)
    {
      SCOPED_TRACE(testing::Message() << "error " << error << ", call " << i);
      std::vector<uint32_t> minorVersions;
      Serve(error, 2, calls[i].first, minorVersions);
      if (IsSkipped())
        return;
      std::vector<uint32_t> expected(1 + calls[i].second, 2);
      expected[0] = 0; // the first mount
      EXPECT_EQ(expected, minorVersions);
    }
  }
}

// a call that times out can cost the session
TEST_F(TestNfsMount, ACallWaitsForTheServerOverNFSv42)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const uint32_t timeout{settings->m_nfsTimeout};
  settings->m_nfsTimeout = 2;
  std::vector<uint32_t> minorVersions;
  const auto use = [this]
  {
    const CURL url("nfs://127.0.0.2/folder/file");
    std::string path;
    EXPECT_TRUE(gNfsConnection.GetContext(url, path));
    // libnfs looks once a second for calls that timed out, and connects again after two timeouts
    m_silentUntil = std::chrono::steady_clock::now() + 3300ms;
    XFILE::CNFSFile().Exists(url);
    EXPECT_GE(std::chrono::steady_clock::now(), m_silentUntil.load());
  };
  Serve(ACCESS_DENIED, 2, use, minorVersions);
  settings->m_nfsTimeout = timeout;
}

// as after an earlier call that never got to the server
TEST_F(TestNfsMount, ACallGoesPastRefusedSlots)
{
  const CURL url("nfs://127.0.0.2/folder/file");
  std::vector<uint32_t> minorVersions;
  Serve(ACCESS_DENIED, 2, [&] { XFILE::CNFSFile().Exists(url); }, minorVersions, 3);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0, 2, 2, 2, 2}), minorVersions);

  // a call that can't run twice hasn't run either, and goes on with a new context
  minorVersions.clear();
  Serve(ACCESS_DENIED, 2, [&] { XFILE::CNFSFile().Delete(url); }, minorVersions, 1);
  EXPECT_EQ((std::vector<uint32_t>{0, 2, 0, 2}), minorVersions);
}

TEST_F(TestNfsMount, ADelayedCreateIsTriedAgainOverNFSv40)
{
  std::vector<uint32_t> minorVersions;
  Serve(
      DELAY, 0, [] { XFILE::CNFSFile().OpenForWrite(CURL("nfs://127.0.0.2/folder/file"), true); },
      minorVersions);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0, 0}), minorVersions);
}

TEST_F(TestNfsMount, AnErrorsNameInThePathIsNotTheError)
{
  std::vector<uint32_t> minorVersions;
  Serve(
      IO_ERROR, 2, []
      { XFILE::CNFSFile().OpenForWrite(CURL("nfs://127.0.0.2/folder/NFS4ERR_DELAY/file"), false); },
      minorVersions);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0, 2, 0, 2}), minorVersions); // on a new context

  minorVersions.clear();
  Serve(
      IO_ERROR, 2, []
      { XFILE::CNFSFile().Delete(CURL("nfs://127.0.0.2/folder/NFS4ERR_OP_NOT_IN_SESSION/file")); },
      minorVersions);
  EXPECT_EQ((std::vector<uint32_t>{0, 2}), minorVersions); // not repeated
}

// libnfs gives the same result for a connection lost after the server ran the call
TEST_F(TestNfsMount, ADeleteThatMayHaveRunIsNotRepeated)
{
  std::vector<uint32_t> minorVersions;
  Serve(
      IO_ERROR, 0, [] { XFILE::CNFSFile().Delete(CURL("nfs://127.0.0.2/folder/file")); },
      minorVersions);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0}), minorVersions);
}

TEST_F(TestNfsMount, ALostSessionIsReplacedWithAllOfTheExport)
{
  const CURL url("nfs://127.0.0.2/folder/file");
  const auto use = [&]
  {
    std::string path;
    {
      const CNfsContextLease first = gNfsConnection.GetContext(url, path);
      const CNfsContextLease second = gNfsConnection.GetContext(url, path);
    }
    XFILE::CNFSFile().Exists(url);
  };
  for (const uint32_t error : {BAD_SESSION, OP_NOT_IN_SESSION})
  {
    SCOPED_TRACE(error);
    std::vector<uint32_t> minorVersions;
    Serve(error, 2, use, minorVersions);
    if (IsSkipped())
      return;
    // two mounts, the call, a new mount and the call again; each mount tries NFSv4.0 first
    EXPECT_EQ((std::vector<uint32_t>{0, 0, 2, 0, 2}), minorVersions);
  }
}

TEST_F(TestNfsMount, ANewContextFollowsWhenNFSv40IsTurnedOff)
{
  std::vector<uint32_t> minorVersions;
  Serve(
      MINOR_VERS_MISMATCH, 0, [] { XFILE::CNFSFile().Delete(CURL("nfs://127.0.0.2/folder/file")); },
      minorVersions);
  if (IsSkipped())
    return;
  EXPECT_EQ((std::vector<uint32_t>{0, 0}), minorVersions);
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

TEST_F(TestNfsListing, WritingOverAFileReplacesItsContent)
{
  if (!URIUtils::IsProtocol(m_write, "nfs"))
    GTEST_SKIP() << "KODI_TEST_NFS_WRITE_ROOT isn't NFS";

  const std::string url{URIUtils::AddFileToFolder(m_write, "file.txt")};
  for (const std::string content : {"the first content", "the second"})
  {
    XFILE::CFile file;
    ASSERT_TRUE(file.OpenForWrite(url, true));
    EXPECT_EQ(static_cast<ssize_t>(content.size()), file.Write(content.data(), content.size()));
    file.Close();

    std::vector<uint8_t> read;
    file.LoadFile(url, read);
    EXPECT_EQ(content, std::string(read.begin(), read.end()));
  }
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
  // no more than any server gives for a read
  ASSERT_TRUE(ReadAndCheck(file, 4096));
  ASSERT_TRUE(ReadAndCheck(file, 4096));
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
