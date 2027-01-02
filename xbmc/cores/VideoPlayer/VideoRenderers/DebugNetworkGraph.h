/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugPlot.h"
#include "utils/Geometry.h"

#include <chrono>
#include <cstdint>
#include <vector>

struct DEBUG_INFO_NETWORK;

/*!
 * \brief How fast the file's source, e.g. an SMB share, delivered it over the last minutes against
 * the rate the file is played at, and how full the file cache was unless the buffer graphic has it.
 */
class CDebugNetworkGraph
{
public:
  using Clock = std::chrono::steady_clock;

  explicit CDebugNetworkGraph(CDebugDrawThread& drawThread) : m_plot(drawThread) {}

  //! Take a sample if the last one is a second old. Call while the graphic is shown.
  //! cacheLevel: 0 to 1
  //! cacheBytes: negative if not known
  //! cacheShown: another graphic on screen has the cache, so it is left out here
  void Update(const DEBUG_INFO_NETWORK& network,
              double cacheLevel,
              int64_t cacheBytes,
              bool cacheShown,
              Clock::time_point now = Clock::now());
  //! See CDebugPlot::Prepare(), empty if there is nothing to show, e.g. without a file cache
  CSize Prepare(float scale, const DebugTimeAxis& axis, float maxHeight);
  bool Redrew() const { return m_plot.Redrew(); }
  void RenderAt(const CPoint& position) const { m_plot.RenderAt(position); }
  //! Free the samples, pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  struct Sample
  {
    float level; //!< of the cache, 0 to 1
    float rate; //!< in Mb/s, 0 before the first measurement
    uint8_t events; //!< KODI::DEBUG_EVENTS in this second
  };
  //! Runs on the draw thread
  static void Draw(CDebugPlot::Canvas& canvas,
                   const std::vector<Sample>& history,
                   float fileRate,
                   int64_t cacheBytes,
                   bool cacheShown);

  CDebugPlot m_plot;
  Clock::time_point m_lastSample;
  Clock::time_point m_nextSample;
  std::vector<Sample> m_history; //!< oldest first, at most one minute
  float m_fileRate{0.0f}; //!< in Mb/s, 0 if not known
  int64_t m_cacheBytes{-1};
  bool m_cacheShown{false};
  bool m_changed{false};
};
