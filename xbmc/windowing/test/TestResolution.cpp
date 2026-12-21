/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/test/TestGUIStubs.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/Variant.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"

#include <cmath>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr float HZ_23_976 = 24000.0f / 1001.0f;
constexpr float HZ_47_952 = 48000.0f / 1001.0f;
constexpr float HZ_59_94 = 60000.0f / 1001.0f;
constexpr float HZ_119_88 = 120000.0f / 1001.0f;

constexpr auto SETTING_DOUBLE = "videoscreen.whitelistdoublerefreshrate";
constexpr auto SETTING_PULLDOWN = "videoscreen.whitelistpulldown";
constexpr auto SETTING_HIGHEST = "videoscreen.highestrefreshrate";

//! \brief Exposes the whitelist search, which reads the display modes and settings in place
class CWhitelistSearch : public CResolutionUtils
{
public:
  using CResolutionUtils::FindResolutionFromWhitelist;
};

//! \brief Renders the GUI top and bottom, as for a frame-packed 3D mode
class CTopBottomGraphicContext : public CGraphicContext
{
public:
  CTopBottomGraphicContext() { m_stereoMode = RenderStereoMode::SPLIT_HORIZONTAL; }
};

class CWhitelistWinSystem : public KODI::GUILIB::TEST::CTestWinSystem
{
public:
  void RenderTopBottom() { m_gfxContext = std::make_unique<CTopBottomGraphicContext>(); }
};

testing::AssertionResult IsMode(const RESOLUTION_INFO& info,
                                int width,
                                int height,
                                float refreshRate)
{
  if (info.iScreenWidth == width && info.iScreenHeight == height &&
      std::abs(info.fRefreshRate - refreshRate) < 0.001f)
    return testing::AssertionSuccess();

  return testing::AssertionFailure() << "chose " << info.iScreenWidth << "x" << info.iScreenHeight
                                     << " @ " << info.fRefreshRate;
}
} // namespace

//! \brief Display modes, a GUI resolution and whitelist settings, all put back afterwards
class TestResolutionWhitelist : public testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_savedDesktop = CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP);
    m_savedCurrent = CDisplaySettings::GetInstance().GetCurrentResolution();
    m_savedWhitelist = m_settings->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST);
    m_savedDouble = m_settings->GetBool(SETTING_DOUBLE);
    m_savedPulldown = m_settings->GetBool(SETTING_PULLDOWN);
    m_savedHighest = m_settings->GetBool(SETTING_HIGHEST);
    CDisplaySettings::GetInstance().ClearCustomResolutions();
  }

  void TearDown() override
  {
    m_settings->SetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST, m_savedWhitelist);
    m_settings->SetBool(SETTING_DOUBLE, m_savedDouble);
    m_settings->SetBool(SETTING_PULLDOWN, m_savedPulldown);
    m_settings->SetBool(SETTING_HIGHEST, m_savedHighest);
    CDisplaySettings::GetInstance().ClearCustomResolutions();
    CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP) = m_savedDesktop;
    CDisplaySettings::GetInstance().SetCurrentResolution(m_savedCurrent);
    CServiceBroker::UnregisterWinSystem();
  }

  static RESOLUTION AddMode(int width,
                            int height,
                            float refreshRate,
                            unsigned int flags = D3DPRESENTFLAG_PROGRESSIVE)
  {
    RESOLUTION_INFO info(width, height);
    info.fRefreshRate = refreshRate;
    info.dwFlags = flags;
    CDisplaySettings::GetInstance().AddResolutionInfo(info);
    return static_cast<RESOLUTION>(CDisplaySettings::GetInstance().ResolutionInfoSize() - 1);
  }

  static void SetGuiResolution(RESOLUTION res)
  {
    CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP) =
        CDisplaySettings::GetInstance().GetResolutionInfo(res);
    CDisplaySettings::GetInstance().SetCurrentResolution(res);
  }

  //! \param modes the user whitelist, empty for the default one
  bool SetWhitelist(const std::vector<RESOLUTION>& modes,
                    bool doubleRate,
                    bool pulldown,
                    bool highest = false) const
  {
    std::vector<CVariant> list;
    for (const RESOLUTION res : modes)
      list.emplace_back(CDisplaySettings::GetInstance().GetStringFromRes(res));

    return m_settings->SetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST, list) &&
           m_settings->SetBool(SETTING_DOUBLE, doubleRate) &&
           m_settings->SetBool(SETTING_PULLDOWN, pulldown) &&
           m_settings->SetBool(SETTING_HIGHEST, highest);
  }

  //! \brief The mode chosen for a video, searching from the mode the display is in
  static RESOLUTION_INFO Choose(float fps, int width, int height, RESOLUTION displayMode)
  {
    RESOLUTION res = displayMode;
    CWhitelistSearch::FindResolutionFromWhitelist(fps, width, height, false, res);
    return CDisplaySettings::GetInstance().GetResolutionInfo(res);
  }

  void RenderTopBottom() { m_winSystem.RenderTopBottom(); }

  const std::shared_ptr<CSettings> m_settings{
      CServiceBroker::GetSettingsComponent()->GetSettings()};

private:
  CWhitelistWinSystem m_winSystem;
  RESOLUTION_INFO m_savedDesktop;
  RESOLUTION m_savedCurrent{RES_DESKTOP};
  std::vector<CVariant> m_savedWhitelist;
  bool m_savedDouble{false};
  bool m_savedPulldown{false};
  bool m_savedHighest{false};
};

// A declared shape is a statement about how the layout is meant to be seen, and DisplayRatio() is
// what selection and the proportions hold both compare against. The two must agree, or a variant
// competes and holds at a shape nobody stated.
TEST(TestResolution, DeclaredShapeIsTheShapeReported)
{
  const RESOLUTION_INFO wide(2560, 1080, 21.0f / 9.0f);

  EXPECT_NEAR(wide.DisplayRatio(), 21.0f / 9.0f, 0.001f);
}

TEST(TestResolution, PixelsAgreeingWithTheDeclarationNeedNoCorrection)
{
  const RESOLUTION_INFO square(1920, 1080, 16.0f / 9.0f);

  EXPECT_NEAR(square.fPixelRatio, 1.0f, 0.001f);
  EXPECT_NEAR(square.DisplayRatio(), 16.0f / 9.0f, 0.001f);
}

// Estuary's own 21:9 variant, which is self-contradictory - 2560x1080 is 2.370 and 21:9 is 2.333 -
// and is why both a 2.35 and a 2.40 raster select it while only one of them fills.
TEST(TestResolution, AnamorphicDeclarationCorrectsRatherThanCompounds)
{
  const RESOLUTION_INFO estuaryWide(2560, 1080, 21.0f / 9.0f);

  // The correction is the declared shape over the pixel shape, so it undoes the difference.
  EXPECT_NEAR(estuaryWide.fPixelRatio, (21.0f / 9.0f) / (2560.0f / 1080.0f), 0.001f);

  // Not (w/h) squared over the declaration, which is 2.408 - a shape nothing declared.
  EXPECT_LT(estuaryWide.DisplayRatio(), 2.4f);
}

// A declared shape that is not in the vocabulary is still a shape. Estuary's own widest layout
// is 2.37, which no entry names, and it has to compete at 2.37 rather than at a nearby entry.
TEST(TestResolution, AShapeOutsideTheVocabularyIsHonouredAsDeclared)
{
  const RESOLUTION_INFO odd(2560, 1080, 2.37f);

  EXPECT_NEAR(odd.DisplayRatio(), 2.37f, 0.001f);
}

// Declaring nothing means the pixels are the shape, which is what every skin shipping one
// resolution relies on.
TEST(TestResolution, NoDeclarationMeansThePixelsAreTheShape)
{
  const RESOLUTION_INFO plain(1920, 1080);

  EXPECT_NEAR(plain.fPixelRatio, 1.0f, 0.001f);
  EXPECT_NEAR(plain.DisplayRatio(), 1920.0f / 1080.0f, 0.001f);
}

// The default whitelist is the modes at least as big as the GUI resolution. The display can be in
// a bigger mode when the search starts: "adjust refresh rate on start" stays in the last video's
// mode after playback, and a renderer reconfigure searches again from the mode playback started
// in. Measured from that mode, the list loses every mode the video fits.
TEST_F(TestResolutionWhitelist, DefaultWhitelistStartsAtTheGuiResolution)
{
  AddMode(1920, 1080, 50.0f);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  const RESOLUTION uhdFilm = AddMode(3840, 2160, HZ_23_976);
  AddMode(3840, 2160, 50.0f);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({}, false, false));

  EXPECT_TRUE(IsMode(Choose(50.0f, 1920, 1080, gui), 1920, 1080, 50.0f));

  // still in the mode a 4K film was played in
  EXPECT_TRUE(IsMode(Choose(50.0f, 1920, 1080, uhdFilm), 1920, 1080, 50.0f));
}

// When no mode fits the video, the fallback is the GUI resolution at a matching rate (1x, 2x, 2.5x).
// A mode only as wide as the GUI resolution is a different resolution.
TEST_F(TestResolutionWhitelist, DesktopFallbackMatchesTheHeightToo)
{
  const RESOLUTION wuxga50 = AddMode(1920, 1200, 50.0f);
  const RESOLUTION wuxga5994 = AddMode(1920, 1200, HZ_59_94);
  const RESOLUTION fhd50 = AddMode(1920, 1080, 50.0f);
  const RESOLUTION fhd5994 = AddMode(1920, 1080, HZ_59_94);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({wuxga50, wuxga5994, fhd50, fhd5994, gui}, true, true));

  EXPECT_TRUE(IsMode(Choose(50.0f, 1280, 720, gui), 1920, 1080, 50.0f));
  EXPECT_TRUE(IsMode(Choose(25.0f, 1280, 720, gui), 1920, 1080, 50.0f));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1280, 720, gui), 1920, 1080, HZ_59_94));
}

// 3:2 pulldown judders. An exact rate at the GUI resolution is worth more than the video's own
// size at a pulldown rate.
TEST_F(TestResolutionWhitelist, PulldownComesAfterTheGuiResolutionAtAnExactRate)
{
  const RESOLUTION uhdFilm = AddMode(3840, 2160, HZ_23_976);
  const RESOLUTION gui = AddMode(3840, 2160, 60.0f);
  const RESOLUTION uhd5994 = AddMode(3840, 2160, HZ_59_94);
  const RESOLUTION fhd47952 = AddMode(1920, 1080, HZ_47_952);
  const RESOLUTION fhd5994 = AddMode(1920, 1080, HZ_59_94);
  SetGuiResolution(gui);

  ASSERT_TRUE(SetWhitelist({uhdFilm, gui, fhd5994}, false, true));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 3840, 2160, HZ_23_976));

  // a double rate shows every frame twice, so the video's size still comes first
  ASSERT_TRUE(SetWhitelist({uhdFilm, gui, fhd47952, fhd5994}, true, true));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 1920, 1080, HZ_47_952));

  // and pulldown at the video's size is still preferred to pulldown at the GUI resolution
  ASSERT_TRUE(SetWhitelist({gui, uhd5994, fhd5994}, false, true));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 1920, 1080, HZ_59_94));
}

// The default whitelist starts at the GUI resolution, so there the video's size at a pulldown rate
// only exists for videos bigger than the GUI. The GUI resolution at the exact rate comes first too.
TEST_F(TestResolutionWhitelist, DefaultWhitelistPullsDownOnlyWithoutAnExactRate)
{
  AddMode(1920, 1080, HZ_23_976);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  AddMode(3840, 2160, HZ_59_94);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({}, false, false));

  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 3840, 2160, gui), 1920, 1080, HZ_23_976));
}

// Without a whitelist the double and pulldown rates are always allowed, so their switches are
// hidden rather than shown switched off.
TEST_F(TestResolutionWhitelist, RateSwitchesShowOnlyWithAWhitelist)
{
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);

  ASSERT_TRUE(SetWhitelist({}, false, false));
  EXPECT_FALSE(m_settings->GetSetting(SETTING_DOUBLE)->IsVisible());
  EXPECT_FALSE(m_settings->GetSetting(SETTING_PULLDOWN)->IsVisible());

  ASSERT_TRUE(SetWhitelist({gui}, false, false));
  EXPECT_TRUE(m_settings->GetSetting(SETTING_DOUBLE)->IsVisible());
  EXPECT_TRUE(m_settings->GetSetting(SETTING_PULLDOWN)->IsVisible());
}

// The highest refresh rate is the highest whole multiple of the frame rate, the exact rate
// included.
TEST_F(TestResolutionWhitelist, HighestRefreshRateIsTheHighestWholeMultiple)
{
  AddMode(1920, 1080, HZ_23_976);
  AddMode(1920, 1080, 50.0f);
  AddMode(1920, 1080, HZ_59_94);
  AddMode(1920, 1080, 100.0f);
  AddMode(1920, 1080, HZ_119_88);
  AddMode(1920, 1080, 120.0f);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);

  ASSERT_TRUE(SetWhitelist({}, false, false, false));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 1920, 1080, HZ_23_976));
  EXPECT_TRUE(IsMode(Choose(25.0f, 1920, 1080, gui), 1920, 1080, 50.0f));

  ASSERT_TRUE(SetWhitelist({}, false, false, true));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 1920, 1080, HZ_119_88));
  EXPECT_TRUE(IsMode(Choose(24.0f, 1920, 1080, gui), 1920, 1080, 120.0f));
  EXPECT_TRUE(IsMode(Choose(25.0f, 1920, 1080, gui), 1920, 1080, 100.0f));
  EXPECT_TRUE(IsMode(Choose(50.0f, 1920, 1080, gui), 1920, 1080, 100.0f));
}

// It applies to a user whitelist too, without double refresh rates switched on.
TEST_F(TestResolutionWhitelist, HighestRefreshRateWithAWhitelist)
{
  const RESOLUTION film = AddMode(1920, 1080, HZ_23_976);
  const RESOLUTION fast = AddMode(1920, 1080, HZ_119_88);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);

  ASSERT_TRUE(SetWhitelist({film, fast, gui}, false, false, false));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 1920, 1080, HZ_23_976));

  ASSERT_TRUE(SetWhitelist({film, fast, gui}, false, false, true));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1920, 1080, gui), 1920, 1080, HZ_119_88));
}

// The mode that fits the video best still comes first, the highest rate decides between the
// modes that fit it equally well.
TEST_F(TestResolutionWhitelist, HighestRefreshRateKeepsTheBestFit)
{
  AddMode(3840, 2160, 24.0f);
  AddMode(4096, 2160, 120.0f);
  const RESOLUTION gui = AddMode(3840, 2160, 60.0f);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({}, false, false, true));

  EXPECT_TRUE(IsMode(Choose(24.0f, 3840, 2160, gui), 3840, 2160, 24.0f));
}

// No mode fits the video: the GUI resolution, at its highest multiple.
TEST_F(TestResolutionWhitelist, HighestRefreshRateAtTheGuiResolution)
{
  AddMode(1920, 1080, HZ_23_976);
  AddMode(1920, 1080, 48000.0f / 1001.0f);
  AddMode(1920, 1080, HZ_119_88);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);

  ASSERT_TRUE(SetWhitelist({}, false, false, false));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1280, 720, gui), 1920, 1080, HZ_23_976));

  ASSERT_TRUE(SetWhitelist({}, false, false, true));
  EXPECT_TRUE(IsMode(Choose(HZ_23_976, 1280, 720, gui), 1920, 1080, HZ_119_88));
}

// Only 2D video uses it. 3D video, and the GUI when its 3D mode changes, keep the exact rate.
TEST_F(TestResolutionWhitelist, HighestRefreshRateIsFor2DVideoOnly)
{
  AddMode(1920, 1080, HZ_23_976);
  AddMode(1920, 1080, HZ_119_88);
  AddMode(1920, 1080, 120.0f);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({}, false, false, true));

  const auto choose = [](float fps, bool is3D, bool allowHighest)
  {
    return CDisplaySettings::GetInstance().GetResolutionInfo(
        CResolutionUtils::ChooseBestResolution(fps, 1920, 1080, is3D, allowHighest));
  };

  EXPECT_TRUE(IsMode(choose(HZ_23_976, false, true), 1920, 1080, HZ_119_88));
  EXPECT_TRUE(IsMode(choose(HZ_23_976, true, true), 1920, 1080, HZ_23_976));
  EXPECT_TRUE(IsMode(choose(60.0f, false, false), 1920, 1080, 60.0f));
}

// The highest refresh rate shows with or without a whitelist. It allows double refresh rates, so
// that switch is hidden while it is on.
TEST_F(TestResolutionWhitelist, HighestRefreshRateHidesTheDoubleSwitch)
{
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  SetGuiResolution(gui);

  ASSERT_TRUE(SetWhitelist({}, false, false, false));
  EXPECT_TRUE(m_settings->GetSetting(SETTING_HIGHEST)->IsVisible());

  ASSERT_TRUE(SetWhitelist({gui}, false, false, false));
  EXPECT_TRUE(m_settings->GetSetting(SETTING_HIGHEST)->IsVisible());
  EXPECT_TRUE(m_settings->GetSetting(SETTING_DOUBLE)->IsVisible());

  ASSERT_TRUE(SetWhitelist({gui}, false, false, true));
  EXPECT_FALSE(m_settings->GetSetting(SETTING_DOUBLE)->IsVisible());
  EXPECT_TRUE(m_settings->GetSetting(SETTING_PULLDOWN)->IsVisible());
}

// When no mode matches, the display goes back to the GUI resolution rather than staying in the
// mode a disc menu or an earlier video left it in.
TEST_F(TestResolutionWhitelist, NoMatchFallsBackToTheGuiResolution)
{
  AddMode(1920, 1080, 50.0f);
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  const RESOLUTION menu = AddMode(3840, 2160, 24.0f);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({}, false, false));

  EXPECT_TRUE(IsMode(Choose(HZ_59_94, 1920, 1080, menu), 1920, 1080, 60.0f));
}

// The fallback does not replace a frame-packed 3D mode with the 2D GUI mode, including while the
// GUI is rendered top and bottom for it.
TEST_F(TestResolutionWhitelist, NoMatchKeepsA3DMode)
{
  const RESOLUTION gui = AddMode(1920, 1080, 60.0f);
  const RESOLUTION framePacked = AddMode(1920, 2205, 24.0f, D3DPRESENTFLAG_MODE3DTB);
  SetGuiResolution(gui);
  ASSERT_TRUE(SetWhitelist({}, false, false));

  EXPECT_TRUE(IsMode(Choose(HZ_59_94, 1920, 1080, framePacked), 1920, 2205, 24.0f));

  RenderTopBottom();
  EXPECT_TRUE(IsMode(Choose(HZ_59_94, 1920, 1080, framePacked), 1920, 2205, 24.0f));
}
