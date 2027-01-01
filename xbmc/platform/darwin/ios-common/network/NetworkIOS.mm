/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#import "NetworkIOS.h"

#import "utils/StringUtils.h"
#import "utils/log.h"

#include <algorithm>
#import <array>
#include <iterator>
#include <memory>
#include <string_view>
#include <utility>

#import <net/if.h>
#import <netdb.h>
#import <netinet/in.h>
#import <netinet6/in6.h>
#import <resolv.h>
#import <sys/socket.h>

using namespace KODI;

namespace
{
// Lower is preferred: VPN, wired, Wi-Fi, then cellular.
std::size_t InterfacePriority(std::string_view name)
{
#if defined(TARGET_DARWIN_IOS)
  // Unsure interface number for lightning to ethernet adapter, need to confirm
  constexpr std::array<std::string_view, 4> prefixes{"utun", "en1", "en0", "pdp_ip"};
#else // defined(TARGET_DARWIN_TVOS)
  constexpr std::array<std::string_view, 4> prefixes{"utun", "en0", "en1", "pdp_ip"};
#endif

  const auto it = std::ranges::find_if(prefixes, [name](std::string_view prefix)
                                       { return name.starts_with(prefix); });
  return static_cast<std::size_t>(std::distance(prefixes.begin(), it));
}
} // namespace

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkIOS>();
}

CNetworkIOS::CNetworkIOS() : CNetworkBase()
{
  queryInterfaceList();
}

CNetworkIOS::~CNetworkIOS() = default;

void CNetworkIOS::UpdateInterfaces()
{
  // Renew the interfaces to be able to handle hard interface changes (adapters removed/added)
  // This allows interfaces to be discovered if none are available at start eg. (Airplane mode on)
  queryInterfaceList();
}

void CNetworkIOS::queryInterfaceList()
{
  std::optional<std::vector<NETWORK::InterfaceInfo>> queried = m_kernel.QueryInterfaces();
  if (!queried)
    return;
  std::vector<NETWORK::InterfaceInfo> interfaces = std::move(*queried);

  // Skip the interfaces with only link-local IPv6 addresses, such as AWDL.
  std::erase_if(interfaces,
                [](const auto& iface)
                {
                  return iface.loopback ||
                         std::ranges::all_of(
                             iface.addresses, [](const auto& entry)
                             { return !entry.address.IsIPv4() && entry.address.IsLinkLocal(); });
                });

  //! @todo Unable to retrieve MAC address of an interface/ARP table from ios11 onwards.
  for (auto& iface : interfaces)
    iface.mac.reset();

  std::ranges::stable_sort(interfaces, {},
                           [](const auto& iface) { return InterfacePriority(iface.name); });

  GetInterfaces().SetInterfaces(std::move(interfaces));
}

std::vector<std::string> CNetworkIOS::GetNameServers()
{
  std::vector<std::string> nameServers;
  res_state res = static_cast<res_state>(malloc(sizeof(struct __res_state)));
  int result = res_ninit(res);

  if (result != 0)
  {
    CLog::Log(LOGERROR, "GetNameServers - no nameservers could be fetched (error {})", result);
    free(res);
    return nameServers;
  }

  union res_sockaddr_union servers[NI_MAXSERV];
  int serversFound = res_9_getservers(res, servers, NI_MAXSERV);

  for (int i = 0; i < serversFound; i++)
  {
    union res_sockaddr_union s = servers[i];
    if (s.sin.sin_len > 0)
    {
      char hostBuffer[NI_MAXHOST];
      if (getnameinfo(reinterpret_cast<struct sockaddr*>(&s.sin),
                      static_cast<socklen_t>(s.sin.sin_len), static_cast<char*>(hostBuffer),
                      sizeof(hostBuffer), nullptr, 0, NI_NUMERICHOST) == 0)
      {
        nameServers.emplace_back(hostBuffer);
      }
    }
  }

  res_ndestroy(res);
  return nameServers;
}

bool CNetworkIOS::IcmpPing(unsigned long remote_ip, const std::chrono::milliseconds timeout)
{
  /*! @todo ARP table is not accessible from iOS11 on. Was initially deprecated in iOS7
   *  WOL/WakeOnAccess can not work without MAC addresses, so was no need to implement
   *  this at this stage.
   */
  return false;
}
