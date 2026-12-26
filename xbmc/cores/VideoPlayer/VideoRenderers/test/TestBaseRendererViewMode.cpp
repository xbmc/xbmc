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
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/test/TestRenderer.h"
#include "cores/VideoSettings.h"
#include "guilib/test/TestGUIStubs.h"
#include "settings/DisplaySettings.h"
#include "utils/Geometry.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"

#include <gtest/gtest.h>

using KODI::VIDEO::TEST::CTestRenderer;

namespace
{
class CTestRendererOwnGeometry : public CTestRenderer
{
protected:
  void SetViewModeGeometry(const ViewModeGeometry& geometry) override { m_geometry = geometry; }
  ViewModeGeometry GetViewModeGeometry() const override { return m_geometry; }

private:
  ViewModeGeometry m_geometry;
};

RESOLUTION_INFO MakeInfo(int width, int height)
{
  RESOLUTION_INFO info(width, height);
  info.Overscan.left = 0;
  info.Overscan.top = 0;
  info.Overscan.right = width;
  info.Overscan.bottom = height;
  info.fPixelRatio = 1.0f;
  return info;
}

CVideoSettings CustomSettings()
{
  CVideoSettings settings;
  settings.m_CustomPixelRatio = 1.2f;
  settings.m_CustomVerticalShift = 0.5f;
  settings.m_CustomNonLinStretch = true;
  return settings;
}

ViewModeGeometry DisplayGeometry()
{
  const CDisplaySettings& display = CDisplaySettings::GetInstance();
  return {display.GetZoomAmount(), display.GetPixelRatio(), display.GetVerticalShift(),
          display.IsNonLinearStretched()};
}

void SetDisplayGeometry(const ViewModeGeometry& geometry)
{
  CDisplaySettings& display = CDisplaySettings::GetInstance();
  display.SetZoomAmount(geometry.zoomAmount);
  display.SetPixelRatio(geometry.pixelRatio);
  display.SetVerticalShift(geometry.verticalShift);
  display.SetNonLinearStretched(geometry.nonLinearStretch);
}

void ExpectGeometry(const ViewModeGeometry& geometry, const ViewModeGeometry& expected)
{
  EXPECT_FLOAT_EQ(geometry.zoomAmount, expected.zoomAmount);
  EXPECT_FLOAT_EQ(geometry.pixelRatio, expected.pixelRatio);
  EXPECT_FLOAT_EQ(geometry.verticalShift, expected.verticalShift);
  EXPECT_EQ(geometry.nonLinearStretch, expected.nonLinearStretch);
}

// A 2.4:1 picture on a 1920x1080 screen, 800 lines high unless a test says otherwise
ViewModeGeometry ScopeGeometry(int viewMode, bool shapeStated = false, unsigned int height = 800)
{
  return CBaseRenderer::ViewModeGeometryFor(viewMode, 2.4f, height, MakeInfo(1920, 1080),
                                            CustomSettings(), shapeStated, ViewModeNormal);
}

// The graphics context of a window system without a mode describes a 1280x720 screen.
class TestBaseRendererViewMode : public ::testing::Test
{
protected:
  TestBaseRendererViewMode()
    : m_previous(CServiceBroker::GetWinSystem()),
      m_saved(DisplayGeometry())
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_winSystem.GetGfxContext().SetViewWindow(0.0f, 0.0f, 1280.0f, 720.0f);
    CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Clear();
  }

  ~TestBaseRendererViewMode() override
  {
    if (m_previous)
      CServiceBroker::RegisterWinSystem(m_previous);
    else
      CServiceBroker::UnregisterWinSystem();
    SetDisplayGeometry(m_saved);
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previous;
  const ViewModeGeometry m_saved;
};
} // unnamed namespace

TEST_F(TestBaseRendererViewMode, GivesEachViewModeItsGeometry)
{
  ExpectGeometry(ScopeGeometry(ViewModeNormal), {});
  ExpectGeometry(ScopeGeometry(ViewModeStretch4x3), {1.0f, (4.0f / 3.0f) / 2.4f});
  ExpectGeometry(ScopeGeometry(ViewModeStretch16x9), {1.0f, (1920.0f / 1080.0f) / 2.4f});
  ExpectGeometry(ScopeGeometry(ViewModeOriginal, false, 400), {0.5f, 1.0f});
  ExpectGeometry(ScopeGeometry(ViewModeCustom), {1.0f, 1.2f, 0.5f, true});
  ExpectGeometry(ScopeGeometry(ViewModeStretchToFill), {});
}

TEST_F(TestBaseRendererViewMode, ShowsAStatedShapeInNormalOrCustom)
{
  ExpectGeometry(ScopeGeometry(ViewModeStretch4x3, true), {});
  ExpectGeometry(ScopeGeometry(ViewModeCustom, true), {1.0f, 1.2f, 0.5f, true});
}

TEST_F(TestBaseRendererViewMode, StretchesA43PictureAsTheSettingSays)
{
  const RESOLUTION_INFO info = MakeInfo(1920, 1080);

  ExpectGeometry(CBaseRenderer::ViewModeGeometryFor(ViewModeNormal, 4.0f / 3.0f, 1080, info, {},
                                                    false, ViewModeStretch16x9),
                 {1.0f, (1920.0f / 1080.0f) / (4.0f / 3.0f)});
  ExpectGeometry(CBaseRenderer::ViewModeGeometryFor(ViewModeNormal, 4.0f / 3.0f, 1080, info, {},
                                                    true, ViewModeStretch16x9),
                 {});
}

TEST_F(TestBaseRendererViewMode, LeavesTheDisplaySettingsAlone)
{
  const ViewModeGeometry before{0.9f, 1.1f, 0.25f, true};
  SetDisplayGeometry(before);

  ScopeGeometry(ViewModeStretch4x3);

  ExpectGeometry(DisplayGeometry(), before);
}

TEST_F(TestBaseRendererViewMode, KeepsTheGeometryOfKodisPlaybackInTheDisplaySettings)
{
  const RESOLUTION_INFO info = m_winSystem.GetGfxContext().GetResInfo();

  for (const int mode : {ViewModeNormal, ViewModeStretch4x3, ViewModeCustom, ViewModeStretchToFill})
  {
    CTestRenderer renderer;
    renderer.SetPicture(1920, 800);
    renderer.SetVideoSettings(CustomSettings());

    renderer.SetViewMode(mode);

    ExpectGeometry(DisplayGeometry(),
                   CBaseRenderer::ViewModeGeometryFor(mode, 2.4f, 800, info, CustomSettings(),
                                                      false, ViewModeNormal));
  }
}

TEST_F(TestBaseRendererViewMode, LaysAPictureOutWithItsOwnGeometry)
{
  const ViewModeGeometry before{0.9f, 1.1f, 0.25f, true};
  SetDisplayGeometry(before);
  CTestRendererOwnGeometry renderer;
  renderer.SetPicture(1280, 720);

  renderer.SetViewMode(ViewModeStretch4x3);

  EXPECT_EQ(renderer.LayOut(), CRect(160.0f, 0.0f, 1120.0f, 720.0f));
  ExpectGeometry(DisplayGeometry(), before);
}
