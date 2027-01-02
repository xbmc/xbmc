/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "interfaces/AnnouncementManager.h"
#include "network/Network.h"
#include "network/TCPServer.h"
#include "threads/Event.h"
#include "utils/Variant.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>

using namespace JSONRPC;
using namespace std::chrono_literals;

namespace
{
// A peer that stopped reading may still take a few bytes, and each send that
// makes progress waits a full send timeout of CTCPServer. Here the peer holds up
// the others for about three timeouts, 15 seconds.
constexpr auto dispatchTimeout = 45s;

// Queue entries are dispatched one at a time, so the callback for one entry
// shows that every callback for the entries before it has finished
class CDispatchProgress : public ANNOUNCEMENT::IAnnouncer
{
public:
  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override
  {
    if (message == "flood")
      m_flood.Set();
    else if (message == "barrier")
      m_barrier.Set();
  }

  CEvent m_flood;
  CEvent m_barrier;
};

// Reads everything a client receives on its own thread and remembers the tail
class CDrainer
{
public:
  explicit CDrainer(SOCKET client) : m_client(client), m_thread([this] { Run(); }) {}

  ~CDrainer()
  {
    m_stop = true;
    m_thread.join();
  }

  bool WaitFor(const std::string& text, std::chrono::milliseconds timeout)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
      {
        std::unique_lock lock(m_mutex);
        if (m_received.find(text) != std::string::npos)
        {
          m_received.clear();
          return true;
        }
      }
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }

private:
  void Run()
  {
    char buffer[65536];
    while (!m_stop)
    {
      fd_set readable;
      FD_ZERO(&readable);
      FD_SET(m_client, &readable);
      timeval wait{0, 100000};
      if (select(static_cast<int>(m_client) + 1, &readable, nullptr, nullptr, &wait) <= 0)
        continue;
      const int length = recv(m_client, buffer, sizeof(buffer), 0);
      if (length <= 0)
        return;
      std::unique_lock lock(m_mutex);
      m_received.append(buffer, length);
      // A marker split across two reads is still found
      if (m_received.size() > 2 * sizeof(buffer))
        m_received.erase(0, m_received.size() - sizeof(buffer));
    }
  }

  SOCKET m_client;
  std::atomic<bool> m_stop{false};
  std::mutex m_mutex;
  std::string m_received;
  std::thread m_thread;
};

class TestTCPServer : public testing::Test
{
protected:
  void SetUp() override
  {
#if defined(TARGET_WINDOWS)
    WSADATA wsaData;
    ASSERT_EQ(0, WSAStartup(MAKEWORD(2, 2), &wsaData));
    m_wsaStarted = true;
#else
    // Kodi runs with SIGPIPE ignored, so a send to a closed peer fails with EPIPE.
    // The test process must do the same, or such a send ends it.
    m_previousSigpipe = std::signal(SIGPIPE, SIG_IGN);
#endif
    // The test environment has no announcement manager, and the server announces through one
    m_previousManager = CServiceBroker::GetAnnouncementManager();
    m_manager = std::make_shared<ANNOUNCEMENT::CAnnouncementManager>();
    CServiceBroker::RegisterAnnouncementManager(m_manager);
    m_manager->Start();
  }

  void TearDown() override
  {
    m_drainers.clear();
    for (SOCKET client : m_clients)
      closesocket(client);
    // TearDown also runs when SetUp failed, and only a finished SetUp starts these
    if (m_manager)
    {
      CTCPServer::StopServer(true);
      m_manager->Deinitialize();
      CServiceBroker::UnregisterAnnouncementManager();
      if (m_previousManager)
        CServiceBroker::RegisterAnnouncementManager(m_previousManager);
    }
#if defined(TARGET_WINDOWS)
    if (m_wsaStarted)
      WSACleanup();
#else
    std::signal(SIGPIPE, m_previousSigpipe);
#endif
  }

  // Another process may take the free port before the server binds it, so this retries
  bool StartServer()
  {
    for (int attempt = 0; attempt < 5; ++attempt)
    {
      SOCKET probe = socket(AF_INET, SOCK_STREAM, 0);
      sockaddr_in address{};
      address.sin_family = AF_INET;
      address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      socklen_t length = sizeof(address);
      const bool bound = bind(probe, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                         getsockname(probe, reinterpret_cast<sockaddr*>(&address), &length) == 0;
      closesocket(probe);
      if (!bound)
        continue;
      m_port = ntohs(address.sin_port);
      if (CTCPServer::StartServer(m_port, false))
        return true;
    }
    return false;
  }

  SOCKET Connect(int receiveBuffer = 0)
  {
    SOCKET client = socket(AF_INET, SOCK_STREAM, 0);
    if (client == INVALID_SOCKET)
      return client;
    m_clients.push_back(client);
    if (receiveBuffer > 0)
      setsockopt(client, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&receiveBuffer),
                 sizeof(receiveBuffer));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(m_port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
      return INVALID_SOCKET;
    return client;
  }

  CDrainer& Drain(SOCKET client)
  {
    return *m_drainers.emplace_back(std::make_unique<CDrainer>(client));
  }

  // Announcements reach a client only after the server has accepted it
  bool WaitUntilAccepted(CDrainer& client)
  {
    for (int attempt = 0; attempt < 50; ++attempt)
    {
      m_manager->Announce(ANNOUNCEMENT::Other, "test", "accepted", CVariant{});
      if (client.WaitFor("accepted", 100ms))
        return true;
    }
    return false;
  }

  // Reads what the server still delivers, so true means the server closed the
  // connection. A reset counts as closed as well.
  static bool WaitUntilClosedByServer(SOCKET client, std::chrono::milliseconds timeout)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    char buffer[65536];
    while (std::chrono::steady_clock::now() < deadline)
    {
      fd_set readable;
      FD_ZERO(&readable);
      FD_SET(client, &readable);
      timeval wait{0, 100000};
      if (select(static_cast<int>(client) + 1, &readable, nullptr, nullptr, &wait) <= 0)
        continue;
      if (recv(client, buffer, sizeof(buffer), 0) <= 0)
        return true;
    }
    return false;
  }

  // A member, so it outlives the manager thread that TearDown stops, also when an
  // assertion ends the test early
  CDispatchProgress m_progress;
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_manager;
  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_previousManager;
  std::vector<std::unique_ptr<CDrainer>> m_drainers;
  std::vector<SOCKET> m_clients;
  int m_port{0};
#if defined(TARGET_WINDOWS)
  bool m_wsaStarted{false};
#else
  void (*m_previousSigpipe)(int){SIG_DFL};
#endif
};
} // namespace

TEST_F(TestTCPServer, APeerThatStopsReadingIsDropped)
{
  ASSERT_TRUE(StartServer());
  m_manager->AddAnnouncer(&m_progress, ANNOUNCEMENT::Other);

  const SOCKET stalled = Connect(4096);
  ASSERT_NE(INVALID_SOCKET, stalled);
  {
    // Read until accepted, then never again
    CDrainer stalledReader(stalled);
    ASSERT_TRUE(WaitUntilAccepted(stalledReader));
  }

  const SOCKET listener = Connect();
  ASSERT_NE(INVALID_SOCKET, listener);
  CDrainer& listenerReader = Drain(listener);
  ASSERT_TRUE(WaitUntilAccepted(listenerReader));

  // Far more than the socket buffers hold
  const CVariant data(std::string(60000, 'x'));
  bool floodDispatched = true;
  for (int i = 0; i < 400 && floodDispatched; ++i)
  {
    m_manager->Announce(ANNOUNCEMENT::Other, "test", "flood", data);
    floodDispatched = m_progress.m_flood.Wait(dispatchTimeout);
  }
  m_manager->Announce(ANNOUNCEMENT::Other, "test", "barrier", CVariant{});
  const bool barrierDispatched = m_progress.m_barrier.Wait(dispatchTimeout);

  m_manager->Announce(ANNOUNCEMENT::Other, "test", "after the flood", CVariant{});
  const bool delivered = listenerReader.WaitFor("after the flood", 5s);

  const SOCKET late = Connect();
  const bool lateServed = late != INVALID_SOCKET && WaitUntilAccepted(Drain(late));

  // Before StopServer, which closes every connection. Process removes a failed
  // client at least once a second.
  const bool stalledClosed = WaitUntilClosedByServer(stalled, 10s);

  std::promise<void> stopped;
  auto done = stopped.get_future();
  std::thread stopper(
      [&stopped]
      {
        CTCPServer::StopServer(true);
        stopped.set_value();
      });
  const bool stoppedInTime = done.wait_for(5s) == std::future_status::ready;

  // Closing the stalled peer fails a send blocked on it, so a hang ends here
  // rather than in TearDown
  m_drainers.clear();
  for (SOCKET client : m_clients)
    closesocket(client);
  m_clients.clear();
  stopper.join();

  EXPECT_TRUE(floodDispatched) << "a peer that stopped reading held up announcement dispatch";
  EXPECT_TRUE(barrierDispatched) << "flood announcements did not finish dispatching";
  EXPECT_TRUE(delivered) << "a peer that stopped reading held up an announcement to another";
  EXPECT_TRUE(lateServed) << "a peer that stopped reading kept the server from serving others";
  EXPECT_TRUE(stalledClosed) << "the server did not close the connection of a peer that stopped "
                                "reading";
  EXPECT_TRUE(stoppedInTime) << "StopServer waited on a peer that stopped reading";
}
