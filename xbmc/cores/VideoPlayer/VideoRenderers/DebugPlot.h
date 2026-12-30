/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugCanvas.h"
#include "DebugDrawThread.h"
#include "utils/Geometry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class CTexture;

/*!
 * \brief A small graphic for the player debug overlay, with a line of text above one or more plots
 * of the last minutes. It is drawn on the draw thread and uploaded into the texture that isn't
 * shown.
 */
class CDebugPlot
{
public:
  //! The pixels while they are drawn. Values are placed in the plot as a share of its height.
  class Canvas : public CDebugCanvas
  {
  public:
    Canvas(std::vector<uint32_t>& pixels,
           unsigned int width,
           unsigned int height,
           float scale,
           const DebugTimeAxis& axis);

    //! Text above the plots, at the graphic's left and right end
    void Header(const std::string& left, const std::string& right);
    //! Texts in colours above the plots, shortened if they don't fit
    void Header(const std::vector<std::pair<std::string, uint32_t>>& texts);
    //! Text below the plots
    void Footer(const std::string& left, const std::string& right);
    //! Go on with a plot at top below the header, for a 1080 pixel high screen
    void Plot(float top, float height);
    //! Text beside the plot, at the height of a value
    void Label(float share, const std::string& text);
    //! Two lines of text beside the plot
    void Labels(const std::string& first, const std::string& second, uint32_t color);
    //! Two lines of text where the bar would be
    void Values(const std::string& first, const std::string& second);
    //! The same with a colour for each
    void Values(const std::vector<std::pair<std::string, uint32_t>>& lines);
    //! A line of text at top below the header, for a 1080 pixel high screen, with a label
    void Row(float top, const std::string& label, uint32_t color, const std::string& text);
    //! A bar in the plot for each sample
    void Column(size_t index, size_t count, float share, uint32_t color);
    //! Bars of a fixed width in the plot, from its right edge to the left, newest last
    void Bars(const std::vector<std::pair<float, uint32_t>>& bars);
    //! The last bars that fit
    size_t MaxBars() const { return static_cast<size_t>(m_plotWidth / BarStep()); }
    //! Text over the plot, at the oldest samples or in the middle
    void Current(const std::string& text);
    void Note(const std::string& text);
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
    //! The oldest sample of count that is shown
    size_t First(size_t count) const { return m_axis.First(count); }

  private:
    int Y(float share) const;
    int BarStep() const { return Thickness(1.0f) + Thickness(0.5f); }
    int X(size_t index, size_t count) const { return m_plotX + m_axis.X(index, count); }

    DebugTimeAxis m_axis;
    int m_graphicWidth;
    int m_graphicHeight;
    int m_padding;
    int m_plotX;
    int m_plotWidth;
    int m_top{0};
    int m_bottom{0};
    int m_line; //!< thickness of the curve
  };
  using DrawFunction = std::function<void(Canvas&)>;

  explicit CDebugPlot(CDebugDrawThread& drawThread);
  ~CDebugPlot();

  //! Draw the graphic at scale, 1 being for a 1080 pixel high screen, on the draw thread if changed
  //! is set, which is reset then, smaller if it is higher than maxHeight otherwise, and upload it
  //! once drawn. Returns its size on screen.
  //! plotsHeight: of everything below the header, for a 1080 pixel high screen
  //! draw: makes the function to draw with, which runs on the draw thread and so needs copies
  CSize Prepare(float scale,
                const DebugTimeAxis& axis,
                float maxHeight,
                float plotsHeight,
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
  DebugTimeAxis m_drawnAxis;

  unsigned int m_width{0};
  unsigned int m_height{0};
  std::array<std::unique_ptr<CTexture>, 2> m_textures;
  size_t m_front{0};
  bool m_uploaded{false}; //!< the front texture holds a drawn graphic
  bool m_redrew{false};
};
