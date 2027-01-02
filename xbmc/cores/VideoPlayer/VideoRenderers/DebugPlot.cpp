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

CDebugPlot::Canvas::Canvas(std::vector<uint32_t>& pixels,
                           unsigned int width,
                           unsigned int height,
                           float scale,
                           const DebugTimeAxis& axis)
  : CDebugCanvas(pixels, width, height, scale),
    m_axis(axis),
    m_graphicWidth(static_cast<int>(width)),
    m_graphicHeight(static_cast<int>(height)),
    m_padding(Px(PADDING)),
    m_plotX(2 * m_padding + Px(LABEL_WIDTH)),
    m_plotWidth(axis.Width()),
    m_line(Thickness(1.0f))
{
}

void CDebugPlot::Canvas::Plot(float top, float height)
{
  m_top = Px(PADDING + HEADER_HEIGHT + top);
  m_bottom = Px(PADDING + HEADER_HEIGHT + top + height);
  Fill(m_plotX, m_top, m_plotX + m_plotWidth, m_bottom, COLOR_TRACK);
}

int CDebugPlot::Canvas::Y(float share) const
{
  return m_top + static_cast<int>(std::lround(static_cast<float>(m_bottom - m_top - m_line) *
                                              (1.0f - std::clamp(share, 0.0f, 1.0f))));
}

void CDebugPlot::Canvas::Header(const std::string& left, const std::string& right)
{
  Text(m_padding, m_padding, left);
  TextRight(m_graphicWidth - m_padding, m_padding, right);
}

void CDebugPlot::Canvas::Header(const std::vector<std::pair<std::string, uint32_t>>& texts)
{
  const int gap = Px(3 * GAP);
  auto shown = texts;
  // Shorten the widest one until all fit
  while (true)
  {
    int width = -gap;
    int widest = 0;
    std::string* longest = nullptr;
    for (auto& [text, color] : shown)
    {
      const int textWidth = TextWidth(text);
      width += textWidth + gap;
      if (textWidth > widest)
      {
        widest = textWidth;
        longest = &text;
      }
    }
    if (width <= m_graphicWidth - 2 * m_padding || !longest)
      break;
    longest->pop_back();
  }

  int x = m_padding;
  for (const auto& [text, color] : shown)
  {
    Text(x, m_padding, text, color);
    x += TextWidth(text) + gap;
  }
}

void CDebugPlot::Canvas::Footer(const std::string& left, const std::string& right)
{
  const int y = m_graphicHeight - m_padding - TextHeight();
  Text(m_padding, y, left);
  TextRight(m_graphicWidth - m_padding, y, right);
}

void CDebugPlot::Canvas::Label(float share, const std::string& text)
{
  TextRight(
      m_plotX - m_padding / 2,
      std::clamp(Y(share) - TextHeight() / 2, m_top, std::max(m_top, m_bottom - TextHeight())),
      text);
}

void CDebugPlot::Canvas::Labels(const std::string& first, const std::string& second, uint32_t color)
{
  const int gap = Px(2 * GAP);
  const int y = (m_top + m_bottom - gap) / 2;
  TextRight(m_plotX - m_padding / 2, y - TextHeight(), first, color);
  TextRight(m_plotX - m_padding / 2, y + gap, second, COLOR_UNIT);
}

void CDebugPlot::Canvas::Values(const std::string& first, const std::string& second)
{
  const int left = m_plotX + m_plotWidth + m_padding;
  const int gap = Px(2 * GAP);
  const int y = (m_top + m_bottom - gap) / 2;
  TextCentered(left, left + Px(BAR_WIDTH), y - TextHeight(), first);
  TextCentered(left, left + Px(BAR_WIDTH), y + gap, second, COLOR_UNIT);
}

void CDebugPlot::Canvas::Values(const std::vector<std::pair<std::string, uint32_t>>& lines)
{
  const int left = m_plotX + m_plotWidth + m_padding;
  const int step = TextHeight() + Px(2 * GAP);
  int y = (m_top + m_bottom - static_cast<int>(lines.size()) * step + Px(2 * GAP)) / 2;
  for (const auto& [text, color] : lines)
  {
    TextCentered(left, left + Px(BAR_WIDTH), y, text, color);
    y += step;
  }
}

void CDebugPlot::Canvas::Row(float top,
                             const std::string& label,
                             uint32_t color,
                             const std::string& text)
{
  const int y = Px(PADDING + HEADER_HEIGHT + top);
  TextRight(m_plotX - m_padding / 2, y, label, color);
  Text(m_plotX, y, text);
}

void CDebugPlot::Canvas::Column(size_t index, size_t count, float share, uint32_t color)
{
  const int right = X(index, count) + 1;
  if (right > m_plotX)
    Fill(std::max(right - m_axis.pixels, m_plotX), Y(share), right, m_bottom, color);
}

void CDebugPlot::Canvas::Bars(const std::vector<std::pair<float, uint32_t>>& bars)
{
  int right = m_plotX + m_plotWidth;
  for (auto bar = bars.rbegin(); bar != bars.rend() && right - m_line >= m_plotX; ++bar)
  {
    Fill(right - m_line, Y(bar->first), right, m_bottom, bar->second);
    right -= BarStep();
  }
}

void CDebugPlot::Canvas::Current(const std::string& text)
{
  const int gap = Px(GAP);
  Fill(m_plotX, m_top, m_plotX + TextWidth(text) + 2 * gap, m_top + TextHeight() + 2 * gap,
       COLOR_BACKDROP);
  Text(m_plotX + gap, m_top + gap, text);
}

void CDebugPlot::Canvas::Note(const std::string& text)
{
  TextCentered(m_plotX, m_plotX + m_plotWidth, (m_top + m_bottom - TextHeight()) / 2, text,
               COLOR_UNIT);
}

void CDebugPlot::Canvas::Line(float share, uint32_t color)
{
  Fill(m_plotX, Y(share), m_plotX + m_plotWidth, Y(share) + m_line, color);
}

void CDebugPlot::Canvas::DashedLine(float share)
{
  CDebugCanvas::DashedLine(m_plotX, m_plotX + m_plotWidth, Y(share));
}

void CDebugPlot::Canvas::Mark(size_t index, size_t count, uint32_t color)
{
  const int x = std::min(X(index, count), m_plotX + m_plotWidth - m_line);
  if (x >= m_plotX)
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
  if (x2 < m_plotX)
    return;
  const int x1 = joined ? X(index - 1, count) : x2;
  int previousY = Y(joined ? from : to);
  for (int x = x1; x <= x2; ++x)
  {
    const float share =
        x2 > x1 ? from + (to - from) * static_cast<float>(x - x1) / static_cast<float>(x2 - x1)
                : to;
    const int y = Y(share);
    if (x >= m_plotX)
      Fill(x, std::min(previousY, y), x + 1, std::max(previousY, y) + m_line, color(share));
    previousY = y;
  }
}

void CDebugPlot::Canvas::Bar(float share, const std::string& text, uint32_t color)
{
  const int left = m_plotX + m_plotWidth + m_padding;
  const int right = left + Px(BAR_WIDTH);
  const int barTop = m_top + TextHeight() + Px(GAP);
  const int height = static_cast<int>(
      std::lround(static_cast<float>(m_bottom - barTop) * std::clamp(share, 0.0f, 1.0f)));
  const int top = m_bottom - std::max(height, m_line);
  Fill(left, barTop, right, m_bottom, COLOR_TRACK);
  Fill(left, top, right, m_bottom, color);
  Outline(left, top, right, m_bottom);
  TextCentered(left, right, top - TextHeight() - Px(GAP), text);
}

void CDebugPlot::Canvas::Value(size_t index, size_t count, float share, const std::string& text)
{
  const int x = X(index, count);
  if (x < m_plotX)
    return;
  const int y = Y(share);
  Fill(x - m_line, y - m_line, x + 2 * m_line, y + 2 * m_line, COLOR_TEXT);

  const int gap = Px(GAP);
  const int width = TextWidth(text);
  const int left =
      std::max(m_plotX + gap, std::min(x - width / 2, m_plotX + m_plotWidth - width - gap));
  const int above = y - 2 * m_line - TextHeight() - gap;
  const int top = above >= m_top ? above : y + 3 * m_line + gap;
  // A small plot can have no room on either side
  if (top + TextHeight() > m_bottom)
    return;
  Fill(left - gap, top - gap, left + width + gap, top + TextHeight() + gap, COLOR_BACKDROP);
  Text(left, top, text);
}

void CDebugPlot::Canvas::Area(size_t index, size_t count, float from, float to, uint32_t color)
{
  const int x1 = X(index - 1, count);
  const int x2 = X(index, count);
  // Without the last column, which is the next area's first, so none is blended twice
  for (int x = std::max(x1, m_plotX); x < x2; ++x)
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

CSize CDebugPlot::Prepare(float scale,
                          const DebugTimeAxis& axis,
                          float maxHeight,
                          float plotsHeight,
                          bool& changed,
                          const std::function<DrawFunction()>& draw)
{
  m_redrew = false;

  const float height = 2 * CDebugCanvas::PADDING + CDebugCanvas::HEADER_HEIGHT + plotsHeight;
  scale = std::min(scale, maxHeight / height);
  if (scale < CDebugCanvas::MIN_SCALE)
    return {};
  const auto w = static_cast<unsigned int>(CDebugCanvas::Width(scale, axis));
  const auto h = static_cast<unsigned int>(std::lround(height * scale));
  changed = changed || axis != m_drawnAxis;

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
    m_drawnAxis = axis;
    m_job.Start(m_drawThread,
                [this, w, h, scale, axis, function = draw()]
                {
                  Canvas canvas(m_pixels, w, h, scale, axis);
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
