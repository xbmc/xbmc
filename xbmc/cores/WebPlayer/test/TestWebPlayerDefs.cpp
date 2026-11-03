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

TEST(TestWebPlayerDefs, MapToPageIdentity)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);

  const PagePoint last = MapToPage(CPoint(1919.0f, 1079.0f), dest, page);
  EXPECT_TRUE(last.inside);
  EXPECT_FLOAT_EQ(last.point.x, 1919.0f);
  EXPECT_FLOAT_EQ(last.point.y, 1079.0f);

  EXPECT_FALSE(MapToPage(CPoint(1920.0f, 0.0f), dest, page).inside);
  EXPECT_FALSE(MapToPage(CPoint(0.0f, 1080.0f), dest, page).inside);
  EXPECT_FALSE(MapToPage(CPoint(-1.0f, 0.0f), dest, page).inside);
}

TEST(TestWebPlayerDefs, MapToPageZoom)
{
  const CRect dest(-480.0f, -270.0f, 2400.0f, 1350.0f);
  const CSize page(1920.0f, 1080.0f);

  const PagePoint corner = MapToPage(CPoint(0.0f, 0.0f), dest, page);
  EXPECT_TRUE(corner.inside);
  EXPECT_FLOAT_EQ(corner.point.x, 320.0f);
  EXPECT_FLOAT_EQ(corner.point.y, 180.0f);

  const PagePoint centre = MapToPage(CPoint(960.0f, 540.0f), dest, page);
  EXPECT_FLOAT_EQ(centre.point.x, 960.0f);
  EXPECT_FLOAT_EQ(centre.point.y, 540.0f);
}

TEST(TestWebPlayerDefs, MapToPageShift)
{
  const CRect dest(0.0f, 100.0f, 1920.0f, 1180.0f);
  const CSize page(1920.0f, 1080.0f);

  const PagePoint top = MapToPage(CPoint(10.0f, 100.0f), dest, page);
  EXPECT_TRUE(top.inside);
  EXPECT_FLOAT_EQ(top.point.x, 10.0f);
  EXPECT_FLOAT_EQ(top.point.y, 0.0f);

  const PagePoint above = MapToPage(CPoint(10.0f, 50.0f), dest, page);
  EXPECT_FALSE(above.inside);
  EXPECT_FLOAT_EQ(above.point.y, -50.0f);
}

TEST(TestWebPlayerDefs, MapToPageStretch)
{
  const CRect dest(240.0f, 0.0f, 1680.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);

  const PagePoint centre = MapToPage(CPoint(960.0f, 540.0f), dest, page);
  EXPECT_TRUE(centre.inside);
  EXPECT_FLOAT_EQ(centre.point.x, 960.0f);
  EXPECT_FLOAT_EQ(centre.point.y, 540.0f);

  const PagePoint quarter = MapToPage(CPoint(600.0f, 270.0f), dest, page);
  EXPECT_FLOAT_EQ(quarter.point.x, 480.0f);
  EXPECT_FLOAT_EQ(quarter.point.y, 270.0f);

  EXPECT_FALSE(MapToPage(CPoint(100.0f, 540.0f), dest, page).inside);
}

TEST(TestWebPlayerDefs, MapToPageCalibration)
{
  const CRect dest(28.0f, 20.0f, 1912.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);

  const PagePoint corner = MapToPage(CPoint(28.0f, 20.0f), dest, page);
  EXPECT_TRUE(corner.inside);
  EXPECT_FLOAT_EQ(corner.point.x, 0.0f);
  EXPECT_FLOAT_EQ(corner.point.y, 0.0f);

  const PagePoint centre = MapToPage(CPoint(970.0f, 550.0f), dest, page);
  EXPECT_FLOAT_EQ(centre.point.x, 960.0f);
  EXPECT_FLOAT_EQ(centre.point.y, 540.0f);

  EXPECT_FALSE(MapToPage(CPoint(10.0f, 10.0f), dest, page).inside);
}

TEST(TestWebPlayerDefs, MapToPageSplitResolution)
{
  const CRect dest(0.0f, 0.0f, 3840.0f, 2160.0f);
  const CSize page(1920.0f, 1080.0f);

  const PagePoint centre = MapToPage(CPoint(1920.0f, 1080.0f), dest, page);
  EXPECT_TRUE(centre.inside);
  EXPECT_FLOAT_EQ(centre.point.x, 960.0f);
  EXPECT_FLOAT_EQ(centre.point.y, 540.0f);
}

TEST(TestWebPlayerDefs, MapToPageWithoutPage)
{
  EXPECT_FALSE(MapToPage(CPoint(0.0f, 0.0f), CRect(), CSize(1920.0f, 1080.0f)).inside);
}
