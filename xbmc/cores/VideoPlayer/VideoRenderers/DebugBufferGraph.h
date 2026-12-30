/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugInfo.h"
#include "DebugInterval.h"
#include "DebugPlot.h"
#include "utils/Geometry.h"

#include <climits>
#include <cstdint>
#include <string>
#include <vector>

/*!
 * \brief How many decoded pictures waited for their time and how full the player's queues were, which
 * run dry before playback stutters. The text below has the values of the player's own lines.
 */
class CDebugBufferGraph
{
public:
  explicit CDebugBufferGraph(CDebugDrawThread& drawThread) : m_plot(drawThread) {}

  //! The values that other graphics on screen have too, which are left out here
  struct ShownElsewhere
  {
    bool avDifference;
    bool cacheFill; //!< in percent and bytes
    bool frameRate;
  };

  //! Take a sample if the last one is a second old. Call while the graphic is shown.
  void Update(const DEBUG_INFO_PLAYER& info, const ShownElsewhere& elsewhere);
  //! See CDebugPlot::Prepare(), empty if there is nothing to show
  CSize Prepare(float scale, const DebugTimeAxis& axis, float maxHeight);
  bool Redrew() const { return m_plot.Redrew(); }
  void RenderAt(const CPoint& position) const { m_plot.RenderAt(position); }
  //! Free the samples, pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  struct Sample
  {
    float ready; //!< share of the most pictures that can wait
    int pictures;
    float video; //!< level of the queue, 0 to 1, negative without the stream
    float audio;
    uint8_t events; //!< KODI::DEBUG_EVENTS in this second
  };
  //! The newest values, as text
  struct Text
  {
    std::string left;
    std::string right;
    std::string video;
    std::string audio;
    std::string cache;
    std::string videoSeconds;
    std::string audioSeconds;
    std::string maxPictures;
  };
  //! Runs on the draw thread
  static void Draw(CDebugPlot::Canvas& canvas,
                   const std::vector<Sample>& history,
                   const Text& text);

  CDebugPlot m_plot;
  KODI::DEBUG_INTERVAL::CSecondTimer m_timer;
  std::vector<Sample> m_history; //!< oldest first
  Text m_text;
  int m_ready{INT_MAX}; //!< the fewest pictures in this second so far
  bool m_changed{false};
};
