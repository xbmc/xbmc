/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Descriptors.h"

#include <cstddef>
#include <cstdint>
#include <limits.h>

#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

long KODI::UTILS::POSIX::GetDescriptorLimit()
{
#if defined(TARGET_DARWIN)
  // sysconf() returns LONG_MAX for an unlimited soft limit, this is the bound the kernel applies
  return getdtablesize();
#else
  return sysconf(_SC_OPEN_MAX);
#endif
}

void KODI::UTILS::POSIX::CloseDescriptorsFrom(int first, long limit)
{
// Android's seccomp policy kills a caller of close_range() up to Android 12
#if defined(SYS_close_range) && !defined(TARGET_ANDROID)
  if (syscall(SYS_close_range, first, ~0U, 0) == 0)
    return;

  // close_range covers every descriptor above first, including ones that
  // outlive a lowered soft limit, and the limit may be huge: enumerate the
  // open descriptors instead of closing every number up to the limit. Walk
  // /proc/self/fd with getdents64() so only async-signal-safe calls run
  // between fork() and exec()
#ifdef SYS_getdents64
  {
    struct DirEntry
    {
      int64_t d_ino;
      uint64_t d_off;
      uint16_t d_reclen;
      uint8_t d_type;
      char d_name[];
    };

    const int dirFd = open("/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirFd >= 0)
    {
      alignas(DirEntry) char buffer[256];
      bool valid = true;
      for (ssize_t length = syscall(SYS_getdents64, dirFd, buffer, sizeof(buffer));
           valid && length > 0; length = syscall(SYS_getdents64, dirFd, buffer, sizeof(buffer)))
      {
        const char* entry = buffer;
        const char* const end = buffer + length;
        while (valid && static_cast<size_t>(end - entry) >= sizeof(DirEntry))
        {
          const auto* record = reinterpret_cast<const DirEntry*>(entry);
          if (record->d_reclen < sizeof(DirEntry) || entry + record->d_reclen > end)
          {
            valid = false;
            break;
          }

          long fd = 0;
          bool digits = false;
          const char* name = record->d_name;
          for (; *name >= '0' && *name <= '9'; ++name)
          {
            fd = fd * 10 + (*name - '0');
            digits = true;
          }
          if (digits && *name == '\0' && fd >= first && fd != dirFd)
            close(static_cast<int>(fd));

          entry += record->d_reclen;
        }
      }
      close(dirFd);
      return;
    }
  }
#endif

  // sysconf() reports an unknown limit as -1
  if (limit < _POSIX_OPEN_MAX)
    limit = _POSIX_OPEN_MAX;

  for (long fd = first; fd < limit; fd++)
    close(static_cast<int>(fd));
  return;
#endif

  // sysconf() reports an unknown limit as -1
  if (limit < _POSIX_OPEN_MAX)
    limit = _POSIX_OPEN_MAX;

  for (long fd = first; fd < limit; fd++)
    close(static_cast<int>(fd));
}
