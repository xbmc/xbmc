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

#include <cstdint>
#include <vector>

/*!
 * \brief For how many refreshes the pictures stayed on screen: the longest one of each second, and
 * each of the last ones. Those that don't fit the pattern of the frame and refresh rate are red.
 */
class CDebugPictureGraph
{
public:
  explicit CDebugPictureGraph(CDebugDrawThread& drawThread) : m_plot(drawThread) {}

  //! Take the new pictures, and a sample if the last one is a second old. Call while the graphic is
  //! shown.
  void Update(const DEBUG_INFO_CADENCE& cadence, const std::vector<DEBUG_INFO_PICTURE>& pictures);
  //! See CDebugPlot::Prepare(), empty if there is nothing to show
  CSize Prepare(float scale, const DebugTimeAxis& axis, float maxHeight);
  bool Redrew() const { return m_plot.Redrew(); }
  void RenderAt(const CPoint& position) const { m_plot.RenderAt(position); }
  //! Free the samples, pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  struct Sample
  {
    int longest{0}; //!< in refreshes, 0 without a new picture
    int wrong{0}; //!< pictures that don't fit the pattern
    uint8_t events{0}; //!< KODI::DEBUG_EVENTS in this second
  };
  //! Runs on the draw thread
  static void Draw(CDebugPlot::Canvas& canvas,
                   const std::vector<Sample>& history,
                   const std::vector<DEBUG_INFO_PICTURE>& pictures,
                   const DEBUG_INFO_CADENCE& cadence);

  CDebugPlot m_plot;
  KODI::DEBUG_INTERVAL::CSecondTimer m_timer;
  std::vector<Sample> m_history; //!< oldest first
  Sample m_second; //!< so far
  std::vector<DEBUG_INFO_PICTURE> m_pictures; //!< the last ones, oldest first
  DEBUG_INFO_CADENCE m_cadence;
  bool m_changed{false};
};
