/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/HwDecRender/PlaneDestination.h"
#include "utils/Geometry.h"

#include <gtest/gtest.h>

using namespace DRMPRIME;

namespace
{

CRect Sized(float width, float height, float x, float y)
{
  return CRect(x, y, x + width, y + height);
}

} // unnamed namespace

TEST(TestPlaneDestination, KeepsEvenPixels)
{
  EXPECT_EQ(Sized(1920.0f, 1080.0f, 0.0f, 0.0f),
            AlignPlaneDestination(Sized(1920.0f, 1080.0f, 0.0f, 0.0f)));
  EXPECT_EQ(Sized(1728.0f, 884.0f, 96.0f, 88.0f),
            AlignPlaneDestination(Sized(1728.0f, 884.0f, 96.0f, 88.0f)));
  EXPECT_EQ(Sized(1440.0f, 1080.0f, 240.0f, 0.0f),
            AlignPlaneDestination(Sized(1440.0f, 1080.0f, 240.0f, 0.0f)));
}

TEST(TestPlaneDestination, RaisesAnOddSize)
{
  EXPECT_EQ(Sized(1998.0f, 1124.0f, -38.0f, -22.0f),
            AlignPlaneDestination(Sized(1997.0f, 1123.0f, -38.0f, -22.0f)));
}

TEST(TestPlaneDestination, MovesAnOddOriginToThePixelBefore)
{
  EXPECT_EQ(Sized(2016.0f, 1134.0f, -48.0f, -28.0f),
            AlignPlaneDestination(Sized(2016.0f, 1134.0f, -48.0f, -27.0f)));
  EXPECT_EQ(Sized(640.0f, 360.0f, 100.0f, 50.0f),
            AlignPlaneDestination(Sized(640.0f, 360.0f, 101.0f, 51.0f)));
}

TEST(TestPlaneDestination, DropsTheFractionOfOriginAndSize)
{
  EXPECT_EQ(Sized(958.0f, 538.0f, 122.0f, 224.0f),
            AlignPlaneDestination(CRect(122.9f, 225.9f, 1080.5f, 763.5f)));
}

TEST(TestPlaneDestination, IsItsOwnResult)
{
  const CRect aligned = AlignPlaneDestination(Sized(1997.0f, 1123.0f, -37.0f, -21.0f));

  EXPECT_EQ(Sized(1998.0f, 1124.0f, -38.0f, -22.0f), aligned);
  EXPECT_EQ(aligned, AlignPlaneDestination(aligned));
}
