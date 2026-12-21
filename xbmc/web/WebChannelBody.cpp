/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebChannelBody.h"

#include "utils/log.h"

#include <cerrno>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

using KODI::UTILS::POSIX::CFileHandle;

CFileHandle KODI::WEB::WriteWebChannelBody(std::string_view body)
{
  CFileHandle fd(memfd_create("kodi-web-body", MFD_CLOEXEC | MFD_ALLOW_SEALING));
  if (!fd)
  {
    CLog::Log(LOGERROR, "WriteWebChannelBody: memfd_create failed: {}", std::strerror(errno));
    return {};
  }

  size_t written = 0;
  while (written < body.size())
  {
    const ssize_t result = write(fd, body.data() + written, body.size() - written);
    if (result < 0 && errno == EINTR)
      continue;
    if (result < 0)
    {
      CLog::Log(LOGERROR, "WriteWebChannelBody: write failed: {}", std::strerror(errno));
      return {};
    }
    written += static_cast<size_t>(result);
  }

  if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) < 0)
  {
    CLog::Log(LOGERROR, "WriteWebChannelBody: sealing failed: {}", std::strerror(errno));
    return {};
  }
  return fd;
}

std::optional<std::string> KODI::WEB::ReadWebChannelBody(int fd, uint64_t size)
{
  struct stat status{};
  if (fstat(fd, &status) < 0 || status.st_size < 0 ||
      static_cast<uint64_t>(status.st_size) < size || !std::in_range<size_t>(size))
  {
    CLog::Log(LOGERROR, "ReadWebChannelBody: the memfd holds less than the body of {} bytes", size);
    return {};
  }

  std::string body(static_cast<size_t>(size), '\0');
  size_t done = 0;
  while (done < body.size())
  {
    const ssize_t result = pread(fd, body.data() + done, body.size() - done, done);
    if (result < 0 && errno == EINTR)
      continue;
    if (result <= 0)
    {
      CLog::Log(LOGERROR, "ReadWebChannelBody: read failed: {}",
                result < 0 ? std::strerror(errno) : "end of file");
      return {};
    }
    done += static_cast<size_t>(result);
  }
  return body;
}
