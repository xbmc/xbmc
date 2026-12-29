/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugDrawThread.h"
#include "utils/Geometry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class CTexture;

/*!
 * \brief A small graphic of the last minute for the player debug overlay, with a line of text above
 * a plot. It is drawn on the draw thread and uploaded into the texture that isn't shown.
 */
class CDebugPlot
{
public:
  static constexpr size_t HISTORY_SAMPLES = 60;

  static constexpr uint32_t COLOR_TEXT = 0xFFE6E6E6;
  static constexpr uint32_t COLOR_LOW = 0xFF3DDC84;
  static constexpr uint32_t COLOR_MEDIUM = 0xFFFFB547;
  static constexpr uint32_t COLOR_HIGH = 0xFFE5484D;
  static constexpr uint32_t COLOR_LINE = 0xE6FFFFFF;

  //! The pixels while they are drawn. Values are placed in the plot as a share of its height.
  class Canvas
  {
  public:
    Canvas(std::vector<uint32_t>& pixels, unsigned int width, unsigned int height, float scale);

    //! Text above the plot, at its left and right end
    void Header(const std::string& left, const std::string& right);
    //! Text beside the plot, at the height of a value
    void Label(float share, const std::string& text);
    void Line(float share, uint32_t color);
    void DashedLine(float share);
    //! A line from top to bottom through a sample of count, the newest being at the right edge
    void Mark(size_t index, size_t count, uint32_t color);
    //! A curve from the sample before to this one, or a dot without the one before
    //! color: gets the share at each column
    void Curve(size_t index,
               size_t count,
               bool joined,
               float from,
               float to,
               const std::function<uint32_t(float)>& color);
    //! A dot on the curve at a sample with its value above it, or below without room there
    void Value(size_t index, size_t count, float share, const std::string& text);
    //! A bar beside the plot, filled up to share, with a value above the filled part
    void Bar(float share, const std::string& text, uint32_t color);
    //! The area below that curve
    void Area(size_t index, size_t count, float from, float to, uint32_t color);

  private:
    int Px(float value) const;
    int Y(float share) const;
    int X(size_t index, size_t count) const;
    void Fill(int x1, int y1, int x2, int y2, uint32_t color);
    void Text(int x, int y, const std::string& text);
    int TextWidth(const std::string& text) const;

    std::vector<uint32_t>& m_pixels;
    int m_width;
    int m_height;
    float m_scale;
    int m_font;
    int m_padding;
    int m_textHeight;
    int m_plotX;
    int m_plotWidth;
    int m_top;
    int m_bottom;
    int m_line; //!< thickness of the curve
  };
  using DrawFunction = std::function<void(Canvas&)>;

  explicit CDebugPlot(CDebugDrawThread& drawThread);
  ~CDebugPlot();

  //! Draw the graphic at size (1 = normal) on the draw thread if changed is set, which is reset
  //! then, at most at maxScale (0 for no limit) to line up with the graphics above, and at most
  //! maxHeight high, and upload it once drawn. Returns its size on screen.
  //! draw: makes the function to draw with, which runs on the draw thread and so needs copies
  CSize Prepare(const CRect& view,
                float size,
                float maxScale,
                float maxHeight,
                bool& changed,
                const std::function<DrawFunction()>& draw);
  //! Whether the last Prepare() uploaded a newly drawn graphic
  bool Redrew() const { return m_redrew; }
  //! Show the prepared graphic with its top left corner at position
  void RenderAt(const CPoint& position) const;
  //! Free the pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  CDebugDrawThread& m_drawThread;
  CDebugDrawJob m_job;
  // Owned by the running job
  std::vector<uint32_t> m_pixels;
  unsigned int m_drawnWidth{0};
  unsigned int m_drawnHeight{0};

  unsigned int m_width{0};
  unsigned int m_height{0};
  std::array<std::unique_ptr<CTexture>, 2> m_textures;
  size_t m_front{0};
  bool m_uploaded{false}; //!< the front texture holds a drawn graphic
  bool m_redrew{false};
};
