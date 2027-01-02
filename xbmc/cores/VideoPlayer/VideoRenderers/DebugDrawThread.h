/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>

/*!
 * \brief Draws the debug overlay's graphics into their pixel buffers on a thread of its own, so the
 * render thread only uploads them. On slow devices drawing takes longer than a frame at 50 or 60 Hz.
 */
class CDebugDrawThread : private CThread
{
public:
  CDebugDrawThread();
  ~CDebugDrawThread() override;

  //! Run the job on the draw thread, after the jobs added before it
  void Add(std::function<void()> job);

private:
  void Process() override;

  CCriticalSection m_section;
  CEvent m_wake;
  std::deque<std::function<void()>> m_jobs;
};

/*!
 * \brief One graphic's job on the draw thread. While it runs, the job owns the graphic's pixels
 * and the data it draws from, and the render thread keeps showing the last uploaded texture.
 */
class CDebugDrawJob
{
public:
  CDebugDrawJob() = default;
  ~CDebugDrawJob() { Wait(); }

  //! Whether a job was started and hasn't finished
  bool Busy() const { return m_busy.load(std::memory_order_acquire); }
  //! Whether a job finished since the last call, so its pixels can be uploaded
  bool TakeDone();
  //! Run draw on the thread, which must not be Busy()
  void Start(CDebugDrawThread& thread, std::function<void()> draw);
  //! Wait for a running job, e.g. before freeing the pixels
  void Wait() const;
  //! The wall and CPU time of the last finished job
  std::chrono::nanoseconds Time() const { return m_time; }
  std::chrono::nanoseconds CpuTime() const { return m_cpuTime; }

private:
  std::atomic<bool> m_busy{false};
  bool m_done{false};
  // Written by the job before it clears m_busy
  std::chrono::nanoseconds m_time{0};
  std::chrono::nanoseconds m_cpuTime{0};
};
