/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebPointer.h"

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
// a 1280x720 page letterboxed into the middle of a 1920x1200 GUI
const CRect AREA(0.0f, 60.0f, 1920.0f, 1140.0f);
} // unnamed namespace

TEST(TestWebPointer, MapsAPointOfTheAreaToTheView)
{
  const WebViewPoint centre = WebViewPointAt(AREA, 1280.0f, 720.0f, CPoint(960.0f, 600.0f));
  EXPECT_TRUE(centre.inside);
  EXPECT_FLOAT_EQ(centre.point.x, 640.0f);
  EXPECT_FLOAT_EQ(centre.point.y, 360.0f);

  const WebViewPoint corner = WebViewPointAt(AREA, 1280.0f, 720.0f, CPoint(0.0f, 60.0f));
  EXPECT_TRUE(corner.inside);
  EXPECT_FLOAT_EQ(corner.point.x, 0.0f);
  EXPECT_FLOAT_EQ(corner.point.y, 0.0f);
}

TEST(TestWebPointer, MapsAPointOutsideTheAreaBeyondTheView)
{
  const WebViewPoint above = WebViewPointAt(AREA, 1280.0f, 720.0f, CPoint(960.0f, 30.0f));
  EXPECT_FALSE(above.inside);
  EXPECT_FLOAT_EQ(above.point.y, -20.0f);
  EXPECT_FALSE(WebViewPointAt(AREA, 1280.0f, 720.0f, CPoint(960.0f, 1140.0f)).inside);
  EXPECT_FALSE(WebViewPointAt(CRect(), 1280.0f, 720.0f, CPoint(0.0f, 0.0f)).inside);
}
