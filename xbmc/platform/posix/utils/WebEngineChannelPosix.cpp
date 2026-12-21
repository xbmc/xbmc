/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebEngineChannelPosix.h"

#include "utils/log.h"
#include "web/WebChannelStream.h"

#include <cerrno>
#include <cstring>
#include <new>
#include <utility>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace KODI::UTILS::POSIX;

namespace
{
bool SetFlags(int fd, int flags, int command)
{
  const int current = fcntl(fd, command == F_SETFL ? F_GETFL : F_GETFD);
  return current >= 0 && fcntl(fd, command, current | flags) == 0;
}

bool SetNonBlockingCloseOnExec(int fd)
{
  return SetFlags(fd, O_NONBLOCK, F_SETFL) && SetFlags(fd, FD_CLOEXEC, F_SETFD);
}

} // namespace

CWebEngineChannelPosix::CWebEngineChannelPosix(int fd,
                                               unsigned int run,
                                               WEB::IWebEngineChannelObserver& observer)
  : m_fd(fd),
    m_run(run),
    m_observer(observer)
{
}

CWebEngineChannelPosix::~CWebEngineChannelPosix()
{
  Close();
}

bool CWebEngineChannelPosix::Start()
{
  if (m_fd < 0 || m_started)
    return false;
  int wake[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, wake) != 0)
    return false;
  m_wakeRead = wake[0];
  m_wakeWrite = wake[1];
  if (!SetNonBlockingCloseOnExec(m_fd) || !SetNonBlockingCloseOnExec(m_wakeRead) ||
      !SetNonBlockingCloseOnExec(m_wakeWrite))
  {
    close(std::exchange(m_wakeRead, -1));
    close(std::exchange(m_wakeWrite, -1));
    return false;
  }
#if defined(SO_NOSIGPIPE)
  int on = 1;
  if (setsockopt(m_fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0)
  {
    close(std::exchange(m_wakeRead, -1));
    close(std::exchange(m_wakeWrite, -1));
    return false;
  }
#endif
  m_started = true;
  m_thread = std::thread([this] { Process(); });
  return true;
}

void CWebEngineChannelPosix::Send(const WEB::WebChannelMessage& message)
{
  std::vector<std::byte> frame;
  if (!WEB::CWebChannelStream::Encode(message, frame))
  {
    CLog::Log(LOGERROR, "cannot pass a message to the web engine");
    return;
  }
  {
    std::lock_guard lock(m_mutex);
    if (m_stopping || !m_started)
      return;
    m_outgoing.emplace_back(std::move(frame));
    Wake();
  }
}

void CWebEngineChannelPosix::Wake()
{
  const char byte = 1;
  if (m_wakeWrite >= 0)
    (void)write(m_wakeWrite, &byte, sizeof(byte));
}

void CWebEngineChannelPosix::Process()
{
  int receiveSize = 0;
  socklen_t receiveSizeLength = sizeof(receiveSize);
  bool violation = getsockopt(m_fd, SOL_SOCKET, SO_RCVBUF, &receiveSize, &receiveSizeLength) != 0 ||
                   receiveSize <= 0;
  std::vector<std::byte> buffer;
  if (!violation)
  {
    try
    {
      buffer.resize(static_cast<size_t>(receiveSize));
    }
    catch (const std::bad_alloc&)
    {
      violation = true;
    }
  }
  WEB::CWebChannelStream stream(MAX_ENGINE_FRAME_BYTES);
  bool ended = false;
  while (!violation && !ended && !m_stopping)
  {
    short events = POLLIN;
    {
      std::lock_guard lock(m_mutex);
      if (!m_outgoing.empty())
        events |= POLLOUT;
    }
    pollfd fds[2]{{m_fd, events, 0}, {m_wakeRead, POLLIN, 0}};
    int result;
    do
      result = poll(fds, 2, -1);
    while (result < 0 && errno == EINTR);
    if (result < 0)
    {
      violation = true;
      break;
    }
    if (fds[1].revents & POLLIN)
    {
      char wakeBuffer[64];
      while (read(m_wakeRead, wakeBuffer, sizeof(wakeBuffer)) > 0)
      {
      }
    }
    if (fds[0].revents & POLLIN)
    {
      const ssize_t count = recv(m_fd, buffer.data(), buffer.size(), 0);
      if (count > 0)
      {
        stream.Feed({buffer.data(), static_cast<size_t>(count)});
        while (auto message = stream.Next())
          m_observer.OnEngineChannelMessage(m_run, *message);
        violation = stream.Violation();
      }
      else if (count == 0)
      {
        stream.End();
        violation = stream.Violation();
        ended = true;
      }
      else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        violation = true;
    }
    if (fds[0].revents & (POLLERR | POLLNVAL))
      violation = true;
    if (!ended && (fds[0].revents & POLLHUP))
    {
      char byte;
      const ssize_t count = recv(m_fd, &byte, 1, MSG_PEEK);
      if (count == 0)
      {
        stream.End();
        violation = stream.Violation();
        ended = true;
      }
    }
    if (fds[0].revents & POLLOUT)
    {
      std::lock_guard lock(m_mutex);
      if (!m_outgoing.empty())
      {
        auto& frame = m_outgoing.front();
#if defined(MSG_NOSIGNAL)
        constexpr int sendFlags = MSG_NOSIGNAL;
#else
        constexpr int sendFlags = 0;
#endif
        const ssize_t count =
            send(m_fd, frame.data() + m_offset, frame.size() - m_offset, sendFlags);
        if (count > 0)
        {
          m_offset += static_cast<size_t>(count);
          if (m_offset == frame.size())
          {
            m_outgoing.pop_front();
            m_offset = 0;
          }
        }
        else if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
          violation = true;
      }
    }
  }
  if (!m_stopping)
    m_observer.OnEngineChannelEnded(m_run, violation);
}

void CWebEngineChannelPosix::Close()
{
  std::lock_guard closeLock(m_closeMutex);
  if (m_stopping.exchange(true))
    return;
  Wake();
  if (m_thread.joinable())
    m_thread.join();
  std::lock_guard lock(m_mutex);
  if (m_fd >= 0)
    close(std::exchange(m_fd, -1));
  if (m_wakeRead >= 0)
    close(std::exchange(m_wakeRead, -1));
  if (m_wakeWrite >= 0)
    close(std::exchange(m_wakeWrite, -1));
  m_started = false;
}
