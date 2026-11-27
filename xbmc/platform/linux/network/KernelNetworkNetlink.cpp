/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "KernelNetworkNetlink.h"

#include "platform/posix/utils/FileHandle.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>

#include <linux/if_packet.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

using namespace KODI;
using namespace KODI::PLATFORM::LINUX;
using KODI::UTILS::POSIX::CFileHandle;

std::optional<NETWORK::MacAddress> CKernelNetworkNetlink::LookupNeighbour(
    const NETWORK::CIpAddress& host) const
{
  if (!host.IsIPv4())
    return {};

  CFileHandle fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
  const std::unique_ptr<struct if_nameindex[], decltype(&if_freenameindex)> names(if_nameindex(),
                                                                                  if_freenameindex);
  if (!fd || !names)
    return {};

  for (const struct if_nameindex* name = names.get(); name->if_index != 0; ++name)
  {
    arpreq request{};
    auto* address = reinterpret_cast<sockaddr_in*>(&request.arp_pa);
    address->sin_family = AF_INET;
    address->sin_addr.s_addr = host.ToIPv4();
    request.arp_ha.sa_family = ARPHRD_ETHER;
    std::ranges::copy(std::string_view(name->if_name).substr(0, sizeof(request.arp_dev) - 1),
                      request.arp_dev);

    if (ioctl(fd, SIOCGARP, &request) != 0)
      continue;

    NETWORK::MacAddress mac;
    std::copy_n(request.arp_ha.sa_data, mac.size(), mac.begin());
    if (std::ranges::any_of(mac, [](uint8_t byte) { return byte != 0; }))
      return mac;
  }
  return {};
}

CFileHandle CKernelNetworkNetlink::OpenWatchSocket() const
{
  CFileHandle fd(socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE));
  if (!fd)
    return fd;

  sockaddr_nl address{};
  address.nl_family = AF_NETLINK;
  address.nl_groups =
      RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_IFADDR | RTMGRP_IPV6_ROUTE;
  if (bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
    return CFileHandle();

  return fd;
}

std::optional<NETWORK::MacAddress> CKernelNetworkNetlink::ReadMacAddress(
    const sockaddr* address) const
{
  if (address->sa_family != AF_PACKET)
    return {};

  const auto* link = reinterpret_cast<const sockaddr_ll*>(address);
  NETWORK::MacAddress mac;
  if (link->sll_halen != mac.size())
    return {};
  std::copy_n(link->sll_addr, mac.size(), mac.begin());
  if (std::ranges::all_of(mac, [](uint8_t byte) { return byte == 0; }))
    return {};
  return mac;
}

std::optional<std::vector<std::pair<unsigned int, NETWORK::CIpAddress>>> CKernelNetworkNetlink::
    GetDefaultGateways() const
{
  std::vector<std::pair<unsigned int, NETWORK::CIpAddress>> gateways;

  CFileHandle fd(socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE));
  if (!fd)
    return {};

  struct
  {
    nlmsghdr header;
    rtmsg message;
  } request{};
  request.header.nlmsg_len = sizeof(request);
  request.header.nlmsg_type = RTM_GETROUTE;
  request.header.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
  request.message.rtm_family = AF_UNSPEC;
  if (send(fd, &request, sizeof(request), 0) < 0)
    return {};

  alignas(nlmsghdr) std::array<char, 32768> buffer;
  while (true)
  {
    ssize_t size = recv(fd, buffer.data(), buffer.size(), 0);
    if (size <= 0)
      return {};

    for (auto* header = reinterpret_cast<nlmsghdr*>(buffer.data()); NLMSG_OK(header, size);
         header = NLMSG_NEXT(header, size))
    {
      if (header->nlmsg_type == NLMSG_DONE)
        return gateways;
      if (header->nlmsg_type == NLMSG_ERROR)
        return {};
      if (header->nlmsg_type != RTM_NEWROUTE)
        continue;

      const auto* route = static_cast<const rtmsg*>(NLMSG_DATA(header));
      if (route->rtm_dst_len != 0 || route->rtm_type != RTN_UNICAST)
        continue;

      unsigned int table = route->rtm_table;
      unsigned int index = 0;
      std::optional<NETWORK::CIpAddress> gateway;
      std::vector<std::pair<unsigned int, NETWORK::CIpAddress>> nextHops;
      int length = RTM_PAYLOAD(header);
      for (auto* attribute = RTM_RTA(route); RTA_OK(attribute, length);
           attribute = RTA_NEXT(attribute, length))
      {
        const auto* data = static_cast<const uint8_t*>(RTA_DATA(attribute));
        switch (attribute->rta_type)
        {
          case RTA_TABLE:
            std::memcpy(&table, data, sizeof(table));
            break;
          case RTA_OIF:
            std::memcpy(&index, data, sizeof(index));
            break;
          case RTA_GATEWAY:
            gateway = NETWORK::CIpAddress::FromBytes(std::span(data, RTA_PAYLOAD(attribute)));
            break;
          case RTA_MULTIPATH:
          {
            // Routes with several next hops, e.g. through two IPv6 routers.
            int remaining = RTA_PAYLOAD(attribute);
            for (auto* hop = reinterpret_cast<const rtnexthop*>(data); RTNH_OK(hop, remaining);
                 remaining -= RTNH_ALIGN(hop->rtnh_len), hop = RTNH_NEXT(hop))
            {
              int hopLength = hop->rtnh_len - static_cast<int>(sizeof(rtnexthop));
              for (auto* entry = RTNH_DATA(hop); RTA_OK(entry, hopLength);
                   entry = RTA_NEXT(entry, hopLength))
              {
                if (entry->rta_type != RTA_GATEWAY)
                  continue;
                if (auto hopGateway = NETWORK::CIpAddress::FromBytes(std::span(
                        static_cast<const uint8_t*>(RTA_DATA(entry)), RTA_PAYLOAD(entry))))
                  nextHops.emplace_back(hop->rtnh_ifindex, *hopGateway);
              }
            }
            break;
          }
        }
      }

      if (table != RT_TABLE_MAIN)
        continue;
      if (index != 0 && gateway)
        gateways.emplace_back(index, *gateway);
      std::ranges::copy(nextHops, std::back_inserter(gateways));
    }
  }
}
