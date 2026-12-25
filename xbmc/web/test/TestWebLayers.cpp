/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/Geometry.h"
#include "utils/MathUtils.h"
#include "web/WebLayers.h"
#include "web/WebPointer.h"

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

CPoint PagePointAt(const CRect& pageDest, const CSize& pageSize, float x, float y)
{
  return WebViewPointAt(pageDest, pageSize.Width(), pageSize.Height(), CPoint(x, y)).point;
}

CRect PlaneRect(const CRect& destination)
{
  return CRect(static_cast<float>(MathUtils::round_int(destination.x1)),
               static_cast<float>(MathUtils::round_int(destination.y1)),
               static_cast<float>(MathUtils::round_int(destination.x2)),
               static_cast<float>(MathUtils::round_int(destination.y2)));
}

//! Where the renderer lays out a 1920x1080 page in view modes, zoom and calibration, where the
//! plane shows it, and where the video plane covers the hole 154,238 to 1076,756 in it
struct ViewState
{
  CRect renderer;
  CRect plane;
  CRect video;
};

const ViewState VIEW_STATES[] = {
    {Sized(1920.0f, 1080.0f, 0.0f, 0.0f), Sized(1920.0f, 1080.0f, 0.0f, 0.0f),
     Sized(922.0f, 518.0f, 154.0f, 238.0f)},
    {Sized(1997.0f, 1123.0f, -38.0f, -22.0f), Sized(1997.0f, 1123.0f, -38.0f, -22.0f),
     Sized(960.0f, 540.0f, 122.0f, 225.0f)},
    {Sized(2016.0f, 1134.0f, -48.0f, -27.0f), Sized(2016.0f, 1134.0f, -48.0f, -27.0f),
     Sized(969.0f, 545.0f, 113.0f, 222.0f)},
    {Sized(1728.0f, 884.0f, 96.0f, 88.0f), Sized(1728.0f, 884.0f, 96.0f, 88.0f),
     Sized(831.0f, 425.0f, 234.0f, 282.0f)},
    {Sized(1440.0f, 1080.0f, 240.0f, 0.0f), Sized(1440.0f, 1080.0f, 240.0f, 0.0f),
     Sized(692.0f, 518.0f, 355.0f, 238.0f)},
    {Sized(1996.8f, 1123.2f, -38.4f, -21.6f), Sized(1996.0f, 1124.0f, -38.0f, -22.0f),
     Sized(959.0f, 540.0f, 122.0f, 225.0f)},
};

} // unnamed namespace

TEST(TestWebLayers, DisplayWidthOfSquarePixels)
{
  EXPECT_EQ(DisplayWidth(1920, 1, 1), 1920U);
}

TEST(TestWebLayers, DisplayWidthOfAnamorphicVideo)
{
  EXPECT_EQ(DisplayWidth(720, 16, 15), 768U);
  EXPECT_EQ(DisplayWidth(720, 64, 45), 1024U);
  EXPECT_EQ(DisplayWidth(1440, 4, 3), 1920U);
  EXPECT_EQ(DisplayWidth(1920, 2, 3), 1280U);
}

TEST(TestWebLayers, DisplayWidthOfUnreducedRatio)
{
  EXPECT_EQ(DisplayWidth(3840, 4000000, 3000000), 5120U);
}

TEST(TestWebLayers, PlaceWebLayersIdentity)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f);
  ExpectRect(dest, layers.page);
  ExpectRect(hole, layers.video);
}

TEST(TestWebLayers, PlaceWebLayersZoomAndShift)
{
  const CRect dest(-480.0f, -240.0f, 2400.0f, 1380.0f);
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f);
  ExpectRect(dest, layers.page);
  ExpectRect(CRect(-330.0f, -165.0f, 630.0f, 375.0f), layers.video);
}

TEST(TestWebLayers, PlaceWebLayersStretchKeepsHoleAligned)
{
  const CRect dest(240.0f, 0.0f, 1680.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(160.0f, 90.0f, 1760.0f, 990.0f);

  const WebLayers layers = PlaceWebLayers(dest, page, hole, 16.0f / 9.0f);
  ExpectRect(CRect(360.0f, 90.0f, 1560.0f, 990.0f), layers.video);

  const CPoint first = PagePointAt(dest, page, layers.video.x1, layers.video.y1);
  EXPECT_FLOAT_EQ(first.x, hole.x1);
  EXPECT_FLOAT_EQ(first.y, hole.y1);
}

TEST(TestWebLayers, PlaceWebLayersEmptyRectIsWholePage)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CSize page(1920.0f, 1080.0f);

  ExpectRect(dest, PlaceWebLayers(dest, page, CRect(), 0.0f).video);
  ExpectRect(CRect(240.0f, 0.0f, 1680.0f, 1080.0f),
             PlaceWebLayers(dest, page, CRect(), 4.0f / 3.0f).video);
}

TEST(TestWebLayers, PlaceWebLayersFillsTheVideoRect)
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

TEST(TestWebLayers, PlaceWebLayersOfAPageWithoutSizeShowsTheVideoOverIt)
{
  const CRect dest(0.0f, 0.0f, 1920.0f, 1080.0f);
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(), hole, 16.0f / 9.0f);
  ExpectRect(dest, layers.page);
  ExpectRect(dest, layers.video);
}

TEST(TestWebLayers, PlaceWebLayersPlacesTheVideoInThePageOnItsPlane)
{
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(160.0f, 90.0f, 1760.0f, 990.0f);

  for (const ViewState& state : VIEW_STATES)
  {
    const CRect plane = PlaneRect(state.renderer);
    ExpectRect(state.plane, plane);

    const WebLayers layers = PlaceWebLayers(plane, page, hole, 16.0f / 9.0f);
    ExpectRect(state.plane, layers.page);
    EXPECT_GE(layers.video.x1, plane.x1);
    EXPECT_GE(layers.video.y1, plane.y1);
    EXPECT_LE(layers.video.x2, plane.x2);
    EXPECT_LE(layers.video.y2, plane.y2);

    const CPoint first = PagePointAt(plane, page, layers.video.x1, layers.video.y1);
    const CPoint last = PagePointAt(plane, page, layers.video.x2, layers.video.y2);
    EXPECT_NEAR(first.x, hole.x1, 0.001f);
    EXPECT_NEAR(first.y, hole.y1, 0.001f);
    EXPECT_NEAR(last.x, hole.x2, 0.001f);
    EXPECT_NEAR(last.y, hole.y2, 0.001f);

    ExpectRect(state.plane, PlaceWebLayers(plane, page, CRect(), 16.0f / 9.0f).video);
  }
}

TEST(TestWebLayers, VideoPlaneCoversTheHoleInEveryViewState)
{
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(154.0f, 238.0f, 1076.0f, 756.0f);

  for (const ViewState& state : VIEW_STATES)
  {
    const CRect plane = PlaneRect(state.renderer);
    const CRect video = CoverPlanePixels(PlaceWebLayers(plane, page, hole, 16.0f / 9.0f).video);
    ExpectRect(state.video, video);
    ExpectRect(state.video, PlaneRect(video));

    const double planeX = static_cast<double>(state.plane.x1);
    const double planeY = static_cast<double>(state.plane.y1);
    const double scaleX = static_cast<double>(state.plane.Width()) / 1920.0;
    const double scaleY = static_cast<double>(state.plane.Height()) / 1080.0;
    const double left = planeX + 154.0 * scaleX;
    const double top = planeY + 238.0 * scaleY;
    const double right = planeX + 1076.0 * scaleX;
    const double bottom = planeY + 756.0 * scaleY;
    const double videoLeft = static_cast<double>(video.x1);
    const double videoTop = static_cast<double>(video.y1);
    const double videoRight = static_cast<double>(video.x2);
    const double videoBottom = static_cast<double>(video.y2);
    EXPECT_LE(videoLeft, left);
    EXPECT_LE(videoTop, top);
    EXPECT_GE(videoRight, right);
    EXPECT_GE(videoBottom, bottom);
    EXPECT_LT(left - videoLeft, 1.0);
    EXPECT_LT(top - videoTop, 1.0);
    EXPECT_LT(videoRight - right, 1.0);
    EXPECT_LT(videoBottom - bottom, 1.0);
  }
}

TEST(TestWebLayers, PlaceWebLayersPartlyOffScreen)
{
  const CRect dest(-960.0f, -540.0f, 2880.0f, 1620.0f);
  const CRect hole(240.0f, 135.0f, 720.0f, 405.0f);

  const WebLayers layers = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f);
  ExpectRect(CRect(-480.0f, -270.0f, 480.0f, 270.0f), layers.video);
}

TEST(TestWebLayers, PlaceWebLayersOfAViewShownFullScreenAtAnotherSize)
{
  const CRect screen(0.0f, 0.0f, 3840.0f, 2160.0f);
  const CRect hole(640.0f, 0.0f, 1280.0f, 360.0f);

  const WebLayers layers = PlaceWebLayers(screen, CSize(1280.0f, 720.0f), hole, 16.0f / 9.0f);
  ExpectRect(CRect(1920.0f, 0.0f, 3840.0f, 1080.0f), layers.video);
}

TEST(TestWebLayers, CoverPlanePixelsKeepsWholePixels)
{
  const CRect hole(100.0f, 50.0f, 740.0f, 410.0f);

  ExpectRect(hole, CoverPlanePixels(hole));
  ExpectRect(CRect(0.0f, 0.0f, 3840.0f, 2160.0f),
             CoverPlanePixels(CRect(0.0f, 0.0f, 3840.0f, 2160.0f)));
  ExpectRect(CRect(101.0f, 51.0f, 501.0f, 451.0f),
             CoverPlanePixels(CRect(101.0f, 51.0f, 501.0f, 451.0f)));
  ExpectRect(CRect(101.0f, 51.0f, 502.0f, 452.0f),
             CoverPlanePixels(CRect(101.0f, 51.0f, 502.0f, 452.0f)));
}

TEST(TestWebLayers, CoverPlanePixelsCoversPartPixels)
{
  ExpectRect(CRect(101.0f, 51.0f, 502.0f, 452.0f),
             CoverPlanePixels(CRect(101.25f, 51.75f, 501.5f, 451.25f)));
  ExpectRect(CRect(100.0f, 50.0f, 502.0f, 452.0f),
             CoverPlanePixels(CRect(100.75f, 50.5f, 502.0f, 452.0f)));
}

TEST(TestWebLayers, CoverPlanePixelsCoversFractionalScale)
{
  const CSize page(1280.0f, 720.0f);
  const CRect hole(101.0f, 51.0f, 741.0f, 411.0f);

  const CRect fullHd =
      PlaceWebLayers(CRect(0.0f, 0.0f, 1920.0f, 1080.0f), page, hole, 16.0f / 9.0f).video;
  ExpectRect(CRect(151.5f, 76.5f, 1111.5f, 616.5f), fullHd);
  ExpectRect(CRect(151.0f, 76.0f, 1112.0f, 617.0f), CoverPlanePixels(fullHd));

  const CRect ultraHd =
      PlaceWebLayers(CRect(0.0f, 0.0f, 3840.0f, 2160.0f), page, hole, 16.0f / 9.0f).video;
  ExpectRect(CRect(303.0f, 153.0f, 2223.0f, 1233.0f), ultraHd);
  ExpectRect(ultraHd, CoverPlanePixels(ultraHd));
}

TEST(TestWebLayers, CoverPlanePixelsCoversZoomedHole)
{
  const CRect dest(192.0f, 108.0f, 1728.0f, 972.0f);
  const CRect hole(101.0f, 51.0f, 741.0f, 411.0f);

  const CRect video = PlaceWebLayers(dest, CSize(1920.0f, 1080.0f), hole, 16.0f / 9.0f).video;
  const CRect cover = CoverPlanePixels(video);
  ExpectRect(CRect(272.0f, 148.0f, 785.0f, 437.0f), cover);
  EXPECT_LE(cover.x1, video.x1);
  EXPECT_LE(cover.y1, video.y1);
  EXPECT_GE(cover.x2, video.x2);
  EXPECT_GE(cover.y2, video.y2);
  EXPECT_LT(video.x1 - cover.x1, 1.0f);
  EXPECT_LT(video.y1 - cover.y1, 1.0f);
  EXPECT_LT(cover.x2 - video.x2, 1.0f);
  EXPECT_LT(cover.y2 - video.y2, 1.0f);
}

TEST(TestWebLayers, CoverPlanePixelsStaysOnScreen)
{
  ExpectRect(CRect(0.0f, 0.0f, 1920.0f, 1080.0f),
             CoverPlanePixels(CRect(0.5f, 0.25f, 1919.5f, 1079.75f)));
  ExpectRect(CRect(0.0f, 0.0f, 1.0f, 1.0f), CoverPlanePixels(CRect(0.0f, 0.0f, 0.5f, 0.5f)));
  ExpectRect(CRect(1918.0f, 1078.0f, 1920.0f, 1080.0f),
             CoverPlanePixels(CRect(1918.5f, 1078.5f, 1920.0f, 1080.0f)));
}

TEST(TestWebLayers, CoverPlanePixelsOffScreen)
{
  ExpectRect(CRect(-330.0f, -165.0f, 630.0f, 375.0f),
             CoverPlanePixels(CRect(-329.5f, -165.0f, 629.5f, 375.0f)));
}

TEST(TestWebLayers, CoverPlanePixelsKeepsEmpty)
{
  EXPECT_TRUE(CoverPlanePixels(CRect()).IsEmpty());
  EXPECT_TRUE(CoverPlanePixels(CRect(100.5f, 50.5f, 100.5f, 410.5f)).IsEmpty());
  EXPECT_TRUE(CoverPlanePixels(CRect(100.5f, 50.5f, 740.5f, 50.5f)).IsEmpty());
}

TEST(TestWebLayers, ThePageMapsBackOntoThePlacedVideo)
{
  const CRect dest(28.0f, 20.0f, 1468.0f, 1100.0f);
  const CSize page(1920.0f, 1080.0f);
  const CRect hole(160.0f, 90.0f, 1760.0f, 990.0f);

  const CRect video = PlaceWebLayers(dest, page, hole, 0.0f).video;
  const CPoint first = PagePointAt(dest, page, video.x1, video.y1);
  const CPoint last = PagePointAt(dest, page, video.x2, video.y2);
  EXPECT_FLOAT_EQ(first.x, hole.x1);
  EXPECT_FLOAT_EQ(first.y, hole.y1);
  EXPECT_FLOAT_EQ(last.x, hole.x2);
  EXPECT_FLOAT_EQ(last.y, hole.y2);
}
