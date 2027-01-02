/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "KernelNetworkBsd.h"

#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <net/if.h>
#include <net/if_dl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

#if defined(TARGET_DARWIN_EMBEDDED)
#include "platform/darwin/ios-common/network/route.h"
#else
#include <net/route.h>
#endif

using namespace KODI;
using namespace KODI::PLATFORM::POSIX;
using KODI::UTILS::POSIX::CFileHandle;

namespace
{
// Routing messages pad each address to 4 bytes on Darwin and to a long on FreeBSD.
#if defined(TARGET_DARWIN)
constexpr size_t ROUTE_ALIGNMENT = sizeof(uint32_t);
#else
constexpr size_t ROUTE_ALIGNMENT = sizeof(long);
#endif

size_t PaddedSize(size_t length)
{
  return length > 0 ? 1 + ((length - 1) | (ROUTE_ALIGNMENT - 1)) : ROUTE_ALIGNMENT;
}

//! The addresses following a routing message header, indexed by RTAX_*.
std::array<const sockaddr*, RTAX_MAX> GetRouteAddresses(const rt_msghdr* route)
{
  std::array<const sockaddr*, RTAX_MAX> addresses{};
  const auto* address = reinterpret_cast<const sockaddr*>(route + 1);
  for (int i = 0; i < RTAX_MAX; ++i)
  {
    if (!(route->rtm_addrs & (1 << i)))
      continue;
    addresses[i] = address;
    address = reinterpret_cast<const sockaddr*>(reinterpret_cast<const char*>(address) +
                                                PaddedSize(address->sa_len));
  }
  return addresses;
}

//! A routing table dump from sysctl, or nothing if it fails.
std::optional<std::vector<char>> ReadRoutes(int family, int flags)
{
  std::array<int, 6> mib = {CTL_NET, PF_ROUTE, 0, family, NET_RT_FLAGS, flags};
  size_t needed = 0;
  if (sysctl(mib.data(), mib.size(), nullptr, &needed, nullptr, 0) < 0)
    return {};
  if (needed == 0)
    return std::vector<char>();

  std::vector<char> buffer(needed);
  if (sysctl(mib.data(), mib.size(), buffer.data(), &needed, nullptr, 0) < 0)
    return {};
  buffer.resize(needed);
  return buffer;
}
} // namespace

std::optional<NETWORK::MacAddress> CKernelNetworkBsd::LookupNeighbour(
    const NETWORK::CIpAddress& host) const
{
  if (!host.IsIPv4())
    return {};

  const std::optional<std::vector<char>> routes = ReadRoutes(AF_INET, RTF_LLINFO);
  if (!routes)
    return {};

  const std::vector<char>& buffer = *routes;
  const rt_msghdr* route;
  for (const char* next = buffer.data(); next < buffer.data() + buffer.size();
       next += route->rtm_msglen)
  {
    route = reinterpret_cast<const rt_msghdr*>(next);
    const auto* address = reinterpret_cast<const sockaddr_in*>(route + 1);
    const auto* link = reinterpret_cast<const sockaddr_dl*>(reinterpret_cast<const char*>(address) +
                                                            PaddedSize(address->sin_len));

    if (address->sin_addr.s_addr != host.ToIPv4() || link->sdl_alen != 6)
      continue;

    NETWORK::MacAddress mac;
    std::copy_n(reinterpret_cast<const uint8_t*>(LLADDR(link)), mac.size(), mac.begin());
    return mac;
  }
  return {};
}

CFileHandle CKernelNetworkBsd::OpenWatchSocket() const
{
  CFileHandle fd(socket(PF_ROUTE, SOCK_RAW, AF_UNSPEC));
  // A larger buffer makes dropped messages less likely, which macOS doesn't report.
  const int bufferSize = 256 * 1024;
  if (fd && setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufferSize, sizeof(bufferSize)) < 0)
    CLog::LogF(LOGDEBUG, "Unable to enlarge the routing socket buffer: {}", strerror(errno));
#if defined(SO_RERROR)
  // FreeBSD only reports dropped messages with ENOBUFS when asked to.
  const int enable = 1;
  if (fd && setsockopt(fd, SOL_SOCKET, SO_RERROR, &enable, sizeof(enable)) < 0)
    return CFileHandle();
#endif
  return fd;
}

// The routing socket also reports every ARP/NDP and cloned route update, which happen far too
// often to requery for.
bool CKernelNetworkBsd::IsChange(std::span<const char> message) const
{
  // Every message starts like rt_msghdr up to the type, but address and interface messages can be
  // shorter than it.
  if (message.size() < offsetof(rt_msghdr, rtm_type) + sizeof(rt_msghdr::rtm_type))
    return false;

  const auto* header = reinterpret_cast<const rt_msghdr*>(message.data());
  switch (header->rtm_type)
  {
    case RTM_NEWADDR:
    case RTM_DELADDR:
    case RTM_IFINFO:
#if defined(RTM_IFANNOUNCE)
    case RTM_IFANNOUNCE:
#endif
      return true;
    case RTM_ADD:
    case RTM_DELETE:
    case RTM_CHANGE:
      return message.size() >= sizeof(rt_msghdr) && (header->rtm_flags & RTF_GATEWAY) &&
             !(header->rtm_flags & RTF_HOST);
    default:
      return false;
  }
}

std::optional<NETWORK::CIpAddress> CKernelNetworkBsd::ReadAddress(const sockaddr* address) const
{
  // The BSD kernels embed the scope of a link-local IPv6 address in its second 16 bits.
  if (address && address->sa_family == AF_INET6)
  {
    sockaddr_in6 in6;
    std::memcpy(&in6, address, sizeof(in6));
    if (IN6_IS_ADDR_LINKLOCAL(&in6.sin6_addr))
    {
      in6.sin6_addr.s6_addr[2] = 0;
      in6.sin6_addr.s6_addr[3] = 0;
    }
    return NETWORK::CIpAddress::FromSockaddr(reinterpret_cast<const sockaddr*>(&in6));
  }
  return CKernelNetwork::ReadAddress(address);
}

uint8_t CKernelNetworkBsd::GetPrefixLength(const sockaddr* netmask,
                                           NETWORK::CIpAddress::Family family) const
{
  if (!netmask)
    return CKernelNetwork::GetPrefixLength(netmask, family);

  // The BSD kernels shorten a netmask to its non-zero bytes.
  const std::span<const uint8_t> bytes = GetNetmaskBytes(netmask, family);
  const size_t offset = bytes.data() - reinterpret_cast<const uint8_t*>(netmask);
  const size_t size =
      netmask->sa_len > offset ? std::min<size_t>(bytes.size(), netmask->sa_len - offset) : 0;
  return CountBits(bytes.first(size));
}

std::optional<NETWORK::MacAddress> CKernelNetworkBsd::ReadMacAddress(const sockaddr* address) const
{
  if (address->sa_family != AF_LINK)
    return {};

  const auto* link = reinterpret_cast<const sockaddr_dl*>(address);
  NETWORK::MacAddress mac;
  if (link->sdl_alen != mac.size())
    return {};
  std::copy_n(reinterpret_cast<const uint8_t*>(LLADDR(link)), mac.size(), mac.begin());
  if (std::ranges::all_of(mac, [](uint8_t byte) { return byte == 0; }))
    return {};
  return mac;
}

std::optional<std::vector<std::pair<unsigned int, NETWORK::CIpAddress>>> CKernelNetworkBsd::
    GetDefaultGateways() const
{
  std::vector<std::pair<unsigned int, NETWORK::CIpAddress>> gateways;

  const std::optional<std::vector<char>> routes = ReadRoutes(0, RTF_GATEWAY);
  if (!routes)
    return {};

  const std::vector<char>& buffer = *routes;
  const rt_msghdr* route;
  for (const char* next = buffer.data(); next < buffer.data() + buffer.size();
       next += route->rtm_msglen)
  {
    route = reinterpret_cast<const rt_msghdr*>(next);
    const std::array<const sockaddr*, RTAX_MAX> addresses = GetRouteAddresses(route);

    const std::optional<NETWORK::CIpAddress> destination = ReadAddress(addresses[RTAX_DST]);
    const std::optional<NETWORK::CIpAddress> gateway = ReadAddress(addresses[RTAX_GATEWAY]);
    const bool defaultRoute = !addresses[RTAX_NETMASK] ||
                              GetPrefixLength(addresses[RTAX_NETMASK],
                                              destination ? destination->GetFamily()
                                                          : NETWORK::CIpAddress::Family::IPV4) == 0;
    if (destination && destination->IsAny() && defaultRoute && gateway)
      gateways.emplace_back(route->rtm_index, *gateway);
  }

  return gateways;
}
