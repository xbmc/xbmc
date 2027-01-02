/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/posix/network/KernelNetwork.h"

namespace KODI::PLATFORM::POSIX
{
//! Reads and watches the routing table of the BSD kernels (FreeBSD, macOS, iOS) over a routing
//! socket and sysctl.
class CKernelNetworkBsd : public CKernelNetwork
{
public:
  std::optional<NETWORK::MacAddress> LookupNeighbour(
      const NETWORK::CIpAddress& host) const override;

protected:
  UTILS::POSIX::CFileHandle OpenWatchSocket() const override;
  bool IsChange(std::span<const char> message) const override;
  std::optional<NETWORK::CIpAddress> ReadAddress(const sockaddr* address) const override;
  uint8_t GetPrefixLength(const sockaddr* netmask,
                          NETWORK::CIpAddress::Family family) const override;
  std::optional<NETWORK::MacAddress> ReadMacAddress(const sockaddr* address) const override;
  std::optional<std::vector<std::pair<unsigned int, NETWORK::CIpAddress>>> GetDefaultGateways()
      const override;
};
} // namespace KODI::PLATFORM::POSIX
