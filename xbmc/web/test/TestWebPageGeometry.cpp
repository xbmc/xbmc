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
#include "cores/VideoSettings.h"
#include "guilib/test/TestGUIStubs.h"
#include "settings/DisplaySettings.h"
#include "utils/Geometry.h"
#include "web/WebPageGeometry.h"
#include "windowing/GraphicContext.h"

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
// The graphics context of a window system without a mode describes a 1280x720 screen.
class TestWebPageGeometry : public ::testing::Test
{
protected:
  TestWebPageGeometry()
    : m_previous(CServiceBroker::GetWinSystem()),
      m_pixelRatio(CDisplaySettings::GetInstance().GetPixelRatio()),
      m_zoomAmount(CDisplaySettings::GetInstance().GetZoomAmount()),
      m_verticalShift(CDisplaySettings::GetInstance().GetVerticalShift()),
      m_nonLinearStretched(CDisplaySettings::GetInstance().IsNonLinearStretched())
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_winSystem.GetGfxContext().SetViewWindow(0.0f, 0.0f, 1280.0f, 720.0f);
    CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Clear();
  }

  ~TestWebPageGeometry() override
  {
    if (m_previous)
      CServiceBroker::RegisterWinSystem(m_previous);
    else
      CServiceBroker::UnregisterWinSystem();
    CDisplaySettings& display = CDisplaySettings::GetInstance();
    display.SetPixelRatio(m_pixelRatio);
    display.SetZoomAmount(m_zoomAmount);
    display.SetVerticalShift(m_verticalShift);
    display.SetNonLinearStretched(m_nonLinearStretched);
  }

  void SetViewMode(int mode, float pixelRatio = 1.0f, float verticalShift = 0.0f)
  {
    CVideoSettings settings;
    settings.m_ViewMode = mode;
    settings.m_CustomPixelRatio = pixelRatio;
    settings.m_CustomVerticalShift = verticalShift;
    m_geometry.SetVideoSettings(settings);
    m_geometry.SetViewMode(mode);
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previous;
  const float m_pixelRatio;
  const float m_zoomAmount;
  const float m_verticalShift;
  const bool m_nonLinearStretched;
  CWebPageGeometry m_geometry;
};
} // unnamed namespace

TEST_F(TestWebPageGeometry, FitsThePictureToTheScreen)
{
  SetViewMode(ViewModeNormal);

  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(0.0f, 0.0f, 1280.0f, 720.0f));
  EXPECT_EQ(m_geometry.GetPageRect(1024, 768), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
}

TEST_F(TestWebPageGeometry, StretchesThePictureAsAViewModeSays)
{
  SetViewMode(ViewModeNormal);
  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(0.0f, 0.0f, 1280.0f, 720.0f));

  SetViewMode(ViewModeStretch4x3);
  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(160.0f, 0.0f, 1120.0f, 720.0f));

  SetViewMode(ViewModeCustom, 0.75f);
  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
}

TEST_F(TestWebPageGeometry, ShiftsThePictureWithinItsBars)
{
  SetViewMode(ViewModeCustom, 1.0f, 1.0f);

  EXPECT_EQ(m_geometry.GetPageRect(1728, 720), CRect(0.0f, 187.0f, 1280.0f, 720.0f));
}

TEST_F(TestWebPageGeometry, PlacesNoPictureWithoutASize)
{
  SetViewMode(ViewModeNormal);

  EXPECT_TRUE(m_geometry.GetPageRect(0, 1080).IsEmpty());
  EXPECT_TRUE(m_geometry.GetPageRect(1920, 0).IsEmpty());
}

TEST_F(TestWebPageGeometry, LeavesTheDisplaySettingsAlone)
{
  CDisplaySettings& display = CDisplaySettings::GetInstance();
  display.SetPixelRatio(1.1f);
  display.SetZoomAmount(0.9f);
  display.SetVerticalShift(0.25f);
  display.SetNonLinearStretched(true);

  SetViewMode(ViewModeStretch4x3);
  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(160.0f, 0.0f, 1120.0f, 720.0f));

  EXPECT_FLOAT_EQ(display.GetPixelRatio(), 1.1f);
  EXPECT_FLOAT_EQ(display.GetZoomAmount(), 0.9f);
  EXPECT_FLOAT_EQ(display.GetVerticalShift(), 0.25f);
  EXPECT_TRUE(display.IsNonLinearStretched());
}

TEST_F(TestWebPageGeometry, FollowsTheViewWindow)
{
  SetViewMode(ViewModeNormal);
  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(0.0f, 0.0f, 1280.0f, 720.0f));

  m_winSystem.GetGfxContext().SetViewWindow(0.0f, 0.0f, 640.0f, 720.0f);

  EXPECT_EQ(m_geometry.GetPageRect(1920, 1080), CRect(0.0f, 180.0f, 640.0f, 540.0f));
}

TEST_F(TestWebPageGeometry, OffersTheViewSettingsOfAPicture)
{
  EXPECT_TRUE(m_geometry.Supports(RENDERFEATURE_STRETCH));
  EXPECT_TRUE(m_geometry.Supports(RENDERFEATURE_PIXEL_RATIO));
  EXPECT_TRUE(m_geometry.Supports(RENDERFEATURE_VERTICAL_SHIFT));
  EXPECT_FALSE(m_geometry.Supports(RENDERFEATURE_BRIGHTNESS));
}

TEST_F(TestWebPageGeometry, MapsScreenPixelsToTheGui)
{
  RESOLUTION_INFO resolution;
  resolution.iWidth = 1280;
  resolution.iHeight = 720;
  resolution.iScreenWidth = 1920;
  resolution.iScreenHeight = 1080;
  const CRect page(240.0f, 0.0f, 1680.0f, 1080.0f);

  EXPECT_EQ(ScreenPixelsToGui(page, resolution), CRect(160.0f, 0.0f, 1120.0f, 720.0f));

  resolution.iScreenWidth = 0;
  EXPECT_TRUE(ScreenPixelsToGui(page, resolution).IsEmpty());
}

TEST(TestPageSurfaceSize, DrawsTheViewportEvenlyAtTheRectanglesSize)
{
  const CSize plane(1280.0f, 720.0f);

  EXPECT_EQ(PageSurfaceSize(CRect(0.0f, 0.0f, 1920.0f, 1080.0f), plane, CSize(1920.0f, 1080.0f)),
            CSize(1920.0f, 1080.0f));
  EXPECT_EQ(PageSurfaceSize(CRect(0.0f, 12.0f, 1024.0f, 588.0f), plane, CSize(1024.0f, 600.0f)),
            CSize(1024.0f, 576.0f));
  EXPECT_EQ(PageSurfaceSize(CRect(320.0f, 0.0f, 2240.0f, 1080.0f), plane, CSize(2560.0f, 1080.0f)),
            CSize(1920.0f, 1080.0f));
  EXPECT_EQ(PageSurfaceSize(CRect(0.0f, 0.0f, 3840.0f, 2160.0f), plane, CSize(3840.0f, 2160.0f)),
            CSize(3840.0f, 2160.0f));
  EXPECT_EQ(PageSurfaceSize(CRect(0.0f, 12.0f, 1024.0f, 588.0f), CSize(1920.0f, 1080.0f),
                            CSize(1024.0f, 600.0f)),
            CSize(1024.0f, 576.0f));
}

TEST(TestPageSurfaceSize, LeavesAViewModesStretchToTheLayer)
{
  const CSize plane(1280.0f, 720.0f);
  const CSize screen(1920.0f, 1080.0f);

  EXPECT_EQ(PageSurfaceSize(CRect(240.0f, 0.0f, 1680.0f, 1080.0f), plane, screen),
            CSize(1920.0f, 1080.0f));
  EXPECT_EQ(PageSurfaceSize(CRect(-240.0f, -135.0f, 2160.0f, 1215.0f), plane, screen),
            CSize(1920.0f, 1080.0f));
  EXPECT_EQ(PageSurfaceSize(CRect(0.0f, 0.0f, 1024.0f, 600.0f), plane, CSize(1024.0f, 600.0f)),
            CSize(1024.0f, 576.0f));
}

TEST(TestPageSurfaceSize, DrawsAPageWithoutViewportAtItsRectangle)
{
  EXPECT_EQ(PageSurfaceSize(CRect(0.0f, 0.0f, 1024.0f, 600.0f), CSize(), CSize(1024.0f, 600.0f)),
            CSize(1024.0f, 600.0f));
  EXPECT_EQ(
      PageSurfaceSize(CRect(-100.0f, -50.0f, 1124.0f, 650.0f), CSize(), CSize(1024.0f, 600.0f)),
      CSize(1024.0f, 600.0f));
}

TEST(TestPageSurfaceSize, DrawsNothingWithoutARectangleOrScreen)
{
  const CSize plane(1280.0f, 720.0f);

  EXPECT_TRUE(PageSurfaceSize(CRect(), plane, CSize(1920.0f, 1080.0f)).IsZero());
  EXPECT_TRUE(PageSurfaceSize(CRect(0.0f, 0.0f, 1920.0f, 1080.0f), plane, CSize()).IsZero());
}
