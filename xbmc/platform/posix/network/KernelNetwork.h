/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

struct sockaddr;

namespace KODI::PLATFORM::POSIX
{
/*!
 * \brief The interfaces and routes the kernel reports.
 *
 * Reading the routing table and the address layouts that differ between kernels are left to a
 * derived class for each kernel interface.
 */
class CKernelNetwork
{
public:
  virtual ~CKernelNetwork() = default;

  //! All interfaces, with their gateways, or nothing if getifaddrs fails.
  std::optional<std::vector<NETWORK::InterfaceInfo>> QueryInterfaces() const;

  //! The MAC address of an IPv4 host on a local link, from the kernel's neighbour table.
  virtual std::optional<NETWORK::MacAddress> LookupNeighbour(
      const NETWORK::CIpAddress& host) const = 0;

protected:
  virtual std::optional<NETWORK::CIpAddress> ReadAddress(const sockaddr* address) const;
  virtual uint8_t GetPrefixLength(const sockaddr* netmask,
                                  NETWORK::CIpAddress::Family family) const;
  virtual std::optional<NETWORK::MacAddress> ReadMacAddress(const sockaddr* address) const = 0;

  //! The default gateways of both families, with the index of their interface.
  virtual std::vector<std::pair<unsigned int, NETWORK::CIpAddress>> GetDefaultGateways() const = 0;

  //! The address bytes of a netmask of the family.
  static std::span<const uint8_t> GetNetmaskBytes(const sockaddr* netmask,
                                                  NETWORK::CIpAddress::Family family);
  static uint8_t CountBits(std::span<const uint8_t> bytes);
};
} // namespace KODI::PLATFORM::POSIX
