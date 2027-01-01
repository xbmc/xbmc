/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include "platform/wasm/TizenWebApis.h"

#include <chrono>
#include <mutex>
#include <string>
#include <vector>

/*!
 * \brief The network of the wasm build, which has a single interface.
 *
 * On a Samsung TV the addresses come from the Tizen Network API. Plain browsers
 * expose nothing beyond navigator.onLine, so loopback placeholders are reported
 * there; they keep CNetworkBase::HasInterfaceForIP() usable for local queries.
 */
class CNetworkWasm : public CNetworkBase
{
public:
  CNetworkWasm();
  ~CNetworkWasm() override;

  bool GetHostName(std::string& hostname) override;
  bool IcmpPing(unsigned long host,
                std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) override;
  std::vector<std::string> GetNameServers() override;

protected:
  void UpdateInterfaces() override;

private:
  std::mutex m_mutex;
  std::chrono::steady_clock::time_point m_refreshed;
  KODI::PLATFORM::WASM::TizenNetworkInfo m_info;
  std::string m_loggedState;
  std::string m_tvName;
};
