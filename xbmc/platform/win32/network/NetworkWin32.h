/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"
#include "threads/CriticalSection.h"
#include "utils/stopwatch.h"

#include <string>
#include <vector>

#include <ws2ipdef.h> /* Microsoft can't write standalone headers */
#include <Iphlpapi.h> /* Microsoft can't write standalone headers */

class CNetworkWin32 : public CNetworkBase
{
public:
  CNetworkWin32();
  ~CNetworkWin32(void) override;

  // Ping remote host
  bool IcmpPing(unsigned long host,
                const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) override;
  bool IcmpPing(const struct sockaddr& host,
                const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000));

  // Get/set the nameserver(s)
  std::vector<std::string> GetNameServers(void) override;

protected:
  void UpdateInterfaces() override;
  std::optional<KODI::NETWORK::MacAddress> LookupHostMacAddress(
      const KODI::NETWORK::CIpAddress& host) override;

private:
  int GetSocket() { return m_sock; }
  void queryInterfaceList();

  template<typename Row>
  static void CALLBACK OnChange(PVOID context, Row* row, MIB_NOTIFICATION_TYPE type);

  int m_sock;
  CStopWatch m_netrefreshTimer;
  CCriticalSection m_critSection;
  HANDLE m_interfaceChange{nullptr};
  HANDLE m_addressChange{nullptr};
  HANDLE m_routeChange{nullptr};
  bool m_watching{false};
};
