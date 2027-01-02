/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugInterval.h"
#include "DebugPlot.h"
#include "DebugThreadUsage.h"
#include "utils/Geometry.h"

#include <memory>
#include <vector>

/*!
 * \brief The CPU usage of the busiest threads over the last minutes, and the next ones as text
 */
class CDebugThreadGraph
{
public:
  explicit CDebugThreadGraph(CDebugDrawThread& drawThread) : m_plot(drawThread) {}

  //! Take a sample if the last one is a second old. Call while the graphic is shown.
  //! entries: the last reading, null if not known
  //! count: how many threads to show
  void Update(std::shared_ptr<const CDebugThreadUsage::Entries> entries, int count);
  //! See CDebugPlot::Prepare(), empty if there is nothing to show
  CSize Prepare(float scale, const DebugTimeAxis& axis, float maxHeight);
  bool Redrew() const { return m_plot.Redrew(); }
  void RenderAt(const CPoint& position) const { m_plot.RenderAt(position); }
  //! Free the samples, pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  //! Shared, so copying them for the draw thread is cheap
  using History = std::vector<std::shared_ptr<const CDebugThreadUsage::Entries>>;

  //! Runs on the draw thread
  static void Draw(CDebugPlot::Canvas& canvas, const History& history, int count);

  CDebugPlot m_plot;
  KODI::DEBUG_INTERVAL::CSecondTimer m_timer;
  History m_history; //!< oldest first
  int m_count{0};
  bool m_changed{false};
};
