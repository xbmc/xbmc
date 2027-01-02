/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugCanvas.h"

#include "filesystem/File.h"
#include "threads/CriticalSection.h"
#include "utils/log.h"

#include <cmath>
#include <mutex>

#include <ft2build.h>
#include FT_FREETYPE_H

namespace
{
constexpr const char* FONT_FILE = "special://xbmc/media/Fonts/arial.ttf";
constexpr float FONT_SIZE = 15.0f; //!< for a 1080 pixel high screen
constexpr int MIN_FONT_SIZE = 9;
// The graphics and the frame size graph use one size each, and more only while they are resized
constexpr size_t MAX_FONTS = 4;

CCriticalSection g_fontSection;
std::map<int, std::shared_ptr<const CDebugFont>> g_fonts;
} // namespace

std::shared_ptr<const CDebugFont> CDebugFont::Get(int size)
{
  std::unique_lock lock(g_fontSection);
  if (const auto it = g_fonts.find(size); it != g_fonts.end())
    return it->second;

  auto font = std::make_shared<CDebugFont>();
  // Without the font, the graphics still have their curves
  font->m_height = static_cast<int>(std::lround(size * CDebugCanvas::TEXT_HEIGHT / FONT_SIZE));

  std::vector<uint8_t> data;
  FT_Library library = nullptr;
  FT_Face face = nullptr;
  if (XFILE::CFile().LoadFile(FONT_FILE, data) > 0 && FT_Init_FreeType(&library) == 0 &&
      FT_New_Memory_Face(library, data.data(), static_cast<FT_Long>(data.size()), 0, &face) == 0 &&
      FT_Set_Pixel_Sizes(face, 0, size) == 0)
  {
    for (char c = ' '; c <= '~'; ++c)
    {
      if (FT_Load_Char(face, static_cast<FT_ULong>(c), FT_LOAD_RENDER) != 0)
        continue;
      const FT_GlyphSlot slot = face->glyph;
      Glyph glyph{slot->bitmap_left,
                  slot->bitmap_top,
                  static_cast<int>(slot->bitmap.width),
                  static_cast<int>(slot->bitmap.rows),
                  static_cast<int>((slot->advance.x + 32) >> 6),
                  {}};
      glyph.pixels.reserve(static_cast<size_t>(glyph.width) * glyph.height);
      for (int row = 0; row < glyph.height; ++row)
      {
        const uint8_t* const line = slot->bitmap.buffer + row * slot->bitmap.pitch;
        glyph.pixels.insert(glyph.pixels.end(), line, line + glyph.width);
      }
      if (c == '0')
        font->m_height = glyph.top;
      font->m_glyphs[c] = std::move(glyph);
    }
  }
  else
    CLog::Log(LOGWARNING, "CDebugFont: can't load {}", FONT_FILE);
  if (face)
    FT_Done_Face(face);
  if (library)
    FT_Done_FreeType(library);

  if (g_fonts.size() >= MAX_FONTS)
    g_fonts.clear();
  g_fonts[size] = font;
  return font;
}

int CDebugFont::Width(std::string_view text) const
{
  int width = 0;
  for (const char c : text)
  {
    if (const auto it = m_glyphs.find(c); it != m_glyphs.end())
      width += it->second.advance;
  }
  return width;
}

uint32_t CDebugCanvas::Blend(uint32_t dst, uint32_t src)
{
  const uint32_t a = src >> 24;
  if (a == 0xFF)
    return src;

  const uint32_t da = dst >> 24;
  const uint32_t outA = a + da * (255 - a) / 255;
  if (outA == 0)
    return 0;

  uint32_t out = outA << 24;
  for (int shift = 0; shift < 24; shift += 8)
  {
    const uint32_t s = (src >> shift) & 0xFF;
    const uint32_t d = (dst >> shift) & 0xFF;
    out |= ((s * a + d * da * (255 - a) / 255) / outA) << shift;
  }
  return out;
}

int CDebugCanvas::Width(float scale, const DebugTimeAxis& axis)
{
  return static_cast<int>(std::lround((4 * PADDING + LABEL_WIDTH + BAR_WIDTH) * scale)) +
         axis.Width();
}

CDebugCanvas::CDebugCanvas(std::vector<uint32_t>& pixels,
                           unsigned int width,
                           unsigned int height,
                           float scale)
  : m_pixels(pixels),
    m_width(static_cast<int>(width)),
    m_height(static_cast<int>(height)),
    m_scale(scale),
    m_font(CDebugFont::Get(std::max(MIN_FONT_SIZE, Px(FONT_SIZE))))
{
  m_pixels.assign(static_cast<size_t>(width) * height, COLOR_BACKDROP);
}

int CDebugCanvas::Px(float value) const
{
  return static_cast<int>(std::lround(value * m_scale));
}

void CDebugCanvas::Fill(int x1, int y1, int x2, int y2, uint32_t color)
{
  const int from = std::max(x1, 0);
  const int to = std::min(x2, m_width);
  if (from >= to)
    return;
  for (int y = std::max(y1, 0); y < std::min(y2, m_height); ++y)
  {
    uint32_t* const row = m_pixels.data() + static_cast<size_t>(y) * m_width;
    // An opaque colour simply replaces the pixels
    if ((color >> 24) == 0xFF)
    {
      std::fill(row + from, row + to, color);
      continue;
    }
    for (int x = from; x < to; ++x)
    {
      uint32_t& pixel = row[x];
      if (pixel != m_lastPixel || color != m_lastColor)
      {
        m_lastPixel = pixel;
        m_lastColor = color;
        m_lastBlend = Blend(pixel, color);
      }
      pixel = m_lastBlend;
    }
  }
}

void CDebugCanvas::Text(int x, int y, std::string_view text, uint32_t color)
{
  m_font->Draw(text, x, y,
               [this, color](int column, int row, uint8_t coverage)
               {
                 if (column < 0 || column >= m_width || row < 0 || row >= m_height)
                   return;
                 uint32_t& pixel = m_pixels[static_cast<size_t>(row) * m_width + column];
                 pixel =
                     Blend(pixel, (color & 0x00FFFFFF) | (((color >> 24) * coverage / 255) << 24));
               });
}

void CDebugCanvas::TextRight(int right, int y, std::string_view text, uint32_t color)
{
  Text(right - TextWidth(text), y, text, color);
}

void CDebugCanvas::TextCentered(int left, int right, int y, std::string_view text, uint32_t color)
{
  Text((left + right - TextWidth(text)) / 2, y, text, color);
}

void CDebugCanvas::DashedLine(int x1, int x2, int y, uint32_t color)
{
  const int dash = Thickness(4.0f);
  const int gap = Thickness(3.0f);
  for (int x = x1; x < x2; x += dash + gap)
    Fill(x, y, std::min(x + dash, x2), y + Thickness(1.0f), color);
}

void CDebugCanvas::Outline(int x1, int y1, int x2, int y2)
{
  const int t = Thickness(1.0f);
  Fill(x1, y1, x2, y1 + t, COLOR_TEXT);
  Fill(x1, y2 - t, x2, y2, COLOR_TEXT);
  Fill(x1, y1, x1 + t, y2, COLOR_TEXT);
  Fill(x2 - t, y1, x2, y2, COLOR_TEXT);
}
