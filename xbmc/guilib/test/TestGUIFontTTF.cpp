/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIFontTTF.h"
#include "guilib/GUIListLabel.h"
#include "guilib/GUITextLayout.h"
#include "guilib/Texture.h"
#include "guilib/test/TestGUIStubs.h"
#include "test/TestUtils.h"
#include "utils/TransformMatrix.h"
#include "windowing/GraphicContext.h"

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

TEST_F(TestGUIFontTTF, FittingLengthMeasuresTabBeforeGlyphCacheInsertion)
{
  // Measuring the tab inserts the regular 'X' before the styled tab in the glyph cache.
  const vecText text{U'\t' | (static_cast<character_t>(FONT_STYLE_BOLD) << 40)};
  std::array<float, 1> widths{};

  ASSERT_EQ(m_font->GetFittingLengthInternal(text, 500.0f, widths), 1u);
  EXPECT_FLOAT_EQ(widths[0], m_font->GetTextWidthInternal(text));
}

TEST_F(TestGUIFontTTF, FittingLengthReusesWidthsOnBothSidesOfWrap)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  const vecText text{U'K', U'o', U'd', U'i', U'电', U'影', U' ', U'T', U'V'};
  const float width = font.GetTextWidth({text.data(), 4});
  std::vector<float> widths(text.size());

  EXPECT_EQ(font.GetFittingLength(text, width, widths), 4u);
  EXPECT_FLOAT_EQ(widths[3], width);
  EXPECT_GT(widths[4], width);
  for (size_t i = 0; i < widths.size(); ++i)
  {
    if (widths[i] >= 0)
    {
      EXPECT_FLOAT_EQ(widths[i], font.GetTextWidth({text.data(), i + 1}));
    }
  }
}

TEST_F(TestGUIFontTTF, FittingLengthRejectsContextDependentPrefixes)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  const vecText text{U'!', U' ', U'e', U'\u0301', U' ', U'影'};
  std::vector<float> widths(text.size(), 42.0f);

  EXPECT_EQ(font.GetFittingLength(text, 500.0f, widths), text.size());
  EXPECT_LT(widths[0], 0.0f); // The punctuation inherits the script of the following letter.
  EXPECT_LT(widths[2], 0.0f); // Inside a combining sequence.
  EXPECT_LT(widths[3], 0.0f); // The last cluster spans multiple code points.
  EXPECT_FLOAT_EQ(widths.back(), font.GetTextWidth(text));
}

namespace
{
class CWrapLayout : public CGUITextLayout
{
public:
  using CGUITextLayout::CGUITextLayout;
  using CGUITextLayout::m_lines;
  using CGUITextLayout::WrapText;
};
} // namespace

TEST_F(TestGUIFontTTF, WrapFitsLaterBreakAfterWideEmojiPrefix)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true, font.GetLineHeight());
  const vecText first{U'🎬',     U'👨', U'\u200D', U'👩', U'\u200D', U'👧',
                      U'\u200D', U'👦', U'K',      U'i',  U'd',      U's'};
  const float width = font.GetTextWidth(first);
  ASSERT_GT(font.GetTextWidth({first.data(), 8}), width);

  layout.WrapText(first, width);
  ASSERT_EQ(layout.m_lines.size(), 1u);
  EXPECT_EQ(layout.m_lines.front().m_text, first);

  vecText text = first;
  text.insert(text.end(), {U' ', U'T', U'V'});
  layout.WrapText(text, width);
  ASSERT_EQ(layout.m_lines.size(), 1u);
  EXPECT_EQ(layout.m_lines.front().m_text, first);
}

TEST_F(TestGUIFontTTF, WrapKeepsWordWithSoftHyphenTogether)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText word{U'D', U'o', U'n', U'a', U'u', U'\u00AD', U'd', U'a', U'm', U'p', U'f'};
  vecText text{U'a', U' '};
  text.insert(text.end(), word.begin(), word.end());

  layout.WrapText(text, font.GetTextWidth(word));
  ASSERT_EQ(layout.m_lines.size(), 2u);
  EXPECT_EQ(layout.m_lines.front().m_text, vecText{U'a'});
  EXPECT_EQ(layout.m_lines.back().m_text, word);
}

TEST_F(TestGUIFontTTF, WrapMixedTextAfterIdeographs)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText first{U'T', U'V', U' ', U'电', U'影' | (character_t{1} << 32)};
  const vecText second{U'简', U'介'};
  vecText text = first;
  text.insert(text.end(), second.begin(), second.end());

  layout.WrapText(text, font.GetTextWidth(first));
  ASSERT_EQ(layout.m_lines.size(), 2u);
  EXPECT_EQ(layout.m_lines[0].m_text, first);
  EXPECT_FALSE(layout.m_lines[0].m_carriageReturn);
  EXPECT_EQ(layout.m_lines[1].m_text, second);
  EXPECT_TRUE(layout.m_lines[1].m_carriageReturn);
}

TEST_F(TestGUIFontTTF, WrapKeepsClosingPunctuationWithPrecedingText)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText pair{U'影', U'，'};
  layout.WrapText({U'电', U'影', U'，', U'好'}, font.GetTextWidth(pair));

  ASSERT_EQ(layout.m_lines.size(), 3u);
  EXPECT_EQ(layout.m_lines[0].m_text, vecText{U'电'});
  EXPECT_EQ(layout.m_lines[1].m_text, pair);
  EXPECT_EQ(layout.m_lines[2].m_text, vecText{U'好'});
}

TEST_F(TestGUIFontTTF, WrapPreservesGraphemesEvenWhenNoneFit)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  layout.WrapText({U'e', 0x0301, U'x'}, 0.5f);

  ASSERT_EQ(layout.m_lines.size(), 2u);
  EXPECT_EQ(layout.m_lines[0].m_text, (vecText{U'e', 0x0301}));
  EXPECT_EQ(layout.m_lines[1].m_text, vecText{U'x'});
}

TEST_F(TestGUIFontTTF, WrapRespectsWordBoundariesAndLineLimit)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true, 2 * font.GetLineHeight());
  const vecText word{U'o', U'n', U'e'};
  layout.WrapText({U'o', U'n', U'e', U' ', U' ', U'i', U't', U'\n', U'x'}, font.GetTextWidth(word));

  ASSERT_EQ(layout.m_lines.size(), 2u);
  EXPECT_EQ(layout.m_lines[0].m_text, word);
  EXPECT_EQ(layout.m_lines[1].m_text, (vecText{U'i', U't'}));
}

TEST_F(TestGUIFontTTF, WrapHonorsMandatoryBreaksAndBlankLines)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  for (float width : {0.0f, 500.0f})
  {
    SCOPED_TRACE(width);
    layout.WrapText({U'a', U'\u2028', U'b', U'\r', U'\n', U'\n', U'c', U'\u2029', U'd'}, width);

    ASSERT_EQ(layout.m_lines.size(), 5u);
    EXPECT_EQ(layout.m_lines[0].m_text, vecText{U'a'});
    EXPECT_EQ(layout.m_lines[1].m_text, vecText{U'b'});
    EXPECT_TRUE(layout.m_lines[2].m_text.empty());
    EXPECT_EQ(layout.m_lines[3].m_text, vecText{U'c'});
    EXPECT_EQ(layout.m_lines[4].m_text, vecText{U'd'});
    for (const auto& line : layout.m_lines)
      EXPECT_TRUE(line.m_carriageReturn);
  }
}

TEST_F(TestGUIFontTTF, WrapPreservesSpaceOnlyLines)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText text{U'a', U'\n', U' ', U' ', U'\u2028', U'b'};

  for (float width : {0.0f, 500.0f})
  {
    SCOPED_TRACE(width);
    layout.WrapText(text, width);
    ASSERT_EQ(layout.m_lines.size(), 3u);
    EXPECT_EQ(layout.m_lines[0].m_text, vecText{U'a'});
    EXPECT_EQ(layout.m_lines[1].m_text, width == 0 ? vecText(2, U' ') : vecText{});
    EXPECT_TRUE(layout.m_lines[1].m_carriageReturn);
    EXPECT_EQ(layout.m_lines[2].m_text, vecText{U'b'});
  }
}

TEST_F(TestGUIFontTTF, WrapUnlimitedWidthPreservesSpacesAndLineLimit)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true, 2 * font.GetLineHeight());
  const vecText first{U' ', U'a', U' '};
  vecText text = first;
  text.insert(text.end(), {U'\u0085', U'\u2028', U'b'});

  layout.WrapText(text, 0.0f);
  ASSERT_EQ(layout.m_lines.size(), 2u);
  EXPECT_EQ(layout.m_lines[0].m_text, first);
  EXPECT_TRUE(layout.m_lines[1].m_text.empty());
}

TEST_F(TestGUIFontTTF, WrapKeepsMandatoryBreaksAfterSoftWrap)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText row(120, U'影');
  vecText text{U'A', U'\u2028'};
  text.insert(text.end(), row.begin(), row.end());
  text.insert(text.end(), {U'尾', U' ', U'\u2028', U'\n', U'B'});

  layout.WrapText(text, font.GetTextWidth(row));
  ASSERT_EQ(layout.m_lines.size(), 5u);
  EXPECT_EQ(layout.m_lines[0].m_text, vecText{U'A'});
  EXPECT_EQ(layout.m_lines[1].m_text, row);
  EXPECT_FALSE(layout.m_lines[1].m_carriageReturn);
  EXPECT_EQ(layout.m_lines[2].m_text, vecText{U'尾'});
  EXPECT_TRUE(layout.m_lines[2].m_carriageReturn);
  EXPECT_TRUE(layout.m_lines[3].m_text.empty());
  EXPECT_EQ(layout.m_lines[4].m_text, vecText{U'B'});
}

TEST_F(TestGUIFontTTF, WrapKeepsNonBreakingSpaceInsideWord)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText word{U'1', U'\u00A0', U'2'};
  layout.WrapText({U'0', U' ', U'1', U'\u00A0', U'2'}, font.GetTextWidth(word));

  ASSERT_EQ(layout.m_lines.size(), 2u);
  EXPECT_EQ(layout.m_lines[0].m_text, vecText{U'0'});
  EXPECT_EQ(layout.m_lines[1].m_text, word);
}

TEST_F(TestGUIFontTTF, WrapPreservesIdeographicSpaces)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText indented{U'\u3000', U'\u3000', U'电', U'影'};
  vecText text = indented;
  text.insert(text.end(), {U'\n', U'\u3000', U'\u3000', U'\n', U'简', U'介', U'\u3000'});

  layout.WrapText(text, font.GetTextWidth(indented));
  ASSERT_EQ(layout.m_lines.size(), 3u);
  EXPECT_EQ(layout.m_lines[0].m_text, indented);
  EXPECT_EQ(layout.m_lines[1].m_text, (vecText{U'\u3000', U'\u3000'}));
  EXPECT_EQ(layout.m_lines[2].m_text, (vecText{U'简', U'介', U'\u3000'}));
}

TEST_F(TestGUIFontTTF, WrapDenseBreaksAtExactWidth)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText row(80, U'电');
  vecText text(row.size() * 12, U'电');

  layout.WrapText(text, font.GetTextWidth(row));
  ASSERT_EQ(layout.m_lines.size(), 12u);
  for (const auto& line : layout.m_lines)
    EXPECT_EQ(line.m_text, row);
}

TEST_F(TestGUIFontTTF, WrapFitsExactLineBeforeSpaces)
{
  CGUIFont font("test", 0, 0, 0, 1.0f, 20.0f, m_font.get());
  CWrapLayout layout(&font, true);
  const vecText first(70, U'影');
  const vecText word{U'K', U'o', U'd', U'i'};
  vecText text = first;
  text.insert(text.end(), {U' ', U' ', U'K', U'o', U'd', U'i', U'\u2028', U'尾'});

  layout.WrapText(text, font.GetTextWidth(first));
  ASSERT_EQ(layout.m_lines.size(), 3u);
  EXPECT_EQ(layout.m_lines[0].m_text, first);
  EXPECT_EQ(layout.m_lines[1].m_text, word);
  EXPECT_TRUE(layout.m_lines[1].m_carriageReturn);
  EXPECT_EQ(layout.m_lines[2].m_text, vecText{U'尾'});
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
