/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AdapterAddresses.h"

#include "utils/log.h"

#include <algorithm>
#include <cstdint>

// clang-format off
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
// clang-format on

std::vector<KODI::NETWORK::InterfaceInfo> KODI::PLATFORM::WINDOWS::GetAdapterInterfaces()
{
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
                      GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS;
  ULONG size = 0;
  std::vector<uint8_t> buffer;
  ULONG result = ERROR_BUFFER_OVERFLOW;
  // The list can grow between the two calls.
  for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; ++attempt)
  {
    buffer.resize(size);
    result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                  reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &size);
  }

  std::vector<NETWORK::InterfaceInfo> interfaces;
  if (result != NO_ERROR)
  {
    CLog::LogF(LOGDEBUG, "GetAdaptersAddresses() failed with error {}", result);
    return interfaces;
  }

  for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter;
       adapter = adapter->Next)
  {
    if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
      continue;

    NETWORK::InterfaceInfo& iface = interfaces.emplace_back();
    iface.name = adapter->AdapterName;
    iface.running = adapter->OperStatus == IfOperStatusUp;

    NETWORK::MacAddress mac;
    if (adapter->PhysicalAddressLength == mac.size())
    {
      std::copy_n(adapter->PhysicalAddress, mac.size(), mac.begin());
      iface.mac = mac;
    }

    for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next)
    {
      if (const auto address = NETWORK::CIpAddress::FromSockaddr(unicast->Address.lpSockaddr))
        iface.addresses.push_back({*address, unicast->OnLinkPrefixLength});
    }

    for (auto* gateway = adapter->FirstGatewayAddress; gateway; gateway = gateway->Next)
    {
      if (const auto address = NETWORK::CIpAddress::FromSockaddr(gateway->Address.lpSockaddr))
        iface.gateways.push_back(*address);
    }
  }

  return interfaces;
}
