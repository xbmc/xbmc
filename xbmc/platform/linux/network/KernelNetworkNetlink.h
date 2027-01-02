/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/posix/network/KernelNetwork.h"

namespace KODI::PLATFORM::LINUX
{
//! Reads and watches the routing table over netlink.
class CKernelNetworkNetlink : public POSIX::CKernelNetwork
{
public:
  std::optional<NETWORK::MacAddress> LookupNeighbour(
      const NETWORK::CIpAddress& host) const override;

protected:
  UTILS::POSIX::CFileHandle OpenWatchSocket() const override;
  std::optional<NETWORK::MacAddress> ReadMacAddress(const sockaddr* address) const override;
  std::optional<std::vector<std::pair<unsigned int, NETWORK::CIpAddress>>> GetDefaultGateways()
      const override;
};
} // namespace KODI::PLATFORM::LINUX
