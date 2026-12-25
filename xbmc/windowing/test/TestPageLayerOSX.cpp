/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/osx/PageLayerOSX.h"

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::OSX;

TEST(TestPageLayerOSX, TheWindowSystemsLayersTakeNativeViewsUnderAnOpenGLTopLayer)
{
  CPageLayersOSX layers([](TopLayerSink sink) {});

  const PageLayerCaps caps = layers.GetCaps();
  ASSERT_EQ(caps.nativeViews.size(), 1u);
  EXPECT_EQ(caps.nativeViews[0], NativeViewKind::NSVIEW);
  EXPECT_TRUE(caps.buffers.empty());
  EXPECT_FALSE(caps.planes);
  EXPECT_FALSE(caps.pageVideoOnVideoLayer);
  EXPECT_EQ(caps.topLayer, TopLayerKind::OPENGL);
}

TEST(TestPageLayerOSX, MakesNoLayerForBuffersOrWithoutKodisWindow)
{
  CPageLayersOSX layers([](TopLayerSink sink) {});

  EXPECT_EQ(layers.Create({{}, {PageBufferKind::IOSURFACE, PageBufferKind::DMA_BUF}}, nullptr),
            nullptr);
  EXPECT_EQ(layers.Create({NativeViewKind::NSVIEW, {}}, nullptr), nullptr);
  EXPECT_FALSE(layers.OfferEvent(nullptr));
}

TEST(TestPageLayerOSX, LaysAPageOutAtTheLargestSizeOfItsViewportInTheWindow)
{
  const CSize wide = PageLayoutSize(CSize(1280, 720), CSize(1440, 900));
  EXPECT_FLOAT_EQ(wide.Width(), 1440);
  EXPECT_FLOAT_EQ(wide.Height(), 810);

  const CSize tall = PageLayoutSize(CSize(720, 1280), CSize(1440, 900));
  EXPECT_FLOAT_EQ(tall.Width(), 506.25f);
  EXPECT_FLOAT_EQ(tall.Height(), 900);
}

TEST(TestPageLayerOSX, LaysAPageWithoutAViewportOutAtTheWindowsSize)
{
  const CSize size = PageLayoutSize(CSize(), CSize(1440, 900));
  EXPECT_FLOAT_EQ(size.Width(), 1440);
  EXPECT_FLOAT_EQ(size.Height(), 900);
}

TEST(TestPageLayerOSX, ScalesTheDestinationOntoTheWindowFromItsBottomLeft)
{
  const CRect frame = PageFrame(CRect(640, 0, 1280, 360), CSize(1280, 720), CSize(1440, 810));
  EXPECT_FLOAT_EQ(frame.x1, 720);
  EXPECT_FLOAT_EQ(frame.y1, 405);
  EXPECT_FLOAT_EQ(frame.x2, 1440);
  EXPECT_FLOAT_EQ(frame.y2, 810);
}

TEST(TestPageLayerOSX, StretchesThePageWhereKodisViewModeStretchesIt)
{
  // Stretch 4:3 of a 16:9 page on a 16:9 screen: the full height at a 4:3 width, centred.
  const CRect frame = PageFrame(CRect(240, 0, 1680, 1080), CSize(1920, 1080), CSize(1440, 810));
  const CSize layout = PageLayoutSize(CSize(1280, 720), CSize(1440, 810));
  EXPECT_FLOAT_EQ(frame.Width(), 1080);
  EXPECT_FLOAT_EQ(frame.Height(), 810);
  EXPECT_FLOAT_EQ(layout.Width(), 1440);
  EXPECT_FLOAT_EQ(layout.Height(), 810);
}

TEST(TestPageLayerOSX, PlacesNothingWithoutAScreenSize)
{
  EXPECT_TRUE(PageFrame(CRect(0, 0, 100, 100), CSize(), CSize(1440, 900)).IsEmpty());
}
