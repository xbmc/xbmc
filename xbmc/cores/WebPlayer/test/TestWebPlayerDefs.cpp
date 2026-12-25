/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "cores/WebPlayer/WebPlayerDefs.h"
#include "utils/Geometry.h"
#include "video/geometry/GeometryTransforms.h"

#include <gtest/gtest.h>

using namespace KODI::WEB;

TEST(TestWebPlayerDefs, UrlForLogDropsCredentialsQueryAndFragment)
{
  EXPECT_EQ(UrlForLog("https://user:secret@example.com/watch/page?token=MARK#MARK"),
            "https://USERNAME:PASSWORD@example.com/watch/page");
  EXPECT_EQ(UrlForLog("http://example.com:8080/?token=MARK"), "http://example.com:8080/");
  EXPECT_EQ(UrlForLog("https://example.com/watch/page#MARK"), "https://example.com/watch/page");
  EXPECT_EQ(UrlForLog("https://user:secret@example.com/watch/page"),
            "https://USERNAME:PASSWORD@example.com/watch/page");
}

TEST(TestWebPlayerDefs, UrlForLogDropsQueryOfEveryScheme)
{
  EXPECT_EQ(UrlForLog("file:///srv/app/index.html?token=MARK#MARK"), "file:///srv/app/index.html");
  EXPECT_EQ(UrlForLog("wss://user:secret@example.com/socket?token=MARK"),
            "wss://USERNAME:PASSWORD@example.com/socket");
  EXPECT_EQ(UrlForLog("blob:https://example.com/0af3c1d2?MARK"),
            "blob:https://example.com/0af3c1d2");
}

TEST(TestWebPlayerDefs, UrlForLogKeepsEmpty)
{
  EXPECT_EQ(UrlForLog(""), "");
}

TEST(TestWebPlayerDefs, UrlForLogKeepsAboutBlank)
{
  EXPECT_EQ(UrlForLog("about:blank"), "about:blank");
}

TEST(TestWebPlayerDefs, UrlForLogDropsInlineData)
{
  EXPECT_EQ(UrlForLog("data:text/html,<p>MARK</p>"), "data:[REDACTED]");
  EXPECT_EQ(UrlForLog("data:text/html;base64,TUFSSw==#MARK"), "data:[REDACTED]");
}

TEST(TestWebPlayerDefs, ContentGeometryAtRestDescribesNoPage)
{
  const auto geometry =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>();
  geometry->Clear();

  EXPECT_FALSE(KODI::VIDEO::GEOMETRY::DescribesFrame(geometry->GetRenderInputs().geometry,
                                                     CRect(0.0f, 0.0f, 1920.0f, 1080.0f)));
}
