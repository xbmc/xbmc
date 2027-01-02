/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

#include <algorithm>

/*!
 * \brief Places output pictures at a constant rate between source pictures.
 */
class CVideoProcessorSchedule
{
public:
  explicit CVideoProcessorSchedule(double fps) : m_interval(DVD_TIME_BASE / fps) {}

  double Interval() const { return m_interval; }
  double Pts() const { return m_pts; }

  void Start(double pts) { m_pts = pts; }
  void Advance() { m_pts += m_interval; }

  //! \brief Whether an output is left before the source picture at \p next.
  // Matroska rounds timestamps to the millisecond
  bool IsDue(double next) const { return m_pts < next - DVD_TIME_BASE / 1000; }

  double Position(double current, double next) const
  {
    return std::clamp((m_pts - current) / (next - current), 0.0, 1.0);
  }

private:
  double m_interval;
  double m_pts{0.0};
};
