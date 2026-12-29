/*
 *  Copyright (C) 2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "guilib/GUIAction.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIControlFactory.h"
#include "guilib/GUIFont.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUIListItemLayout.h"
#include "guilib/GUITextBox.h"
#include "guilib/GUITexture.h"
#include "guilib/Tween.h"
#include "guilib/VisibleEffect.h"
#include "guilib/guiinfo/GUIInfoLabel.h"
#include "guilib/listproviders/DirectoryProvider.h"
#include "guilib/listproviders/MultiProvider.h"
#include "guilib/listproviders/StaticProvider.h"
#include "guilib/test/TestGUIStubs.h"
#include "language/LanguageLoader.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/SystemInfo.h"
#include "utils/TransformMatrix.h"
#include "utils/XBMCTinyXML2.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <limits>
#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace KODI;

class CGFTestable : public CGUIControlFactory
{
public:
  static std::string GetType(const tinyxml2::XMLElement* pControlNode)
  {
    return CGUIControlFactory::GetType(pControlNode);
  }

  static bool GetIntRange(const tinyxml2::XMLNode* pRootNode,
                          const char* strTag,
                          int& iMinValue,
                          int& iMaxValue,
                          int& iIntervalValue)
  {
    return CGUIControlFactory::GetIntRange(pRootNode, strTag, iMinValue, iMaxValue, iIntervalValue);
  }

  static bool GetFloatRange(const tinyxml2::XMLNode* pRootNode,
                            const char* strTag,
                            float& fMinValue,
                            float& fMaxValue,
                            float& fIntervalValue)
  {
    return CGUIControlFactory::GetFloatRange(pRootNode, strTag, fMinValue, fMaxValue,
                                             fIntervalValue);
  }

  static bool GetPosition(const tinyxml2::XMLNode* node,
                          const char* tag,
                          const float parentSize,
                          float& value)
  {
    return CGUIControlFactory::GetPosition(node, tag, parentSize, value);
  }

  static bool GetDimension(const tinyxml2::XMLNode* node,
                           const char* strTag,
                           const float parentSize,
                           float& value,
                           float& min)
  {
    return CGUIControlFactory::GetDimension(node, strTag, parentSize, value, min);
  }

  static bool GetDimensions(const tinyxml2::XMLNode* node,
                            const char* leftTag,
                            const char* rightTag,
                            const char* centerLeftTag,
                            const char* centerRightTag,
                            const char* widthTag,
                            const float parentSize,
                            float& left,
                            float& width,
                            float& min_width)
  {
    return CGUIControlFactory::GetDimensions(node, leftTag, rightTag, centerLeftTag, centerRightTag,
                                             widthTag, parentSize, left, width, min_width);
  }

  static bool GetMovingSpeedConfig(const tinyxml2::XMLNode* pRootNode,
                                   const char* strTag,
                                   UTILS::MOVING_SPEED::MapEventConfig& movingSpeedCfg)
  {
    return CGUIControlFactory::GetMovingSpeedConfig(pRootNode, strTag, movingSpeedCfg);
  }

  static bool GetConditionalVisibility(const tinyxml2::XMLNode* control,
                                       std::string& condition,
                                       std::string& allowHiddenFocus)
  {
    return CGUIControlFactory::GetConditionalVisibility(control, condition, allowHiddenFocus);
  }

  static bool GetString(const tinyxml2::XMLNode* pRootNode,
                        const char* strTag,
                        std::string& strString)
  {
    return CGUIControlFactory::GetString(pRootNode, strTag, strString);
  }
};

namespace
{

using namespace std::string_literals;

class CGUITestColorManager : public CGUIColorManager
{
public:
  CGUITestColorManager()
  {
    CXBMCTinyXML2 xmlDoc;
    xmlDoc.Parse(R"(<colors>
                      <color name="white">ffffffff</color>
                      <color name="black">00000000</color>
                      <color name="navy">ff000080</color>
                    </colors>)"s);
    LoadXML(xmlDoc);
  }
};

class CGUITestComponent : public CGUIComponent
{
public:
  CGUITestComponent() : CGUIComponent(false)
  {
    m_guiColorManager = std::make_unique<CGUITestColorManager>();
    m_guiInfoManager = std::make_unique<CGUIInfoManager>();
    CServiceBroker::RegisterGUI(this);
  }
};

struct ActionsTest
{
  std::string def;
  std::vector<CGUIAction::CExecutableAction> actions;
  bool result = true;
};

class TestGetActions : public testing::WithParamInterface<ActionsTest>, public testing::Test
{
};

const auto ActionsTests = std::array{
    ActionsTest{R"(<root>
                     <test condition="foo">bar</test>
                     <test condition="bar">foo</test>
                   </root>)"s,
                {{"foo"s, "bar"s}, {"bar"s, "foo"s}}},
    ActionsTest{R"(<root><test>bar</test></root>)"s, {{""s, "bar"s}}},
    ActionsTest{R"(<root><test/></root>)"s, {}, false},
    ActionsTest{R"(<root/>)"s, {}, false},
};

struct AlignmentTest
{
  std::string def;
  uint32_t align;
  bool result = true;
};

class TestGetAlignment : public testing::WithParamInterface<AlignmentTest>, public testing::Test
{
};

const auto AlignmentTests = std::array{
    AlignmentTest{R"(<root><test>right</test></root>)"s, XBFONT_RIGHT},
    AlignmentTest{R"(<root><test>bottom</test></root>)"s, XBFONT_RIGHT},
    AlignmentTest{R"(<root><test>center</test></root>)"s, XBFONT_CENTER_X},
    AlignmentTest{R"(<root><test>justify</test></root>)"s, XBFONT_JUSTIFIED},
    AlignmentTest{R"(<root><test>start</test></root>)"s, XBFONT_START},
    AlignmentTest{R"(<root><test>left</test></root>)"s, XBFONT_LEFT},
    AlignmentTest{R"(<root><test>foo</test></root>)"s, XBFONT_LEFT},
    AlignmentTest{R"(<root><test/></root>)"s, 0, false},
    AlignmentTest{R"(<root/>)"s, 0, false},
};

class TestGetLabelAlignmentY : public testing::WithParamInterface<AlignmentTest>,
                               public testing::Test
{
};

const auto LabelAlignmentYTests = std::array{
    AlignmentTest{R"(<root><test>top</test></root>)"s, 0},
    AlignmentTest{R"(<root><test>center</test></root>)"s, XBFONT_CENTER_Y},
    AlignmentTest{R"(<root><test>bottom</test></root>)"s, 0},
    AlignmentTest{R"(<root><test/></root>)"s, std::numeric_limits<uint32_t>::max(), false},
    AlignmentTest{R"(<root/>)"s, std::numeric_limits<uint32_t>::max(), false},
};

struct AspectRatioTest
{
  std::string def;
  CAspectRatio ratio;
  bool result = true;
};

class TestAspectRatio : public testing::WithParamInterface<AspectRatioTest>, public testing::Test
{
};

const auto AspectRatioTests = std::array{
    AspectRatioTest{R"(<root><test align="center">keep</test></root>)"s,
                    {CAspectRatio::KEEP, ASPECT_ALIGN_CENTER, true}},
    AspectRatioTest{R"(<root><test align="right">scale</test></root>)"s,
                    {CAspectRatio::SCALE, ASPECT_ALIGN_RIGHT, true}},
    AspectRatioTest{R"(<root><test align="left">center</test></root>)"s,
                    {CAspectRatio::CENTER, ASPECT_ALIGN_LEFT, true}},
    AspectRatioTest{R"(<root><test align="center">stretch</test></root>)"s,
                    {CAspectRatio::STRETCH, ASPECT_ALIGN_CENTER, true}},
    AspectRatioTest{R"(<root><test aligny="center" scalediffuse="true">keep</test></root>)"s,
                    {CAspectRatio::KEEP, ASPECT_ALIGNY_CENTER, true}},
    AspectRatioTest{R"(<root><test aligny="bottom" scalediffuse="yes">keep</test></root>)"s,
                    {CAspectRatio::KEEP, ASPECT_ALIGNY_BOTTOM, true}},
    AspectRatioTest{
        R"(<root><test align="right" aligny="top" scalediffuse="no">keep</test></root>)"s,
        {CAspectRatio::KEEP, ASPECT_ALIGN_RIGHT | ASPECT_ALIGNY_TOP, false}},
    AspectRatioTest{R"(<root><test scalediffuse="false">keep</test></root>)"s,
                    {CAspectRatio::KEEP, ASPECT_ALIGN_CENTER, false}},
    AspectRatioTest{
        R"(<root><test/></root>)"s, {CAspectRatio::STRETCH, ASPECT_ALIGN_CENTER, true}, false},
    AspectRatioTest{R"(<root/>)"s, {CAspectRatio::STRETCH, ASPECT_ALIGN_CENTER, true}, false},
};

struct ColorTest
{
  std::string def;
  UTILS::COLOR::Color value;
  bool result = true;
};

class TestGetColor : public testing::WithParamInterface<ColorTest>, public testing::Test
{
};

const auto ColorTests = std::array{
    ColorTest{R"(<root><test>white</test></root>)"s, 0xFFFFFFFF},
    ColorTest{R"(<root><test>navy</test></root>)"s, 0xFF000080},
    ColorTest{R"(<root><test>black</test></root>)"s, 0x00000000},
    ColorTest{R"(<root><test>0x12345678</test></root>)"s, 0x12345678},
    ColorTest{R"(<root><test/></root>)"s, std::numeric_limits<uint32_t>::max(), false},
    ColorTest{R"(<root/>)"s, std::numeric_limits<uint32_t>::max(), false},
};

struct ConditionalVisibilityTest
{
  std::string def;
  std::string condition;
  std::string hidden;
  bool result = true;
};

class TestConditionalVisibility : public testing::WithParamInterface<ConditionalVisibilityTest>,
                                  public testing::Test
{
};

const auto ConditionalVisibilityTests = std::array{
    ConditionalVisibilityTest{R"(<root>
                                  <visible>foo</visible>
                                 </root>)"s,
                              "foo"s, ""s},
    ConditionalVisibilityTest{R"(<root>
                                  <visible allowhiddenfocus="bar">foo</visible>
                                 </root>)"s,
                              "foo"s, "bar"s},
    ConditionalVisibilityTest{R"(<root>
                                  <visible allowhiddenfocus="bar">foo</visible>
                                  <visible allowhiddenfocus="foobar">bar</visible>
                                 </root>)"s,
                              "[foo] + [bar]"s, "foobar"s},
    ConditionalVisibilityTest{R"(<root/>)", ""s, ""s, false},
};

struct DimensionTest
{
  std::string def;
  float min, value;
  bool result = true;
};

class TestGetDimension : public testing::WithParamInterface<DimensionTest>, public testing::Test
{
};

const auto DimensionTests = std::array{
    DimensionTest{R"(<root><test>0.1</test></root>)"s, 0.f, 0.1f},
    DimensionTest{R"(<root><test max="3.0">auto</test></root>)"s, 1.f, 3.f},
    DimensionTest{R"(<root><test max="3.0r">auto</test></root>)"s, 1.f, -2.9f},
    DimensionTest{R"(<root><test max="3.0%">auto</test></root>)"s, 1.f, 3.f * 0.1f / 100.f},
    DimensionTest{R"(<root><test min="2.0" max="3.0">auto</test></root>)"s, 2.f, 3.f},
    DimensionTest{R"(<root><test min="2.0r" max="3.0">auto</test></root>)"s, -1.9f, 3.f},
    DimensionTest{R"(<root><test min="2.0%" max="3.0">auto</test></root>)"s, 2.f * 0.1f / 100.f,
                  3.f},
    DimensionTest{R"(<root><test>something</test></root>)"s, 0.f, 0.f},
    DimensionTest{R"(<root><test/></root>)"s, 0.f, 0.f, false},
    DimensionTest{R"(<root/>)"s, 0.f, 0.f, false},
};

struct DimensionsTest
{
  std::string def;
  float left, width, min_width;
  bool result = true;
};

class TestGetDimensions : public testing::WithParamInterface<DimensionsTest>, public testing::Test
{
};

const auto DimensionsTests = std::array{
    DimensionsTest{R"(<root><left>0.1</left><width>0.2</width></root>)"s, 0.1f, 0.2f, 0.f},
    DimensionsTest{R"(<root><left>0.01</left><right>50%</right></root>)"s, 0.01f,
                   0.1f - 0.1f * 50.f / 100.f - 0.01f, 0.f},
    DimensionsTest{R"(<root><center_left>0.025f</center_left><right>50%</right></root>)"s, 0.f,
                   (0.05f - 0.025f) * 2, 0.f},
    DimensionsTest{
        R"(<root><center_right>0.025f</center_right><width min="0.5" max="0.2">auto</width></root>)"s,
        (0.1f - 0.025f) - 0.2f / 2, 0.2f, 0.5f},
};

template<class T>
struct RangeTest
{
  std::string def;
  T min, max, interval;
  bool result = true;
};

class TestGetFloatRange : public testing::WithParamInterface<RangeTest<float>>, public testing::Test
{
};

const auto FloatRangeTests = std::array{
    RangeTest<float>{R"(<root><test>1.0,100.0,0.25</test></root>)"s, 1.f, 100.f, 0.25f},
    RangeTest<float>{R"(<root><test>1.0,100.0</test></root>)"s, 1.f, 100.f, 0.f},
    RangeTest<float>{R"(<root><test>,100.0,5.0</test></root>)"s, 0.f, 100.f, 5.f},
    RangeTest<float>{R"(<root><test>1.0</test></root>)"s, 1.f, 0.f, 0.f},
    RangeTest<float>{R"(<root><test/></root>)"s, 0.f, 0.f, 0.f, false},
    RangeTest<float>{R"(<root/>)"s, 0.f, 0.f, 0.f, false},
};

struct HitRectTest
{
  std::string def;
  CRect rect;
  bool result = true;
};

class TestGetHitRect : public testing::WithParamInterface<HitRectTest>, public testing::Test
{
};

const auto HitRectTests = std::array{
    HitRectTest{R"(<root><hitrect x="1.0" y="2.0" w="3.0" h="4.0"/></root>)"s,
                CRect{1.0, 2.0, 4.0, 6.0}},
    HitRectTest{R"(<root><hitrect y="2.0" right="3.0" h="4.0"/></root>)"s,
                CRect{0.0, 2.0, 0.0, 6.0}},
    HitRectTest{R"(<root><hitrect x="1.0" y="2.0" w="3.0" bottom="4.0"/></root>)"s,
                CRect{1.0, 2.0, 4.0, 2.0}},
    HitRectTest{R"(<root/>)"s, CRect{0.0, 0.0, 0.0, 0.0}, false},
};

struct InfoLabelTest
{
  std::string def;
  std::string label;
  std::string fallback;
  bool result = true;
};

class TestGetInfoLabel : public testing::WithParamInterface<InfoLabelTest>, public testing::Test
{
};

const auto InfoLabelTests = std::array{
    InfoLabelTest{R"(<root>Foo dat bar</root>)"s, "Foo dat bar"s, ""s},
    InfoLabelTest{R"(<root fallback="yo">Foo dat bar</root>)"s, "Foo dat bar"s, "yo"s},
    InfoLabelTest{R"(<root fallback="yo">1</root>)"s, "Pictures"s, "yo"s},
    InfoLabelTest{R"(<root fallback="1">Bar</root>)"s, "Bar"s, "Pictures"s},
    InfoLabelTest{R"(<root fallback="1"></root>)"s, ""s, ""s, false},
    InfoLabelTest{R"(<root/>)"s, ""s, ""s, false},
};

struct InfoLabelsTest
{
  std::string def;
  std::vector<std::array<std::string, 2>> labels;
};

class TestGetInfoLabels : public testing::WithParamInterface<InfoLabelsTest>, public testing::Test
{
};

const auto InfoLabelsTests = std::array{
    InfoLabelsTest{R"(<root><number>1234</number></root>)"s, {{"1234"s, ""s}}},
    InfoLabelsTest{R"(<root><test>1</test><test fallback="1">foo</test></root>)"s,
                   {{"Pictures"s, ""s}, {"foo"s, "Pictures"s}}},
    InfoLabelsTest{R"(<root>
                        <test fallback="1">foo</test>
                        <info>System.BuildVersion</info>
                        <info>System.BuildVersionShort</info>
                      </root>)"s,
                   {{CSysInfo::GetVersion(), "foo"s}, {CSysInfo::GetVersionShort(), "foo"s}}},
    InfoLabelsTest{R"(<root/>)"s, {}},
};

class TestGetIntRange : public testing::WithParamInterface<RangeTest<int>>, public testing::Test
{
};

const auto IntRangeTests = std::array{
    RangeTest<int>{R"(<root><test>1,100,5</test></root>)"s, 1, 100, 5},
    RangeTest<int>{R"(<root><test>1,100</test></root>)"s, 1, 100, 0},
    RangeTest<int>{R"(<root><test>,100,5</test></root>)"s, 0, 100, 5},
    RangeTest<int>{R"(<root><test>1</test></root>)"s, 1, 0, 0},
    RangeTest<int>{R"(<root><test/></root>)"s, 0, 0, 0, false},
    RangeTest<int>{R"(<root/>)"s, 0, 0, 0, false},
};

struct MovingSpeedTest
{
  std::string def;
  UTILS::MOVING_SPEED::MapEventConfig config;
  bool result = true;
};

class TestGetMovingSpeed : public testing::WithParamInterface<MovingSpeedTest>, public testing::Test
{
};

const auto MovingSpeedTests = std::array{
    MovingSpeedTest{
        R"(<root><test acceleration="1.0" maxvelocity="2.0"
                                   resettimeout="3" delta="4.0">
                         <eventconfig type="up"/>
                         <eventconfig type="down" acceleration="2.0"/>
                         <eventconfig type="left" maxvelocity="3.0"/>
                         <eventconfig type="right" resettimeout="4"/>
                         <eventconfig type="none" delta="5"/>
                       </test></root>)"s,
        {
            {UTILS::MOVING_SPEED::EventType::UP, UTILS::MOVING_SPEED::EventCfg{1.0, 2.0, 3, 4.0}},
            {UTILS::MOVING_SPEED::EventType::DOWN, UTILS::MOVING_SPEED::EventCfg{2.0, 2.0, 3, 4.0}},
            {UTILS::MOVING_SPEED::EventType::LEFT, UTILS::MOVING_SPEED::EventCfg{1.0, 3.0, 3, 4.0}},
            {UTILS::MOVING_SPEED::EventType::RIGHT,
             UTILS::MOVING_SPEED::EventCfg{1.0, 2.0, 4, 4.0}},
            {UTILS::MOVING_SPEED::EventType::NONE, UTILS::MOVING_SPEED::EventCfg{1.0, 2.0, 3, 5.0}},
        }},
    MovingSpeedTest{
        R"(<root><test>
                         <eventconfig type="up"/>
                         <eventconfig type="down" acceleration="2.0"/>
                         <eventconfig type="left" maxvelocity="3.0"/>
                         <eventconfig type="right" resettimeout="4"/>
                         <eventconfig type="none" delta="5"/>
                       </test></root>)"s,
        {
            {UTILS::MOVING_SPEED::EventType::UP, UTILS::MOVING_SPEED::EventCfg{0.0, 0.0, 0, 0.0}},
            {UTILS::MOVING_SPEED::EventType::DOWN, UTILS::MOVING_SPEED::EventCfg{2.0, 0.0, 0, 0.0}},
            {UTILS::MOVING_SPEED::EventType::LEFT, UTILS::MOVING_SPEED::EventCfg{0.0, 3.0, 0, 0.0}},
            {UTILS::MOVING_SPEED::EventType::RIGHT,
             UTILS::MOVING_SPEED::EventCfg{0.0, 0.0, 4, 0.0}},
            {UTILS::MOVING_SPEED::EventType::NONE, UTILS::MOVING_SPEED::EventCfg{0.0, 0.0, 0, 5.0}},
        }},
    MovingSpeedTest{R"(<root><test/></root>)"s, {}, true},
    MovingSpeedTest{R"(<root/>)"s, {}, false},
};

struct PositionTest
{
  std::string def;
  float pos;
  bool result = true;
};

class TestGetPosition : public testing::WithParamInterface<PositionTest>, public testing::Test
{
};

const auto PositionTests = std::array{
    PositionTest{R"(<root><test>0.1</test></root>)"s, 0.1f},
    PositionTest{R"(<root><test>0.2r</test></root>)"s, -0.1f},
    PositionTest{R"(<root><test>0.2%</test></root>)"s, 0.2f * 0.1f / 100.f},
    PositionTest{R"(<root><test>something</test></root>)"s, 0.f},
    PositionTest{R"(<root><test/></root>)"s, 0.f, false},
    PositionTest{R"(<root/>)"s, 0.f, false},
};

struct ScrollerTest
{
  std::string def;
  int duration;
  std::vector<std::pair<int, float>> values;
  bool result = true;
};

class TestGetScroller : public testing::WithParamInterface<ScrollerTest>, public testing::Test
{
};

const auto ScrollerTests = std::array{
    ScrollerTest{R"(<root><test>400</test></root>)"s, 400, {{100, 24.75f}, {200, 62.186874f}}},
    ScrollerTest{R"(<root><test tween="linear">400</test></root>)"s,
                 400,
                 {{100, 24.75f}, {200, 62.186874f}}},
    ScrollerTest{R"(<root><test tween="quadratic">400</test></root>)"s,
                 400,
                 {{100, 43.374378f}, {200, 85.701675f}}},
    ScrollerTest{R"(<root><test tween="cubic">400</test></root>)"s,
                 400,
                 {{100, 57.389225f}, {200, 94.593353f}}},
    ScrollerTest{R"(<root><test tween="sine">400</test></root>)"s,
                 400,
                 {{100, 37.905243f}, {200, 81.640106f}}},
    ScrollerTest{
        R"(<root><test tween="back">400</test></root>)"s, 400, {{100, 81.236595f}, {200, 101.63f}}},
    ScrollerTest{R"(<root><test tween="circle">400</test></root>)"s,
                 400,
                 {{100, 65.85923f}, {200, 95.376564f}}},
    ScrollerTest{R"(<root><test tween="bounce">400</test></root>)"s,
                 400,
                 {{100, 46.325039f}, {200, 87.514725f}}},
    ScrollerTest{R"(<root><test tween="elastic">400</test></root>)"s,
                 400,
                 {{100, 91.834221f}, {200, 100.14141f}}},
    ScrollerTest{R"(<root><test tween="linear" easing="in">400</test></root>)"s,
                 400,
                 {{100, 24.75f}, {200, 62.186874f}}},
    ScrollerTest{R"(<root><test tween="linear" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 24.75f}, {200, 62.186874f}}},
    ScrollerTest{R"(<root><test tween="quadratic" easing="in">400</test></root>)"s,
                 400,
                 {{100, 6.1256237f}, {200, 29.360115f}}},
    ScrollerTest{R"(<root><test tween="quadratic" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 24.502501f}, {200, 61.87281f}}},
    ScrollerTest{R"(<root><test tween="cubic" easing="in">400</test></root>)"s,
                 400,
                 {{100, 1.5160923f}, {200, 13.642845f}}},
    ScrollerTest{R"(<root><test tween="cubic" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 6.0643692f}, {200, 88.081032f}}},
    ScrollerTest{R"(<root><test tween="sine" easing="in">400</test></root>)"s,
                 400,
                 {{100, 7.4624777f}, {200, 34.309639f}}},
    ScrollerTest{R"(<root><test tween="sine" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 14.368075f}, {200, 74.68074f}}},
    ScrollerTest{R"(<root><test tween="back" easing="in">400</test></root>)"s,
                 400,
                 {{100, -6.3273964f}, {200, -15.736771f}}},
    ScrollerTest{R"(<root><test tween="back" easing="inout">400</test></root>)"s,
                 400,
                 {{100, -9.9900274f}, {200, 121.89823f}}},
    ScrollerTest{R"(<root><test tween="circle" easing="in">400</test></root>)"s,
                 400,
                 {{100, 3.1112075f}, {200, 15.952465f}}},
    ScrollerTest{R"(<root><test tween="circle" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 6.5553517f}, {200, 87.345459f}}},
    ScrollerTest{R"(<root><test tween="bounce" easing="in">400</test></root>)"s,
                 400,
                 {{100, 2.9874623f}, {200, 25.886932f}}},
    ScrollerTest{R"(<root><test tween="bounce" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 11.881172f}, {200, 79.502777f}}},
    ScrollerTest{R"(<root><test tween="elastic" easing="in">400</test></root>)"s,
                 400,
                 {{100, -0.5421927f}, {200, -1.9441023f}}},
    ScrollerTest{R"(<root><test tween="elastic" easing="inout">400</test></root>)"s,
                 400,
                 {{100, 1.085682f}, {200, 97.521629f}}},
    ScrollerTest{R"(<root><test/></root>)"s, 200, {}, false},
    ScrollerTest{R"(<root/>)"s, 200, {}, false},
};

struct StringTest
{
  std::string def;
  std::string value;
  bool result = true;
};

class TestGetString : public testing::WithParamInterface<StringTest>, public testing::Test
{
};

const auto StringTests = std::array{
    StringTest{R"(<root><test>foo</test></root>)"s, "foo"s},
    StringTest{R"(<root><test>1</test></root>)"s, "Pictures"s},
    StringTest{R"(<root><test>-1</test></root>)"s, "-1"s},
    StringTest{R"(<root><test/></root>)"s, ""s, true},
    StringTest{R"(<root/>)"s, ""s, false},
};

struct TextureTest
{
  std::string def;
  CTextureInfo info;
  bool result = true;
};

class TestGetTexture : public testing::WithParamInterface<TextureTest>, public testing::Test
{
};

const auto TextureTests = std::array{
    TextureTest{R"(<root><test>foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test flipx="true">foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 1, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test flipy="true">foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 3, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test flipx="true" flipy="true">foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 2, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test border="1,2,3,4">foo.png</test></root>)"s,
                {false, CRect{1.0, 2.0, 3.0, 4.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test infill="false" border="1,2,3,4">foo.png</test></root>)"s,
                {false, CRect{1.0, 2.0, 3.0, 4.0}, false, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test diffuse="bar.png">foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, "bar.png"s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test colordiffuse="1">foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{1, 0}, "foo.png"s}},
    TextureTest{R"(<root><test colordiffuse="white">foo.png</test></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0xFFFFFFFF, 0}, "foo.png"s}},
    TextureTest{R"(<root><test background="true">foo.png</test></root>)"s,
                {true, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, "foo.png"s}},
    TextureTest{R"(<root><test/></root>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, ""s},
                true},
    TextureTest{R"(<root/>)"s,
                {false, CRect{0.0, 0.0, 0.0, 0.0}, true, 0, ""s,
                 KODI::GUILIB::GUIINFO::CGUIInfoColor{0, 0}, ""s},
                false},
};

struct TypeTest
{
  std::string def;
  std::string type;
};

class TestGetType : public testing::WithParamInterface<TypeTest>, public testing::Test
{
};

const auto TypeTests = std::array{
    TypeTest{R"(<root type="foo"/>)"s, "foo"s},
    TypeTest{R"(<root><type>foo</type></root>)"s, "foo"s},
    TypeTest{R"(<root/>)"s, ""s},
};

} // namespace

TEST_P(TestGetActions, GetActions)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  CGUIAction action;
  EXPECT_EQ(CGFTestable::GetActions(doc.RootElement(), "test", action), GetParam().result);
  EXPECT_EQ(action.GetActionCount(), GetParam().actions.size());
  CGUIAction ref;
  for (const auto& act : GetParam().actions)
    ref.Append(act);
  EXPECT_EQ(action, ref);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetActions, testing::ValuesIn(ActionsTests));

TEST_P(TestGetAlignment, GetAlignment)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  uint32_t align{};
  EXPECT_EQ(CGFTestable::GetAlignment(doc.RootElement(), "test", align), GetParam().result);
  EXPECT_EQ(align, GetParam().align);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetAlignment,
                         testing::ValuesIn(AlignmentTests));

TEST_P(TestGetLabelAlignmentY, GetAlignmentY)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  uint32_t align = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(CGFTestable::GetLabelAlignmentY(doc.RootElement(), "test", align), GetParam().result);
  EXPECT_EQ(align, GetParam().align);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetLabelAlignmentY,
                         testing::ValuesIn(LabelAlignmentYTests));

TEST_P(TestAspectRatio, GetAspectRatio)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  CAspectRatio ratio;
  EXPECT_EQ(CGFTestable::GetAspectRatio(doc.RootElement(), "test", ratio), GetParam().result);
  EXPECT_EQ(ratio.ratio, GetParam().ratio.ratio);
  EXPECT_EQ(ratio.align, GetParam().ratio.align);
  EXPECT_EQ(ratio.scaleDiffuse, GetParam().ratio.scaleDiffuse);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestAspectRatio,
                         testing::ValuesIn(AspectRatioTests));

TEST_P(TestGetColor, GetColor)
{
  CGUITestComponent comp;
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  UTILS::COLOR::Color value = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(CGFTestable::GetColor(doc.RootElement(), "test", value), GetParam().result);
  EXPECT_EQ(value, GetParam().value);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetColor, testing::ValuesIn(ColorTests));

TEST_P(TestGetDimension, GetDimension)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  float min = 0.f, value = 0.f;
  EXPECT_EQ(CGFTestable::GetDimension(doc.RootElement(), "test", 0.1f, value, min),
            GetParam().result);
  EXPECT_EQ(min, GetParam().min);
  EXPECT_EQ(value, GetParam().value);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetDimension,
                         testing::ValuesIn(DimensionTests));

TEST_P(TestGetDimensions, GetDimensions)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  float left = 0.f, width = 0.f, min_width = 0.f;
  EXPECT_EQ(CGFTestable::GetDimensions(doc.RootElement(), "left", "right", "center_left",
                                       "center_right", "width", 0.1f, left, width, min_width),
            GetParam().result);
  EXPECT_EQ(left, GetParam().left);
  EXPECT_EQ(width, GetParam().width);
  EXPECT_EQ(min_width, GetParam().min_width);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetDimensions,
                         testing::ValuesIn(DimensionsTests));

TEST_P(TestGetFloatRange, GetFloatRange)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  float min = 0.f, max = 0.f, interval = 0.f;
  EXPECT_EQ(CGFTestable::GetFloatRange(doc.RootElement(), "test", min, max, interval),
            GetParam().result);
  EXPECT_EQ(min, GetParam().min);
  EXPECT_EQ(max, GetParam().max);
  EXPECT_EQ(interval, GetParam().interval);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetFloatRange,
                         testing::ValuesIn(FloatRangeTests));

TEST_P(TestGetHitRect, GetHitRect)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  CRect rect, parentRect{1.0, 2.0, 3.0, 4.0};
  EXPECT_EQ(CGFTestable::GetHitRect(doc.RootElement(), rect, parentRect), GetParam().result);
  EXPECT_EQ(rect.x1, GetParam().rect.x1);
  EXPECT_EQ(rect.x2, GetParam().rect.x2);
  EXPECT_EQ(rect.y1, GetParam().rect.y1);
  EXPECT_EQ(rect.y2, GetParam().rect.y2);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetHitRect, testing::ValuesIn(HitRectTests));

TEST_P(TestGetInfoLabel, GetInfoLabel)
{
  CGUITestComponent comp;
  ASSERT_TRUE(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Load(
      KODI::LANGUAGE::CLanguageLoader::GetLanguagePath(), "resource.language.en_gb"));
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  KODI::GUILIB::GUIINFO::CGUIInfoLabel infoLabel;
  EXPECT_EQ(CGFTestable::GetInfoLabelFromElement(doc.RootElement(), infoLabel, 100),
            GetParam().result);
  EXPECT_EQ(infoLabel.GetLabel(INFO::DEFAULT_CONTEXT), GetParam().label);
  EXPECT_EQ(infoLabel.GetFallback(), GetParam().fallback);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetInfoLabel,
                         testing::ValuesIn(InfoLabelTests));

TEST_P(TestGetInfoLabels, GetInfoLabels)
{
  CGUITestComponent comp;
  ASSERT_TRUE(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Load(
      KODI::LANGUAGE::CLanguageLoader::GetLanguagePath(), "resource.language.en_gb"));
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  std::vector<KODI::GUILIB::GUIINFO::CGUIInfoLabel> infoLabel;
  CGFTestable::GetInfoLabels(doc.RootElement(), "test", infoLabel, 100);
  EXPECT_EQ(infoLabel.size(), GetParam().labels.size());
  for (size_t i = 0; i < infoLabel.size(); ++i)
  {
    EXPECT_EQ(infoLabel[i].GetLabel(INFO::DEFAULT_CONTEXT), GetParam().labels[i][0]);
    EXPECT_EQ(infoLabel[i].GetFallback(), GetParam().labels[i][1]);
  }
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetInfoLabels,
                         testing::ValuesIn(InfoLabelsTests));

TEST_P(TestGetIntRange, GetIntRange)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  int min = 0, max = 0, interval = 0;
  EXPECT_EQ(CGFTestable::GetIntRange(doc.RootElement(), "test", min, max, interval),
            GetParam().result);
  EXPECT_EQ(min, GetParam().min);
  EXPECT_EQ(max, GetParam().max);
  EXPECT_EQ(interval, GetParam().interval);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetIntRange, testing::ValuesIn(IntRangeTests));

TEST_P(TestGetMovingSpeed, GetMovingSpeed)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  UTILS::MOVING_SPEED::MapEventConfig config;
  EXPECT_EQ(CGFTestable::GetMovingSpeedConfig(doc.RootElement(), "test", config),
            GetParam().result);
  EXPECT_EQ(config, GetParam().config);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory,
                         TestGetMovingSpeed,
                         testing::ValuesIn(MovingSpeedTests));

TEST_P(TestGetPosition, GetPosition)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  float pos = 0.f;
  EXPECT_EQ(CGFTestable::GetPosition(doc.RootElement(), "test", 0.1f, pos), GetParam().result);
  EXPECT_EQ(pos, GetParam().pos);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetPosition, testing::ValuesIn(PositionTests));

TEST_P(TestGetScroller, GetScroller)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  CScroller value;
  EXPECT_EQ(CGFTestable::GetScroller(doc.RootElement(), "test", value), GetParam().result);
  EXPECT_EQ(value.GetDuration(), GetParam().duration);
  if (!GetParam().values.empty())
  {
    value.ScrollTo(GetParam().values[0].first);
    EXPECT_TRUE(value.Update(1));
  }
  for (const auto& def : GetParam().values)
  {
    EXPECT_TRUE(value.Update(def.first));
    EXPECT_FLOAT_EQ(value.GetValue(), def.second);
    value.ScrollTo(def.first);
    EXPECT_TRUE(value.Update(1));
  }
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetScroller, testing::ValuesIn(ScrollerTests));

TEST_P(TestGetString, GetString)
{
  ASSERT_TRUE(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Load(
      KODI::LANGUAGE::CLanguageLoader::GetLanguagePath(), "resource.language.en_gb"));
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  std::string value;
  EXPECT_EQ(CGFTestable::GetString(doc.RootElement(), "test", value), GetParam().result);
  EXPECT_EQ(value, GetParam().value);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetString, testing::ValuesIn(StringTests));

TEST_P(TestGetTexture, GetTexture)
{
  CGUITestComponent comp;
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  CTextureInfo info;
  EXPECT_EQ(CGFTestable::GetTexture(doc.RootElement(), "test", info), GetParam().result);
  EXPECT_EQ(info.border, GetParam().info.border);
  EXPECT_EQ(info.diffuse, GetParam().info.diffuse);
  EXPECT_EQ(info.diffuseColor, GetParam().info.diffuseColor);
  EXPECT_EQ(info.filename, GetParam().info.filename);
  EXPECT_EQ(info.m_infill, GetParam().info.m_infill);
  EXPECT_EQ(info.orientation, GetParam().info.orientation);
  EXPECT_EQ(info.useLarge, GetParam().info.useLarge);
  EXPECT_FALSE(info.m_mipmap);
  EXPECT_FALSE(info.m_subpixel);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetTexture, testing::ValuesIn(TextureTests));

TEST(TestGUIControlFactory, GetTextureMipmap)
{
  CGUITestComponent comp;
  CXBMCTinyXML2 doc;
  doc.Parse(R"(<root><test mipmap="true">foo.png</test></root>)"s);
  CTextureInfo info;
  EXPECT_TRUE(CGFTestable::GetTexture(doc.RootElement(), "test", info));
  EXPECT_TRUE(info.m_mipmap);
}

TEST(TestGUIControlFactory, GetTextureMipmapFalse)
{
  CGUITestComponent comp;
  CXBMCTinyXML2 doc;
  doc.Parse(R"(<root><test mipmap="false">foo.png</test></root>)"s);
  CTextureInfo info;
  info.m_mipmap = true;
  EXPECT_TRUE(CGFTestable::GetTexture(doc.RootElement(), "test", info));
  EXPECT_FALSE(info.m_mipmap);
}

TEST(TestGUIControlFactory, GetTextureSubpixel)
{
  CGUITestComponent comp;
  CXBMCTinyXML2 doc;
  doc.Parse(R"(<root><test subpixel="true">foo.png</test></root>)"s);
  CTextureInfo info;
  EXPECT_TRUE(CGFTestable::GetTexture(doc.RootElement(), "test", info));
  EXPECT_TRUE(info.m_subpixel);
}

TEST(TestGUIControlFactory, GetTextureSubpixelFalse)
{
  CGUITestComponent comp;
  CXBMCTinyXML2 doc;
  doc.Parse(R"(<root><test subpixel="false">foo.png</test></root>)"s);
  CTextureInfo info;
  info.m_subpixel = true;
  EXPECT_TRUE(CGFTestable::GetTexture(doc.RootElement(), "test", info));
  EXPECT_FALSE(info.m_subpixel);
}

TEST_P(TestGetType, GetType)
{
  CXBMCTinyXML2 doc;
  doc.Parse(GetParam().def);
  std::string type;
  EXPECT_EQ(CGFTestable::GetType(doc.RootElement()), GetParam().type);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlFactory, TestGetType, testing::ValuesIn(TypeTests));

namespace
{
class CTestGUIComponentWithColors : public GUILIB::TEST::CTestGUIComponent
{
public:
  CTestGUIComponentWithColors() : CTestGUIComponent(InfoManager::WITH)
  {
    m_guiColorManager = std::make_unique<CGUITestColorManager>();
  }
};

class CTestTextBox : public CGUITextBox
{
public:
  CTestTextBox() : CGUITextBox(0, 1, 0, 0, 100, 100, CLabelInfo()) {}

  int GetAutoScrollDelay() const { return m_autoScrollDelay; }
  int GetAutoScrollTime() const { return m_autoScrollTime; }
  bool HasAutoScrollCondition() const { return m_autoScrollCondition != nullptr; }
  bool HasAutoScrollRepeat() const { return m_autoScrollRepeatAnim != nullptr; }
};

class CTestListContainer : public CGUIListContainer
{
public:
  CTestListContainer() : CGUIListContainer(0, 1, 0, 0, 100, 100, VERTICAL, CScroller(0), 0) {}

  int GetAutoScrollMoveTime() const { return m_autoScrollMoveTime; }
  bool IsAutoScrollReversed() const { return m_autoScrollIsReversed; }
  bool HasAutoScrollCondition() const { return m_autoScrollCondition != nullptr; }
  IListProvider* GetListProvider() const { return m_listProvider.get(); }
  const auto& GetLayouts() const { return m_layouts; }
  const auto& GetFocusedLayouts() const { return m_focusedLayouts; }
};

void ExpectNear(const TransformMatrix& actual, const TransformMatrix& expected)
{
  for (int row = 0; row < 3; ++row)
  {
    for (int column = 0; column < 4; ++column)
    {
      SCOPED_TRACE(testing::Message() << "m[" << row << "][" << column << "]");
      EXPECT_NEAR(actual.m[row][column], expected.m[row][column], 1e-5f);
    }
  }
  EXPECT_NEAR(actual.alpha, expected.alpha, 1e-5f);
  EXPECT_NEAR(actual.red, expected.red, 1e-5f);
  EXPECT_NEAR(actual.green, expected.green, 1e-5f);
  EXPECT_NEAR(actual.blue, expected.blue, 1e-5f);
}

TransformMatrix AppliedTransform(CAnimation animation)
{
  animation.ApplyAnimation();
  TransformMatrix matrix;
  animation.RenderAnimation(matrix);
  return matrix;
}

class TestGUIControlParsing : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    m_previousGUI = CServiceBroker::GetGUI();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponentWithColors>();
  }

  void TearDown() override
  {
    m_gui.reset();
    CServiceBroker::RegisterGUI(m_previousGUI);
    CServiceBroker::RegisterWinSystem(m_previousWinSystem);
  }

  const tinyxml2::XMLElement* Parse(const std::string& xml)
  {
    EXPECT_TRUE(m_doc.Parse(xml)) << m_doc.ErrorStr();
    return m_doc.RootElement();
  }

  std::unique_ptr<CGUIControl> Create(const std::string& xml)
  {
    const tinyxml2::XMLElement* root = Parse(xml);
    if (!root)
      return nullptr;
    return std::unique_ptr<CGUIControl>(
        CGUIControlFactory().Create(0, CRect(0, 0, 1920, 1080), root));
  }

private:
  GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  CGUIComponent* m_previousGUI{nullptr};
  std::unique_ptr<CTestGUIComponentWithColors> m_gui;
  CXBMCTinyXML2 m_doc;
};

struct TextBoxAutoScrollTest
{
  std::string xml;
  int delay;
  int time;
  bool condition;
  bool repeat;
};

class TestTextBoxAutoScroll : public TestGUIControlParsing,
                              public testing::WithParamInterface<TextBoxAutoScrollTest>
{
};

const auto TextBoxAutoScrollTests = std::array{
    TextBoxAutoScrollTest{
        R"(<control><autoscroll delay="1000" time="2000" repeat="5000">true</autoscroll>
           </control>)",
        1000, 2000, true, true},
    TextBoxAutoScrollTest{R"(<control><autoscroll>true</autoscroll></control>)", 3000, 0, true,
                          false},
    TextBoxAutoScrollTest{R"(<control><autoscroll delay="soon" time="slow"/></control>)", 3000, 0,
                          false, false},
    TextBoxAutoScrollTest{R"(<control/>)", 3000, 0, false, false},
};

struct ContainerAutoScrollTest
{
  std::string xml;
  int time;
  bool reversed;
  bool condition;
};

class TestContainerAutoScroll : public TestGUIControlParsing,
                                public testing::WithParamInterface<ContainerAutoScrollTest>
{
};

const auto ContainerAutoScrollTests = std::array{
    ContainerAutoScrollTest{
        R"(<control><autoscroll time="1500" reverse="true">true</autoscroll></control>)", 1500,
        true, true},
    ContainerAutoScrollTest{R"(<control><autoscroll>true</autoscroll></control>)", 0, false, true},
    ContainerAutoScrollTest{R"(<control><autoscroll time="slow"/></control>)", 0, false, false},
    ContainerAutoScrollTest{R"(<control/>)", 0, false, false},
};
} // namespace

TEST_F(TestGUIControlParsing, IdAttribute)
{
  const auto control = Create(R"(<control type="label" id="7"/>)");
  ASSERT_NE(control, nullptr);
  EXPECT_EQ(control->GetID(), 7);
}

TEST_F(TestGUIControlParsing, IdElement)
{
  const auto control = Create(R"(<control type="label"><id>8</id></control>)");
  ASSERT_NE(control, nullptr);
  EXPECT_EQ(control->GetID(), 8);
}

TEST_F(TestGUIControlParsing, IdAttributeOverridesIdElement)
{
  const auto control = Create(R"(<control type="label" id="7"><id>8</id></control>)");
  ASSERT_NE(control, nullptr);
  EXPECT_EQ(control->GetID(), 7);
}

TEST_F(TestGUIControlParsing, Animations)
{
  const auto control = Create(R"(<control type="group">
    <animation effect="fade" start="20" end="80" time="200">WindowOpen</animation>
    <animation effect="slide" end="10,20" time="200">WindowClose</animation>
    <animation type="Focus" reversible="false">
      <effect type="zoom" end="50" center="10,20" time="200"/>
    </animation>
    <animation type="Unfocus"><effect type="rotate" end="90" center="10,20" time="200"/></animation>
    <animation type="Visible"><effect type="rotatey" end="90" center="10,20"/></animation>
    <animation type="Hidden"><effect type="rotatex" end="90" center="10,20"/></animation>
    <animation type="Conditional" condition="true" pulse="true">
      <effect type="fadediffuse" start="white" end="navy" time="200"/>
    </animation>
    <animation effect="fade" start="20" end="80" time="200">VisibleChange</animation>
  </control>)");
  ASSERT_NE(control, nullptr);
  const auto& animations = control->GetAnimations();
  ASSERT_EQ(animations.size(), 9);

  constexpr float degreeToRadian = 0.01745329252f;
  TransformMatrix rotation;

  EXPECT_EQ(animations[0].GetType(), ANIM_TYPE_WINDOW_OPEN);
  EXPECT_TRUE(animations[0].IsReversible());
  ExpectNear(AppliedTransform(animations[0]), TransformMatrix::CreateFader(0.8f));

  EXPECT_EQ(animations[1].GetType(), ANIM_TYPE_WINDOW_CLOSE);
  ExpectNear(AppliedTransform(animations[1]), TransformMatrix::CreateTranslation(10, 20));

  EXPECT_EQ(animations[2].GetType(), ANIM_TYPE_FOCUS);
  EXPECT_FALSE(animations[2].IsReversible());
  TransformMatrix scaler;
  scaler.SetScaler(0.5f, 0.5f, 10, 20);
  ExpectNear(AppliedTransform(animations[2]), scaler);

  EXPECT_EQ(animations[3].GetType(), ANIM_TYPE_UNFOCUS);
  rotation.SetZRotation(-90 * degreeToRadian, 10, 20,
                        CServiceBroker::GetWinSystem()->GetGfxContext().GetScalingPixelRatio());
  ExpectNear(AppliedTransform(animations[3]), rotation);

  EXPECT_EQ(animations[4].GetType(), ANIM_TYPE_VISIBLE);
  rotation.SetYRotation(-90 * degreeToRadian, 10, 20);
  ExpectNear(AppliedTransform(animations[4]), rotation);

  EXPECT_EQ(animations[5].GetType(), ANIM_TYPE_HIDDEN);
  rotation.SetXRotation(-90 * degreeToRadian, 10, 20);
  ExpectNear(AppliedTransform(animations[5]), rotation);

  EXPECT_EQ(animations[6].GetType(), ANIM_TYPE_CONDITIONAL);
  CAnimation pulse = animations[6];
  pulse.ApplyAnimation();
  EXPECT_EQ(pulse.GetProcess(), ANIM_PROCESS_REVERSE);
  ExpectNear(AppliedTransform(animations[6]),
             TransformMatrix::CreateFader(1.0f, 0.0f, 0.0f, 0x80 / 255.0f));

  // VisibleChange adds a hidden animation with start and end swapped
  EXPECT_EQ(animations[7].GetType(), ANIM_TYPE_VISIBLE);
  ExpectNear(AppliedTransform(animations[7]), TransformMatrix::CreateFader(0.8f));
  EXPECT_EQ(animations[8].GetType(), ANIM_TYPE_HIDDEN);
  ExpectNear(AppliedTransform(animations[8]), TransformMatrix::CreateFader(0.2f));
}

TEST_F(TestGUIControlParsing, AnimationTiming)
{
  const auto control = Create(R"(<control type="group">
    <animation effect="fade" delay="100" time="200" tween="quadratic" easing="in">WindowOpen</animation>
  </control>)");
  ASSERT_NE(control, nullptr);
  ASSERT_EQ(control->GetAnimations().size(), 1);
  CAnimation animation = control->GetAnimations().front();

  QuadTweener tweener;
  tweener.SetEasing(EASE_IN);
  animation.QueueAnimation(ANIM_PROCESS_NORMAL);
  for (const auto& [time, alpha] :
       {std::pair{1000u, 0.0f}, std::pair{1050u, 0.0f},
        std::pair{1200u, tweener.Tween(0.5f, 0.0f, 1.0f, 1.0f)}, std::pair{1300u, 1.0f}})
  {
    SCOPED_TRACE(time);
    animation.Animate(time, true);
    TransformMatrix matrix;
    animation.RenderAnimation(matrix);
    EXPECT_NEAR(matrix.alpha, alpha, 1e-5f);
  }
}

TEST_P(TestTextBoxAutoScroll, SetAutoScrolling)
{
  CTestTextBox textBox;
  textBox.SetAutoScrolling(Parse(GetParam().xml));
  EXPECT_EQ(textBox.GetAutoScrollDelay(), GetParam().delay);
  EXPECT_EQ(textBox.GetAutoScrollTime(), GetParam().time);
  EXPECT_EQ(textBox.HasAutoScrollCondition(), GetParam().condition);
  EXPECT_EQ(textBox.HasAutoScrollRepeat(), GetParam().repeat);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlParsing,
                         TestTextBoxAutoScroll,
                         testing::ValuesIn(TextBoxAutoScrollTests));

TEST_P(TestContainerAutoScroll, SetAutoScrolling)
{
  CTestListContainer container;
  container.SetAutoScrolling(Parse(GetParam().xml));
  EXPECT_EQ(container.GetAutoScrollMoveTime(), GetParam().time);
  EXPECT_EQ(container.IsAutoScrollReversed(), GetParam().reversed);
  EXPECT_EQ(container.HasAutoScrollCondition(), GetParam().condition);
}

INSTANTIATE_TEST_SUITE_P(TestGUIControlParsing,
                         TestContainerAutoScroll,
                         testing::ValuesIn(ContainerAutoScrollTests));

TEST_F(TestGUIControlParsing, StaticContent)
{
  CTestListContainer container;
  container.LoadListProvider(Parse(R"(<control><content>
    <item id="3">
      <label>First</label>
      <label2>Second</label2>
      <property name="key">value</property>
      <onclick>Foo</onclick>
    </item>
    <item><label>Hidden</label><visible>false</visible></item>
    <item/>
    <item><label>Third</label></item>
  </content></control>)"),
                             0, false);
  auto* provider = dynamic_cast<CStaticListProvider*>(container.GetListProvider());
  ASSERT_NE(provider, nullptr);
  provider->Update(true);
  std::vector<std::shared_ptr<CGUIListItem>> items;
  provider->Fetch(items);
  ASSERT_EQ(items.size(), 2);
  EXPECT_EQ(items[0]->GetLabel(), "First");
  EXPECT_EQ(items[0]->GetLabel2(), "Second");
  EXPECT_EQ(items[0]->GetProperty("key").asString(), "value");
  EXPECT_EQ(std::static_pointer_cast<CFileItem>(items[0])->GetProgramCount(), 3);
  EXPECT_EQ(items[1]->GetLabel(), "Third");
}

TEST_F(TestGUIControlParsing, ListProviders)
{
  {
    CTestListContainer container;
    container.LoadListProvider(
        Parse(R"(<control><content target="videos">videodb://movies/</content></control>)"), 0,
        false);
    EXPECT_NE(dynamic_cast<CDirectoryProvider*>(container.GetListProvider()), nullptr);
  }
  {
    CTestListContainer container;
    container.LoadListProvider(Parse(R"(<control>
      <content><item><label>A</label></item></content>
      <content>videodb://movies/</content>
    </control>)"),
                               0, false);
    EXPECT_NE(dynamic_cast<CMultiProvider*>(container.GetListProvider()), nullptr);
  }
  {
    CTestListContainer container;
    container.LoadListProvider(Parse(R"(<control><content/></control>)"), 0, false);
    EXPECT_EQ(container.GetListProvider(), nullptr);
  }
}

TEST_F(TestGUIControlParsing, ItemLayouts)
{
  CTestListContainer container;
  container.LoadLayout(Parse(R"(<control>
    <itemlayout width="50" height="10"><control type="label" id="5"/></itemlayout>
    <itemlayout height="15" condition="false"/>
    <focusedlayout height="20"/>
  </control>)"));
  ASSERT_EQ(container.GetLayouts().size(), 2);
  EXPECT_EQ(container.GetLayouts().front().Size(VERTICAL), 10);
  EXPECT_EQ(container.GetLayouts().front().Size(HORIZONTAL), 50);
  EXPECT_EQ(container.GetLayouts().back().Size(VERTICAL), 15);
  ASSERT_EQ(container.GetFocusedLayouts().size(), 1);
  EXPECT_EQ(container.GetFocusedLayouts().front().Size(VERTICAL), 20);
}
