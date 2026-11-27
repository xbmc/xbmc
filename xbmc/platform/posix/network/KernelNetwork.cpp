/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "KernelNetwork.h"

#include "utils/log.h"

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace KODI;
using namespace KODI::PLATFORM::POSIX;

namespace
{
bool SetNonBlockingAndCloseOnExec(int fd)
{
  const int flags = fcntl(fd, F_GETFL);
  return flags != -1 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
         fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}
} // namespace

CKernelNetwork::~CKernelNetwork()
{
  StopWatching();
}

std::optional<std::vector<NETWORK::InterfaceInfo>> CKernelNetwork::QueryInterfaces(
    bool* complete) const
{
  if (complete)
    *complete = false;

  ifaddrs* list;
  if (getifaddrs(&list) < 0)
  {
    CLog::LogF(LOGERROR, "getifaddrs failed: {}", strerror(errno));
    return {};
  }

  // getifaddrs lists an interface once for each address, in the order of the interfaces.
  std::vector<NETWORK::InterfaceInfo> interfaces;
  std::map<std::string, size_t, std::less<>> positions;
  for (const ifaddrs* entry = list; entry; entry = entry->ifa_next)
  {
    auto [position, added] = positions.try_emplace(entry->ifa_name, interfaces.size());
    if (added)
    {
      NETWORK::InterfaceInfo& iface = interfaces.emplace_back();
      iface.name = entry->ifa_name;
      iface.running = (entry->ifa_flags & (IFF_UP | IFF_RUNNING)) == (IFF_UP | IFF_RUNNING);
      iface.loopback = entry->ifa_flags & IFF_LOOPBACK;
    }
    NETWORK::InterfaceInfo& iface = interfaces[position->second];

    if (!entry->ifa_addr)
      continue;

    if (const std::optional<NETWORK::CIpAddress> address = ReadAddress(entry->ifa_addr))
      iface.addresses.push_back(
          {*address, GetPrefixLength(entry->ifa_netmask, address->GetFamily())});
    else if (const std::optional<NETWORK::MacAddress> mac = ReadMacAddress(entry->ifa_addr))
      iface.mac = mac;
  }
  freeifaddrs(list);

  const auto gateways = GetDefaultGateways();
  if (!gateways)
    return interfaces;
  if (complete)
    *complete = true;

  for (const auto& [index, gateway] : *gateways)
  {
    std::array<char, IF_NAMESIZE> name{};
    if (!if_indextoname(index, name.data()))
      continue;

    const auto position = positions.find(std::string_view(name.data()));
    if (position != positions.end())
      interfaces[position->second].gateways.push_back(gateway);
  }

  return interfaces;
}

bool CKernelNetwork::StartWatching(std::function<void()> onChange)
{
  m_onChange = std::move(onChange);
  m_watchSocket = OpenWatchSocket();

  int stop[2];
  if (pipe(stop) == 0)
  {
    m_stopReader.attach(stop[0]);
    m_stopWriter.attach(stop[1]);
  }

  if (!m_watchSocket || !m_stopReader || !SetNonBlockingAndCloseOnExec(m_watchSocket) ||
      !SetNonBlockingAndCloseOnExec(m_stopReader) || !SetNonBlockingAndCloseOnExec(m_stopWriter))
  {
    CLog::LogF(LOGWARNING, "Unable to watch for interface changes: {}", strerror(errno));
    return false;
  }

  m_watching = true;
  m_watcher = std::thread([this] { Watch(); });
  return true;
}

void CKernelNetwork::StopWatching()
{
  if (!m_watcher.joinable())
    return;

  const char stop = 0;
  if (write(m_stopWriter, &stop, sizeof(stop)) != sizeof(stop))
    CLog::LogF(LOGERROR, "Unable to stop watching for interface changes: {}", strerror(errno));
  m_watcher.join();
  m_watching = false;
}

void CKernelNetwork::Watch()
{
  std::array<pollfd, 2> fds{};
  fds[0] = {m_watchSocket, POLLIN, 0};
  fds[1] = {m_stopReader, POLLIN, 0};
  std::array<char, 8192> buffer;

  while (true)
  {
    if (poll(fds.data(), fds.size(), -1) < 0)
    {
      if (errno == EINTR)
        continue;

      CLog::LogF(LOGERROR, "Stopped watching for interface changes: {}", strerror(errno));
      m_watching = false;
      return;
    }

    if (fds[1].revents != 0)
      return;

    if (fds[0].revents == 0)
      continue;

    // Read every queued notification first, so that a burst of them causes a single requery.
    // Linux and FreeBSD report dropped notifications with ENOBUFS, so requery then too.
    bool changed = false;
    ssize_t size;
    while ((size = recv(m_watchSocket, buffer.data(), buffer.size(), 0)) > 0)
      changed = changed || IsChange(std::span(buffer.data(), static_cast<size_t>(size)));
    if (size < 0 && errno == ENOBUFS)
      changed = true;

    if (changed)
      m_onChange();
  }
}

std::optional<NETWORK::CIpAddress> CKernelNetwork::ReadAddress(const sockaddr* address) const
{
  return NETWORK::CIpAddress::FromSockaddr(address);
}

uint8_t CKernelNetwork::GetPrefixLength(const sockaddr* netmask,
                                        NETWORK::CIpAddress::Family family) const
{
  if (!netmask)
    return family == NETWORK::CIpAddress::Family::IPV4 ? 32 : 128;
  return CountBits(GetNetmaskBytes(netmask, family));
}

std::span<const uint8_t> CKernelNetwork::GetNetmaskBytes(const sockaddr* netmask,
                                                         NETWORK::CIpAddress::Family family)
{
  const bool ipv4 = family == NETWORK::CIpAddress::Family::IPV4;
  const size_t offset = ipv4 ? offsetof(sockaddr_in, sin_addr) : offsetof(sockaddr_in6, sin6_addr);
  return {reinterpret_cast<const uint8_t*>(netmask) + offset, ipv4 ? 4u : 16u};
}

uint8_t CKernelNetwork::CountBits(std::span<const uint8_t> bytes)
{
  uint8_t length = 0;
  for (const uint8_t byte : bytes)
    length += static_cast<uint8_t>(std::popcount(byte));
  return length;
}
