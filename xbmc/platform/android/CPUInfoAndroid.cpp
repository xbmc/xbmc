/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CPUInfoAndroid.h"

#include "URL.h"

#include "platform/linux/threads/ThreadCpuTimes.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#if defined(__arm__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif
#include <dirent.h>
#include <fcntl.h>
#include <sys/auxv.h>
#include <sys/resource.h>
#include <unistd.h>

std::shared_ptr<CCPUInfo> CCPUInfo::GetCPUInfo()
{
  return std::make_shared<CCPUInfoAndroid>();
}

CCPUInfoAndroid::CCPUInfoAndroid()
  : m_posixFile(std::make_unique<CPosixFile>()),
    m_clockTicks(sysconf(_SC_CLK_TCK))
{
  std::ifstream cpuInfo("/proc/cpuinfo");
  for (std::string line; std::getline(cpuInfo, line);)
  {
    if (line.find("vendor_id") != std::string::npos)
      m_cpuVendor = line.substr(line.find(':') + 2);

    else if (line.find("model name") != std::string::npos)
      m_cpuModel = line.substr(line.find(':') + 2);

    else if (line.find("BogoMIPS") != std::string::npos)
      m_cpuBogoMips = line.substr(line.find(':') + 2);

    else if (line.find("Hardware") != std::string::npos)
      m_cpuHardware = line.substr(line.find(':') + 2);

    else if (line.find("Serial") != std::string::npos)
      m_cpuSerial = line.substr(line.find(':') + 2);

    else if (line.find("Revision") != std::string::npos)
      m_cpuRevision = line.substr(line.find(':') + 2);
  }

  m_cpuCount = GetCPUCount();

  for (int i = 0; i < m_cpuCount; i++)
  {
    CoreInfo core;
    core.m_id = i;
    m_cores.emplace_back(core);
  }

  if (HasNeon())
    m_cpuFeatures |= CPU_FEATURE_NEON;
}

// Apps cannot read /proc/stat on Android, so system-wide load is unavailable.
// Report Kodi's own usage instead. The total includes threads that have exited;
// per-core values attribute each live thread's CPU time to the core it last ran
// on.
int CCPUInfoAndroid::GetUsedPercentage()
{
  std::unique_lock lock(m_usageSection);

  if (!m_nextUsedReadTime.IsTimePast())
    return m_lastUsedPercentage;

  DIR* dir = opendir("/proc/self/task");
  if (!dir)
    return m_lastUsedPercentage;

  const auto now = std::chrono::steady_clock::now();

  rusage usage{};
  getrusage(RUSAGE_SELF, &usage);
  const double processCpuTime = usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6 +
                                usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6;

  std::unordered_map<pid_t, uint64_t> threadTicks;
  std::vector<uint64_t> coreTicks(m_cores.size(), 0);

  const int taskDirFd = dirfd(dir);
  while (const dirent* entry = readdir(dir))
  {
    if (entry->d_name[0] == '.')
      continue;

    char statPath[64];
    const int pathLen = std::snprintf(statPath, sizeof(statPath), "%s/stat", entry->d_name);
    if (pathLen <= 0 || static_cast<size_t>(pathLen) >= sizeof(statPath))
      continue;

    const int fd = openat(taskDirFd, statPath, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
      continue;
    char buf[1024];
    const ssize_t bytes = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (bytes <= 0)
      continue;
    buf[bytes] = '\0';

    // The thread name (field 2) may contain spaces, so parse after its closing ')'
    const char* close = std::strrchr(buf, ')');
    if (!close)
      continue;

    const char* p = close + 1;
    uint64_t ticks = 0;
    int core = -1;
    for (int i = 3; i <= 39; ++i)
    {
      while (*p == ' ')
        ++p;
      if (*p == '\0' || *p == '\n')
        break;
      const char* start = p;
      while (*p != '\0' && *p != ' ' && *p != '\n')
        ++p;
      if (i == 14 || i == 15) // utime, stime
        ticks += std::strtoull(start, nullptr, 10);
      else if (i == 39) // processor
        core = std::atoi(start);
    }

    const pid_t tid = std::atoi(entry->d_name);
    threadTicks[tid] = ticks;

    const auto prev = m_threadTicks.find(tid);
    const uint64_t delta =
        (prev != m_threadTicks.end() && prev->second <= ticks) ? ticks - prev->second : ticks;
    if (core >= 0 && static_cast<std::size_t>(core) < coreTicks.size())
      coreTicks[core] += delta;
  }
  closedir(dir);

  // The first read only establishes a baseline
  if (m_lastUsageRead != std::chrono::steady_clock::time_point{})
  {
    const double elapsed = std::chrono::duration<double>(now - m_lastUsageRead).count();
    const double elapsedTicks = elapsed * m_clockTicks;

    if (elapsedTicks > 0)
    {
      m_lastUsedPercentage =
          static_cast<int>(std::min(100.0, (processCpuTime - m_lastProcessCpuTime) * 100.0 /
                                               (elapsed * std::max(m_cpuCount, 1))));

      for (std::size_t i = 0; i < m_cores.size(); i++)
        m_cores[i].m_usagePercent = std::min(100.0, coreTicks[i] * 100.0 / elapsedTicks);
    }
  }
  else
  {
    m_lastUsedPercentage = 0;
  }

  m_threadTicks = std::move(threadTicks);
  m_lastProcessCpuTime = processCpuTime;
  m_lastUsageRead = now;
  m_nextUsedReadTime.Set(MINIMUM_TIME_BETWEEN_READS);

  return m_lastUsedPercentage;
}

std::vector<ThreadCpuTime> CCPUInfoAndroid::GetThreadCpuTimes()
{
  return KODI::LINUX::GetThreadCpuTimes();
}

float CCPUInfoAndroid::GetCPUFrequency()
{
  float freq = 0.f;

  if (!m_posixFile)
    return freq;

  if (m_posixFile->Open(CURL("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq")))
  {
    std::array<char, 32> buffer = {};

    if (0 < m_posixFile->Read(buffer.data(), buffer.size()))
      freq = std::atof(buffer.data()) / 1000;

    m_posixFile->Close();
  }

  return freq;
}

int CCPUInfoAndroid::GetCPUCount()
{
  static int count = -1;

  if (count == -1)
    count = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));

  return count;
}

bool CCPUInfoAndroid::HasNeon()
{
#if defined(__aarch64__)
  // All ARMv8-based devices support Neon
  return true;
#elif defined(__arm__)
  return (getauxval(AT_HWCAP) & HWCAP_NEON) != 0;
#else
  return false;
#endif
}
