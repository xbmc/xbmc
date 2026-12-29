/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DebugDrawThread.h"

#include "DebugFrameTime.h"

#include <mutex>
#include <thread>
#include <utility>

CDebugDrawThread::CDebugDrawThread() : CThread("DebugDraw")
{
}

CDebugDrawThread::~CDebugDrawThread()
{
  StopThread(true);
}

void CDebugDrawThread::Add(std::function<void()> job)
{
  {
    std::unique_lock lock(m_section);
    m_jobs.push_back(std::move(job));
  }
  if (!IsRunning())
    Create();
  m_wake.Set();
}

void CDebugDrawThread::Process()
{
  while (!m_bStop)
  {
    AbortableWait(m_wake);
    while (true)
    {
      std::function<void()> job;
      {
        std::unique_lock lock(m_section);
        if (m_jobs.empty())
          break;
        job = std::move(m_jobs.front());
        m_jobs.pop_front();
      }
      job();
    }
  }
}

bool CDebugDrawJob::TakeDone()
{
  if (Busy() || !m_done)
    return false;
  m_done = false;
  return true;
}

void CDebugDrawJob::Start(CDebugDrawThread& thread, std::function<void()> draw)
{
  m_busy.store(true, std::memory_order_relaxed);
  m_done = true;
  thread.Add(
      [this, draw = std::move(draw)]
      {
        const auto start = std::chrono::steady_clock::now();
        const auto cpuStart = KODI::DEBUG_FRAME_TIME::ThreadCpuTime();
        draw();
        m_time = std::chrono::steady_clock::now() - start;
        m_cpuTime = KODI::DEBUG_FRAME_TIME::ThreadCpuTime() - cpuStart;
        m_busy.store(false, std::memory_order_release);
      });
}

void CDebugDrawJob::Wait() const
{
  while (Busy())
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
