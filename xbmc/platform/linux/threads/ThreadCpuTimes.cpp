/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ThreadCpuTimes.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

std::vector<ThreadCpuTime> KODI::LINUX::GetThreadCpuTimes()
{
  std::vector<ThreadCpuTime> threads;

  DIR* dir = opendir("/proc/self/task");
  if (!dir)
    return threads;

  const int taskDirFd = dirfd(dir);
  const double ticksPerSecond = static_cast<double>(sysconf(_SC_CLK_TCK));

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

    // The thread name (field 2) is in parentheses and may itself contain them
    const char* open = std::strchr(buf, '(');
    const char* close = std::strrchr(buf, ')');
    if (!open || !close || close < open)
      continue;

    const char* p = close + 1;
    unsigned long long ticks = 0;
    for (int i = 3; i <= 15; ++i)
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
    }

    threads.push_back({std::atoi(entry->d_name),
                       std::string(open + 1, static_cast<size_t>(close - open - 1)),
                       static_cast<double>(ticks) / ticksPerSecond});
  }
  closedir(dir);

  return threads;
}
