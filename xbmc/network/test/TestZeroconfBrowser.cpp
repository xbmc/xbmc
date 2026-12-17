/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "network/ZeroconfBrowser.h"

#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
const std::string TEST_TYPE = "_test._tcp.";

// Records which types the platform browser would browse
class CTestZeroconfBrowser : public CZeroconfBrowser
{
public:
  std::set<std::string> m_browsing;
  bool m_failAdd = false;

  // What a platform browser does when it finds or loses a service
  void FindService() { ServicesChanged(); }

protected:
  bool doAddServiceType(const std::string& type) override
  {
    return !m_failAdd && m_browsing.insert(type).second;
  }
  bool doRemoveServiceType(const std::string& type) override { return m_browsing.erase(type) > 0; }
  std::vector<ZeroconfService> doGetFoundServices() override { return {}; }
  bool doResolveService(ZeroconfService&, double) override { return false; }
};
} // namespace

TEST(TestZeroconfBrowser, RemovedTypeCanBeAddedAgain)
{
  CTestZeroconfBrowser browser;
  browser.Start();
  EXPECT_TRUE(browser.AddServiceType(TEST_TYPE));
  EXPECT_TRUE(browser.RemoveServiceType(TEST_TYPE));
  EXPECT_FALSE(browser.m_browsing.contains(TEST_TYPE));

  EXPECT_TRUE(browser.AddServiceType(TEST_TYPE));
  EXPECT_TRUE(browser.m_browsing.contains(TEST_TYPE));
}

TEST(TestZeroconfBrowser, FailedTypeIsRetriedAfterRemove)
{
  // AirTunes adds the dacp type for each stream and removes it when the stream ends
  CTestZeroconfBrowser browser;
  browser.Start();
  browser.m_failAdd = true;
  EXPECT_FALSE(browser.AddServiceType(TEST_TYPE));
  browser.m_failAdd = false;
  browser.RemoveServiceType(TEST_TYPE);

  EXPECT_TRUE(browser.AddServiceType(TEST_TYPE));
  EXPECT_TRUE(browser.m_browsing.contains(TEST_TYPE));
}

TEST(TestZeroconfBrowser, RemovedTypeStaysRemovedAfterRestart)
{
  CTestZeroconfBrowser browser;
  browser.Start();
  browser.AddServiceType(TEST_TYPE);
  browser.RemoveServiceType(TEST_TYPE);
  browser.Stop();
  browser.Start();
  EXPECT_FALSE(browser.m_browsing.contains(TEST_TYPE));
}

TEST(TestZeroconfBrowser, RestartBrowsesTypesAgain)
{
  CTestZeroconfBrowser browser;
  browser.Start();
  browser.AddServiceType(TEST_TYPE);
  browser.Stop();
  EXPECT_TRUE(browser.m_browsing.empty());

  browser.Start();
  EXPECT_TRUE(browser.m_browsing.contains(TEST_TYPE));
}

TEST(TestZeroconfBrowser, ServicesChangedCallsCallback)
{
  CTestZeroconfBrowser browser;
  browser.FindService(); // no callback set

  int first = 0;
  browser.SetServicesChangedCallback([&first] { ++first; });
  browser.FindService();
  EXPECT_EQ(1, first);

  int second = 0;
  browser.SetServicesChangedCallback([&second] { ++second; });
  browser.FindService();
  EXPECT_EQ(1, first);
  EXPECT_EQ(1, second);
}

TEST(TestZeroconfBrowser, CallbackCanReplaceItself)
{
  CTestZeroconfBrowser browser;
  int calls = 0;
  browser.SetServicesChangedCallback(
      [&]
      {
        ++calls;
        browser.SetServicesChangedCallback({});
      });
  browser.FindService();
  browser.FindService();
  EXPECT_EQ(1, calls);
}
