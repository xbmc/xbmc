/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/GUIButtonControl.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIFontTTF.h"
#include "guilib/GUILabel.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIListLabel.h"
#include "guilib/GUITextLayout.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/test/TestGUIStubs.h"
#include "test/TestUtils.h"
#include "utils/TransformMatrix.h"
#include "windowing/GraphicContext.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
class CTestTexture : public CTexture
{
public:
  using CTexture::CTexture;
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int unit) override {}
};

class CTestFont : public CGUIFontTTF
{
public:
  CTestFont() : CGUIFontTTF("test") {}

  using CGUIFontTTF::FontFace;
  using CGUIFontTTF::GetCharacter;
  using CGUIFontTTF::GetFittingLengthInternal;
  using CGUIFontTTF::GetHarfBuzzShapedGlyphs;
  using CGUIFontTTF::GetTextWidthInternal;
  using CGUIFontTTF::m_color;
  using CGUIFontTTF::RenderCharacter;

  std::vector<uint8_t> m_pixels;
  mutable unsigned int m_buffersCreated{0};

private:
  std::unique_ptr<CTexture> ReallocTexture(unsigned int& newHeight) override
  {
    newHeight = CTexture::PadPow2(newHeight);
    m_textureHeight = newHeight;
    m_textureScaleY = 1.0f / newHeight;
    return std::make_unique<CTestTexture>(m_textureWidth, newHeight);
  }
  bool CopyCharToTexture(const uint8_t* pixels,
                         unsigned int pitch,
                         unsigned int x1,
                         unsigned int y1,
                         unsigned int x2,
                         unsigned int y2) override
  {
    m_pixels.assign(pixels, pixels + pitch * (y2 - y1));
    return true;
  }
  CVertexBuffer CreateVertexBuffer(const std::vector<SVertex>& vertices) const override
  {
    ++m_buffersCreated;
    return {};
  }
  void DeleteHardwareTexture() override {}
  bool FirstBegin() override { return false; }
  void LastEnd() override {}
};

// a texture that draws nothing
class CTestGUITexture : public CGUITexture
{
public:
  CTestGUITexture(float posX, float posY, float width, float height, const CTextureInfo& texture)
    : CGUITexture(posX, posY, width, height, texture)
  {
  }
  CGUITexture* Clone() const override { return new CTestGUITexture(*this); }

protected:
  void Begin(KODI::UTILS::COLOR::Color color) override {}
  void Draw(float* x,
            float* y,
            float* z,
            const CRect& texture,
            const CRect& diffuse,
            int orientation) override
  {
  }
  void End() override {}
};

using FontFace = CTestFont::FontFace;
constexpr char PRIMARY_FONT[] = "addons/skin.estuary/fonts/NotoSans-Regular.ttf";
constexpr character_t SYMBOL = 0x25D3;
} // namespace

class TestGUIFontTTF : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_font = std::make_unique<CTestFont>();
    ASSERT_TRUE(m_font->Load(XBMC_REF_FILE_PATH(PRIMARY_FONT)));
  }

  void TearDown() override
  {
    m_font.reset();
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  std::unique_ptr<CTestFont> m_font;
};

TEST_F(TestGUIFontTTF, FadeAndZoomReuseTextAndShadowBuffers)
{
  CGUIFont font("test", 0, 0xffffffff, 0x80000000, 1.0f, 20.0f, m_font.get());
  const vecText text{U'A', U'B'};
  auto& context = m_winSystem.GetGfxContext();

  font.DrawText(0, 0, 0, 0, text, 0, 0);
  ASSERT_EQ(m_font->m_buffersCreated, 2u);

  context.AddTransform(TransformMatrix::CreateFader(0.5f));
  font.DrawText(0, 0, 0, 0, text, 0, 0);
  context.RemoveTransform();
  EXPECT_EQ(m_font->m_buffersCreated, 2u);

  context.AddTransform(TransformMatrix::CreateScaler(1.2f, 1.2f));
  font.DrawText(0, 0, 0, 0, text, 0, 0);
  context.RemoveTransform();
  EXPECT_EQ(m_font->m_buffersCreated, 2u);

  font.DrawText(0, 0, 0x80ffffff, 0, text, 0, 0);
  EXPECT_EQ(m_font->m_buffersCreated, 3u);
}

TEST_F(TestGUIFontTTF, MissingSymbolUsesFallback)
{
  const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(vecText{SYMBOL});
  ASSERT_EQ(glyphs.size(), 1u);
  EXPECT_NE(glyphs[0].m_glyphInfo.codepoint, 0u);
  EXPECT_EQ(glyphs[0].m_fontFace, FontFace::Symbols);
}

TEST_F(TestGUIFontTTF, MissingLetterUsesTextFallback)
{
  // Arabic letter alef, which Noto Sans has no glyph for
  const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(vecText{0x0627});
  ASSERT_EQ(glyphs.size(), 1u);
  EXPECT_NE(glyphs[0].m_glyphInfo.codepoint, 0u);
  EXPECT_EQ(glyphs[0].m_fontFace, FontFace::Text);
}

TEST_F(TestGUIFontTTF, SymbolInCaptionKeepsTextClusters)
{
  const std::u32string caption = U"8 Badges [👁️121/251] [◓145/251] [🅰26/26]";
  const vecText text(caption.begin(), caption.end());
  const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(text);
  ASSERT_EQ(glyphs.size(), text.size() - 1);
  for (const auto& glyph : glyphs)
  {
    EXPECT_NE(glyph.m_glyphInfo.codepoint, 0u);
    ASSERT_LT(glyph.m_glyphInfo.cluster, text.size());
    const character_t codepoint = text[glyph.m_glyphInfo.cluster];
    EXPECT_EQ(glyph.m_fontFace, codepoint == SYMBOL                            ? FontFace::Symbols
                                : codepoint == 0x1F441 || codepoint == 0x1F170 ? FontFace::Emoji
                                                                               : FontFace::Primary);
  }
}

TEST_F(TestGUIFontTTF, PrimarySymbolTakesPrecedence)
{
  CTestFont font;
  ASSERT_TRUE(font.Load(XBMC_REF_FILE_PATH("media/Fonts/arial.ttf")));
  const auto glyphs = font.GetHarfBuzzShapedGlyphs(vecText{SYMBOL});
  ASSERT_EQ(glyphs.size(), 1u);
  EXPECT_NE(glyphs[0].m_glyphInfo.codepoint, 0u);
  EXPECT_EQ(glyphs[0].m_fontFace, FontFace::Primary);
}

TEST_F(TestGUIFontTTF, EmojiSequencesStayTogetherBesideSymbols)
{
  for (const vecText& sequence : {vecText{0x263A, 0xFE0F}, vecText{0x1F469, 0x200D, 0x1F4BB},
                                  vecText{0x1F44D, 0x1F3FD}, vecText{0x1F1FA, 0x1F1F8}})
  {
    SCOPED_TRACE(testing::PrintToString(sequence));
    for (const bool prefixText : {false, true})
    {
      SCOPED_TRACE(prefixText);
      const size_t firstEmoji = prefixText ? 1 : 0;
      vecText referenceText(firstEmoji, U'A');
      referenceText.insert(referenceText.end(), sequence.begin(), sequence.end());
      const auto reference = m_font->GetHarfBuzzShapedGlyphs(referenceText);
      ASSERT_GT(reference.size(), firstEmoji);
      EXPECT_NE(reference[firstEmoji].m_glyphInfo.codepoint, 0u);

      vecText text = referenceText;
      text.insert(text.begin() + firstEmoji, SYMBOL);
      text.push_back(SYMBOL);
      const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(text);
      ASSERT_EQ(glyphs.size(), reference.size() + 2);
      EXPECT_EQ(glyphs[firstEmoji].m_fontFace, FontFace::Symbols);
      for (size_t i = firstEmoji; i < reference.size(); ++i)
      {
        EXPECT_EQ(reference[i].m_fontFace, FontFace::Emoji);
        EXPECT_EQ(glyphs[i + 1].m_fontFace, FontFace::Emoji);
        EXPECT_EQ(glyphs[i + 1].m_glyphInfo.codepoint, reference[i].m_glyphInfo.codepoint);
        EXPECT_EQ(glyphs[i + 1].m_glyphInfo.cluster, reference[i].m_glyphInfo.cluster + 1);
        EXPECT_EQ(glyphs[i + 1].m_glyphPosition.x_advance, reference[i].m_glyphPosition.x_advance);
        EXPECT_EQ(glyphs[i + 1].m_glyphPosition.y_advance, reference[i].m_glyphPosition.y_advance);
        EXPECT_EQ(glyphs[i + 1].m_glyphPosition.x_offset, reference[i].m_glyphPosition.x_offset);
        EXPECT_EQ(glyphs[i + 1].m_glyphPosition.y_offset, reference[i].m_glyphPosition.y_offset);
      }
      EXPECT_EQ(glyphs.back().m_fontFace, FontFace::Symbols);
      EXPECT_EQ(glyphs.back().m_glyphInfo.cluster, text.size() - 1);
    }
  }

  const auto textGlyphs = m_font->GetHarfBuzzShapedGlyphs(vecText{0x263A, 0xFE0E});
  ASSERT_FALSE(textGlyphs.empty());
  for (const auto& glyph : textGlyphs)
    EXPECT_EQ(glyph.m_fontFace, FontFace::Primary);
}

TEST_F(TestGUIFontTTF, CacheSeparatesEqualGlyphIndicesFromDifferentFaces)
{
  const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(vecText{SYMBOL});
  ASSERT_EQ(glyphs.size(), 1u);
  const FT_UInt glyphIndex = glyphs[0].m_glyphInfo.codepoint;
  const std::array faces{FontFace::Primary, FontFace::Symbols, FontFace::Emoji, FontFace::Text};
  std::array<character_t, 4> keys{};
  for (size_t i = 0; i < faces.size(); ++i)
  {
    const auto* character = m_font->GetCharacter(SYMBOL, glyphIndex, faces[i]);
    ASSERT_NE(character, nullptr);
    keys[i] = character->m_glyphAndStyle;
  }
  for (size_t i = 0; i < keys.size(); ++i)
  {
    for (size_t j = i + 1; j < keys.size(); ++j)
    {
      EXPECT_NE(keys[i], keys[j]);
    }
  }
  for (size_t i = 0; i < faces.size(); ++i)
  {
    const auto* character = m_font->GetCharacter(SYMBOL, glyphIndex, faces[i]);
    ASSERT_NE(character, nullptr);
    EXPECT_EQ(character->m_glyphAndStyle, keys[i]);
  }
}

TEST_F(TestGUIFontTTF, SymbolKeepsTextStylesAndColor)
{
  const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(vecText{SYMBOL});
  ASSERT_EQ(glyphs.size(), 1u);
  const FT_UInt glyphIndex = glyphs[0].m_glyphInfo.codepoint;
  const auto* normal = m_font->GetCharacter(SYMBOL, glyphIndex, FontFace::Symbols);
  ASSERT_NE(normal, nullptr);
  const auto normalPixels = m_font->m_pixels;
  const auto normalKey = normal->m_glyphAndStyle;
  ASSERT_FALSE(normalPixels.empty());
  bool visible = false;
  for (size_t i = 0; i < normalPixels.size(); i += 4)
  {
    EXPECT_EQ(normalPixels[i], 255);
    EXPECT_EQ(normalPixels[i + 1], 255);
    EXPECT_EQ(normalPixels[i + 2], 255);
    visible |= normalPixels[i + 3] != 0;
  }
  EXPECT_TRUE(visible);

  constexpr KODI::UTILS::COLOR::Color color = 0x7F129B30;
  std::vector<SVertex> vertices;
  m_font->RenderCharacter(m_winSystem.GetGfxContext(), 0, 0, normal, color, true, vertices);
  EXPECT_FALSE(vertices.empty());
  EXPECT_EQ(m_font->m_color, color);

  const auto* shadow = m_font->GetCharacter(SYMBOL, glyphIndex, FontFace::Symbols, true);
  ASSERT_NE(shadow, nullptr);
  EXPECT_EQ(shadow->m_glyphAndStyle, normalKey);

  for (const uint32_t style : {FONT_STYLE_BOLD, FONT_STYLE_ITALICS, FONT_STYLE_LIGHT})
  {
    const auto* styled = m_font->GetCharacter(SYMBOL | (static_cast<character_t>(style) << 40),
                                              glyphIndex, FontFace::Symbols);
    ASSERT_NE(styled, nullptr);
    EXPECT_NE(styled->m_glyphAndStyle, normalKey);
    EXPECT_NE(m_font->m_pixels, normalPixels);
  }
}

TEST_F(TestGUIFontTTF, SymbolReceivesTextBorder)
{
  const auto glyphs = m_font->GetHarfBuzzShapedGlyphs(vecText{SYMBOL});
  ASSERT_EQ(glyphs.size(), 1u);
  const FT_UInt glyphIndex = glyphs[0].m_glyphInfo.codepoint;
  const auto* normal = m_font->GetCharacter(SYMBOL, glyphIndex, FontFace::Symbols);
  ASSERT_NE(normal, nullptr);

  CTestFont borderFont;
  ASSERT_TRUE(borderFont.Load(XBMC_REF_FILE_PATH(PRIMARY_FONT), 20.0f, 1.0f, 1.0f, true));
  const auto* border = borderFont.GetCharacter(SYMBOL, glyphIndex, FontFace::Symbols, true);
  ASSERT_NE(border, nullptr);
  EXPECT_GT(border->m_right - border->m_left, normal->m_right - normal->m_left);
  EXPECT_GT(border->m_bottom - border->m_top, normal->m_bottom - normal->m_top);
}

TEST_F(TestGUIFontTTF, FittingLengthMatchesWidthOfPrefixes)
{
  // digits have no kerning, so the width of a prefix does not depend on the following character
  vecText text;
  for (int i = 0; i < 200; ++i)
    text.push_back(U'0' + i % 10);
  const float textWidth = m_font->GetTextWidthInternal(text);
  for (float maxWidth = 0; maxWidth <= textWidth + 10; maxWidth += 7.5f)
  {
    SCOPED_TRACE(maxWidth);
    size_t expected = 0;
    for (size_t n = 1; n <= text.size(); ++n)
    {
      if (m_font->GetTextWidthInternal({text.data(), n}) <= maxWidth)
        expected = n;
    }
    EXPECT_EQ(m_font->GetFittingLengthInternal(text, maxWidth), expected);
  }
}

TEST_F(TestGUIFontTTF, FittingLengthKeepsClustersTogether)
{
  vecText text;
  for (int i = 0; i < 50; ++i)
    text.insert(text.end(), {U'e', 0x0301});
  const float textWidth = m_font->GetTextWidthInternal(text);
  for (float maxWidth = 0; maxWidth <= textWidth; maxWidth += 3.0f)
  {
    SCOPED_TRACE(maxWidth);
    EXPECT_EQ(m_font->GetFittingLengthInternal(text, maxWidth) % 2, 0u);
  }
}

TEST_F(TestGUIFontTTF, ScrollingListLabelWaitsWithoutRedrawing)
{
  CGUIFont font("test", FONT_STYLE_NORMAL, 0, 0, 1.0f, 20.0f, m_font.get());
  CLabelInfo info;
  info.font = &font;
  CGUIListLabel label(0, 1, 0, 0, 50, 20, info, {}, CGUIControl::FOCUS);
  label.SetLabel("A title wider than the label");
  label.SetFocus(true);

  CDirtyRegionList dirtyRegions;
  label.DoProcess(0, dirtyRegions);
  ASSERT_FALSE(dirtyRegions.empty());
  dirtyRegions.clear();
  for (unsigned int time = 10; time < 1000; time += 10)
  {
    label.DoProcess(time, dirtyRegions);
    ASSERT_TRUE(dirtyRegions.empty()) << time;
    ASSERT_TRUE(label.IsControlDirty()) << time;
  }
  label.DoProcess(1000, dirtyRegions);
  EXPECT_FALSE(dirtyRegions.empty());

  dirtyRegions.clear();
  label.SetLabel("Another title wider than the label");
  label.DoProcess(1100, dirtyRegions);
  EXPECT_FALSE(dirtyRegions.empty());
  dirtyRegions.clear();
  label.DoProcess(2099, dirtyRegions);
  EXPECT_TRUE(dirtyRegions.empty());
  label.DoProcess(2100, dirtyRegions);
  EXPECT_FALSE(dirtyRegions.empty());
}

TEST_F(TestGUIFontTTF, WrappedLinesKeepTheDirectionOfTheirParagraph)
{
  class CTestLayout : public CGUITextLayout
  {
  public:
    using CGUITextLayout::CGUITextLayout;
    using CGUITextLayout::m_lines;
  };

  CGUIFont font("test", 0, 0xffffffff, 0, 1.0f, 20.0f, m_font.get());
  const vecText word{U'2', U'0', U'0', U'1'};
  const float width = font.GetTextWidth(word) * 1.5f;

  // the first line has a number only, the second a word in the other direction
  CTestLayout layout(&font, true);
  layout.Update("2001 שלום Kodi", width);
  ASSERT_GE(layout.m_lines.size(), 3u);
  for (const CGUIString& line : layout.m_lines)
    EXPECT_TRUE(line.m_rightToLeft);

  // the word that makes it read right to left is cut off
  CTestLayout oneLine(&font, true, font.GetLineHeight());
  oneLine.Update("2001 שלום", width);
  ASSERT_EQ(oneLine.m_lines.size(), 1u);
  EXPECT_TRUE(oneLine.IsRightToLeft());
}

TEST_F(TestGUIFontTTF, StartAlignmentStaysInsideTheAutoWidth)
{
  using KODI::GUILIB::TEST::CTestGUIComponent;
  const CTestGUIComponent gui(CTestGUIComponent::InfoManager::WITH);

  constexpr float left = 100;
  constexpr float maxWidth = 300;
  constexpr float minWidth = 90;
  CGUIFont font("test", FONT_STYLE_NORMAL, 0, 0, 1.0f, 20.0f, m_font.get());
  CLabelInfo info;
  info.font = &font;
  info.align = XBFONT_START;

  CGUILabelControl control(0, 1, left, 0, maxWidth, 100, info, false, false);
  control.SetWidthControl(1, false);
  const std::unique_ptr<CGUILabelControl> label(control.Clone());
  unsigned int time = 0;
  CDirtyRegionList dirtyRegions;
  const auto show = [&](const std::string& text)
  {
    label->SetLabel(text);
    label->UpdateInfo();
    label->DoProcess(++time, dirtyRegions);
    return label->CalcRenderRegion();
  };

  for (const std::string text : {"Hello", "שלום", "Hello Kodi[CR]שלום", "שלום Kodi[CR]Hello"})
  {
    SCOPED_TRACE(text);
    const CRect rect = show(text);
    const float width = label->GetWidth();
    ASSERT_GT(width, 1.0f);
    ASSERT_LT(width, maxWidth);
    EXPECT_FLOAT_EQ(left, rect.x1);
    EXPECT_FLOAT_EQ(left + width, rect.x2);

    // nothing changes, so nothing is drawn again
    dirtyRegions.clear();
    show(text);
    EXPECT_TRUE(dirtyRegions.empty());
  }

  // a longer text gets all the space up to the maximum
  std::string longText;
  for (int i = 0; i < 40; ++i)
    longText += "שלום ";
  const CRect rect = show(longText);
  EXPECT_FLOAT_EQ(left, rect.x1);
  EXPECT_FLOAT_EQ(left + maxWidth, rect.x2);

  // a text narrower than the minimum ends at the edge of the minimum
  label->SetWidthControl(minWidth, false);
  EXPECT_FLOAT_EQ(left + minWidth, show("של").x2);
  EXPECT_FLOAT_EQ(left, show("Hi").x1);
  EXPECT_FLOAT_EQ(left, show("Hi[CR]של").x1);
  EXPECT_FLOAT_EQ(left + minWidth, label->CalcRenderRegion().x2);

  // right aligned text is at the edge of the maximum
  label->SetAlignment(XBFONT_RIGHT);
  EXPECT_FLOAT_EQ(left + maxWidth, show("שלום").x2);
}

TEST_F(TestGUIFontTTF, StartAlignmentLeavesRoomForTheLabelAtTheSameEdge)
{
  constexpr float left = 100;
  constexpr float width = 300;
  constexpr float space = 10;
  constexpr float cutSpace = 20;
  CGUIFont font("test", FONT_STYLE_NORMAL, 0, 0, 1.0f, 20.0f, m_font.get());
  CLabelInfo info;
  info.font = &font;
  info.align = XBFONT_START;
  CGUILabel title(left, 0, width, 20, info, CGUILabel::OVER_FLOW_TRUNCATE);
  info.align = XBFONT_RIGHT;
  CGUILabel value(left, 0, width, 20, info, CGUILabel::OVER_FLOW_TRUNCATE);

  std::string longText;
  for (int i = 0; i < 40; ++i)
    longText += "שלום ";

  // a title narrower than the value, a wider one, and one that is too long
  for (const std::string& text : {std::string("של"), std::string("שלום שלום שלום"), longText})
  {
    for (const bool titleFirst : {true, false})
    {
      SCOPED_TRACE(text);
      title.SetMaxRect(left, 0, width, 20);
      value.SetMaxRect(left, 0, width, 20);
      title.SetText(text);
      value.SetText("2001");
      const float titleWidth = title.GetRenderRect().Width();
      const CRect valueRect = value.GetRenderRect();

      EXPECT_TRUE(titleFirst ? CGUILabel::CheckAndCorrectOverlap(title, value)
                             : CGUILabel::CheckAndCorrectOverlap(value, title));
      EXPECT_EQ(valueRect, value.GetRenderRect());
      const bool isCut = titleWidth + space > valueRect.x1 - left;
      EXPECT_EQ(isCut, text == longText);
      EXPECT_FLOAT_EQ(valueRect.x1 - (isCut ? cutSpace : space), title.GetRenderRect().x2);
      EXPECT_FLOAT_EQ(isCut ? valueRect.x1 - cutSpace - left : titleWidth,
                      title.GetRenderRect().Width());
      EXPECT_FALSE(CGUILabel::CheckAndCorrectOverlap(title, value));
    }
  }

  // two long texts share the space, as they do if the title is on the left
  title.SetMaxRect(left, 0, width, 20);
  value.SetMaxRect(left, 0, width, 20);
  value.SetText(std::string(200, 'x'));
  EXPECT_TRUE(CGUILabel::CheckAndCorrectOverlap(title, value));
  EXPECT_FLOAT_EQ(left, title.GetRenderRect().x1);
  EXPECT_FLOAT_EQ(left + width / 2 - cutSpace / 2, title.GetRenderRect().x2);
  EXPECT_FLOAT_EQ(left + width / 2 + cutSpace / 2, value.GetRenderRect().x1);
  EXPECT_FLOAT_EQ(left + width, value.GetRenderRect().x2);
}

TEST_F(TestGUIFontTTF, StartAlignmentCutsNothingInAnAutoWidthButton)
{
  using KODI::GUILIB::TEST::CTestGUIComponent;
  const CTestGUIComponent gui(CTestGUIComponent::InfoManager::WITH);

  CGUITexture::Register(
      [](float posX, float posY, float width, float height,
         const CTextureInfo& texture) -> CGUITexture*
      { return new CTestGUITexture(posX, posY, width, height, texture); },
      [](const CRect&, KODI::UTILS::COLOR::Color, CTexture*, const CRect*, float, bool) {});

  struct CTestButton : CGUIButtonControl
  {
    using CGUIButtonControl::CGUIButtonControl;
    using CGUIButtonControl::m_bInvalidated;
    using CGUIButtonControl::m_controlDirtyState;
    using CGUIButtonControl::m_label;
    using CGUIButtonControl::m_label2;
    using CGUIButtonControl::ProcessText;
  };

  CGUIFont font("test", FONT_STYLE_NORMAL, 0, 0, 1.0f, 20.0f, m_font.get());
  CLabelInfo info;
  info.font = &font;
  info.align = XBFONT_START;
  for (const float offset : {0.0f, 2.0f, 10.0f})
  {
    for (const std::string text : {"Hello", "שלום שלום"})
    {
      SCOPED_TRACE(text + " " + std::to_string(offset));
      info.offsetX = offset;
      CTestButton button(0, 1, 100.3f, 0, 0, 20, {}, {}, info);
      button.SetMinWidth(1);
      button.SetLabel(text);
      button.SetLabel2("2001");
      button.ProcessText(1); // the width is known once the texts are
      button.ProcessText(2);
      EXPECT_NEAR(button.m_label.GetTextWidth(), button.m_label.GetRenderRect().Width(), 0.5f);
      EXPECT_NEAR(button.m_label2.GetTextWidth(), button.m_label2.GetRenderRect().Width(), 0.5f);

      // nothing changes, so nothing is drawn again
      button.m_controlDirtyState = 0;
      button.m_bInvalidated = false;
      button.ProcessText(3);
      EXPECT_FALSE(button.IsControlDirty());
      EXPECT_FALSE(button.m_bInvalidated);
    }
  }
}

TEST_F(TestGUIFontTTF, StartAlignmentKeepsTheTextOffsetInTheAutoWidth)
{
  using KODI::GUILIB::TEST::CTestGUIComponent;
  const CTestGUIComponent gui(CTestGUIComponent::InfoManager::WITH);

  constexpr float left = 100;
  constexpr float maxWidth = 300;
  constexpr float minWidth = 90;
  constexpr float offset = 10;
  CGUIFont font("test", FONT_STYLE_NORMAL, 0, 0, 1.0f, 20.0f, m_font.get());
  CLabelInfo info;
  info.font = &font;
  info.align = XBFONT_START;
  info.offsetX = offset;

  CGUILabelControl label(0, 1, left, 0, maxWidth, 100, info, false, false);
  label.SetWidthControl(1, false);
  unsigned int time = 0;
  CDirtyRegionList dirtyRegions;
  const auto show = [&](const std::string& text)
  {
    label.SetLabel(text);
    label.UpdateInfo();
    label.DoProcess(++time, dirtyRegions);
    return label.CalcRenderRegion();
  };

  // both directions begin at the same place, also if the paragraphs change their order
  for (const std::string text : {"Hello", "שלום", "Hello Kodi[CR]שלום", "שלום[CR]Hello Kodi"})
  {
    SCOPED_TRACE(text);
    const CRect rect = show(text);
    EXPECT_FLOAT_EQ(left + offset, rect.x1);
    EXPECT_FLOAT_EQ(left + offset + label.GetWidth(), rect.x2);
  }

  // the offset is kept at both edges of the minimum and of the maximum
  label.SetWidthControl(minWidth, false);
  EXPECT_FLOAT_EQ(left + minWidth - offset, show("של").x2);
  EXPECT_FLOAT_EQ(left + offset, show("Hi").x1);
  std::string longText;
  for (int i = 0; i < 40; ++i)
    longText += "שלום ";
  const CRect rect = show(longText);
  EXPECT_FLOAT_EQ(left + offset, rect.x1);
  EXPECT_FLOAT_EQ(left + maxWidth - offset, rect.x2);
}

TEST_F(TestGUIFontTTF, StartAlignmentUsesTheMinimumWithoutAMaximum)
{
  using KODI::GUILIB::TEST::CTestGUIComponent;
  const CTestGUIComponent gui(CTestGUIComponent::InfoManager::WITH);

  constexpr float left = 100;
  constexpr float minWidth = 90;
  CGUIFont font("test", FONT_STYLE_NORMAL, 0, 0, 1.0f, 20.0f, m_font.get());
  CLabelInfo info;
  info.font = &font;
  info.align = XBFONT_START;

  CGUILabelControl label(0, 1, left, 0, 0, 100, info, false, false);
  label.SetWidthControl(minWidth, false);
  unsigned int time = 0;
  CDirtyRegionList dirtyRegions;
  const auto show = [&](const std::string& text)
  {
    label.SetLabel(text);
    label.UpdateInfo();
    label.DoProcess(++time, dirtyRegions);
    return label.CalcRenderRegion();
  };

  EXPECT_FLOAT_EQ(left, show("Hi").x1);
  EXPECT_FLOAT_EQ(left + minWidth, show("של").x2);
  EXPECT_FLOAT_EQ(minWidth, label.GetWidth());
  const CRect both = show("Hi[CR]של");
  EXPECT_FLOAT_EQ(left, both.x1);
  EXPECT_FLOAT_EQ(left + minWidth, both.x2);

  // a longer text takes up its own width
  const CRect rect = show("שלום שלום שלום שלום שלום שלום");
  ASSERT_GT(label.GetWidth(), minWidth);
  EXPECT_FLOAT_EQ(left, rect.x1);
  EXPECT_FLOAT_EQ(left + label.GetWidth(), rect.x2);
}
