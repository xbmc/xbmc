/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugDrawThread.h"
#include "DebugInfo.h"
#include "utils/Geometry.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class CTexture;

/*!
 * \brief Plots the size of each video packet as a dot along the bottom of the
 * player debug overlay, one column per packet, plus a one second average.
 *
 * Column i always shows packet i modulo the width, also in scroll mode, which only
 * moves where the columns are drawn. So a new packet changes a few columns, and only
 * the rectangles of the texture that hold them are redrawn and uploaded again. The
 * graph alternates between two buffers, each split into texture tiles, so the GPU
 * can still read the previous frame while the next one is uploaded, and the columns
 * a buffer missed are replayed when it is used again.
 *
 * The columns are drawn on the draw thread. The render thread only uploads them once drawn, and
 * keeps showing the last uploaded texture in between. New packets wait while a drawing runs.
 */
class CDebugFrameGraph
{
public:
  explicit CDebugFrameGraph(CDebugDrawThread& drawThread);
  ~CDebugFrameGraph();

  //! The packets to draw next
  void SetFrames(const DEBUG_INFO_FRAMES& frames);
  //! How far down the text at the top reaches and where the text at the bottom starts, as shares
  //! of the view's height, for fitting below the first and ending above the second
  void SetTextExtents(float bottom, float lowerTop)
  {
    m_textBottom = bottom;
    m_textLowerTop = lowerTop;
  }
  //! The Frame sizes line for the packets drawn last, so it follows the graph
  std::string GetLegend() const { return m_legend; }
  //! Returns whether parts of the graph were uploaded. Without update, new packets wait for a later
  //! call, unless the graph has to be drawn anew.
  bool Render(const CRect& view, bool update = true);
  //! How long the draw thread took to draw what the last Render() uploaded
  std::chrono::nanoseconds DrawTime() const { return m_drawTime; }
  //! The time the draw thread actually ran for it, see KODI::DEBUG_FRAME_TIME::ThreadCpuTime()
  std::chrono::nanoseconds DrawCpuTime() const { return m_drawCpu; }
  //! How many texture rectangles the last Render() uploaded
  unsigned int UploadedRects() const { return m_uploadedRects; }
  //! How many bytes of texture data the last Render() uploaded
  size_t UploadedBytes() const { return m_uploadedBytes; }
  //! Free the frames, pixels and textures, e.g. when the overlay is closed
  void Reset();

private:
  //! Number of graph textures uploaded to in turn, so the GPU can still read the previous
  //! frame while the next one is uploaded. 3 also works and gives the driver more slack.
  static constexpr size_t BUFFER_COUNT = 2;
  //! Columns uploaded per frame at most. A change of scale redraws all columns, up to 3840 by over
  //! 1000 rows, which would take one frame tens of milliseconds to upload on slow devices.
  static constexpr int MAX_UPLOAD_COLUMNS = 480;
  static constexpr unsigned int TILE_WIDTH = 480;
  static constexpr int MIN_UPLOAD_COLUMNS = 8;
  //! Time per frame for uploading, the columns follow from the measured speed
  static constexpr double UPLOAD_TIME_MS = 4.0;

  //! A buffer is split into tiles of TILE_WIDTH columns, each a texture of its own. The first
  //! upload into a new texture took 50 to 120 ms on a Fire TV Stick 4K Max, whatever its size,
  //! as the driver commits the texture's memory then, which is cheaper spread over small tiles.
  struct Buffer
  {
    std::vector<std::unique_ptr<CTexture>> tiles;
    //! Whether a tile's storage was created on the GPU
    std::vector<bool> allocated;
    //! Whether this buffer has been queued for upload whole at least once
    bool initialized{false};
    //! Columns drawn since this buffer was last uploaded, as inclusive [first, last] pairs
    std::vector<std::pair<int, int>> missed;
  };

  //! The second of video with the most data among the shown packets, marked in the graph
  struct Strongest
  {
    size_t end; //!< index of its last packet in m_frames.frames
    double sum; //!< its bytes
    double rate; //!< in Mb/s
    std::string label;
    int start; //!< column of its first packet
    int labelLeft; //!< column where its label starts, can be outside the texture
    int from; //!< first column of the marker and its label, can be outside the texture
    int to; //!< last column, from <= to
  };
  std::optional<Strongest> FindStrongest() const;

  //! Redraw columns x1 to x2, both included and x1 <= x2
  void Draw(
      int x1, int x2, double linearMax, double audioMax, const std::optional<Strongest>& strongest);
  //! Show the uploaded texture at the bottom of view
  void DrawFront(const CRect& view) const;
  //! Runs on the draw thread
  void DrawChanged();
  std::string BuildLegend() const;
  //! Queue what the next buffer missed and the drawn changes for uploading to it
  void QueueUpload();
  //! Upload up to MAX_UPLOAD_COLUMNS of the queue, and show the buffer once it is complete
  void UploadQueued();
  //! Packets per second from the packets' time stamps, which is the frame rate halved for
  //! interlaced video with a frame per packet that is shown at the field rate
  double PacketRate() const;
  unsigned int AverageWindow() const;
  size_t VisibleCount() const;
  double LinearMax() const;
  //! Upper end of the audio scale in Mb/s, 0 if there is no audio to show
  double AudioScaleMax() const;

  CDebugDrawThread& m_drawThread;
  double m_packetRate{0.0}; //!< of m_frames, set with it
  CDebugDrawJob m_job;

  // Render thread: what SetFrames() got, applied when the next drawing starts
  DEBUG_INFO_FRAMES m_pendingFrames;
  uint64_t m_setSerial{0}; //!< of the frames SetFrames() got last
  bool m_hasPending{false};
  bool m_pendingLogScale{true};
  bool m_pendingSweep{true};
  int m_pendingAudioMode{0};
  // Render thread: what the uploaded texture shows
  std::string m_legend;
  uint64_t m_shownCount{0};
  bool m_shownSweep{true};

  // Owned by the running drawing
  std::string m_drawnLegend;
  DEBUG_INFO_FRAMES m_frames;
  bool m_logScale{true};
  bool m_sweep{true};
  int m_heightPercent{35};
  //! m_heightPercent's value for filling the space below the text
  static constexpr int HEIGHT_FIT = 0;
  static constexpr float FIT_GAP = 0.01f; //!< of the view's height
  static constexpr int FIT_MIN_PERCENT = 10; //!< e.g. when the text is at the bottom
  float m_textBottom{0.0f};
  float m_textLowerTop{1.0f};
  float m_bottomOffset{0.0f}; //!< from the view's bottom up to the graph, above the text there
  int m_audioMode{0}; //!< 0 off, 1 overlay, 2 band
  bool m_redrawAll{true};

  uint64_t m_drawnCount{0}; //!< m_frames.count when the graph was last drawn
  std::vector<float> m_drawnAudioRates; //!< m_frames.audioRates then
  std::chrono::nanoseconds m_drawTime{0};
  std::chrono::nanoseconds m_drawCpu{0};
  unsigned int m_uploadedRects{0};
  size_t m_uploadedBytes{0};
  //! Whether the first partial upload attempt was logged, so the log tells which path is used
  bool m_loggedUploadMode{false};
  double m_drawnLinearMax{0.0};
  double m_drawnAudioMax{0.0};
  //! The strongest second's last packet, counted like m_frames.count, and its marker's columns
  std::optional<uint64_t> m_drawnStrongestEnd;
  int m_drawnStrongestFrom{0};
  int m_drawnStrongestTo{0};

  unsigned int m_width{0};
  unsigned int m_height{0};
  std::vector<uint32_t> m_pixels;
  std::array<Buffer, BUFFER_COUNT> m_buffers;
  //! The buffer that holds the latest graph and is drawn
  size_t m_front{0};
  //! Columns drawn since the last upload, as inclusive [first, last] pairs
  std::vector<std::pair<int, int>> m_dirty;
  //! Columns still to upload to m_uploadTarget, which is shown once they are
  std::vector<std::pair<int, int>> m_uploadQueue;
  size_t m_uploadTarget{0};
  //! Measured upload speed, starting slow like a new texture on a Fire TV Stick 4K Max
  double m_uploadMsPerColumn{0.3};
  bool m_uploading{false};
  bool m_frontReady{false}; //!< the front buffer was uploaded completely

  //! Cached AudioScaleMax() and FindStrongest() so DrawChanged() and BuildLegend() don't scan
  //! twice
  mutable uint64_t m_audioMaxSerial{0};
  mutable unsigned int m_audioMaxWidth{0};
  mutable bool m_audioMaxSweep{true};
  mutable int m_audioMaxMode{-1};
  mutable bool m_audioMaxValid{false};
  mutable double m_cachedAudioMax{0.0};

  mutable uint64_t m_strongestSerial{0};
  mutable unsigned int m_strongestWidth{0};
  mutable bool m_strongestSweep{true};
  mutable bool m_strongestValid{false};
  mutable std::optional<Strongest> m_cachedStrongest;
};
