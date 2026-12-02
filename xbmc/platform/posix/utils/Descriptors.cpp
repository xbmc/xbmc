/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Descriptors.h"

#include <limits.h>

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
#endif

  // sysconf() reports an unknown limit as -1
  if (limit < _POSIX_OPEN_MAX)
    limit = _POSIX_OPEN_MAX;

  for (long fd = first; fd < limit; fd++)
    close(static_cast<int>(fd));
}
