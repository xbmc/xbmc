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
#include "cores/VideoPlayer/VideoRenderers/test/TestRenderer.h"
#include "cores/VideoSettings.h"
#include "guilib/test/TestGUIStubs.h"
#include "settings/DisplaySettings.h"
#include "utils/Geometry.h"
#include "windowing/GraphicContext.h"

#include <gtest/gtest.h>

using KODI::VIDEO::TEST::CTestRenderer;

namespace
{
// The graphics context of a window system without a mode describes a 1280x720 screen whose GUI
// is in screen pixels.
class TestBaseRendererPlacedWindow : public ::testing::Test
{
protected:
  TestBaseRendererPlacedWindow()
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

  ~TestBaseRendererPlacedWindow() override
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

  CGraphicContext& Context() { return m_winSystem.GetGfxContext(); }

  static CRect LayOut(unsigned int width, unsigned int height, int viewMode)
  {
    CVideoSettings settings;
    settings.m_ViewMode = viewMode;
    settings.m_CustomPixelRatio = 0.75f;
    settings.m_CustomVerticalShift = 1.0f;
    CTestRenderer renderer;
    renderer.SetPicture(width, height);
    renderer.SetVideoSettings(settings);
    renderer.SetViewMode(viewMode);
    return renderer.LayOut();
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previous;
  const float m_pixelRatio;
  const float m_zoomAmount;
  const float m_verticalShift;
  const bool m_nonLinearStretched;
};
} // unnamed namespace

TEST_F(TestBaseRendererPlacedWindow, FillsThePlacedWindowWhateverItsShape)
{
  Context().SetFullScreenVideo(true);

  for (const CRect& window :
       {CRect(640.0f, 0.0f, 1280.0f, 360.0f), CRect(640.0f, 0.0f, 1120.0f, 360.0f)})
  {
    Context().SetPlacedVideoWindow(window);
    for (const int mode : {ViewModeNormal, ViewModeStretch4x3, ViewModeStretch16x9,
                           ViewModeOriginal, ViewModeCustom, ViewModeStretchToFill})
    {
      EXPECT_EQ(LayOut(1920, 1080, mode), window) << mode;
      EXPECT_EQ(LayOut(1440, 1080, mode), window) << mode;
    }
  }
}

TEST_F(TestBaseRendererPlacedWindow, PlacesOnlyFullScreenVideo)
{
  Context().SetPlacedVideoWindow(CRect(640.0f, 0.0f, 1280.0f, 360.0f));

  EXPECT_TRUE(Context().GetPlacedVideoWindow().IsEmpty());
  EXPECT_EQ(LayOut(1920, 1080, ViewModeStretch4x3), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
}

TEST_F(TestBaseRendererPlacedWindow, LaysTheVideoOutAsTheViewSettingsSayOnceCleared)
{
  Context().SetFullScreenVideo(true);
  const CRect unplaced = LayOut(1920, 1080, ViewModeStretch4x3);
  CVideoSettings settings;
  settings.m_ViewMode = ViewModeStretch4x3;
  CTestRenderer renderer;
  renderer.SetPicture(1920, 1080);
  renderer.SetVideoSettings(settings);
  renderer.SetViewMode(ViewModeStretch4x3);

  Context().SetPlacedVideoWindow(CRect(640.0f, 0.0f, 1280.0f, 360.0f));
  EXPECT_EQ(renderer.LayOut(), CRect(640.0f, 0.0f, 1280.0f, 360.0f));
  Context().SetPlacedVideoWindow({});

  EXPECT_TRUE(Context().GetPlacedVideoWindow().IsEmpty());
  EXPECT_EQ(renderer.LayOut(), unplaced);
}

TEST_F(TestBaseRendererPlacedWindow, LeavesTheViewWindowAlone)
{
  Context().SetFullScreenVideo(true);
  const CRect view = Context().GetViewWindow();

  Context().SetPlacedVideoWindow(CRect(640.0f, 0.0f, 1280.0f, 360.0f));

  EXPECT_EQ(Context().GetViewWindow(), view);
  EXPECT_EQ(Context().GetPlacedVideoWindow(), CRect(640.0f, 0.0f, 1280.0f, 360.0f));
}
