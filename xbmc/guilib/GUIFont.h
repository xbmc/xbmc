/*
 *  Copyright (C) 2003-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file GUIFont.h
\brief
*/

#include "utils/ColorUtils.h"

#include <assert.h>
#include <chrono>
#include <math.h>
#include <optional>
#include <span>
#include <stdint.h>
#include <string>
#include <vector>

typedef uint64_t character_t;
typedef std::vector<character_t> vecText;

class CGUIFontTTF;
class CGraphicContext;

///
/// \defgroup kodi_gui_font_alignment Font alignment flags
/// \ingroup python_xbmcgui_control_radiobutton
/// @{
/// @brief Flags for alignment
///
/// Flags are used as bits to have several together, e.g. `XBFONT_LEFT | XBFONT_CENTER_Y`
///
// clang-format off
constexpr int XBFONT_LEFT = 0; ///< Align X left
constexpr int XBFONT_RIGHT = (1 << 0); ///< Align X right
constexpr int XBFONT_CENTER_X = (1 << 1); ///< Align X center
constexpr int XBFONT_CENTER_Y = (1 << 2); ///< Align Y center
constexpr int XBFONT_TRUNCATED = (1 << 3); ///< Truncated text from right (text end with ellipses)
constexpr int XBFONT_JUSTIFIED = (1 << 4); ///< Justify text
constexpr int XBFONT_TRUNCATED_LEFT = (1 << 5); ///< Truncated text from left (text start with ellipses)
// clang-format on
/// @}

// flags for font style. lower 16 bits are the unicode code
// points, 16-24 are color bits and 24-32 are style bits
constexpr int FONT_STYLE_NORMAL = 0;
constexpr int FONT_STYLE_BOLD = (1 << 0);
constexpr int FONT_STYLE_ITALICS = (1 << 1);
constexpr int FONT_STYLE_LIGHT = (1 << 2);
constexpr int FONT_STYLE_UPPERCASE = (1 << 3);
constexpr int FONT_STYLE_LOWERCASE = (1 << 4);
constexpr int FONT_STYLE_CAPITALIZE = (1 << 5);
constexpr int FONT_STYLE_MASK = 0xFF;
constexpr int FONT_STYLES_COUNT = 7;

class CScrollInfo
{
public:
  // Match the GUI frame counter so elapsed time survives wraparound.
  using FrameTime = std::chrono::duration<unsigned int, std::milli>;

  CScrollInfo(float pos = 0, int speed = defaultSpeed, const std::string& scrollSuffix = " | ");

  void SetSpeed(int speed) { m_pixelSpeed = speed * 0.001f; }
  void Reset()
  {
    m_waitStart.reset();
    // pixelPos is where we start the current letter, so is measured
    // to the left of the text rendering's left edge.  Thus, a negative
    // value will mean the text starts to the right
    m_pixelPos = -m_initialPos;
    // privates:
    m_averageFrameTime = 1000.f / fabs((float)defaultSpeed);
    m_lastFrameTime.reset();
    m_textWidth = 0;
    m_totalWidth = 0;
    m_widthValid = false;
    m_loopCount = 0;
  }
  float GetPixelsPerFrame();
  bool IsScrolling() const { return m_lastFrameTime.has_value() && m_pixelSpeed; }

  float m_pixelPos;
  float m_pixelSpeed;
  std::optional<FrameTime> m_waitStart;
  float m_initialPos;
  vecText m_suffix;
  mutable float m_textWidth;
  mutable float m_totalWidth;
  mutable bool m_widthValid;

  unsigned int m_loopCount;

  static const int defaultSpeed = 60;
  static constexpr std::chrono::seconds DEFAULT_SCROLL_DELAY{1};

private:
  float m_averageFrameTime;
  std::optional<FrameTime> m_lastFrameTime;
};

/*!
 \ingroup textures
 \brief
 */
class CGUIFont
{
public:
  CGUIFont(const std::string& strFontName,
           uint32_t style,
           KODI::UTILS::COLOR::Color textColor,
           KODI::UTILS::COLOR::Color shadowColor,
           float lineSpacing,
           float origHeight,
           CGUIFontTTF* font);
  virtual ~CGUIFont();

  std::string& GetFontName();

  void DrawText(float x,
                float y,
                KODI::UTILS::COLOR::Color color,
                KODI::UTILS::COLOR::Color shadowColor,
                std::span<const character_t> text,
                uint32_t alignment,
                float maxPixelWidth)
  {
    DrawText(x, y, std::span(&color, 1), shadowColor, text, alignment, maxPixelWidth);
  };

  void DrawText(float x,
                float y,
                std::span<const KODI::UTILS::COLOR::Color> colors,
                KODI::UTILS::COLOR::Color shadowColor,
                std::span<const character_t> text,
                uint32_t alignment,
                float maxPixelWidth)
  {
    DrawTextInternal(x, y, colors, shadowColor, text, alignment, maxPixelWidth, false);
  }

  void DrawScrollingText(float x,
                         float y,
                         std::span<const KODI::UTILS::COLOR::Color> colors,
                         KODI::UTILS::COLOR::Color shadowColor,
                         std::span<const character_t> text,
                         uint32_t alignment,
                         float maxPixelWidth,
                         const CScrollInfo& scrollInfo);

  void DrawVScrollingText(float x,
                          float y,
                          std::span<const KODI::UTILS::COLOR::Color> colors,
                          KODI::UTILS::COLOR::Color shadowColor,
                          std::span<const character_t> text,
                          uint32_t alignment,
                          float maxPixelWidth,
                          bool isScrolling)
  {
    DrawTextInternal(x, y, colors, shadowColor, text, alignment, maxPixelWidth, isScrolling);
  }

  bool UpdateScrollInfo(std::span<const character_t> text, CScrollInfo& scrollInfo);

  float GetTextWidth(std::span<const character_t> text);
  //! Number of characters from the start of text that fit into maxWidth, without splitting a cluster
  //! Optional prefixWidths[i] measures the first i + 1 characters, or is negative if they
  //! need to be shaped separately.
  size_t GetFittingLength(std::span<const character_t> text,
                          float maxWidth,
                          std::span<float> prefixWidths = {});
  float GetCharWidth(character_t ch);
  float GetTextHeight(int numLines) const;
  float GetTextBaseLine() const;
  float GetLineHeight() const;

  //! get font scale factor (rendered height / original height)
  float GetScaleFactor() const;

  void Begin();
  void End();

  uint32_t GetStyle() const { return m_style; }

  CGUIFontTTF* GetFont() const { return m_font; }

  void SetFont(CGUIFontTTF* font);

protected:
  std::string m_strFontName;
  uint32_t m_style;
  KODI::UTILS::COLOR::Color m_shadowColor;
  KODI::UTILS::COLOR::Color m_textColor;
  float m_lineSpacing;
  float m_origHeight;
  CGUIFontTTF* m_font; // the font object has the size information

private:
  bool ClippedRegionIsEmpty(
      CGraphicContext& context, float x, float y, float width, uint32_t alignment) const;

  void DrawTextInternal(float x,
                        float y,
                        std::span<const KODI::UTILS::COLOR::Color> colors,
                        KODI::UTILS::COLOR::Color shadowColor,
                        std::span<const character_t> text,
                        uint32_t alignment,
                        float maxPixelWidth,
                        bool isVScrolling);
};
