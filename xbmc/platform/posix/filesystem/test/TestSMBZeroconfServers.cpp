/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/posix/filesystem/SMBZeroconfServers.h"

#include <functional>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace XFILE;

namespace
{
using Servers = std::vector<SMBZeroconfServer>;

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
  const Servers announced{{"mint", "192.0.2.11", 445}};
  int resolves = 0;
  int changes = 0;
  std::vector<std::function<void()>> queued;
  CSMBZeroconfServers servers(
      [&]
      {
        ++resolves;
        return announced;
      },
      [&](std::function<void()> work) { queued.emplace_back(std::move(work)); },
      [&] { ++changes; });

  // Nothing resolved yet: the list gets what is known, a pass is queued
  EXPECT_TRUE(servers.GetServers().empty());
  EXPECT_EQ(0, resolves);
  ASSERT_EQ(1U, queued.size());

  // One pass at a time
  EXPECT_TRUE(servers.GetServers().empty());
  EXPECT_EQ(1U, queued.size());

  RunQueued(queued);
  EXPECT_EQ(1, resolves);
  EXPECT_EQ(1, changes);
  EXPECT_EQ(announced, servers.GetServers());
  EXPECT_EQ(1U, queued.size());
}

TEST(TestSMBZeroconfServers, ChangedOnlyWhenServersChange)
{
  Servers announced{{"mint", "192.0.2.11", 445}, {"mac", "192.0.2.12", 445}};
  int changes = 0;
  CSMBZeroconfServers servers([&] { return announced; }, [](std::function<void()> work) { work(); },
                              [&] { ++changes; });

  EXPECT_TRUE(servers.GetServers().empty());
  EXPECT_EQ(1, changes);
  const Servers sorted{{"mac", "192.0.2.12", 445}, {"mint", "192.0.2.11", 445}};
  EXPECT_EQ(sorted, servers.GetServers());
  EXPECT_EQ(1, changes);

  // The same servers in another order
  announced = sorted;
  EXPECT_EQ(sorted, servers.GetServers());
  EXPECT_EQ(1, changes);

  // A server stops answering
  announced = {{"mac", "192.0.2.12", 445}};
  EXPECT_EQ(sorted, servers.GetServers());
  EXPECT_EQ(2, changes);
  EXPECT_EQ(announced, servers.GetServers());
}

TEST(TestSMBZeroconfServers, DroppedPassAllowsNextPass)
{
  int resolves = 0;
  int runs = 0;
  CSMBZeroconfServers servers(
      [&]
      {
        ++resolves;
        return Servers{};
      },
      [&](std::function<void()>) { ++runs; }, [] {});

  servers.GetServers();
  servers.GetServers();
  EXPECT_EQ(2, runs);
  EXPECT_EQ(0, resolves);
}

TEST(TestSMBZeroconfServers, PassOutlivesServers)
{
  int changes = 0;
  std::vector<std::function<void()>> queued;
  {
    CSMBZeroconfServers servers([] { return Servers{{"mint", "192.0.2.11", 445}}; },
                                [&](std::function<void()> work)
                                { queued.emplace_back(std::move(work)); }, [&] { ++changes; });
    servers.GetServers();
  }

  RunQueued(queued);
  EXPECT_EQ(1, changes);
}
