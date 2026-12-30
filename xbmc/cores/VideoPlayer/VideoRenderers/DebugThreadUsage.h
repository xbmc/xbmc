/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DebugDrawThread.h"

#include <chrono>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

/*!
 * \brief CPU usage of Kodi's busiest threads for the player debug overlay.
 *
 * Threads with the same name, e.g. a decoder and its FFmpeg worker threads,
 * are combined. Only available where CCPUInfo reports the CPU time of each
 * thread (Linux, Android).
 */
class CDebugThreadUsage
{
public:
  struct Entry
  {
    std::string name; //!< e.g. "VideoPlayerVide"
    int count{1}; //!< threads with that name
    float percent{0.0f}; //!< of all of them, of one core

    std::string Label() const; //!< e.g. "VideoPlayerVide x13"
  };
  using Entries = std::vector<Entry>; //!< busiest first

  explicit CDebugThreadUsage(CDebugDrawThread& drawThread) : m_drawThread(drawThread) {}
  //! Waits for a running reading, which uses members destroyed before m_job
  ~CDebugThreadUsage() { m_job.Wait(); }

  //! e.g. "VideoPlayerVide x13 182%, ActiveAE 9%", empty if not available. Read once a second on
  //! the draw thread, as reading every thread's stat file took milliseconds on slow devices, so
  //! this shows the last finished reading.
  std::string GetSummary(int maxEntries);
  //! Of the last finished reading, null before. Read by GetSummary().
  std::shared_ptr<const Entries> GetEntries() const { return m_entries; }

private:
  //! Runs on the draw thread
  void Update();

  CDebugDrawThread& m_drawThread;
  CDebugDrawJob m_job;
  std::chrono::steady_clock::time_point m_lastCall;
  bool m_outdated{false}; //!< the running reading is from before a break
  std::chrono::steady_clock::time_point m_nextAttempt;
  std::shared_ptr<const Entries> m_entries;
  // Owned by the running job
  std::chrono::steady_clock::time_point m_lastRead;
  std::unordered_map<int, double> m_threadSeconds;
  std::shared_ptr<const Entries> m_readEntries;
};
