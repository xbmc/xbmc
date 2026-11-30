/*
 *  Copyright (C) 2016 Christian Browet
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkAndroid.h"

#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/posix/utils/FileHandle.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

#include <androidjni/ConnectivityManager.h>
#include <androidjni/Context.h>
#include <androidjni/InetAddress.h>
#include <androidjni/LinkAddress.h>
#include <androidjni/LinkProperties.h>
#include <androidjni/NetworkInfo.h>
#include <androidjni/NetworkInterface.h>
#include <androidjni/RouteInfo.h>
#include <arpa/inet.h>
#include <net/if_arp.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>

using namespace KODI;
using KODI::UTILS::POSIX::CFileHandle;

namespace
{
std::optional<NETWORK::CIpAddress> ReadAddress(CJNIInetAddress address)
{
  const std::vector<char> bytes = address.getAddress();
  return NETWORK::CIpAddress::FromBytes(
      std::span(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
}

//! Clears a pending Java exception.
//! \return whether there was one
bool ClearException()
{
  if (!xbmc_jnienv()->ExceptionCheck())
    return false;
  xbmc_jnienv()->ExceptionClear();
  return true;
}

std::optional<NETWORK::InterfaceInfo> MakeInterface(const CJNILinkProperties& lp)
{
  if (!lp)
    return {};

  CJNINetworkInterface intf = CJNINetworkInterface::getByName(lp.getInterfaceName());
  if (ClearException() || !intf)
  {
    CLog::Log(LOGERROR, "CNetworkAndroid: Cannot get interface by name: {}", lp.getInterfaceName());
    return {};
  }

  NETWORK::InterfaceInfo iface;
  iface.name = intf.getName();
  // These throw when the interface is going away.
  iface.running = intf.isUp();
  if (ClearException())
    return {};
  iface.loopback = intf.isLoopback();
  if (ClearException())
    return {};

  const std::vector<char> mac = intf.getHardwareAddress();
  if (!ClearException() && mac.size() == 6)
    std::ranges::copy(mac, iface.mac.emplace().begin());

  CJNIList<CJNILinkAddress> addresses = lp.getLinkAddresses();
  for (int i = 0; i < addresses.size(); ++i)
  {
    CJNILinkAddress address = addresses.get(i);
    if (const auto ip = ReadAddress(address.getAddress()))
      iface.addresses.push_back({*ip, static_cast<uint8_t>(address.getPrefixLength())});
  }

  CJNIList<CJNIRouteInfo> routes = lp.getRoutes();
  for (int i = 0; i < routes.size(); ++i)
  {
    CJNIRouteInfo route = routes.get(i);
    if (!route.isDefaultRoute())
      continue;
    if (const auto gateway = ReadAddress(route.getGateway()); gateway && !gateway->IsAny())
      iface.gateways.push_back(*gateway);
  }

  CJNIList<CJNIInetAddress> nameServers = lp.getDnsServers();
  for (int i = 0; i < nameServers.size(); ++i)
    iface.nameServers.push_back(nameServers.get(i).getHostAddress());

  return iface;
}
} // namespace

/*************************/

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkAndroid>();
}

CNetworkAndroid::CNetworkAndroid() : CNetworkBase(), CJNIXBMCConnectivityManagerNetworkCallback()
{
  RetrieveInterfaces();

  CJNIConnectivityManager connman{CJNIContext::getSystemService(CJNIContext::CONNECTIVITY_SERVICE)};
  connman.registerDefaultNetworkCallback(this->get_raw());
}

CNetworkAndroid::~CNetworkAndroid()
{
  CJNIConnectivityManager connman{CJNIContext::getSystemService(CJNIContext::CONNECTIVITY_SERVICE)};
  connman.unregisterNetworkCallback(this->get_raw());

  // Unregistering doesn't wait for a callback that is already running.
  DetachCallbacks();
}

std::vector<std::string> CNetworkAndroid::GetNameServers()
{
  return GetInterfaces().GetNameServers();
}

bool CNetworkAndroid::IcmpPing(unsigned long remote_ip, const std::chrono::milliseconds timeout)
{
  char cmd_line [64];

  struct in_addr host_ip;
  host_ip.s_addr = remote_ip;

  snprintf(cmd_line, sizeof(cmd_line), "ping -c 1 -w %d %s",
           static_cast<int>(std::chrono::ceil<std::chrono::seconds>(timeout).count()),
           inet_ntoa(host_ip));

  int status = system (cmd_line);

  int result = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

  // http://linux.about.com/od/commands/l/blcmdl8_ping.htm ;
  // 0 reply
  // 1 no reply
  // else some error

  if (result < 0 || result > 1)
    CLog::Log(LOGERROR, "Ping fail : status = {}, errno = {} : '{}'", status, errno, cmd_line);

  return result == 0;
}

void CNetworkAndroid::RetrieveInterfaces()
{
  CNetworkInterfaces::InterfaceList interfaces;

  CJNIConnectivityManager connman(CJNIContext::getSystemService(CJNIContext::CONNECTIVITY_SERVICE));
  std::vector<CJNINetwork> networks = connman.getAllNetworks();

  for (const auto& n : networks)
  {
    if (auto iface = MakeInterface(connman.getLinkProperties(n)))
      interfaces.push_back(std::move(*iface));
    else
      CLog::Log(LOGERROR,
                "CNetworkAndroid::RetrieveInterfaces Cannot get link properties for network: {}",
                n.toString());
  }

  GetInterfaces().SetInterfaces(std::move(interfaces));
}

bool CNetworkAndroid::GetHostName(std::string& hostname)
{
  // The name of the current IPv4 address, from a reverse lookup.
  const std::string address = GetCurrentIPv4Address();
  if (!address.empty())
  {
    std::unique_lock lock(m_hostNameMutex);
    if (address != m_hostNameAddress)
    {
      m_hostNameAddress = address;
      m_hostName.clear();
      CJNIInetAddress inet = CJNIInetAddress::getByName(address);
      if (ClearException())
        m_hostNameAddress.clear();
      else if (inet)
      {
        // Without a reverse record, Android returns the address as the name.
        const std::string name = inet.getHostName();
        if (name != address)
          m_hostName = name;
      }
    }
    if (!m_hostName.empty())
    {
      hostname = m_hostName;
      return true;
    }
  }

  return CNetworkBase::GetHostName(hostname);
}

std::optional<NETWORK::MacAddress> CNetworkAndroid::LookupHostMacAddress(
    const NETWORK::CIpAddress& host)
{
  if (!host.IsIPv4())
    return {};

  CFileHandle sock(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
  if (!sock)
    return {};

  const auto interfaces = GetInterfaces().GetAll();
  for (const auto& iface : *interfaces)
  {
    arpreq request{};
    auto* address = reinterpret_cast<sockaddr_in*>(&request.arp_pa);
    address->sin_family = AF_INET;
    address->sin_addr.s_addr = host.ToIPv4();
    request.arp_ha.sa_family = ARPHRD_ETHER;
    std::ranges::copy(std::string_view(iface.name).substr(0, sizeof(request.arp_dev) - 1),
                      request.arp_dev);

    if (ioctl(sock, SIOCGARP, &request) != 0)
      continue;

    NETWORK::MacAddress mac;
    std::copy_n(request.arp_ha.sa_data, mac.size(), mac.begin());
    if (std::ranges::any_of(mac, [](uint8_t byte) { return byte != 0; }))
      return mac;
  }

  return {};
}

void CNetworkAndroid::onAvailable(const CJNINetwork n)
{
  CLog::Log(LOGDEBUG, "CNetworkAndroid::onAvailable: The default network is now: {}", n.toString());

  CJNIConnectivityManager connman{CJNIContext::getSystemService(CJNIContext::CONNECTIVITY_SERVICE)};
  SetDefaultInterface(connman.getLinkProperties(n));

  // The list is emptied when the default network is lost, so it is read again here
  RetrieveInterfaces();
}

void CNetworkAndroid::onLinkPropertiesChanged(const CJNINetwork n, const CJNILinkProperties lp)
{
  CLog::Log(LOGDEBUG, "CNetworkAndroid::onLinkPropertiesChanged: The default network changed: {}",
            n.toString());

  SetDefaultInterface(lp);
  RetrieveInterfaces();
}

void CNetworkAndroid::SetDefaultInterface(const CJNILinkProperties& lp)
{
  if (auto iface = MakeInterface(lp))
    GetInterfaces().SetDefaultInterface(std::move(iface));
}

void CNetworkAndroid::onLost(const CJNINetwork n)
{
  CLog::Log(LOGDEBUG, "CNetworkAndroid::onLost No default network (the last was: {})",
            n.toString());

  GetInterfaces().SetDefaultInterface(std::nullopt);
  RetrieveInterfaces();
}
