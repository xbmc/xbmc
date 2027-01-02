/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \brief Time Kodi's render thread and, where the GPU driver supports timer queries, the GPU
 * spend on each frame, for the player debug overlay.
 *
 * All functions except ThreadCpuTime(), which measures the calling thread, must be called from the
 * render thread.
 */
#include <chrono>
#include <cstddef>
#include <vector>

namespace KODI::DEBUG_FRAME_TIME
{
struct Stats
{
  int frames{0};
  float averageMs{0.0f}; //!< render thread time per frame
  //! The part of it the thread actually ran, without waiting e.g. for a free buffer to draw into
  float cpuMs{0.0f};
  float maxMs{0.0f};
  float maxCpuMs{0.0f}; //!< the most the thread ran for one frame
  int overBudget{0}; //!< frames whose work, without the waiting if known, was over the budget
  //! Frames that began over 1.5 budgets after the previous one, so a refresh showed no new frame
  int late{0};
  float gpuMs{-1.0f}; //!< GPU time per frame, negative if not available
};

/*!
 * \brief One rendered frame, split into its phases, for the debug recorder.
 *
 * The phases are measured here. The render manager and the debug overlay add their own parts
 * while the frame is rendered, through Recording().
 */
struct FrameRecord
{
  std::chrono::steady_clock::time_point begin; //!< when the render system began the frame
  std::chrono::nanoseconds interval{0}; //!< since the previous recorded frame began
  //! Begin to the end of the GUI pass, which in fullscreen video includes the video and overlay
  std::chrono::nanoseconds gui{0};
  //! The video layer rendered outside the GUI pass and the video capture taps
  std::chrono::nanoseconds layer{0};
  std::chrono::nanoseconds work{0}; //!< begin to EndFrame(), as timed for the Frames line
  //! EndFrame() to after the flip: ending the render and presenting, waiting for vsync and GPU
  std::chrono::nanoseconds swap{0};
  //! The render thread's CPU time from begin to after the flip
  std::chrono::nanoseconds cpu{0};

  // Between the previous frame's flip and this frame's begin, 0 if not known
  std::chrono::nanoseconds process{0}; //!< the application's messages, scripts and slow work
  std::chrono::nanoseconds frameMove{0}; //!< events, input and the window for external calls
  std::chrono::nanoseconds beginRender{0}; //!< the render system beginning the frame
  std::chrono::nanoseconds betweenCpu{0}; //!< the render thread's CPU time in all of that

  // Set by the render manager
  std::chrono::nanoseconds video{0}; //!< presenting the video picture
  std::chrono::nanoseconds overlay{0}; //!< the whole debug overlay, gathering included
  std::chrono::nanoseconds gather{0}; //!< gathering the debug info, 0 if not this frame
  //! Parts of gather: reading the player's and renderer's info, the frames for the graph, making
  //! the lines from them and the recording's row each second
  std::chrono::nanoseconds gatherPlayer{0};
  std::chrono::nanoseconds gatherFrames{0};
  std::chrono::nanoseconds gatherLines{0};
  std::chrono::nanoseconds gatherSecond{0};
  std::chrono::nanoseconds subtitles{0}; //!< drawing the subtitles and other overlays
  //! The render manager's whole part of the GUI pass: video, subtitles, debug overlay and waits
  std::chrono::nanoseconds renderManager{0};
  //! Of that, waiting at its end to get the graphics context back, which it releases meanwhile
  std::chrono::nanoseconds relock{0};
  bool newPicture{false}; //!< a new video picture was picked for this frame
  double pts{0.0}; //!< of the picture shown, in seconds
  double lateMs{0.0}; //!< how late the picture was when it was picked
  int skipped{0}; //!< pictures the render manager skipped so far
  int lateFrames{0};
  int queued{0}; //!< pictures waiting to be shown
  int missedVblanks{0};
  double clockSpeed{0.0}; //!< in percent

  // Set by the debug overlay
  std::chrono::nanoseconds graph{0};
  unsigned int graphRects{0};
  size_t graphBytes{0};
  std::chrono::nanoseconds cpuGraphic{0};
  std::chrono::nanoseconds framesGraphic{0};
  //! libass time of the text put on screen in this frame, negative if none
  std::chrono::nanoseconds layout{-1};
};

//! Measure from the next frame on, or stop and free the GPU queries
void SetEnabled(bool enabled);
//! Record every frame's phases from the next frame on, or stop
void SetRecording(bool recording);
//! The frame being rendered, if frames are recorded, else nullptr
FrameRecord* Recording();
//! Call after the GUI pass
void MarkGui();
//! Call after the video layer and the capture taps
void MarkLayer();
//! Call after the frame was presented
void AfterFlip();
//! Call after the application processed its messages, before FrameMove()
void MarkProcess();
//! Call after FrameMove(), before the render system begins the frame
void MarkFrameMove();
//! The frames recorded since the last call, oldest first
std::vector<FrameRecord> TakeRecorded();
//! Count the frames that take longer than this, e.g. a refresh interval
void SetBudget(float ms);
//! Call right after the render system began the frame
void BeginFrame();
//! Call right before the render system ends the frame, before it is presented
void EndFrame();
//! The frames since the last call
Stats Take();
//! The time the calling thread has run on a CPU, to tell work from waiting, e.g. while it was
//! paused for other threads. Zero without HAS_THREAD_CPU_TIME.
std::chrono::nanoseconds ThreadCpuTime();
#if defined(TARGET_POSIX)
constexpr bool HAS_THREAD_CPU_TIME = true;
#else
constexpr bool HAS_THREAD_CPU_TIME = false;
#endif
} // namespace KODI::DEBUG_FRAME_TIME
