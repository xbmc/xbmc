/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkLinux.h"

#include "KernelNetworkNetlink.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/posix/utils/Descriptors.h"
#include "platform/posix/utils/FileHandle.h"

#include <algorithm>
#include <chrono>
#include <errno.h>
#include <signal.h>
#include <thread>
#include <utility>

#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/ip_icmp.h>
#include <resolv.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace KODI::UTILS::POSIX;

namespace
{

constexpr unsigned int ICMP_PACKET_SIZE{64};
constexpr unsigned int TTL{64};

bool PingWithCommand(unsigned long remoteIp, unsigned int timeoutMs)
{
  // A zero timeout is a nonblocking probe; a new child cannot provide a result yet.
  if (timeoutMs == 0)
    return false;

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  in_addr address{};
  address.s_addr = remoteIp;
  char host[INET_ADDRSTRLEN];
  if (!inet_ntop(AF_INET, &address, host, sizeof(host)))
    return false;

  const long descriptorLimit = KODI::UTILS::POSIX::GetDescriptorLimit();
  const pid_t child = fork();
  if (child < 0)
  {
    CLog::Log(LOGERROR, "ping fork failed: {} ({})", strerror(errno), errno);
    return false;
  }
  if (child == 0)
  {
    const int nullFd = open("/dev/null", O_RDWR);
    if (nullFd < 0 || dup2(nullFd, STDIN_FILENO) < 0 || dup2(nullFd, STDOUT_FILENO) < 0 ||
        dup2(nullFd, STDERR_FILENO) < 0)
      _exit(127);
    KODI::UTILS::POSIX::CloseDescriptorsFrom(STDERR_FILENO + 1, descriptorLimit);

    // Avoid ping-specific timeout options; their syntax and resolution vary by implementation.
    execlp("ping", "ping", "-n", "-c", "1", host, static_cast<char*>(nullptr));
    _exit(127);
  }

  int status;
  while (true)
  {
    const pid_t result = waitpid(child, &status, WNOHANG);
    if (result == child)
    {
      if (!WIFEXITED(status) || WEXITSTATUS(status) > 1)
        CLog::Log(LOGERROR, "ping failed for {}: status={}", host, status);
      return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    if (result < 0 && errno != EINTR)
    {
      CLog::Log(LOGERROR, "ping waitpid failed: {} ({})", strerror(errno), errno);
      return false;
    }

    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline)
      break;
    std::this_thread::sleep_until(std::min(deadline, now + std::chrono::milliseconds(10)));
  }

  // Kodi owns the timeout, so terminate and reap ping if it outlives the deadline.
  kill(child, SIGKILL);
  while (waitpid(child, &status, 0) < 0 && errno == EINTR)
  {
  }
  return false;
}

struct IcmpPacket
{
  icmphdr header;
  uint8_t data[ICMP_PACKET_SIZE - sizeof(icmphdr)];

  uint16_t Checksum()
  {
    auto data = reinterpret_cast<const uint16_t*>(this);
    unsigned int length = sizeof(IcmpPacket);

    unsigned int sum;

    for (sum = 0; length > 1; length -= 2)
    {
      sum += *data++;
    }

    if (length == 1)
    {
      sum += *data;
    }

    sum = (sum >> 16) + (sum & 0xFFFF);

    sum += (sum >> 16);

    return ~sum;
  }
};

} // namespace

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkLinux>();
}

CNetworkLinux::CNetworkLinux()
  : CNetworkPosix(std::make_unique<KODI::PLATFORM::LINUX::CKernelNetworkNetlink>())
{
}

std::vector<std::string> CNetworkLinux::GetNameServers()
{
  std::vector<std::string> result;

  res_init();

  for (int i = 0; i < _res.nscount; i++)
  {
    std::string ns = inet_ntoa(_res.nsaddr_list[i].sin_addr);
    result.push_back(ns);
  }
  return result;
}

bool CNetworkLinux::IcmpPing(unsigned long remote_ip, const std::chrono::milliseconds timeout)
{
  CFileHandle fd(socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP));
  if (!fd)
  {
    if (errno == EACCES || errno == EPERM)
    {
      CLog::Log(LOGDEBUG, "ICMP socket permission denied, falling back to ping");
      return PingWithCommand(remote_ip, static_cast<unsigned int>(timeout.count()));
    }
    CLog::Log(LOGERROR, "socket failed: {} ({})", strerror(errno), errno);
    return false;
  }

  int ret = setsockopt(fd, SOL_IP, IP_TTL, &TTL, sizeof(TTL));
  if (ret != 0)
  {
    CLog::Log(LOGERROR, "setsockopt failed: {} ({})", strerror(errno), errno);
    return false;
  }

  CFileHandle epfd(epoll_create1(EPOLL_CLOEXEC));
  if (!epfd)
  {
    CLog::Log(LOGERROR, "epoll_create1 failed: {} ({})", strerror(errno), errno);
    return false;
  }

  epoll_event event;
  event.events = EPOLLIN;
  event.data.fd = fd;
  ret = epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &event);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "epoll_ctl failed: {} ({})", strerror(errno), errno);
    return false;
  }

  IcmpPacket packet = {};

  packet.header.type = ICMP_ECHO;
  packet.header.un.echo.id = getpid();

  packet.header.un.echo.sequence = 0;
  packet.header.checksum = packet.Checksum();

  sockaddr_in addr = {};
  addr.sin_addr.s_addr = remote_ip;
  addr.sin_family = AF_INET;

  const auto start = std::chrono::steady_clock::now();

  ret = sendto(fd, &packet, sizeof(packet), 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  if (ret < 1)
  {
    CLog::Log(LOGERROR, "sendto failed: {} ({})", strerror(errno), errno);
    return false;
  }

  event = {};
  ret = epoll_wait(epfd, &event, 1, static_cast<int>(timeout.count()));
  if (ret < 1)
  {
    if (ret == 0)
    {
      CLog::Log(LOGERROR, "timed out while waiting to receive ({} ms)", timeout.count());
    }
    else
    {
      CLog::Log(LOGERROR, "epoll_wait failed: {} ({})", strerror(errno), errno);
    }

    return false;
  }

  if (event.events & EPOLLIN)
  {
    socklen_t length = sizeof(addr);
    ret = recvfrom(fd, &packet, sizeof(packet), 0, reinterpret_cast<sockaddr*>(&addr), &length);
    if (ret < 1)
    {
      CLog::Log(LOGERROR, "recvfrom failed: {} ({})", strerror(errno), errno);
      return false;
    }
  }

  const auto end = std::chrono::steady_clock::now();

  if (!(packet.header.type == ICMP_ECHOREPLY && packet.header.code == 0))
  {
    CLog::Log(LOGERROR, "unexpected ping reply: type={} code={}", packet.header.type,
              packet.header.code);
    return false;
  }
  else
  {
    const auto duration =
        std::chrono::duration_cast<std::chrono::duration<float, std::milli>>(end - start);

    CLog::Log(LOGDEBUG, "PING {}: icmp_seq={} ttl={} time={:0.3f} ms", inet_ntoa(addr.sin_addr),
              packet.header.un.echo.sequence, TTL, duration.count());
    return true;
  }
}
