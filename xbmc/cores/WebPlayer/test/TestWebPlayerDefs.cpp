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
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/PlaneDestination.h"
#include "cores/WebPlayer/WebPlayerDefs.h"
#include "utils/Geometry.h"
#include "video/geometry/GeometryTransforms.h"

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{

void ExpectRect(const CRect& expected, const CRect& actual)
{
  EXPECT_FLOAT_EQ(expected.x1, actual.x1);
  EXPECT_FLOAT_EQ(expected.y1, actual.y1);
  EXPECT_FLOAT_EQ(expected.x2, actual.x2);
  EXPECT_FLOAT_EQ(expected.y2, actual.y2);
}

CRect Sized(float width, float height, float x, float y)
{
  return CRect(x, y, x + width, y + height);
}

struct ViewState
{
  CRect renderer;
  CRect plane;
  CRect video;
};

const ViewState VIEW_STATES[] = {
    {Sized(1920.0f, 1080.0f, 0.0f, 0.0f), Sized(1920.0f, 1080.0f, 0.0f, 0.0f),
     Sized(922.0f, 518.0f, 154.0f, 238.0f)},
    {Sized(1997.0f, 1123.0f, -38.0f, -22.0f), Sized(1998.0f, 1124.0f, -38.0f, -22.0f),
     Sized(960.0f, 542.0f, 122.0f, 224.0f)},
    {Sized(2016.0f, 1134.0f, -48.0f, -27.0f), Sized(2016.0f, 1134.0f, -48.0f, -28.0f),
     Sized(970.0f, 546.0f, 112.0f, 220.0f)},
    {Sized(1728.0f, 884.0f, 96.0f, 88.0f), Sized(1728.0f, 884.0f, 96.0f, 88.0f),
     Sized(832.0f, 426.0f, 234.0f, 282.0f)},
    {Sized(1440.0f, 1080.0f, 240.0f, 0.0f), Sized(1440.0f, 1080.0f, 240.0f, 0.0f),
     Sized(694.0f, 518.0f, 354.0f, 238.0f)},
};

} // unnamed namespace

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

TEST(TestWebPlayerDefs, DisplayWidthOfSquarePixels)
{
  EXPECT_EQ(DisplayWidth(1920, 1, 1), 1920U);
}

TEST(TestWebPlayerDefs, DisplayWidthOfAnamorphicVideo)
{
  EXPECT_EQ(DisplayWidth(720, 16, 15), 768U);
  EXPECT_EQ(DisplayWidth(720, 64, 45), 1024U);
  EXPECT_EQ(DisplayWidth(1440, 4, 3), 1920U);
  EXPECT_EQ(DisplayWidth(1920, 2, 3), 1280U);
}

TEST(TestWebPlayerDefs, DisplayWidthOfUnreducedRatio)
{
  EXPECT_EQ(DisplayWidth(3840, 4000000, 3000000), 5120U);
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

TEST(TestWebPlayerDefs, PlaceWebLayersIdentity)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f);
  ExpectRect(dest, layers.page);
  ExpectRect(hole, layers.video);
}

TEST(TestWebPlayerDefs, PlaceWebLayersZoomAndShift)
{
  const CRect dest(-480.0f, -240.0f, 2400.0f, 1380.0f);
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f);
  ExpectRect(dest, layers.page);
  ExpectRect(CRect(-330.0f, -165.0f, 630.0f, 375.0f), layers.video);
}

TEST(TestWebPlayerDefs, PlaceWebLayersStretchKeepsHoleAligned)
{
  const CRect dest(240.0f, 0.0f, 1680.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(160.0f, 90.0f, 1760.0f, 990.0f);

  const WebLayers layers = PlaceWebLayers(dest, page, hole, 16.0f / 9.0f);
  ExpectRect(CRect(360.0f, 90.0f, 1560.0f, 990.0f), layers.video);

  const PagePoint first = MapToPage(CPoint(layers.video.x1, layers.video.y1), dest, page);
  EXPECT_FLOAT_EQ(first.point.x, hole.x1);
  EXPECT_FLOAT_EQ(first.point.y, hole.y1);
}

TEST(TestWebPlayerDefs, PlaceWebLayersEmptyRectIsWholePage)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);

  ExpectRect(dest, PlaceWebLayers(dest, page, CRect(), 0.0f).video);
  ExpectRect(CRect(240.0f, 0.0f, 1680.0f, 1080.0f),
             PlaceWebLayers(dest, page, CRect(), 4.0f / 3.0f).video);
}

TEST(TestWebPlayerDefs, PlaceWebLayersFillsTheVideoRect)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);
  const CRect wide(100.0f, 100.0f, 900.0f, 400.0f);
  const CRect tall(100.0f, 100.0f, 500.0f, 700.0f);
  const CRect snapped(154.0f, 238.0f, 1076.0f, 756.0f);

  ExpectRect(wide, PlaceWebLayers(dest, page, wide, 4.0f / 3.0f).video);
  ExpectRect(tall, PlaceWebLayers(dest, page, tall, 2.0f).video);
  ExpectRect(snapped, PlaceWebLayers(dest, page, snapped, 16.0f / 9.0f).video);
}

TEST(TestWebPlayerDefs, PlaceWebLayersPlacesTheVideoInTheAlignedPage)
{
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(160.0f, 90.0f, 1760.0f, 990.0f);

  for (const ViewState& state : VIEW_STATES)
  {
    const CRect plane = DRMPRIME::AlignPlaneDestination(state.renderer);
    ExpectRect(state.plane, plane);

    const WebLayers layers = PlaceWebLayers(plane, page, hole, 16.0f / 9.0f);
    ExpectRect(state.plane, layers.page);
    EXPECT_GE(layers.video.x1, plane.x1);
    EXPECT_GE(layers.video.y1, plane.y1);
    EXPECT_LE(layers.video.x2, plane.x2);
    EXPECT_LE(layers.video.y2, plane.y2);

    const PagePoint first = MapToPage(CPoint(layers.video.x1, layers.video.y1), plane, page);
    const PagePoint last = MapToPage(CPoint(layers.video.x2, layers.video.y2), plane, page);
    EXPECT_NEAR(first.point.x, hole.x1, 0.001f);
    EXPECT_NEAR(first.point.y, hole.y1, 0.001f);
    EXPECT_NEAR(last.point.x, hole.x2, 0.001f);
    EXPECT_NEAR(last.point.y, hole.y2, 0.001f);

    ExpectRect(state.plane, PlaceWebLayers(plane, page, CRect(), 16.0f / 9.0f).video);
  }
}

TEST(TestWebPlayerDefs, VideoPlaneCoversTheHoleInEveryViewState)
{
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(154.0f, 238.0f, 1076.0f, 756.0f);

  for (const ViewState& state : VIEW_STATES)
  {
    const CRect plane = DRMPRIME::AlignPlaneDestination(state.renderer);
    const CRect video = CoverPlanePixels(PlaceWebLayers(plane, page, hole, 16.0f / 9.0f).video);
    ExpectRect(state.video, video);
    ExpectRect(state.video, DRMPRIME::AlignPlaneDestination(video));

    const double planeX = state.plane.x1;
    const double planeY = state.plane.y1;
    const double scaleX = static_cast<double>(state.plane.Width()) / 1920.0;
    const double scaleY = static_cast<double>(state.plane.Height()) / 1080.0;
    const double left = planeX + 154.0 * scaleX;
    const double top = planeY + 238.0 * scaleY;
    const double right = planeX + 1076.0 * scaleX;
    const double bottom = planeY + 756.0 * scaleY;
    const double videoLeft = video.x1;
    const double videoTop = video.y1;
    const double videoRight = video.x2;
    const double videoBottom = video.y2;
    EXPECT_LE(videoLeft, left);
    EXPECT_LE(videoTop, top);
    EXPECT_GE(videoRight, right);
    EXPECT_GE(videoBottom, bottom);
    EXPECT_LT(left - videoLeft, 2.0);
    EXPECT_LT(top - videoTop, 2.0);
    EXPECT_LT(videoRight - right, 2.0);
    EXPECT_LT(videoBottom - bottom, 2.0);
  }
}

TEST(TestWebPlayerDefs, PlaceWebLayersPartlyOffScreen)
{
  const CRect dest(-960.0f, -540.0f, 2880.0f, 1620.0f);
  const CRect hole(240.0f, 135.0f, 720.0f, 405.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f);
  ExpectRect(CRect(-480.0f, -270.0f, 480.0f, 270.0f), layers.video);
}

TEST(TestWebPlayerDefs, CoverPlanePixelsKeepsEvenPixels)
{
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  ExpectRect(hole, CoverPlanePixels(hole));
  ExpectRect(CRect(0.0f, 0.0f, 3840.0f, 2160.0f),
             CoverPlanePixels(CRect(0.0f, 0.0f, 3840.0f, 2160.0f)));
}

TEST(TestWebPlayerDefs, CoverPlanePixelsCoversOddPixels)
{
  ExpectRect(CRect(100.0f, 50.0f, 502.0f, 452.0f),
             CoverPlanePixels(CRect(101.0f, 51.0f, 501.0f, 451.0f)));
  ExpectRect(CRect(100.0f, 50.0f, 502.0f, 452.0f),
             CoverPlanePixels(CRect(101.0f, 51.0f, 502.0f, 452.0f)));
}

TEST(TestWebPlayerDefs, CoverPlanePixelsCoversFractionalScale)
{
  const CSize page(1280.0f, 720.0f);
  const CRect hole(101.0f, 51.0f, 741.0f, 411.0f);

  const CRect fullHd =
      PlaceWebLayers(CRect(0.0f, 0.0f, 1920.0f, 1080.0f), page, hole, 16.0f / 9.0f).video;
  ExpectRect(CRect(151.5f, 76.5f, 1111.5f, 616.5f), fullHd);
  ExpectRect(CRect(150.0f, 76.0f, 1112.0f, 618.0f), CoverPlanePixels(fullHd));

  const CRect ultraHd =
      PlaceWebLayers(CRect(0.0f, 0.0f, 3840.0f, 2160.0f), page, hole, 16.0f / 9.0f).video;
  ExpectRect(CRect(303.0f, 153.0f, 2223.0f, 1233.0f), ultraHd);
  ExpectRect(CRect(302.0f, 152.0f, 2224.0f, 1234.0f), CoverPlanePixels(ultraHd));
}

TEST(TestWebPlayerDefs, CoverPlanePixelsCoversZoomedHole)
{
  const CRect dest(192.0f, 108.0f, 1728.0f, 972.0f);
  const CRect hole(101.0f, 51.0f, 741.0f, 411.0f);

  const CRect video = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f).video;
  const CRect cover = CoverPlanePixels(video);
  ExpectRect(CRect(272.0f, 148.0f, 786.0f, 438.0f), cover);
  EXPECT_LE(cover.x1, video.x1);
  EXPECT_LE(cover.y1, video.y1);
  EXPECT_GE(cover.x2, video.x2);
  EXPECT_GE(cover.y2, video.y2);
  EXPECT_LT(video.x1 - cover.x1, 2.0f);
  EXPECT_LT(video.y1 - cover.y1, 2.0f);
  EXPECT_LT(cover.x2 - video.x2, 2.0f);
  EXPECT_LT(cover.y2 - video.y2, 2.0f);
}

TEST(TestWebPlayerDefs, CoverPlanePixelsStaysOnScreen)
{
  ExpectRect(CRect(0.0f, 0.0f, 1920.0f, 1080.0f),
             CoverPlanePixels(CRect(0.5f, 0.25f, 1919.5f, 1079.75f)));
  ExpectRect(CRect(0.0f, 0.0f, 2.0f, 2.0f), CoverPlanePixels(CRect(0.0f, 0.0f, 0.5f, 0.5f)));
  ExpectRect(CRect(1918.0f, 1078.0f, 1920.0f, 1080.0f),
             CoverPlanePixels(CRect(1918.5f, 1078.5f, 1920.0f, 1080.0f)));
}

TEST(TestWebPlayerDefs, CoverPlanePixelsOffScreen)
{
  ExpectRect(CRect(-330.0f, -166.0f, 630.0f, 376.0f),
             CoverPlanePixels(CRect(-329.5f, -165.0f, 629.5f, 375.0f)));
}

TEST(TestWebPlayerDefs, CoverPlanePixelsKeepsEmpty)
{
  EXPECT_TRUE(CoverPlanePixels(CRect()).IsEmpty());
  EXPECT_TRUE(CoverPlanePixels(CRect(100.5f, 50.5f, 100.5f, 410.5f)).IsEmpty());
  EXPECT_TRUE(CoverPlanePixels(CRect(100.5f, 50.5f, 740.5f, 50.5f)).IsEmpty());
}

TEST(TestWebPlayerDefs, MapToPageInvertsPlaceWebLayers)
{
  const CRect dest(28.0f, 20.0f, 1468.0f, 1100.0f);
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(160.0f, 90.0f, 1760.0f, 990.0f);

  const CRect video = PlaceWebLayers(dest, page, hole, 0.0f).video;
  const PagePoint first = MapToPage(CPoint(video.x1, video.y1), dest, page);
  const PagePoint last = MapToPage(CPoint(video.x2, video.y2), dest, page);
  EXPECT_FLOAT_EQ(first.point.x, hole.x1);
  EXPECT_FLOAT_EQ(first.point.y, hole.y1);
  EXPECT_FLOAT_EQ(last.point.x, hole.x2);
  EXPECT_FLOAT_EQ(last.point.y, hole.y2);
}
