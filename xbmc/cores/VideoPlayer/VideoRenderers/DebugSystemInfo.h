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
#include <string>
#include <vector>

class CTexture;

/*!
 * \brief CPU clocks, memory, frame times, GPU and thermal state for the player debug overlay,
 * as a System and a Frames line and optionally as a history graphic of the frame times.
 *
 * Only what the device lets Kodi read is shown: GPU time needs GL_EXT_disjoint_timer_query,
 * the GPU clock a readable Mali clock file and the thermal state Android 11.
 */
class CDebugSystemInfo
{
public:
  explicit CDebugSystemInfo(CDebugDrawThread& drawThread);
  ~CDebugSystemInfo();

  //! Take a sample if the last one is a second old. Call while the overlay is shown.
  //! timeFrames: whether the frame times are needed, i.e. their line or graphic is shown
  void Update(bool timeFrames);
  //! Add the render thread's time for the overlay in one frame, in total and for its graphics
  //! graphic and draw: the frame size, CPU and frame time graphics, in total and for drawing
  //! totalCpu, graphicsCpu and drawCpu: the parts of those the thread actually ran
  //! graphRects and graphBytes: the rectangles and bytes the frame size graph uploaded
  void AddOverlayTime(std::chrono::nanoseconds total,
                      std::chrono::nanoseconds graphics,
                      const std::array<std::chrono::nanoseconds, 3>& graphic,
                      const std::array<std::chrono::nanoseconds, 3>& draw,
                      std::chrono::nanoseconds totalCpu,
                      std::chrono::nanoseconds graphicsCpu,
                      const std::array<std::chrono::nanoseconds, 3>& drawCpu,
                      unsigned int graphRects,
                      size_t graphBytes);
  //! Add how long libass took to lay out the text, on its own thread
  void AddTextLayoutTime(std::chrono::nanoseconds time);
  //! e.g. "CPU 1.33 / 2.37 GHz  RAM Kodi 350 MB, free 5.1 GB  Thermal ok 0.65"
  std::string GetSystemSummary() const;
  //! e.g. "3.2 ms (cpu 2.4), max 7.9 of 16.7 ms, 0 over (0 in 10 s), 19% busy, late 0 (0.0/min)
  //! GPU 2.1 ms, 13% @ 590 MHz"
  std::string GetFrameSummary() const;
  //! Frames that missed a refresh since the overlay was opened
  int GetLateFrames() const { return m_lateTotal; }
  //! The slowest frame of the last second in ms
  float GetSlowestFrame() const { return m_current.maxMs; }
  //! Android's thermal status, negative if not known
  int GetThermalStatus() const { return m_readings.thermalStatus; }
  //! In bytes, 0 if not known
  uint64_t GetFreeMemory() const { return m_readings.availableBytes; }
  uint64_t GetTotalMemory() const { return m_readings.totalBytes; }
  //! The overlay's own time per frame on the render thread, i.e. what it adds to the frame times,
  //! empty if not known yet
  std::string GetOverlaySummary() const;
  //! The overlay's own threads: laying out the text and drawing the graphics, empty if not known
  std::string GetBackgroundSummary() const;
  //! Draw the frame time history at scale, 1 being for a 1080 pixel high screen, on the draw thread
  //! if it changed, smaller if it is higher than maxHeight otherwise, and upload it once drawn.
  //! Returns its size on screen, empty if there is nothing to show.
  CSize Prepare(float scale, const DebugTimeAxis& axis, float maxHeight);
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
  //! Free the samples, pixels and texture and stop timing frames, e.g. when the overlay is closed
  void Reset();

private:
  struct Sample
  {
    float averageMs{0.0f};
    float maxMs{0.0f};
    float gpuMs{-1.0f}; //!< negative if not available
    float cpuMs{-1.0f}; //!< the part of averageMs the render thread ran, negative if unknown
    //! Share of the second the render thread ran for frames. Not the time they took, as that
    //! includes waiting for a free buffer, which the driver does either while presenting or at the
    //! start of the next frame, switching between both after a slow frame.
    //! Negative if unknown.
    float busyPercent{-1.0f};
    float gpuPercent{
        -1.0f}; //!< share of the second the GPU spent on Kodi's frames, negative if unknown
    //! The average and longest work per frame, i.e. without the waiting if that is known
    float workMs{0.0f};
    float maxWorkMs{0.0f};
    int overBudget{0}; //!< frames whose work was over the budget
    int late{0}; //!< frames that missed a refresh
    uint8_t events{0}; //!< KODI::DEBUG_EVENTS in this second
    float budgetMs{0.0f}; //!< the time per frame then, which changes with the refresh rate
  };

  void ReadClusters();
  //! Runs on the draw thread, from the m_draw* copies into m_pixels
  void Draw(float scale);

  CDebugDrawThread& m_drawThread;
  CDebugDrawJob m_job;
  // Owned by the running job, set before it starts
  std::vector<Sample> m_drawHistory;
  float m_drawBudgetMs{0.0f};
  DebugTimeAxis m_drawAxis;
  unsigned int m_drawWidth{0};
  unsigned int m_drawHeight{0};

  std::chrono::steady_clock::time_point m_lastSample;
  std::chrono::steady_clock::time_point m_nextSample;
  //! What the System line and the GPU clock show, read from files and Android
  struct Readings
  {
    std::vector<int> clockKHz; //!< per cluster
    uint64_t kodiBytes{0};
    uint64_t availableBytes{0};
    uint64_t totalBytes{0};
    int gpuMHz{-1};
    int thermalStatus{-1};
    float thermalHeadroom{-1.0f};
  };
  //! The last finished reading
  Readings m_readings;
  float m_budgetMs{0.0f};
  std::chrono::nanoseconds m_overlaySum{0};
  std::chrono::nanoseconds m_graphicsSum{0};
  std::chrono::nanoseconds m_overlayMax{0};
  std::chrono::nanoseconds m_graphicsMax{0};
  std::chrono::nanoseconds m_textMax{0}; //!< everything but the graphics
  std::chrono::nanoseconds m_textMaxCpu{0}; //!< the part of it the thread ran
  std::chrono::nanoseconds m_layoutMax{0}; //!< the slowest layout of the text
  //! Of the frame size, CPU and frame time graphics
  std::array<std::chrono::nanoseconds, 3> m_graphicMax{};
  //! The drawing part of each graphic's slowest frame
  std::array<std::chrono::nanoseconds, 3> m_graphicMaxDraw{};
  std::array<std::chrono::nanoseconds, 3> m_graphicMaxDrawCpu{};
  unsigned int m_graphMaxRects{0}; //!< uploaded in the frame size graph's slowest frame
  size_t m_graphMaxBytes{0}; //!< bytes uploaded in the frame size graph's slowest frame
  unsigned int m_overlayFrames{0};
  float m_overlayMs{-1.0f}; //!< per frame over the last second, negative if not known yet
  float m_graphicsMs{-1.0f};
  float m_overlayMaxMs{0.0f}; //!< the slowest frame over the last second
  float m_graphicsMaxMs{0.0f};
  float m_textMaxMs{0.0f};
  float m_textMaxCpuMs{0.0f};
  float m_layoutMaxMs{0.0f};
  std::array<float, 3> m_graphicMaxMs{};
  std::array<float, 3> m_graphicMaxDrawMs{};
  std::array<float, 3> m_graphicMaxDrawCpuMs{};
  unsigned int m_graphMaxRectsShown{0};
  size_t m_graphMaxBytesShown{0};
  Sample m_current;
  //! Oldest first
  std::vector<Sample> m_history;
  // Since the overlay was shown, for the rate per minute
  int m_lateTotal{0};
  float m_lateSeconds{0.0f};
  bool m_changed{false};
  bool m_redrawDue{false};
  bool m_redrew{false};
  std::chrono::nanoseconds m_drawTime{0};
  std::chrono::nanoseconds m_drawCpu{0};

  struct Thermal;

  //! Runs on the draw thread: read the CPU clusters and set up the thermal manager
  void PrepareSources();
  //! Runs on the draw thread after PrepareSources(), into m_read
  void Read();
  CDebugDrawJob m_setupJob;
  bool m_setupStarted{false};
  CDebugDrawJob m_readJob;
  // Only used on the draw thread, which runs the setup before any reading
  std::vector<std::vector<int>> m_clusters; //!< cores that share a clock
  bool m_clustersRead{false};
  std::unique_ptr<Thermal> m_thermal;
  std::chrono::steady_clock::time_point m_nextHeadroom;
  //! Owned by the read job while it runs
  Readings m_read;

  float m_scale{0.0f};
  unsigned int m_width{0};
  unsigned int m_height{0};
  std::vector<uint32_t> m_pixels;
  std::array<std::unique_ptr<CTexture>, 2> m_textures;
  size_t m_front{0};
  bool m_uploaded{false}; //!< the front texture holds a drawn graphic
};
