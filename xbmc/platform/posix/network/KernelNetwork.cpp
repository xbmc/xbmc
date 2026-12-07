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

#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>

using namespace KODI;
using namespace KODI::PLATFORM::POSIX;

std::optional<std::vector<NETWORK::InterfaceInfo>> CKernelNetwork::QueryInterfaces() const
{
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

  for (const auto& [index, gateway] : GetDefaultGateways())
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
