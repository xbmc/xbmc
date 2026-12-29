/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugPlot.h"

#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/TextureFormats.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace
{
constexpr uint32_t COLOR_BACKDROP = 0xAA000000;
constexpr uint32_t COLOR_TRACK = 0x26FFFFFF;

// Sizes for a 1080 pixel high screen, as wide as the frame time graphic so their seconds line up
constexpr float MARGIN = 8.0f;
constexpr float PADDING = 12.0f;
constexpr float PLOT_WIDTH = 300.0f;
constexpr float PLOT_HEIGHT = 96.0f;
constexpr float TOTAL_WIDTH = 48.0f;
constexpr float FONT = 2.0f;
// The text doesn't get smaller than one pixel per dot, so a smaller plot has no room for it
constexpr float MIN_SCALE = 0.15f;

//! 5x7 pixel glyphs, one row per entry, bit 4 is the left column
constexpr std::string_view GLYPH_CHARS = "0123456789+-/AVmsfixed.%CachMbo";
constexpr int GLYPH_WIDTH = 5;
constexpr int GLYPH_HEIGHT = 7;
constexpr std::array<std::array<uint8_t, GLYPH_HEIGHT>, GLYPH_CHARS.size()> GLYPHS = {{
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, // 0
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, // 1
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, // 2
    {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}, // 3
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, // 4
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, // 5
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, // 6
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, // 7
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, // 8
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, // 9
    {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}, // +
    {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, // -
    {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}, // /
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, // A
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, // V
    {0x00, 0x00, 0x1A, 0x15, 0x15, 0x15, 0x15}, // m
    {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E}, // s
    {0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08}, // f
    {0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E}, // i
    {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11}, // x
    {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E}, // e
    {0x01, 0x01, 0x0F, 0x11, 0x11, 0x11, 0x0F}, // d
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}, // .
    {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}, // %
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, // C
    {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F}, // a
    {0x00, 0x00, 0x0E, 0x10, 0x10, 0x11, 0x0E}, // c
    {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11}, // h
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, // M
    {0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x1E}, // b
    {0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E}, // o
}};
constexpr float LABEL_WIDTH = 3 * (GLYPH_WIDTH + 1) * FONT;

uint32_t Blend(uint32_t dst, uint32_t src)
{
  const uint32_t a = src >> 24;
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
} // namespace

CDebugPlot::Canvas::Canvas(std::vector<uint32_t>& pixels,
                           unsigned int width,
                           unsigned int height,
                           float scale)
  : m_pixels(pixels),
    m_width(static_cast<int>(width)),
    m_height(static_cast<int>(height)),
    m_scale(scale),
    m_font(std::max(1, Px(FONT))),
    m_padding(Px(PADDING)),
    m_textHeight(GLYPH_HEIGHT * m_font),
    m_plotX(2 * m_padding + Px(LABEL_WIDTH)),
    m_plotWidth(m_width - m_plotX - 2 * m_padding - Px(TOTAL_WIDTH)),
    m_top(m_padding + m_textHeight + m_padding / 2),
    m_bottom(m_height - m_padding),
    m_line(std::max(1, Px(2.0f)))
{
  m_pixels.assign(static_cast<size_t>(width) * height, COLOR_BACKDROP);
  Fill(m_plotX, m_top, m_plotX + m_plotWidth, m_bottom, COLOR_TRACK);
}

int CDebugPlot::Canvas::Px(float value) const
{
  return static_cast<int>(std::lround(value * m_scale));
}

int CDebugPlot::Canvas::Y(float share) const
{
  return m_top + static_cast<int>(std::lround(static_cast<float>(m_bottom - m_top - m_line) *
                                              (1.0f - std::clamp(share, 0.0f, 1.0f))));
}

int CDebugPlot::Canvas::X(size_t index, size_t count) const
{
  return m_plotX +
         static_cast<int>(std::lround(static_cast<float>(index + HISTORY_SAMPLES - count) *
                                      static_cast<float>(m_plotWidth - 1) / (HISTORY_SAMPLES - 1)));
}

void CDebugPlot::Canvas::Fill(int x1, int y1, int x2, int y2, uint32_t color)
{
  for (int y = std::max(y1, 0); y < std::min(y2, m_height); ++y)
  {
    uint32_t* const row = m_pixels.data() + static_cast<size_t>(y) * m_width;
    for (int x = std::max(x1, 0); x < std::min(x2, m_width); ++x)
      row[x] = (color >> 24) == 0xFF ? color : Blend(row[x], color);
  }
}

int CDebugPlot::Canvas::TextWidth(const std::string& text) const
{
  return static_cast<int>(text.size()) * (GLYPH_WIDTH + 1) * m_font - m_font;
}

void CDebugPlot::Canvas::Text(int x, int y, const std::string& text)
{
  for (const char c : text)
  {
    const auto glyph = GLYPH_CHARS.find(c);
    if (glyph != std::string_view::npos)
    {
      for (int row = 0; row < GLYPH_HEIGHT; ++row)
        for (int col = 0; col < GLYPH_WIDTH; ++col)
          if (GLYPHS[glyph][row] & (0x10 >> col))
            Fill(x + col * m_font, y + row * m_font, x + (col + 1) * m_font, y + (row + 1) * m_font,
                 COLOR_TEXT);
    }
    x += (GLYPH_WIDTH + 1) * m_font;
  }
}

void CDebugPlot::Canvas::Header(const std::string& left, const std::string& right)
{
  Text(m_padding, m_padding, left);
  Text(m_width - m_padding - TextWidth(right), m_padding, right);
}

void CDebugPlot::Canvas::Label(float share, const std::string& text)
{
  Text(m_plotX - m_padding / 2 - TextWidth(text),
       std::clamp(Y(share) - m_textHeight / 2, m_top, m_bottom - m_textHeight), text);
}

void CDebugPlot::Canvas::Line(float share, uint32_t color)
{
  Fill(m_plotX, Y(share), m_plotX + m_plotWidth, Y(share) + std::max(1, Px(1.0f)), color);
}

void CDebugPlot::Canvas::DashedLine(float share)
{
  const int dash = std::max(1, Px(6.0f));
  const int gap = std::max(1, Px(4.0f));
  for (int x = 0; x < m_plotWidth; x += dash + gap)
    Fill(m_plotX + x, Y(share), m_plotX + std::min(x + dash, m_plotWidth),
         Y(share) + std::max(1, Px(1.5f)), COLOR_LINE);
}

void CDebugPlot::Canvas::Mark(size_t index, size_t count, uint32_t color)
{
  const int x = std::min(X(index, count), m_plotX + m_plotWidth - m_line);
  Fill(x, m_top, x + m_line, m_bottom, color);
}

void CDebugPlot::Canvas::Curve(size_t index,
                               size_t count,
                               bool joined,
                               float from,
                               float to,
                               const std::function<uint32_t(float)>& color)
{
  const int x2 = X(index, count);
  const int x1 = joined ? X(index - 1, count) : x2;
  int previousY = Y(joined ? from : to);
  for (int x = x1; x <= x2; ++x)
  {
    const float share =
        x2 > x1 ? from + (to - from) * static_cast<float>(x - x1) / static_cast<float>(x2 - x1)
                : to;
    const int y = Y(share);
    Fill(x, std::min(previousY, y), x + 1, std::max(previousY, y) + m_line, color(share));
    previousY = y;
  }
}

void CDebugPlot::Canvas::Bar(float share, const std::string& text, uint32_t color)
{
  const int left = m_plotX + m_plotWidth + m_padding;
  const int right = left + Px(TOTAL_WIDTH);
  const int barTop = m_top + m_textHeight + m_font;
  const int height = static_cast<int>(
      std::lround(static_cast<float>(m_bottom - barTop) * std::clamp(share, 0.0f, 1.0f)));
  const int top = m_bottom - std::max(height, m_line);
  Fill(left, barTop, right, m_bottom, COLOR_TRACK);
  Fill(left, top, right, m_bottom, color);
  // Outlined like the totals of the graphics above
  Fill(left, top, right, top + m_line, COLOR_TEXT);
  Fill(left, m_bottom - m_line, right, m_bottom, COLOR_TEXT);
  Fill(left, top, left + m_line, m_bottom, COLOR_TEXT);
  Fill(right - m_line, top, right, m_bottom, COLOR_TEXT);
  Text((left + right - TextWidth(text)) / 2, top - m_textHeight - m_font, text);
}

void CDebugPlot::Canvas::Value(size_t index, size_t count, float share, const std::string& text)
{
  const int x = X(index, count);
  const int y = Y(share);
  Fill(x - m_line, y - m_line, x + 2 * m_line, y + 2 * m_line, COLOR_TEXT);

  const int width = TextWidth(text);
  const int left =
      std::clamp(x - width / 2, m_plotX + m_font, m_plotX + m_plotWidth - width - m_font);
  const int above = y - 2 * m_line - m_textHeight - m_font;
  const int top = above >= m_top ? above : y + 3 * m_line + m_font;
  // A small plot can have no room on either side
  if (top + m_textHeight > m_bottom)
    return;
  Fill(left - m_font, top - m_font, left + width + m_font, top + m_textHeight + m_font,
       COLOR_BACKDROP);
  Text(left, top, text);
}

void CDebugPlot::Canvas::Area(size_t index, size_t count, float from, float to, uint32_t color)
{
  const int x1 = X(index - 1, count);
  const int x2 = X(index, count);
  // Without the last column, which is the next area's first, so none is blended twice
  for (int x = x1; x < x2; ++x)
    Fill(x, Y(from + (to - from) * static_cast<float>(x - x1) / static_cast<float>(x2 - x1)), x + 1,
         m_bottom, color);
}

CDebugPlot::CDebugPlot(CDebugDrawThread& drawThread) : m_drawThread(drawThread)
{
}

CDebugPlot::~CDebugPlot()
{
  m_job.Wait();
}

CSize CDebugPlot::Prepare(const CRect& view,
                          float size,
                          float maxScale,
                          float maxHeight,
                          bool& changed,
                          const std::function<DrawFunction()>& draw)
{
  m_redrew = false;
  if (view.IsEmpty())
    return {};

  constexpr float width = 4 * PADDING + LABEL_WIDTH + PLOT_WIDTH + TOTAL_WIDTH;
  constexpr float height = 2.5f * PADDING + GLYPH_HEIGHT * FONT + PLOT_HEIGHT;
  const float scale =
      std::min({maxScale > 0.0f ? maxScale : std::max(view.Height() / 1080.0f, 0.5f) * size,
                (view.Width() - 2 * MARGIN) / width, maxHeight / height});
  if (scale < MIN_SCALE)
    return {};
  const auto w = static_cast<unsigned int>(std::lround(width * scale));
  const auto h = static_cast<unsigned int>(std::lround(height * scale));

  // A finished drawing goes to the texture that isn't shown, unless the size changed since
  if (m_job.TakeDone() && m_drawnWidth == m_width && m_drawnHeight == m_height && m_textures[0])
  {
    m_front = (m_front + 1) % m_textures.size();
    m_textures[m_front]->Update(m_width, m_height, m_width * 4, XB_FMT_A8R8G8B8,
                                reinterpret_cast<const unsigned char*>(m_pixels.data()), false);
    m_uploaded = true;
    m_redrew = true;
  }

  // The textures and pixels are only replaced while no drawing runs
  if ((w != m_width || h != m_height || !m_textures[0]) && !m_job.Busy())
  {
    m_width = w;
    m_height = h;
    m_uploaded = false;
    m_front = 0;
    changed = true;
    for (auto& texture : m_textures)
    {
      texture = CTexture::CreateTexture(w, h, XB_FMT_A8R8G8B8);
      if (!texture)
      {
        m_textures = {};
        return {};
      }
    }
  }
  if (!m_textures[m_front])
    return {};

  if (changed && !m_job.Busy() && w == m_width && h == m_height)
  {
    m_drawnWidth = w;
    m_drawnHeight = h;
    m_job.Start(m_drawThread,
                [this, w, h, scale, function = draw()]
                {
                  Canvas canvas(m_pixels, w, h, scale);
                  function(canvas);
                });
    changed = false;
  }
  return {static_cast<float>(w), static_cast<float>(h)};
}

void CDebugPlot::RenderAt(const CPoint& position) const
{
  const auto& texture = m_textures[m_front];
  if (!texture || !m_uploaded)
    return;

  const CRect rect(position.x, position.y, position.x + static_cast<float>(m_width),
                   position.y + static_cast<float>(m_height));
  // The texture may be padded, e.g. to a power of two
  const CRect texCoords(
      0.0f, 0.0f, static_cast<float>(m_width) / static_cast<float>(texture->GetTextureWidth()),
      static_cast<float>(m_height) / static_cast<float>(texture->GetTextureHeight()));
  CGUITexture::DrawQuad(rect, 0xFFFFFFFF, texture.get(), &texCoords, -1.0f);
}

void CDebugPlot::Reset()
{
  m_job.Wait();
  m_job.TakeDone();
  m_pixels = std::vector<uint32_t>();
  m_width = 0;
  m_height = 0;
  m_textures = {};
  m_front = 0;
  m_uploaded = false;
  m_redrew = false;
}
