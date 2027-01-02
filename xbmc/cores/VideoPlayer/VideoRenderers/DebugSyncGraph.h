/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugInfo.h"
#include "DebugPlot.h"
#include "utils/Geometry.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

/*!
 * \brief How far the audio was ahead of the player's clock, with the limit from which the player
 * corrects its clock and a mark for each correction, and below it how the pictures met the screen's
 * refreshes.
 */
class CDebugSyncGraph
{
public:
  using Clock = std::chrono::steady_clock;

  explicit CDebugSyncGraph(CDebugDrawThread& drawThread) : m_plot(drawThread) {}

  //! Take a sample if the last one is a second old. Call while the graphic is shown.
  void Update(const DEBUG_INFO_AUDIO_SYNC& sync,
              const DEBUG_INFO_VSYNC& vsync,
              Clock::time_point now = Clock::now());
  //! See CDebugPlot::Prepare(), empty if there is nothing to show
  CSize Prepare(float scale, const DebugTimeAxis& axis, float maxHeight);
  bool Redrew() const { return m_plot.Redrew(); }
  void RenderAt(const CPoint& position) const { m_plot.RenderAt(position); }
  //! Free the samples, pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  struct Sample
  {
    std::optional<float> errorMs; //!< positive when the audio is ahead, empty if not measured
    bool corrected; //!< the player moved its clock in this second
    uint8_t events; //!< KODI::DEBUG_EVENTS in this second
    std::optional<float> vsyncMs; //!< see DEBUG_INFO_VSYNC::offsetMs
  };
  //! Runs on the draw thread
  static void Draw(CDebugPlot::Canvas& canvas,
                   const std::vector<Sample>& history,
                   float limitMs,
                   int corrections,
                   const DEBUG_INFO_VSYNC& vsync);

  CDebugPlot m_plot;
  Clock::time_point m_lastSample;
  Clock::time_point m_nextSample;
  std::vector<Sample> m_history; //!< oldest first
  float m_limitMs{0.0f};
  int m_corrections{0};
  DEBUG_INFO_VSYNC m_vsync;
  bool m_changed{false};
};
