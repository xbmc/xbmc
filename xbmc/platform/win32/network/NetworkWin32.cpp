/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkWin32.h"

#include "AdapterAddresses.h"
#include "network/NetworkUtils.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/win32/WIN32Util.h"

#include <algorithm>
#include <errno.h>
#include <mutex>
#include <optional>
#include <vector>

#include <IcmpAPI.h>
#include <Mstcpip.h>
#include <iphlpapi.h>
#include <netinet/in.h>

#include "PlatformDefs.h"

#pragma comment(lib, "Ntdll.lib")

namespace
{
constexpr auto MAC_LENGTH = 6;
}

using namespace KODI;

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkWin32>();
}

CNetworkWin32::CNetworkWin32()
 : CNetworkBase()
{
  m_watching = NotifyIpInterfaceChange(AF_UNSPEC, OnChange<MIB_IPINTERFACE_ROW>, this, FALSE,
                                       &m_interfaceChange) == NO_ERROR &&
               NotifyUnicastIpAddressChange(AF_UNSPEC, OnChange<MIB_UNICASTIPADDRESS_ROW>, this,
                                            FALSE, &m_addressChange) == NO_ERROR &&
               NotifyRouteChange2(AF_UNSPEC, OnChange<MIB_IPFORWARD_ROW2>, this, FALSE,
                                  &m_routeChange) == NO_ERROR;

  // Query after subscribing, so that a change in between isn't missed.
  {
    std::unique_lock lock(m_critSection);
    queryInterfaceList();
  }

  if (!m_watching)
    CLog::LogF(LOGWARNING, "Unable to watch for interface changes, polling instead");
}

CNetworkWin32::~CNetworkWin32(void)
{
  // Waits for running callbacks to return.
  for (HANDLE notification : {m_interfaceChange, m_addressChange, m_routeChange})
  {
    if (notification)
      CancelMibChangeNotify2(notification);
  }

  m_netrefreshTimer.Stop();
}

template<typename Row>
void CALLBACK CNetworkWin32::OnChange(PVOID context, Row*, MIB_NOTIFICATION_TYPE)
{
  auto* network = static_cast<CNetworkWin32*>(context);
  std::unique_lock lock(network->m_critSection);
  network->queryInterfaceList();
}

// Without notifications, requery at most every 5 s while connected, and on every lookup while not
// connected. An empty list, as after a failed query, is requeried on every lookup either way.
void CNetworkWin32::UpdateInterfaces()
{
  std::unique_lock lock(m_critSection);
  if (!GetInterfaces().IsAvailable() ||
      (!m_watching &&
       (m_netrefreshTimer.GetElapsedSeconds() >= 5.0f || !GetInterfaces().IsConnected())))
    queryInterfaceList();
}

void CNetworkWin32::queryInterfaceList()
{
  m_netrefreshTimer.StartZero();
  GetInterfaces().SetInterfaces(PLATFORM::WINDOWS::GetAdapterInterfaces());
}

std::vector<std::string> CNetworkWin32::GetNameServers(void)
{
  std::vector<std::string> result;

  const ULONG flags = GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME;
  ULONG ulOutBufLen;

  if (GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, nullptr, &ulOutBufLen) != ERROR_BUFFER_OVERFLOW)
    return result;

  std::vector<uint8_t> buffer(ulOutBufLen);
  auto adapterAddresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());

  if (GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, adapterAddresses, &ulOutBufLen) == NO_ERROR)
  {
    for (PIP_ADAPTER_ADDRESSES adapter = adapterAddresses; adapter; adapter = adapter->Next)
    {
      if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK || adapter->OperStatus != IF_OPER_STATUS::IfOperStatusUp)
        continue;
      for (PIP_ADAPTER_DNS_SERVER_ADDRESS dnsAddress = adapter->FirstDnsServerAddress; dnsAddress; dnsAddress = dnsAddress->Next)
      {
        std::string strIp = NETWORK::GetIpStr(dnsAddress->Address.lpSockaddr);
        if (!strIp.empty())
          result.push_back(strIp);
      }
    }
  }

  return result;
}

bool CNetworkWin32::IcmpPing(unsigned long host, const std::chrono::milliseconds timeout)
{
  struct sockaddr sockHost;
  sockHost.sa_family = AF_INET;
  reinterpret_cast<struct sockaddr_in&>(sockHost).sin_addr.S_un.S_addr = host;
  return IcmpPing(sockHost, timeout);
}

bool CNetworkWin32::IcmpPing(const struct sockaddr& host, const std::chrono::milliseconds timeout)
{
  char SendData[]    = "poke";
  BYTE ReplyBuffer [sizeof(ICMP_ECHO_REPLY) + sizeof(SendData)];

  SetLastError(ERROR_SUCCESS);

  HANDLE hIcmpFile;
  DWORD dwRetVal;

  switch (host.sa_family)
  {
    case AF_INET:
      hIcmpFile = IcmpCreateFile();
      dwRetVal =
          IcmpSendEcho2(hIcmpFile, nullptr, nullptr, nullptr,
                        reinterpret_cast<const struct sockaddr_in&>(host).sin_addr.S_un.S_addr,
                        SendData, sizeof(SendData), nullptr, ReplyBuffer, sizeof(ReplyBuffer),
                        static_cast<DWORD>(timeout.count()));
      break;

    case AF_INET6:
    {
      hIcmpFile = Icmp6CreateFile();
      struct sockaddr_in6 source = { AF_INET6, 0, 0, in6addr_any };
      dwRetVal = Icmp6SendEcho2(
          hIcmpFile, nullptr, nullptr, nullptr, &source,
          &const_cast<struct sockaddr_in6&>(reinterpret_cast<const struct sockaddr_in6&>(host)),
          SendData, sizeof(SendData), nullptr, ReplyBuffer, sizeof(ReplyBuffer),
          static_cast<DWORD>(timeout.count()));
      break;
    }

    default:
      return false;
  }

  DWORD lastErr = GetLastError();
  if (lastErr != ERROR_SUCCESS && lastErr != IP_REQ_TIMED_OUT)
    CLog::LogF(LOGERROR, "{} failed - {}",
               host.sa_family == AF_INET ? "IcmpSendEcho2" : "Icmp6SendEcho2",
               CWIN32Util::WUSysMsg(lastErr));

  IcmpCloseHandle (hIcmpFile);

  if (dwRetVal > 0U)
  {
    PICMP_ECHO_REPLY pEchoReply = reinterpret_cast<PICMP_ECHO_REPLY>(ReplyBuffer);
    return pEchoReply->Status == IP_SUCCESS;
  }
  return false;
}

std::optional<NETWORK::MacAddress> CNetworkWin32::LookupHostMacAddress(
    const NETWORK::CIpAddress& address)
{
  sockaddr_storage storage;
  address.ToSockaddr(storage);
  auto* host = reinterpret_cast<sockaddr*>(&storage);

  DWORD InterfaceIndex;
  if (GetBestInterfaceEx(host, &InterfaceIndex) != NO_ERROR)
    return {};

  NET_LUID luid{};
  if (ConvertInterfaceIndexToLuid(InterfaceIndex, &luid) != NO_ERROR)
    return {};

  MIB_IPNET_ROW2 neighborIp{};
  neighborIp.InterfaceLuid = luid;
  switch (host->sa_family)
  {
    case AF_INET:
      neighborIp.Address.Ipv4 = reinterpret_cast<const sockaddr_in&>(storage);
      break;
    case AF_INET6:
      neighborIp.Address.Ipv6 = reinterpret_cast<const sockaddr_in6&>(storage);
      break;
    default:
      return {};
  }

  DWORD dwRetVal = GetIpNetEntry2(&neighborIp);

  if (dwRetVal != NO_ERROR)
  {
    CLog::LogF(LOGDEBUG, "Host not found in the cache (error {}), resolve the address.", dwRetVal);
    dwRetVal = ResolveIpNetEntry2(&neighborIp, nullptr);
  }

  if (dwRetVal != NO_ERROR)
  {
    CLog::LogF(LOGERROR, "ResolveIpNetEntry2 failed with error ({})", dwRetVal);
    return {};
  }

  if (neighborIp.PhysicalAddressLength < MAC_LENGTH)
  {
    CLog::LogF(LOGERROR,
               "ResolveIpNetEntry2 completed successfully, but mac address has length < {} ({})",
               MAC_LENGTH, neighborIp.PhysicalAddressLength);
    return {};
  }

  NETWORK::MacAddress mac;
  std::copy_n(neighborIp.PhysicalAddress, mac.size(), mac.begin());
  return mac;
}
