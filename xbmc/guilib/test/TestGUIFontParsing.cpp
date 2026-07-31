/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIFontParsing.h"
#include "utils/XBMCTinyXML2.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// Parses a <fontset> document and hands back the first <font> child, which is
// what ParseFontSet expects, mirroring LoadFontsFromFile's call.
const tinyxml2::XMLNode* FirstFontNode(CXBMCTinyXML2& doc, const std::string& xml)
{
  EXPECT_TRUE(doc.Parse(xml));
  const tinyxml2::XMLElement* root = doc.RootElement();
  EXPECT_NE(root, nullptr);
  return root->FirstChildElement("font");
}
} // namespace

TEST(TestGUIFontParsing, ParseFontSetReadsNameFileAndSize)
{
  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font><name>font12</name><filename>MyFont.ttf</filename><size>24</size></font>
      <font><name>font14</name><filename>Other.ttf</filename><size>30</size></font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 2U);
  EXPECT_EQ(fonts[0].name, "font12");
  EXPECT_EQ(fonts[0].fileName, "MyFont.ttf");
  EXPECT_EQ(fonts[0].size, 24);
  EXPECT_EQ(fonts[1].name, "font14");
  EXPECT_EQ(fonts[1].size, 30);
}

TEST(TestGUIFontParsing, ParseFontSetSkipsEmptyName)
{
  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font><name></name><filename>MyFont.ttf</filename></font>
      <font><name>font13</name><filename>Good.ttf</filename></font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 1U);
  EXPECT_EQ(fonts[0].name, "font13");
}

TEST(TestGUIFontParsing, ParseFontSetKeepsEntryWithNoFilename)
{
  // An omitted <filename> means "inherit the active skin's typeface". The
  // parser must pass it through; only the skin's own loader rejects it.
  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font><name>title</name><size>46</size><style>bold</style></font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 1U);
  EXPECT_EQ(fonts[0].name, "title");
  EXPECT_TRUE(fonts[0].fileName.empty());
  EXPECT_EQ(fonts[0].size, 46);
  EXPECT_EQ(fonts[0].style, FONT_STYLE_BOLD);
}

TEST(TestGUIFontParsing, ParseFontSetKeepsEntryWithNonTtfFilename)
{
  // An addon font scope ignores <filename>, so an entry naming a non-ttf file
  // must still reach it with its size and style. The global loader is the one
  // that rejects a file it cannot load.
  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font><name>title</name><filename>MyFont.otf</filename><size>46</size></font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 1U);
  EXPECT_EQ(fonts[0].name, "title");
  EXPECT_EQ(fonts[0].fileName, "MyFont.otf");
  EXPECT_EQ(fonts[0].size, 46);
}

TEST(TestGUIFontParsing, ParseFontSetAppliesDefaultsWhenAbsent)
{
  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font><name>font13</name><filename>Good.ttf</filename></font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 1U);
  EXPECT_EQ(fonts[0].size, 20);
  EXPECT_FLOAT_EQ(fonts[0].aspect, 1.0f);
  EXPECT_FLOAT_EQ(fonts[0].lineSpacing, 1.0f);
  EXPECT_EQ(fonts[0].style, FONT_STYLE_NORMAL);
}

TEST(TestGUIFontParsing, ParseFontSetReadsStyleBitmask)
{
  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font><name>f</name><filename>a.ttf</filename><style>bold italics</style></font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 1U);
  EXPECT_EQ(fonts[0].style, FONT_STYLE_BOLD | FONT_STYLE_ITALICS);
}

TEST(TestGUIFontParsing, ParseFontSetOnNullNodeYieldsEmpty)
{
  EXPECT_TRUE(ParseFontSet(nullptr).empty());
}

namespace
{
// ParseFontSet resolves <color>/<shadow> names through the colour manager, so
// this fixture registers a CGUIComponent the same way
// TestGUIControlFactory.cpp does for its GetColor tests.
class CGUITestColorManager : public CGUIColorManager
{
public:
  CGUITestColorManager()
  {
    CXBMCTinyXML2 xmlDoc;
    xmlDoc.Parse(std::string(R"(<colors>
                      <color name="red">ffff0000</color>
                      <color name="blue">ff0000ff</color>
                    </colors>)"));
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
} // namespace

TEST(TestGUIFontParsing, ParseFontSetReadsColorAndShadow)
{
  CGUITestComponent comp;

  CXBMCTinyXML2 doc;
  const auto* node = FirstFontNode(doc, R"(
    <fontset id="Default">
      <font>
        <name>font12</name>
        <filename>MyFont.ttf</filename>
        <color>red</color>
        <shadow>blue</shadow>
      </font>
    </fontset>)");

  const std::vector<FontDefinition> fonts = ParseFontSet(node);

  ASSERT_EQ(fonts.size(), 1U);
  EXPECT_EQ(fonts[0].textColor, 0xFFFF0000U);
  EXPECT_EQ(fonts[0].shadowColor, 0xFF0000FFU);
}

TEST(TestGUIFontParsing, StripIncludesRemovesFileAndConditionIncludes)
{
  CXBMCTinyXML2 doc;
  ASSERT_TRUE(doc.Parse(std::string(R"xml(
    <fonts>
      <include file="resource://resource.font.evil/Font.xml" />
      <include condition="System.HasAddon(x)">Something</include>
      <fontset id="Default"><font><name>f</name><filename>a.ttf</filename></font></fontset>
    </fonts>)xml")));

  EXPECT_EQ(StripIncludes(doc.RootElement()), 2);
  EXPECT_EQ(doc.RootElement()->FirstChildElement("include"), nullptr);
  EXPECT_NE(doc.RootElement()->FirstChildElement("fontset"), nullptr);
}

TEST(TestGUIFontParsing, StripIncludesLeavesCleanDocumentAlone)
{
  CXBMCTinyXML2 doc;
  ASSERT_TRUE(doc.Parse(std::string(
      R"(<fonts><fontset id="Default"><font><name>f</name><filename>a.ttf</filename></font></fontset></fonts>)")));

  EXPECT_EQ(StripIncludes(doc.RootElement()), 0);
  EXPECT_NE(doc.RootElement()->FirstChildElement("fontset"), nullptr);
}

TEST(TestGUIFontParsing, StripIncludesOnNullRootIsSafe)
{
  EXPECT_EQ(StripIncludes(nullptr), 0);
}

TEST(TestGUIFontParsing, EscapeFontNameNeutralisesLogInjection)
{
  EXPECT_EQ(EscapeFontName("font12"), "font12");
  EXPECT_EQ(EscapeFontName("a\nERROR: forged"), "a\\nERROR: forged");
  EXPECT_EQ(EscapeFontName("a\r\nb"), "a\\r\\nb");
  EXPECT_EQ(EscapeFontName("a\tb"), "a\\tb");
}

TEST(TestGUIFontParsing, EscapeFontNameTruncatesAbsurdlyLongNames)
{
  const std::string huge(1000, 'x');
  EXPECT_LE(EscapeFontName(huge).size(), 128U);
}
