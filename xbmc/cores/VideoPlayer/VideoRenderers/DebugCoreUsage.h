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
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CCPUInfo;
class CTexture;

/*!
 * \brief CPU usage per core for the player debug overlay, as a text line and
 * optionally as a graphic with the clock speeds and the memory, which the caller places.
 *
 * The values come from CCPUInfo, so on Android they are Kodi's own usage and on
 * other platforms the whole system's.
 */
class CDebugCoreUsage
{
public:
  enum class Graph
  {
    OFF,
    BARS, //!< one bar per core with its current usage
    HISTORY, //!< usage of each core over the last minutes
  };

  explicit CDebugCoreUsage(CDebugDrawThread& drawThread);
  ~CDebugCoreUsage();

  //! Once a second, read the usage on the draw thread, as this takes milliseconds on slow devices,
  //! and take over the last finished reading. Call in every frame while the overlay is shown.
  //! graph: the clock speeds are only read for a graphic
  //! memory: also read the memory and show it in the graphic
  //! lateFrames: a counter, seconds in which it rose are marked in the history
  //! thermalStatus: Android's, shown in the history, negative if not known
  void Update(Graph graph, bool memory, int lateFrames, int thermalStatus);
  //! e.g. "#0 78%  #1 64%  (total 71%)", empty if not available
  std::string GetSummary() const;
  //! Draw the graphic at scale, 1 being for a 1080 pixel high screen, on the draw thread if it
  //! changed, smaller if it doesn't fit into view otherwise, and upload it once drawn. Returns its
  //! size on screen, empty if there is nothing to show.
  CSize Prepare(const CRect& view, Graph graph, float scale, const DebugTimeAxis& axis);
  //! Whether the last Prepare() uploaded a newly drawn graphic
  bool Redrew() const { return m_redrew; }
  //! How long the draw thread took to draw what the last Prepare() uploaded
  std::chrono::nanoseconds DrawTime() const { return m_drawTime; }
  //! The time the draw thread actually ran for it, see KODI::DEBUG_FRAME_TIME::ThreadCpuTime()
  std::chrono::nanoseconds DrawCpuTime() const { return m_drawCpu; }
  //! Show the prepared graphic with its top left corner at position
  void RenderAt(const CPoint& position) const;
  //! The scale of the prepared graphic, 0 if none
  float GetScale() const { return m_scale; }
  //! Free the samples, pixels and texture, e.g. when the overlay is closed
  void Reset();

private:
  struct Sample
  {
    float usage{0.0f}; //!< in percent
    float clock{0.0f}; //!< in GHz, 0 if unknown
  };
  struct Core
  {
    int id{0};
    //! The top of the clock's curve: the highest one if known, or else the highest one seen
    float maxClock{0.0f};
    std::vector<Sample> samples; //!< oldest first
  };
  //! In GB
  struct Memory
  {
    float kodi{0.0f};
    float other{0.0f};
    float free{0.0f};
  };

  //! Runs on the draw thread, into the m_read* members
  void Read(bool clocks, bool memory);
  static bool HasClocks(const std::vector<Core>& cores);
  //! Runs on the draw thread, from the m_draw* copies into m_pixels
  void Draw(Graph graph, float scale);
  void DrawBars(CDebugCanvas& canvas) const;
  void DrawHistory(CDebugCanvas& canvas) const;
  //! The memory now: Kodi at the bottom, everything else, and what is free at the top, in GB
  void DrawMemoryBar(CDebugCanvas& canvas, int x, int top, int bottom) const;

  CDebugDrawThread& m_drawThread;
  CDebugDrawJob m_job;
  // Owned by the running job, set before it starts
  std::vector<Core> m_drawHistory;
  std::vector<Memory> m_drawMemory;
  std::vector<int> m_drawLate;
  std::vector<int> m_drawHeat;
  int m_drawTotal{0};
  DebugTimeAxis m_drawAxis;
  unsigned int m_drawWidth{0};
  unsigned int m_drawHeight{0};

  CDebugDrawJob m_readJob;
  bool m_outdated{false}; //!< the running reading is from before a break
  // Owned by the running reading
  //! Not the shared one, which isn't thread-safe and is also read by the GUI
  std::shared_ptr<CCPUInfo> m_cpuInfo;
  std::chrono::steady_clock::time_point m_lastRead;
  std::vector<Core> m_readCores; //!< with one sample each
  std::optional<Memory> m_readMemory;
  int m_readTotal{0};

  std::chrono::steady_clock::time_point m_lastUpdate;
  std::chrono::steady_clock::time_point m_nextSample;
  std::vector<Core> m_history;
  std::vector<Memory> m_memory; //!< oldest first, empty if not shown
  std::vector<int> m_late; //!< late frames per sample, oldest first
  std::vector<int> m_heat; //!< thermal status, oldest first, empty if not known
  int m_lateFrames{0}; //!< the counter at the last sample
  int m_total{0};
  bool m_changed{false};
  bool m_redrew{false};
  std::chrono::nanoseconds m_drawTime{0};
  std::chrono::nanoseconds m_drawCpu{0};

  Graph m_drawnGraph{Graph::OFF};
  float m_scale{0.0f};
  unsigned int m_width{0};
  unsigned int m_height{0};
  std::vector<uint32_t> m_pixels;
  std::array<std::unique_ptr<CTexture>, 2> m_textures;
  size_t m_front{0};
  bool m_uploaded{false}; //!< the front texture holds a drawn graphic
};
