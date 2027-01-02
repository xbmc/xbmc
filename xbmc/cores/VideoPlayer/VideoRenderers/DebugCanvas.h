/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string_view>
#include <vector>

/*!
 * \brief Kodi's default font in one size for the debug graphics, as coverage per pixel. It can be
 * used from any thread.
 */
class CDebugFont
{
public:
  //! size: in pixels per em. Reads the font file the first time a size is used.
  static std::shared_ptr<const CDebugFont> Get(int size);

  int Width(std::string_view text) const;
  //! Of a digit or capital letter
  int Height() const { return m_height; }
  //! Call put(x, y, coverage) for each pixel, with the top left corner of a capital letter at x, y
  template<class Put>
  void Draw(std::string_view text, int x, int y, const Put& put) const
  {
    for (const char c : text)
    {
      const auto it = m_glyphs.find(c);
      if (it == m_glyphs.end())
        continue;
      const Glyph& glyph = it->second;
      for (int row = 0; row < glyph.height; ++row)
      {
        for (int column = 0; column < glyph.width; ++column)
        {
          const uint8_t coverage = glyph.pixels[static_cast<size_t>(row) * glyph.width + column];
          if (coverage > 0)
            put(x + glyph.left + column, y + m_height - glyph.top + row, coverage);
        }
      }
      x += glyph.advance;
    }
  }

private:
  struct Glyph
  {
    int left{0};
    int top{0}; //!< above the baseline
    int width{0};
    int height{0};
    int advance{0};
    std::vector<uint8_t> pixels;
  };
  std::map<char, Glyph> m_glyphs;
  int m_height{0};
};

/*!
 * \brief The seconds a debug graphic shows, a fixed number of screen pixels each. The newest is at
 * the right edge, so the curves move by exactly those pixels every second.
 */
struct DebugTimeAxis
{
  static constexpr size_t MAX_SECONDS = 15 * 60;

  int pixels{1}; //!< per second
  int seconds{8 * 60};

  int Width() const { return pixels * seconds; }
  //! The column of a sample of count, negative if it is too old to be shown
  int X(size_t index, size_t count) const
  {
    return Width() - 1 - static_cast<int>(count - 1 - index) * pixels;
  }
  //! The sample at a column, also between two, negative before the first
  float Position(int x, size_t count) const
  {
    return static_cast<float>(count) - 1.0f -
           static_cast<float>(Width() - 1 - x) / static_cast<float>(pixels);
  }
  //! The oldest sample of count that is shown
  size_t First(size_t count) const { return count - std::min(count, static_cast<size_t>(seconds)); }
  bool operator==(const DebugTimeAxis&) const = default;
};

/*!
 * \brief The pixels of a debug graphic while it is drawn, on the draw thread
 */
class CDebugCanvas
{
public:
  static constexpr uint32_t COLOR_BACKDROP = 0xAA000000;
  static constexpr uint32_t COLOR_TRACK = 0x26FFFFFF; //!< behind a plot or bar
  static constexpr uint32_t COLOR_TEXT = 0xFFE6E6E6;
  static constexpr uint32_t COLOR_UNIT = 0xFF96A0A8; //!< less important text
  static constexpr uint32_t COLOR_LOW = 0xFF3DDC84;
  static constexpr uint32_t COLOR_MEDIUM = 0xFFFFB547;
  static constexpr uint32_t COLOR_HIGH = 0xFFE5484D;
  static constexpr uint32_t COLOR_LINE = 0xE6FFFFFF;

  // Sizes for a 1080 pixel high screen, the same in all graphics, so their seconds line up
  static constexpr float MARGIN = 8.0f; //!< around the graphics
  static constexpr float PADDING = 8.0f;
  static constexpr float LABEL_WIDTH = 34.0f; //!< left of a plot
  static constexpr float BAR_WIDTH = 40.0f; //!< right of a plot
  static constexpr float PLOT_HEIGHT = 60.0f;
  static constexpr float TEXT_HEIGHT = 11.0f; //!< of a digit
  static constexpr float GAP = 2.0f; //!< between a text and what is next to it
  static constexpr float HEADER_HEIGHT = TEXT_HEIGHT + 7.0f; //!< a line of text above a plot
  //! Smaller graphics have no room for their text
  static constexpr float MIN_SCALE = 0.4f;

  //! The colour src over dst
  static uint32_t Blend(uint32_t dst, uint32_t src);
  //! The width of a graphic with a plot
  static int Width(float scale, const DebugTimeAxis& axis);

  CDebugCanvas(std::vector<uint32_t>& pixels, unsigned int width, unsigned int height, float scale);

  int Px(float value) const;
  //! At least one pixel
  int Thickness(float value) const { return std::max(1, Px(value)); }
  int TextHeight() const { return m_font->Height(); }
  int TextWidth(std::string_view text) const { return m_font->Width(text); }
  void Fill(int x1, int y1, int x2, int y2, uint32_t color);
  //! x, y: the top left corner of a capital letter
  void Text(int x, int y, std::string_view text, uint32_t color = COLOR_TEXT);
  //! Ending at right
  void TextRight(int right, int y, std::string_view text, uint32_t color = COLOR_TEXT);
  void TextCentered(int left, int right, int y, std::string_view text, uint32_t color = COLOR_TEXT);
  void DashedLine(int x1, int x2, int y, uint32_t color = COLOR_LINE);
  void Outline(int x1, int y1, int x2, int y2);

private:
  std::vector<uint32_t>& m_pixels;
  int m_width;
  int m_height;
  float m_scale;
  std::shared_ptr<const CDebugFont> m_font;
  // Most areas are filled over the same background, so the last blend can usually be reused
  uint32_t m_lastPixel{0};
  uint32_t m_lastColor{0};
  uint32_t m_lastBlend{0};
};
