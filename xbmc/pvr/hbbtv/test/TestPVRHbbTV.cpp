/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "pvr/hbbtv/AITParser.h"
#include "pvr/hbbtv/PVRHbbTV.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace PVR;

namespace
{
CPVRHbbTVApplication Application(uint16_t applicationId,
                                 HbbTVControlCode controlCode,
                                 uint8_t priority,
                                 std::string url)
{
  CPVRHbbTVApplication app;
  app.organisationId = 0x11;
  app.applicationId = applicationId;
  app.controlCode = static_cast<uint8_t>(controlCode);
  app.priority = priority;
  app.url = std::move(url);
  return app;
}

CAITSection Section(uint8_t version,
                    uint8_t sectionNumber,
                    std::vector<CPVRHbbTVApplication> applications,
                    bool currentNext = true)
{
  CAITSection section;
  section.version = version;
  section.currentNext = currentNext;
  section.sectionNumber = sectionNumber;
  section.lastSectionNumber = sectionNumber;
  section.applications = std::move(applications);
  return section;
}

constexpr const char* URL = "http://hbbtv.example.org/index.html";
} // unnamed namespace

TEST(TestPVRHbbTV, ChoosesTheAutostartApplicationOfTheHighestPriority)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0,
                          {Application(1, HbbTVControlCode::AUTOSTART, 1, URL),
                           Application(2, HbbTVControlCode::PRESENT, 9, URL),
                           Application(3, HbbTVControlCode::AUTOSTART, 5, URL)}));

  const auto app = hbbtv.GetAutostartApplication();
  ASSERT_TRUE(app);
  EXPECT_EQ(app->applicationId, 3);
}

TEST(TestPVRHbbTV, PassesOverAutostartApplicationsWithoutUrl)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0,
                          {Application(1, HbbTVControlCode::AUTOSTART, 9, ""),
                           Application(2, HbbTVControlCode::AUTOSTART, 1, URL)}));

  const auto app = hbbtv.GetAutostartApplication();
  ASSERT_TRUE(app);
  EXPECT_EQ(app->applicationId, 2);
}

TEST(TestPVRHbbTV, ChoosesAmongTheSectionsOfTheTable)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0, {Application(1, HbbTVControlCode::AUTOSTART, 1, URL)}));
  hbbtv.OnSection(Section(1, 1, {Application(2, HbbTVControlCode::AUTOSTART, 2, URL)}));

  EXPECT_EQ(hbbtv.GetApplications().size(), 2U);
  const auto app = hbbtv.GetAutostartApplication();
  ASSERT_TRUE(app);
  EXPECT_EQ(app->applicationId, 2);
}

TEST(TestPVRHbbTV, ForgetsTheSectionsOfAnOlderVersion)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0, {Application(1, HbbTVControlCode::AUTOSTART, 9, URL)}));
  hbbtv.OnSection(Section(2, 1, {Application(2, HbbTVControlCode::AUTOSTART, 1, URL)}));

  EXPECT_EQ(hbbtv.GetApplications().size(), 1U);
  const auto app = hbbtv.GetAutostartApplication();
  ASSERT_TRUE(app);
  EXPECT_EQ(app->applicationId, 2);
}

TEST(TestPVRHbbTV, WaitsForTheSectionsToApply)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0, {Application(1, HbbTVControlCode::AUTOSTART, 1, URL)}, false));

  EXPECT_FALSE(hbbtv.HasApplications());
  EXPECT_FALSE(hbbtv.GetAutostartApplication());
}

TEST(TestPVRHbbTV, HasNoAutostartApplicationWithoutOneSignalled)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0, {Application(1, HbbTVControlCode::PRESENT, 1, URL)}));

  EXPECT_TRUE(hbbtv.HasApplications());
  EXPECT_FALSE(hbbtv.GetAutostartApplication());
}

TEST(TestPVRHbbTV, ForgetsTheApplicationsWhenCleared)
{
  CPVRHbbTV hbbtv;
  hbbtv.OnSection(Section(1, 0, {Application(1, HbbTVControlCode::AUTOSTART, 1, URL)}));
  hbbtv.Clear();

  EXPECT_FALSE(hbbtv.HasApplications());
  EXPECT_FALSE(hbbtv.GetAutostartApplication());
}

TEST(TestPVRHbbTVViewSetup, AWebAppWithoutAnUplinkLeavesThroughThePVRUplink)
{
  KODI::WEB::WebViewSetup webApp;
  webApp.viewportWidth = 1920;
  KODI::WEB::WebViewSetup pvr;
  pvr.uplink = "wg0";

  EXPECT_EQ(CPVRHbbTV::ApplicationViewSetup(webApp, pvr).uplink, "wg0");
  EXPECT_EQ(CPVRHbbTV::ApplicationViewSetup(webApp, pvr).viewportWidth, 1920U);
  EXPECT_EQ(CPVRHbbTV::ApplicationViewSetup(std::nullopt, pvr).uplink, "wg0");

  webApp.uplink = "192.0.2.1";
  EXPECT_EQ(CPVRHbbTV::ApplicationViewSetup(webApp, pvr).uplink, "192.0.2.1");
}
