/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace KODI::VIDEO
{
/*!
 \brief Where a scan's time went, and its memory, for the summary it logs as it ends: its scraper
 calls and probes, and what its scan thread waited for. A scan's thread has it for as long as the
 scan runs (CScope), and the look-up threads take it from the thread they look up for
 (CVideoLookups), so the probes and scraper calls of a look-up count for its scan.
 */
class CScanStats
{
public:
  using Clock = std::chrono::steady_clock;

  //! \brief The process's memory, in bytes: resident, and its own (private) where known, else 0
  struct ProcessMemory
  {
    uint64_t resident{0};
    uint64_t own{0};
  };

  //! \brief The statistics of the scan the calling thread works for, else nullptr
  static CScanStats* Current();

  //! \brief Makes the statistics the calling thread's, for as long as it lives
  class CScope
  {
  public:
    explicit CScope(CScanStats* stats);
    ~CScope();
    CScope(const CScope&) = delete;
    CScope& operator=(const CScope&) = delete;

  private:
    CScanStats* const m_previous;
  };

  //! \brief Start counting afresh, as a scan starts, and note the process's memory
  void Start();

  //! \brief A scraper call made, after waiting for its turn
  void AddScraperCall(Clock::duration call, Clock::duration waited);
  //! \brief A file probed, after waiting for its turn
  void AddProbe(Clock::duration probe, Clock::duration waited);
  //! \brief The scan thread waited for a disc being read ahead
  void AddDiscWait(Clock::duration waited);
  //! \brief The scan thread waited for a video being looked up
  void AddLookUpWait(Clock::duration waited);
  //! \brief Note the process's memory, for its peak. Cheap enough for once a folder.
  void SampleMemory();

  /*!
   \brief The summary's lines: where the scan's time went, and its memory
   \param scan how long the scan took
   */
  std::vector<std::string> Report(Clock::duration scan);

  //! \brief Whether a probe or a scraper call took long enough to be logged as it ends
  static bool Slow(Clock::duration time);

  //! \brief The process's memory now, where the platform tells
  static std::optional<ProcessMemory> ReadProcessMemory();

private:
  struct Total
  {
    std::atomic<size_t> count{0};
    std::atomic<int64_t> time{0};
    std::atomic<int64_t> waited{0};

    void Add(Clock::duration spent, Clock::duration wait);
    void Clear();
  };

  Total m_scraperCalls;
  Total m_probes;
  std::atomic<int64_t> m_discWaits{0};
  std::atomic<int64_t> m_lookUpWaits{0};

  std::mutex m_memoryLock;
  std::optional<ProcessMemory> m_memoryAtStart;
  ProcessMemory m_memoryPeak;
};
} // namespace KODI::VIDEO
