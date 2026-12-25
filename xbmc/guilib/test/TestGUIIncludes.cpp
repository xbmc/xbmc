/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "guilib/GUIIncludes.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/info/SkinVariable.h"
#include "platform/Filesystem.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML2.h"

#include <map>
#include <memory>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

using namespace KODI::GUILIB;

namespace
{
constexpr std::string_view SKIN_ADDON_XML{
    R"(<addon id="skin.includes.test" name="Test" version="1.0.0" provider-name="Team Kodi">)"
    R"(<extension point="xbmc.gui.skin">)"
    R"(<res width="1920" height="1080" aspect="16:9" default="true" folder="xml"/>)"
    R"(</extension>)"
    R"(</addon>)"};

class TestGUIIncludes : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    m_previousGUI = CServiceBroker::GetGUI();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<TEST::CTestGUIComponent>(TEST::CTestGUIComponent::InfoManager::WITH);

    std::error_code ec;
    m_skinPath = KODI::PLATFORM::FILESYSTEM::create_temp_directory(ec);
    ASSERT_FALSE(ec);
    ASSERT_TRUE(XFILE::CDirectory::Create(URIUtils::AddFileToFolder(m_skinPath, "xml")));
    WriteFile("addon.xml", SKIN_ADDON_XML);
    const ADDON::AddonInfoPtr addonInfo = ADDON::CAddonInfoBuilder::Generate(m_skinPath);
    ASSERT_NE(addonInfo, nullptr);
    m_gui->SetSkinInfo(std::make_shared<ADDON::CSkinInfo>(addonInfo));
  }

  void TearDown() override
  {
    m_gui->SetSkinInfo(nullptr);
    m_gui.reset();
    CServiceBroker::RegisterGUI(m_previousGUI);
    CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    if (!m_skinPath.empty())
      XFILE::CDirectory::RemoveRecursive(m_skinPath);
  }

  void WriteFile(const std::string& relativePath, std::string_view content) const
  {
    XFILE::CFile file;
    ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(m_skinPath, relativePath), true));
    ASSERT_EQ(file.Write(content.data(), content.size()), static_cast<ssize_t>(content.size()));
  }

  //! \brief Write an includes file into the skin's xml folder and load it
  void LoadIncludes(std::string_view content, const std::string& fileName = "Includes.xml")
  {
    WriteFile(URIUtils::AddFileToFolder("xml", fileName), content);
    m_includes.Load(URIUtils::AddFileToFolder(m_skinPath, "xml", fileName));
  }

  static std::string Print(const tinyxml2::XMLElement& element)
  {
    tinyxml2::XMLPrinter printer(nullptr, true);
    element.Accept(&printer);
    return printer.CStr();
  }

  //! \brief Reprint expected XML with the same printer as the resolved XML
  static std::string Normalize(std::string_view xml)
  {
    CXBMCTinyXML2 doc;
    EXPECT_TRUE(doc.Parse(xml));
    return doc.RootElement() ? Print(*doc.RootElement()) : "";
  }

  std::string Resolve(std::string_view xml,
                      std::map<INFO::InfoPtr, bool>* includeConditions = nullptr)
  {
    CXBMCTinyXML2 doc;
    EXPECT_TRUE(doc.Parse(xml));
    if (!doc.RootElement())
      return "";
    m_includes.Resolve(doc.RootElement(), includeConditions);
    return Print(*doc.RootElement());
  }

  CGUIIncludes m_includes;

private:
  TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  CGUIComponent* m_previousGUI{nullptr};
  std::unique_ptr<TEST::CTestGUIComponent> m_gui;
  std::string m_skinPath;
};
} // namespace

TEST_F(TestGUIIncludes, IncludeKeepsTheOrderOfItsChildren)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Three">)"
               R"(<control type="a"/><control type="b"/><control type="c"/>)"
               R"(</include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><control type="first"/><include>Three</include>)"
                    R"(<control type="last"/></window>)"),
            Normalize(R"(<window><control type="first"/>)"
                      R"(<control type="a"/><control type="b"/><control type="c"/>)"
                      R"(<control type="last"/></window>)"));
}

TEST_F(TestGUIIncludes, ContentIncludeWithDefinition)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Two"><definition>)"
               R"(<control type="a"/><control type="b"/>)"
               R"(</definition></include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Two"/><include content="Two"/></window>)"),
            Normalize(R"(<window><control type="a"/><control type="b"/>)"
                      R"(<control type="a"/><control type="b"/></window>)"));
}

TEST_F(TestGUIIncludes, NestedIncludes)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Inner"><control type="inner"/></include>)"
               R"(<include name="Outer">)"
               R"(<control type="group"><include>Inner</include></control>)"
               R"(<include>Inner</include>)"
               R"(</include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include>Outer</include></window>)"),
            Normalize(R"(<window><control type="group"><control type="inner"/></control>)"
                      R"(<control type="inner"/></window>)"));
}

TEST_F(TestGUIIncludes, ParametersInAttributesAndText)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Label">)"
               R"(<param name="id" default="1"/>)"
               R"(<param name="text" default="default text"/>)"
               R"(<param name="colour">white</param>)"
               R"(<definition>)"
               R"(<control type="label" id="$PARAM[id]">)"
               R"(<label>$PARAM[text]</label>)"
               R"(<textcolor>$PARAM[colour]</textcolor>)"
               R"(<font>font$PARAM[size]_$PARAM[style]</font>)"
               R"(<description>before $PARAM[id] after</description>)"
               R"(</control>)"
               R"(</definition>)"
               R"(</include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Label"/></window>)"),
            Normalize(R"(<window><control type="label" id="1">)"
                      R"(<label>default text</label>)"
                      R"(<textcolor>white</textcolor>)"
                      R"(<font>font_</font>)"
                      R"(<description>before 1 after</description>)"
                      R"(</control></window>)"));

  EXPECT_EQ(Resolve(R"(<window><include content="Label">)"
                    R"(<param name="id" value="42"/>)"
                    R"(<param name="text">passed text</param>)"
                    R"(<param name="size" value="13"/>)"
                    R"(</include></window>)"),
            Normalize(R"(<window><control type="label" id="42">)"
                      R"(<label>passed text</label>)"
                      R"(<textcolor>white</textcolor>)"
                      R"(<font>font13_</font>)"
                      R"(<description>before 42 after</description>)"
                      R"(</control></window>)"));
}

TEST_F(TestGUIIncludes, ParameterWithoutDefinitionIsInvalid)
{
  LoadIncludes(
      R"(<includes>)"
      R"(<include name="Invalid"><param name="p" default="1"/><control type="a"/></include>)"
      R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Invalid"/></window>)"),
            Normalize(R"(<window><include content="Invalid"/></window>)"));
}

TEST_F(TestGUIIncludes, UndefinedParameterForwardedToNestedIncludeKeepsItsDefault)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Inner">)"
               R"(<param name="label" default="inner default"/>)"
               R"(<param name="info" default="inner info"/>)"
               R"(<definition><control type="label">)"
               R"(<label>$PARAM[label]</label><info>$PARAM[info]</info>)"
               R"(</control></definition>)"
               R"(</include>)"
               R"(<include name="Outer"><definition>)"
               R"(<include content="Inner">)"
               R"(<param name="label" value="$PARAM[label]"/>)"
               R"(<param name="info">$PARAM[info]</param>)"
               R"(</include>)"
               R"(</definition></include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Outer"/></window>)"),
            Normalize(R"(<window><control type="label">)"
                      R"(<label>inner default</label><info>inner info</info>)"
                      R"(</control></window>)"));

  EXPECT_EQ(Resolve(R"(<window><include content="Outer">)"
                    R"(<param name="label" value="outer"/>)"
                    R"(</include></window>)"),
            Normalize(R"(<window><control type="label">)"
                      R"(<label>outer</label><info>inner info</info>)"
                      R"(</control></window>)"));
}

TEST_F(TestGUIIncludes, ParametersAfterLeadingComment)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Commented">)"
               R"(<param name="p" default="value"/>)"
               R"(<definition>)"
               R"(<!-- comment before the first control -->)"
               R"(<control type="group">)"
               R"(<!-- comment before the first child -->)"
               R"(<label>$PARAM[p]</label>)"
               R"(<control type="label"><label>$PARAM[p]</label></control>)"
               R"(</control>)"
               R"(</definition>)"
               R"(</include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Commented"/></window>)"),
            Normalize(R"(<window><control type="group">)"
                      R"(<!-- comment before the first child -->)"
                      R"(<label>value</label>)"
                      R"(<control type="label"><label>value</label></control>)"
                      R"(</control></window>)"));
}

TEST_F(TestGUIIncludes, NestedInsideAControl)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Wrapper"><definition>)"
               R"(<control type="group"><control type="before"/><nested/><control type="after"/>)"
               R"(</control>)"
               R"(</definition></include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Wrapper">)"
                    R"(<param name="p" value="1"/>)"
                    R"(<control type="x"/><control type="y"/>)"
                    R"(</include></window>)"),
            Normalize(R"(<window><control type="group"><control type="before"/>)"
                      R"(<control type="x"/><control type="y"/>)"
                      R"(<control type="after"/></control></window>)"));
}

TEST_F(TestGUIIncludes, NestedInsideMultipleControls)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Wrapper"><definition>)"
               R"(<control type="group"><control type="group"><control type="label">)"
               R"(<label>before</label><nested/><label>after</label>)"
               R"(</control></control></control>)"
               R"(</definition></include></includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Wrapper">)"
                    R"(<param name="p" value="1"/><label>one</label><label>two</label>)"
                    R"(</include></window>)"),
            Normalize(R"(<window><control type="group"><control type="group">)"
                      R"(<control type="label"><label>before</label><label>one</label>)"
                      R"(<label>two</label><label>after</label></control>)"
                      R"(</control></control></window>)"));
}

TEST_F(TestGUIIncludes, NestedAtTopLevel)
{
  LoadIncludes(R"(<includes>)"
               R"(<include name="Wrapper"><definition>)"
               R"(<control type="before"/><nested/><control type="after"/>)"
               R"(</definition></include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window><include content="Wrapper">)"
                    R"(<control type="x"/><control type="y"/>)"
                    R"(</include></window>)"),
            Normalize(R"(<window><control type="before"/>)"
                      R"(<control type="x"/><control type="y"/>)"
                      R"(<nested/><control type="after"/></window>)"));
}

TEST_F(TestGUIIncludes, Constants)
{
  LoadIncludes(R"(<includes>)"
               R"(<constant name="W">100</constant>)"
               R"(<constant name="H">50</constant>)"
               R"(</includes>)");

  EXPECT_EQ(
      Resolve(R"(<window><control type="image">)"
              R"(<width>W</width><posx>W,H,7</posx><label>W</label>)"
              R"(<animation effect="slide" end="W,H" time="H" tween="W">WindowOpen</animation>)"
              R"(</control></window>)"),
      Normalize(
          R"(<window><control type="image">)"
          R"(<width>100</width><posx>100,50,7</posx><label>W</label>)"
          R"(<animation effect="slide" end="100,50" time="50" tween="W">WindowOpen</animation>)"
          R"(</control></window>)"));
}

TEST_F(TestGUIIncludes, Expressions)
{
  LoadIncludes(R"(<includes>)"
               R"(<expression name="A">Player.HasVideo</expression>)"
               R"(<expression name="B">$EXP[A] + Player.Paused</expression>)"
               R"(</includes>)");

  EXPECT_EQ(
      Resolve(R"(<window><control type="image">)"
              R"(<visible>$EXP[B]</visible><label>$EXP[A]</label>)"
              R"(<animation effect="fade" condition="!$EXP[A]">Conditional</animation>)"
              R"(</control></window>)"),
      Normalize(R"(<window><control type="image">)"
                R"(<visible>[[Player.HasVideo] + Player.Paused]</visible><label>$EXP[A]</label>)"
                R"(<animation effect="fade" condition="![Player.HasVideo]">Conditional</animation>)"
                R"(</control></window>)"));
}

TEST_F(TestGUIIncludes, SkinVariable)
{
  LoadIncludes(R"(<includes>)"
               R"(<expression name="Yes">true</expression>)"
               R"(<variable name="V">)"
               R"(<value condition="$EXP[Yes]">conditional</value>)"
               R"(<value>fallback</value>)"
               R"(</variable>)"
               R"(</includes>)");

  std::unique_ptr<const INFO::CSkinVariableString> variable(
      m_includes.CreateSkinVariable("V", INFO::DEFAULT_CONTEXT));
  ASSERT_NE(variable, nullptr);
  EXPECT_EQ(variable->GetName(), "V");
  EXPECT_EQ(variable->GetValue(INFO::DEFAULT_CONTEXT), "conditional");
  EXPECT_EQ(m_includes.CreateSkinVariable("Missing", INFO::DEFAULT_CONTEXT), nullptr);
}

TEST_F(TestGUIIncludes, ConditionalIncludes)
{
  LoadIncludes(R"(<includes>)"
               R"(<expression name="No">false</expression>)"
               R"(<include name="Shown"><control type="shown"/></include>)"
               R"(<include name="Hidden"><control type="hidden"/></include>)"
               R"(</includes>)");

  std::map<INFO::InfoPtr, bool> conditions;
  EXPECT_EQ(Resolve(R"(<window>)"
                    R"(<include condition="true">Shown</include>)"
                    R"(<include content="Hidden" condition="$EXP[No]"/>)"
                    R"(</window>)",
                    &conditions),
            Normalize(R"(<window><control type="shown"/>)"
                      R"(<include content="Hidden" condition="[false]"/></window>)"));

  ASSERT_EQ(conditions.size(), 2u);
  int trueCount = 0;
  for (const auto& [condition, value] : conditions)
    trueCount += value ? 1 : 0;
  EXPECT_EQ(trueCount, 1);
}

TEST_F(TestGUIIncludes, IncludeFiles)
{
  WriteFile("xml/Extra.xml", R"(<includes><include name="FromIncludes"><control type="a"/>)"
                             R"(</include></includes>)");
  WriteFile("xml/Window.xml", R"(<includes><include name="FromWindow"><control type="b"/>)"
                              R"(</include></includes>)");
  LoadIncludes(R"(<includes><include file="Extra.xml"/></includes>)");

  EXPECT_EQ(Resolve(R"(<window><include>FromIncludes</include>)"
                    R"(<include file="Window.xml">FromWindow</include></window>)"),
            Normalize(R"(<window><control type="a"/><control type="b"/></window>)"));
}

TEST_F(TestGUIIncludes, InvalidIncludeStays)
{
  LoadIncludes(R"(<includes><include name="Valid"><control type="a"/></include></includes>)");

  EXPECT_EQ(Resolve(R"(<window><include>Missing</include><include>Valid</include></window>)"),
            Normalize(R"(<window><include>Missing</include><control type="a"/></window>)"));
}

TEST_F(TestGUIIncludes, Defaults)
{
  LoadIncludes(R"(<includes>)"
               R"(<default type="label">)"
               R"(<left>10</left><top>20</top><right>30</right><font>font13</font>)"
               R"(</default>)"
               R"(<include name="Label"><control type="label"><posy>1</posy></control></include>)"
               R"(</includes>)");

  EXPECT_EQ(Resolve(R"(<window>)"
                    R"(<control type="label"><posx>5</posx><font>own</font></control>)"
                    R"(<control type="image"><posx>5</posx></control>)"
                    R"(<include>Label</include>)"
                    R"(</window>)"),
            Normalize(R"(<window>)"
                      R"(<control type="label"><posx>5</posx><font>own</font>)"
                      R"(<top>20</top><font>font13</font></control>)"
                      R"(<control type="image"><posx>5</posx></control>)"
                      R"(<control type="label"><posy>1</posy>)"
                      R"(<left>10</left><right>30</right><font>font13</font></control>)"
                      R"(</window>)"));
}

TEST_F(TestGUIIncludes, Maps)
{
  LoadIncludes(R"(<includes>)"
               R"(<map name="codec"><entry key="h264">AVC</entry></map>)"
               R"(</includes>)");

  EXPECT_EQ(m_includes.LookupSkinMap("codec", "h264"), "AVC");
  EXPECT_EQ(m_includes.LookupSkinMap("codec", "hevc"), "hevc");
}
