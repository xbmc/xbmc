/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScannerStats.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <utility>

#include <fmt/format.h>

#if defined(TARGET_WINDOWS_DESKTOP)
// psapi.h needs windows.h's types first
// clang-format off
#include <windows.h>
#include <psapi.h>
// clang-format on
#elif defined(TARGET_DARWIN)
#include <mach/mach.h>
#endif

namespace KODI::VIDEO
{
namespace
{
//! A probe or scraper call this long is logged as it ends
constexpr std::chrono::seconds SLOW{30};

thread_local CScanStats* currentStats{nullptr};

double Seconds(int64_t ticks)
{
  return std::chrono::duration<double>(CScanStats::Clock::duration{ticks}).count();
}

std::string Megabytes(uint64_t bytes)
{
  return fmt::format("{:.0f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

//! "resident 512 MB, own 480 MB", or the resident memory alone where its own isn't known
std::string Describe(const CScanStats::ProcessMemory& memory)
{
  if (memory.own == 0)
    return fmt::format("resident {}", Megabytes(memory.resident));
  return fmt::format("resident {}, own {}", Megabytes(memory.resident), Megabytes(memory.own));
}
} // namespace

CScanStats* CScanStats::Current()
{
  return currentStats;
}

CScanStats::CScope::CScope(CScanStats* stats) : m_previous(std::exchange(currentStats, stats))
{
}

CScanStats::CScope::~CScope()
{
  currentStats = m_previous;
}

void CScanStats::Total::Add(Clock::duration spent, Clock::duration wait)
{
  ++count;
  time += spent.count();
  waited += wait.count();
}

void CScanStats::Total::Clear()
{
  count = 0;
  time = 0;
  waited = 0;
}

void CScanStats::Start()
{
  m_scraperCalls.Clear();
  m_probes.Clear();
  m_discWaits = 0;
  m_lookUpWaits = 0;
  const std::optional<ProcessMemory> memory{ReadProcessMemory()};
  std::unique_lock lock(m_memoryLock);
  m_memoryAtStart = memory;
  m_memoryPeak = memory.value_or(ProcessMemory{});
}

void CScanStats::AddScraperCall(Clock::duration call, Clock::duration waited)
{
  m_scraperCalls.Add(call, waited);
}

void CScanStats::AddProbe(Clock::duration probe, Clock::duration waited)
{
  m_probes.Add(probe, waited);
}

void CScanStats::AddDiscWait(Clock::duration waited)
{
  m_discWaits += waited.count();
}

void CScanStats::AddLookUpWait(Clock::duration waited)
{
  m_lookUpWaits += waited.count();
}

void CScanStats::SampleMemory()
{
  const std::optional<ProcessMemory> memory{ReadProcessMemory()};
  if (!memory)
    return;
  std::unique_lock lock(m_memoryLock);
  m_memoryPeak.resident = std::max(m_memoryPeak.resident, memory->resident);
  m_memoryPeak.own = std::max(m_memoryPeak.own, memory->own);
}

std::vector<std::string> CScanStats::Report(Clock::duration scan)
{
  std::vector<std::string> lines;
  const double scanSeconds{std::chrono::duration<double>(scan).count()};
  const double callSeconds{Seconds(m_scraperCalls.time)};
  lines.push_back(fmt::format(
      "time - {:.1f} s; scraper calls: {} taking {:.1f} s ({:.0f}% of the scan), {:.1f} s waited "
      "for a turn; probes: {} taking {:.1f} s, {:.1f} s waited for a turn; the scan thread waited "
      "{:.1f} s for look-ups and {:.1f} s for discs",
      scanSeconds, m_scraperCalls.count.load(), callSeconds,
      scanSeconds > 0 ? 100 * callSeconds / scanSeconds : 0.0, Seconds(m_scraperCalls.waited),
      m_probes.count.load(), Seconds(m_probes.time), Seconds(m_probes.waited),
      Seconds(m_lookUpWaits), Seconds(m_discWaits)));

  const std::optional<ProcessMemory> end{ReadProcessMemory()};
  std::unique_lock lock(m_memoryLock);
  if (m_memoryAtStart && end)
  {
    // The end's own reading, as another taken for the peak just before it may be lower
    m_memoryPeak.resident = std::max(m_memoryPeak.resident, end->resident);
    m_memoryPeak.own = std::max(m_memoryPeak.own, end->own);
    lines.push_back(fmt::format("memory - at the start {}; at the end {}; at most {} (sampled once "
                                "a folder)",
                                Describe(*m_memoryAtStart), Describe(*end),
                                Describe(m_memoryPeak)));
  }
  return lines;
}

bool CScanStats::Slow(Clock::duration time)
{
  return time >= SLOW;
}

std::optional<CScanStats::ProcessMemory> CScanStats::ReadProcessMemory()
{
#if defined(TARGET_WINDOWS_DESKTOP)
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  if (!GetProcessMemoryInfo(GetCurrentProcess(),
                            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                            sizeof(counters)))
    return std::nullopt;
  return ProcessMemory{.resident = counters.WorkingSetSize, .own = counters.PrivateUsage};
#elif defined(TARGET_DARWIN)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count{MACH_TASK_BASIC_INFO_COUNT};
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                &count) != KERN_SUCCESS)
    return std::nullopt;
  return ProcessMemory{.resident = info.resident_size, .own = 0};
#elif defined(TARGET_LINUX) || defined(TARGET_ANDROID)
  std::ifstream status("/proc/self/status");
  if (!status)
    return std::nullopt;
  ProcessMemory memory;
  bool found{false};
  std::string line;
  while (std::getline(status, line))
  {
    unsigned long long kb{0};
    if (std::sscanf(line.c_str(), "VmRSS: %llu kB", &kb) == 1)
    {
      memory.resident = kb * 1024;
      found = true;
    }
    else if (std::sscanf(line.c_str(), "RssAnon: %llu kB", &kb) == 1)
      memory.own = kb * 1024;
  }
  return found ? std::optional<ProcessMemory>{memory} : std::nullopt;
#else
  return std::nullopt;
#endif
}
} // namespace KODI::VIDEO
