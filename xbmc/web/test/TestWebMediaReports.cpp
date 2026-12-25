/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebMediaReports.h"

#include <string>

#include <gtest/gtest.h>

using namespace KODI::WEB;

TEST(TestWebMediaReports, CombinesTheFramesOfAPage)
{
  CWebMediaReports media;
  EXPECT_TRUE(media.Take("main:7"));
  EXPECT_EQ(media.State(), (WebMediaState{true, true, true}));

  EXPECT_TRUE(media.Take("main:3"));
  EXPECT_EQ(media.State(), (WebMediaState{true, true, false}));

  EXPECT_TRUE(media.Take("ad:6"));
  EXPECT_EQ(media.State(), (WebMediaState{true, true, true}));
  EXPECT_FALSE(media.Take("ad:6"));

  EXPECT_TRUE(media.Take("main:gone"));
  EXPECT_EQ(media.State(), (WebMediaState{false, true, true}));

  EXPECT_TRUE(media.Take("ad:0"));
  EXPECT_EQ(media.State(), WebMediaState());
  EXPECT_FALSE(media.Take("ad:gone"));
}

TEST(TestWebMediaReports, IgnoresReportsOfAnotherForm)
{
  CWebMediaReports media;
  EXPECT_FALSE(media.Take("7"));
  EXPECT_FALSE(media.Take(":7"));
  EXPECT_FALSE(media.Take("main:"));
  EXPECT_FALSE(media.Take("main:8"));
  EXPECT_FALSE(media.Take("main:-1"));
  EXPECT_FALSE(media.Take("main:4x"));
  EXPECT_FALSE(media.Take("main:playing"));
  EXPECT_EQ(media.State(), WebMediaState());
}

TEST(TestWebMediaReports, ScriptPostsToTheHandler)
{
  EXPECT_NE(MediaReportScript().find(std::string("messageHandlers.") + MEDIA_REPORT_HANDLER),
            std::string::npos);
  EXPECT_NE(MediaReportScript().find(std::string("window.") + MEDIA_REPORT_HANDLER),
            std::string::npos);
}
