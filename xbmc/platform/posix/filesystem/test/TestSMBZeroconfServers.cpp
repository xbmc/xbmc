/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/posix/filesystem/SMBZeroconfServers.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
using Servers = std::vector<SMBZeroconfServer>;

// The announced services, and the address each resolves to
struct Network
{
  Network(std::vector<SMBZeroconfService> services, std::vector<SMBZeroconfServer> resolvable)
    : announced(std::move(services)),
      addresses(std::move(resolvable))
  {
  }

  std::vector<SMBZeroconfService> announced;
  Servers addresses;
  std::function<void()> onFind;
  int finds = 0;
  std::map<std::string, int> resolves;

  int Resolves(const std::string& name) const
  {
    const auto it = resolves.find(name);
    return it == resolves.end() ? 0 : it->second;
  }

  CSMBZeroconfServers MakeServers(CSMBZeroconfServers::Runner run, int& changes)
  {
    return CSMBZeroconfServers(
        [this]
        {
          ++finds;
          std::vector<SMBZeroconfService> found = announced;
          if (const auto then = std::exchange(onFind, nullptr))
            then();
          return found;
        },
        [this](const SMBZeroconfService& service) -> std::optional<SMBZeroconfServer>
        {
          ++resolves[service.name];
          for (const auto& server : addresses)
            if (server.name == service.name)
              return server;
          return std::nullopt;
        },
        std::move(run), [&changes] { ++changes; });
  }
};

void RunNow(std::function<void()> work)
{
  work();
}

void RunQueued(std::vector<std::function<void()>>& queued)
{
  // The work is destroyed after it ran, like a job, which allows the next pass
  std::vector<std::function<void()>> work = std::move(queued);
  queued.clear();
  for (const auto& run : work)
    run();
}
} // unnamed namespace

TEST(TestSMBZeroconfServers, SkipsServerListedByWSDiscovery)
{
  // WS-Discovery listed smb://SERVER/, which is 192.0.2.10 on the default port
  std::set<SMBEndpoint> listed{{"192.0.2.10", SMB_DEFAULT_PORT}};
  EXPECT_TRUE(SelectNewSMBServers(listed, {{"server", "192.0.2.10", 445}}).empty());
  EXPECT_TRUE(SelectNewSMBServers(listed, {{"server", "192.0.2.10", 0}}).empty());
}

TEST(TestSMBZeroconfServers, KeepsSameNameAtOtherAddress)
{
  std::set<SMBEndpoint> listed{{"192.0.2.10", SMB_DEFAULT_PORT}};
  EXPECT_EQ((Servers{{"SERVER", "192.0.2.11", 445}}),
            SelectNewSMBServers(listed, {{"SERVER", "192.0.2.11", 445}}));
}

TEST(TestSMBZeroconfServers, SkipsServerListedByNameWithoutAddress)
{
  // WS-Discovery listed smb://diskstation/ from a host name in XAddrs, so it has no address
  std::set<SMBEndpoint> listed{{"diskstation", SMB_DEFAULT_PORT}};
  // In any order, another service at its address is the same server
  EXPECT_TRUE(
      SelectNewSMBServers(listed, {{"another", "192.0.2.10", 0}, {"DiskStation", "192.0.2.10", 0}})
          .empty());
  // Another port is another server
  EXPECT_EQ((Servers{{"DiskStation", "192.0.2.10", 1445}}),
            SelectNewSMBServers(listed, {{"DiskStation", "192.0.2.10", 1445}}));
}

TEST(TestSMBZeroconfServers, ListsHostByNameAndCachedAddress)
{
  // WS-Discovery listed smb://DiskStation/ from a host name in XAddrs, and opening it cached its
  // IPv6 address, while mDNS gives its IPv4 address
  std::set<SMBEndpoint> listed;
  AddListedHost(listed, "DiskStation", 1445, false, "2001:db8::10");
  EXPECT_EQ((std::set<SMBEndpoint>{{"diskstation", 1445}, {"2001:db8::10", 1445}}), listed);
  EXPECT_TRUE(SelectNewSMBServers(listed, {{"DiskStation", "192.0.2.10", 1445}}).empty());

  std::set<SMBEndpoint> notCached;
  AddListedHost(notCached, "DiskStation", SMB_DEFAULT_PORT, false, "");
  EXPECT_EQ((std::set<SMBEndpoint>{{"diskstation", SMB_DEFAULT_PORT}}), notCached);
}

TEST(TestSMBZeroconfServers, ListsComputerByAddressOnly)
{
  std::set<SMBEndpoint> listed;
  AddListedHost(listed, "NAS", 1445, true, "192.0.2.10");
  EXPECT_EQ((std::set<SMBEndpoint>{{"192.0.2.10", 1445}}), listed);
  // A server with the computer's name at another address can be another server
  EXPECT_EQ((Servers{{"NAS", "192.0.2.20", 1445}}),
            SelectNewSMBServers(listed, {{"NAS", "192.0.2.20", 1445}}));

  std::set<SMBEndpoint> noAddress;
  AddListedHost(noAddress, "NAS", SMB_DEFAULT_PORT, true, "");
  EXPECT_TRUE(noAddress.empty());
}

TEST(TestSMBZeroconfServers, KeepsEachPortOfAnAddress)
{
  const Servers announced{{"a", "192.0.2.10", 445}, {"b", "192.0.2.10", 1445}};

  std::set<SMBEndpoint> listed;
  EXPECT_EQ(announced, SelectNewSMBServers(listed, announced));

  std::set<SMBEndpoint> listedByWSDiscovery{{"192.0.2.10", SMB_DEFAULT_PORT}};
  EXPECT_EQ((Servers{{"b", "192.0.2.10", 1445}}),
            SelectNewSMBServers(listedByWSDiscovery, announced));
}

TEST(TestSMBZeroconfServers, SkipsDuplicateAnnouncements)
{
  std::set<SMBEndpoint> listed;
  EXPECT_EQ(
      (Servers{{"server", "192.0.2.10", 445}}),
      SelectNewSMBServers(listed, {{"server", "192.0.2.10", 0}, {"server-2", "192.0.2.10", 445}}));
  EXPECT_EQ((std::set<SMBEndpoint>{{"192.0.2.10", 445}}), listed);
}

TEST(TestSMBZeroconfServers, SkipsUnusableAddresses)
{
  std::set<SMBEndpoint> listed;
  EXPECT_TRUE(SelectNewSMBServers(listed, {{"empty", "", 445},
                                           {"link-local", "fe80::1", 445},
                                           {"upper case", "FE80::1", 445},
                                           {"end of range", "febf::1", 445},
                                           {"scoped", "fe80::1%wlan0", 445},
                                           {"scoped global", "2001:db8::1%2", 445}})
                  .empty());
  EXPECT_TRUE(listed.empty());

  EXPECT_EQ((Servers{{"global", "2001:db8::1", 445}, {"unique local", "fd00::1", 445}}),
            SelectNewSMBServers(
                listed, {{"global", "2001:db8::1", 445}, {"unique local", "fd00::1", 445}}));
}

TEST(TestSMBZeroconfServers, ListsAllWithoutWSDiscovery)
{
  std::set<SMBEndpoint> listed;
  const Servers announced{{"mac", "192.0.2.12", 445}, {"mint", "192.0.2.11", 445}};
  EXPECT_EQ(announced, SelectNewSMBServers(listed, announced));
}

TEST(TestSMBZeroconfServers, GetServersDoesNotWaitForResolving)
{
  Network network{{{"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  std::vector<std::function<void()>> queued;
  CSMBZeroconfServers servers = network.MakeServers(
      [&](std::function<void()> work) { queued.emplace_back(std::move(work)); }, changes);

  // Nothing resolved yet: the list gets what is known, a pass is queued
  EXPECT_TRUE(servers.GetServers().empty());
  EXPECT_EQ(0, network.Resolves("mint"));
  ASSERT_EQ(1U, queued.size());

  // One pass at a time
  EXPECT_TRUE(servers.GetServers().empty());
  EXPECT_EQ(1U, queued.size());

  RunQueued(queued);
  EXPECT_EQ(1, network.Resolves("mint"));
  EXPECT_EQ(1, changes);
  EXPECT_EQ((Servers{{"mint", "192.0.2.11", 445}}), servers.GetServers());
  EXPECT_EQ(1U, queued.size());
}

TEST(TestSMBZeroconfServers, ChangedOnlyWhenServersChange)
{
  Network network{{{"mint", "local"}, {"mac", "local"}},
                  {{"mint", "192.0.2.11", 445}, {"mac", "192.0.2.12", 445}}};
  int changes = 0;
  CSMBZeroconfServers servers = network.MakeServers(RunNow, changes);

  EXPECT_TRUE(servers.GetServers().empty());
  EXPECT_EQ(1, changes);
  const Servers sorted{{"mac", "192.0.2.12", 445}, {"mint", "192.0.2.11", 445}};
  EXPECT_EQ(sorted, servers.GetServers());
  EXPECT_EQ(1, changes);

  // The same services in another order
  network.announced = {{"mac", "local"}, {"mint", "local"}};
  EXPECT_EQ(sorted, servers.GetServers());
  EXPECT_EQ(1, changes);

  // A service is no longer announced
  network.announced = {{"mac", "local"}};
  EXPECT_EQ(sorted, servers.GetServers());
  EXPECT_EQ(2, changes);
  EXPECT_EQ((Servers{{"mac", "192.0.2.12", 445}}), servers.GetServers());
}

TEST(TestSMBZeroconfServers, ResolvesEachServiceOnce)
{
  // Duplicates, e.g. one per network interface
  Network network{{{"mint", "local"}, {"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  CSMBZeroconfServers servers = network.MakeServers(RunNow, changes);

  servers.GetServers();
  EXPECT_EQ(1, network.Resolves("mint"));

  // Kept while it is announced, even if it would no longer resolve
  network.addresses.clear();
  EXPECT_EQ((Servers{{"mint", "192.0.2.11", 445}}), servers.GetServers());
  EXPECT_EQ((Servers{{"mint", "192.0.2.11", 445}}), servers.GetServers());
  EXPECT_EQ(1, network.Resolves("mint"));
}

TEST(TestSMBZeroconfServers, ResolvesAgainWhenAnnouncedAgain)
{
  Network network{{{"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  CSMBZeroconfServers servers = network.MakeServers(RunNow, changes);
  servers.GetServers();

  network.announced.clear();
  servers.GetServers();
  EXPECT_TRUE(servers.GetServers().empty());

  // Back with a new address
  network.announced = {{"mint", "local"}};
  network.addresses = {{"mint", "192.0.2.21", 445}};
  servers.GetServers();
  EXPECT_EQ((Servers{{"mint", "192.0.2.21", 445}}), servers.GetServers());
  EXPECT_EQ(2, network.Resolves("mint"));
}

TEST(TestSMBZeroconfServers, RetriesFailedResolves)
{
  Network network{{{"mint", "local"}, {"nas", "local"}}, {{"nas", "192.0.2.13", 445}}};
  int changes = 0;
  CSMBZeroconfServers servers = network.MakeServers(RunNow, changes);

  servers.GetServers();
  EXPECT_EQ((Servers{{"nas", "192.0.2.13", 445}}), servers.GetServers());

  network.addresses.push_back({"mint", "192.0.2.11", 445});
  servers.GetServers();
  EXPECT_EQ((Servers{{"mint", "192.0.2.11", 445}, {"nas", "192.0.2.13", 445}}),
            servers.GetServers());
  EXPECT_EQ(3, network.Resolves("mint"));
  EXPECT_EQ(1, network.Resolves("nas"));
}

TEST(TestSMBZeroconfServers, RefreshStartsPass)
{
  Network network{{{"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  std::vector<std::function<void()>> queued;
  CSMBZeroconfServers servers = network.MakeServers(
      [&](std::function<void()> work) { queued.emplace_back(std::move(work)); }, changes);

  servers.Refresh();
  ASSERT_EQ(1U, queued.size());
  RunQueued(queued);
  EXPECT_EQ(1, changes);
  EXPECT_EQ((Servers{{"mint", "192.0.2.11", 445}}), servers.GetServers());
}

TEST(TestSMBZeroconfServers, RefreshDuringPassRunsAnotherPass)
{
  Network network{{}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  std::vector<std::function<void()>> queued;
  CSMBZeroconfServers servers = network.MakeServers(
      [&](std::function<void()> work) { queued.emplace_back(std::move(work)); }, changes);

  servers.GetServers();
  ASSERT_EQ(1U, queued.size());

  // The pass runs and finds nothing, the service is found meanwhile
  network.onFind = [&]
  {
    network.announced = {{"mint", "local"}};
    servers.Refresh();
    EXPECT_TRUE(queued.empty()); // no second pass at the same time
  };
  RunQueued(queued);
  EXPECT_EQ(2, network.finds);
  EXPECT_EQ(1, changes);
  EXPECT_EQ((Servers{{"mint", "192.0.2.11", 445}}), servers.GetServers());

  // Done, so the next call starts a pass
  EXPECT_EQ(1U, queued.size());
}

TEST(TestSMBZeroconfServers, FinishedJobDoesNotEndNextPass)
{
  Network network{{{"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  std::vector<std::function<void()>> queued;
  CSMBZeroconfServers servers = network.MakeServers(
      [&](std::function<void()> work) { queued.emplace_back(std::move(work)); }, changes);
  servers.GetServers();
  ASSERT_EQ(1U, queued.size());

  // A job is destroyed after it ran, which can be after the next pass started
  std::vector<std::function<void()>> first = std::move(queued);
  queued.clear();
  first.front()();
  servers.GetServers();
  ASSERT_EQ(1U, queued.size());
  first.clear();

  servers.GetServers();
  servers.Refresh();
  EXPECT_EQ(1U, queued.size());
}

TEST(TestSMBZeroconfServers, DroppedPassAllowsNextPass)
{
  Network network{{{"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  int runs = 0;
  CSMBZeroconfServers servers =
      network.MakeServers([&](std::function<void()>) { ++runs; }, changes);

  servers.GetServers();
  servers.Refresh();
  servers.GetServers();
  EXPECT_EQ(3, runs);
  EXPECT_EQ(0, network.finds);
}

TEST(TestSMBZeroconfServers, PassOutlivesServers)
{
  Network network{{{"mint", "local"}}, {{"mint", "192.0.2.11", 445}}};
  int changes = 0;
  std::vector<std::function<void()>> queued;
  {
    CSMBZeroconfServers servers = network.MakeServers(
        [&](std::function<void()> work) { queued.emplace_back(std::move(work)); }, changes);
    servers.GetServers();
  }

  RunQueued(queued);
  EXPECT_EQ(1, changes);
}
