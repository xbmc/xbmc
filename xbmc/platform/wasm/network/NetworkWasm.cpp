/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkWasm.h"

#include "utils/StringUtils.h"
#include "utils/log.h"

#include "platform/wasm/WasmWebApis.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>

#include <emscripten.h>

using namespace KODI;
using namespace KODI::PLATFORM::WASM;
using namespace std::chrono_literals;

namespace
{
// Each snapshot is a synchronous round trip to the browser main thread, and
// IsConnected() is polled by several services.
constexpr auto REFRESH_INTERVAL = 3s;

std::string DescribeLink(const TizenNetworkInfo& info)
{
  using ConnectionType = TizenNetworkInfo::ConnectionType;

  std::string desc;
  switch (info.connectionType)
  {
    case ConnectionType::DISCONNECTED:
      return "disconnected";
    case ConnectionType::WIFI:
      desc = StringUtils::Format("Wi-Fi (signal {}/5", info.wifiSignalLevel);
      if (info.wifiFrequencyMHz > 0)
        desc += StringUtils::Format(", {} MHz", info.wifiFrequencyMHz);
      desc += ")";
      break;
    case ConnectionType::CELLULAR:
      desc = "cellular";
      break;
    case ConnectionType::ETHERNET:
      desc = "Ethernet";
      break;
    case ConnectionType::UNKNOWN:
      desc = "unknown link";
      break;
  }

  if (!info.ipMode.empty())
    desc += ", " + info.ipMode;
  desc += info.gatewayConnected ? ", gateway reachable" : ", gateway unreachable";
  return desc;
}
} // namespace

CNetworkWasm::CNetworkWasm()
{
  UpdateInterfaces();
}

CNetworkWasm::~CNetworkWasm() = default;

std::unique_ptr<CNetworkBase> CNetworkBase::GetNetwork()
{
  return std::make_unique<CNetworkWasm>();
}

void CNetworkWasm::UpdateInterfaces()
{
  // Read once, possibly from the browser's main thread, so not under the lock.
  const std::string deviceMac = CWasmWebApis::GetDeviceInfo().macAddress;

  std::unique_lock lock(m_mutex);
  const auto now = std::chrono::steady_clock::now();
  if (CWasmWebApis::GetProvider() == WebApiProvider::TIZEN &&
      (m_refreshed == std::chrono::steady_clock::time_point{} ||
       now - m_refreshed >= REFRESH_INTERVAL))
  {
    m_refreshed = now;
    // The Tizen call waits for the browser's main thread, which may be waiting for this lock.
    lock.unlock();
    const TizenNetworkInfo fetched = CTizenWebApis::GetNetworkInfo();
    lock.lock();
    m_info = fetched;
  }
  const TizenNetworkInfo info = m_info;

  NETWORK::InterfaceInfo iface;
  iface.name = "wasm";

  if (info.available)
  {
    const std::string state = DescribeLink(info);
    if (state != m_loggedState)
    {
      m_loggedState = state;
      CLog::Log(LOGINFO, "Tizen network: {}, IP {}, gateway {}, DNS {} {}", state, info.ipAddress,
                info.gateway, info.dns1, info.dns2);
    }

    iface.running = info.connectionType != TizenNetworkInfo::ConnectionType::DISCONNECTED;
    const auto address = NETWORK::CIpAddress::Parse(info.ipAddress);
    const auto netmask = NETWORK::CIpAddress::Parse(info.netmask);
    if (address)
    {
      // Without a netmask, only the address itself is on the local subnet.
      const uint8_t prefixLength =
          netmask ? static_cast<uint8_t>(std::popcount(netmask->ToIPv4())) : 32;
      iface.addresses.push_back({*address, prefixLength});
    }
    if (const auto gateway = NETWORK::CIpAddress::Parse(info.gateway))
      iface.gateways.push_back(*gateway);
    if (!info.dns1.empty())
      iface.nameServers.push_back(info.dns1);
    if (!info.dns2.empty() && info.dns2 != info.dns1)
      iface.nameServers.push_back(info.dns2);
    m_tvName = info.tvName;
  }
  else
  {
    m_tvName.clear();
    iface.running = EM_ASM_INT({
      return (typeof navigator !== "undefined" && typeof navigator.onLine === "boolean")
               ? (navigator.onLine ? 1 : 0)
               : 1;
    }) != 0;
    iface.addresses.push_back({*NETWORK::CIpAddress::Parse("127.0.0.1"), 8});
    iface.gateways.push_back(*NETWORK::CIpAddress::Parse("127.0.0.1"));
  }

  const std::string mac = info.available ? info.macAddress : deviceMac;
  std::array<unsigned int, 6> bytes{};
  iface.mac.emplace();
  if (std::sscanf(mac.c_str(), "%x:%x:%x:%x:%x:%x", &bytes[0], &bytes[1], &bytes[2], &bytes[3],
                  &bytes[4], &bytes[5]) == 6)
    std::ranges::transform(bytes, iface.mac->begin(),
                           [](unsigned int byte) { return static_cast<uint8_t>(byte); });

  CNetworkInterfaces::InterfaceList interfaces;
  interfaces.push_back(std::move(iface));
  GetInterfaces().SetInterfaces(std::move(interfaces));
}

bool CNetworkWasm::GetHostName(std::string& hostname)
{
  UpdateInterfaces();
  {
    std::unique_lock lock(m_mutex);
    if (!m_tvName.empty())
    {
      hostname = m_tvName;
      return true;
    }
  }

  return CNetworkBase::GetHostName(hostname);
}

bool CNetworkWasm::IcmpPing(unsigned long /*host*/, std::chrono::milliseconds /*timeout*/)
{
  return false;
}

std::vector<std::string> CNetworkWasm::GetNameServers()
{
  UpdateInterfaces();
  const auto interfaces = GetInterfaces().GetAll();
  return interfaces->empty() ? std::vector<std::string>{} : interfaces->front().nameServers;
}
