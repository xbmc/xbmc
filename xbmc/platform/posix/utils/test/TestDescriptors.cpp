/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/posix/utils/Descriptors.h"

#include <cerrno>
#include <cstdlib>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{

bool IsClosed(int fd)
{
  return fcntl(fd, F_GETFD) == -1 && errno == EBADF;
}

void ExpectSuccess(pid_t child)
{
  int status = 0;
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), EXIT_SUCCESS);
}

} // namespace

TEST(TestDescriptors, CloseDescriptorsFrom)
{
  const long limit = KODI::UTILS::POSIX::GetDescriptorLimit();
  const pid_t child = fork();
  ASSERT_NE(child, -1);

  if (child == 0)
  {
    const int kept = open("/dev/null", O_RDONLY);
    const int first = open("/dev/null", O_RDONLY);
    const int second = open("/dev/null", O_RDONLY);
    if (kept < 0 || first < kept || second < first)
      _exit(EXIT_FAILURE);

    KODI::UTILS::POSIX::CloseDescriptorsFrom(first, limit);

    _exit(!IsClosed(kept) && IsClosed(first) && IsClosed(second) ? EXIT_SUCCESS : EXIT_FAILURE);
  }

  ExpectSuccess(child);
}

TEST(TestDescriptors, CloseDescriptorsFromUnknownLimit)
{
  const pid_t child = fork();
  ASSERT_NE(child, -1);

  if (child == 0)
  {
    KODI::UTILS::POSIX::CloseDescriptorsFrom(STDIN_FILENO, -1);

    _exit(IsClosed(STDIN_FILENO) && IsClosed(STDOUT_FILENO) && IsClosed(STDERR_FILENO)
              ? EXIT_SUCCESS
              : EXIT_FAILURE);
  }

  ExpectSuccess(child);
}
