/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

struct sockaddr;
struct sockaddr_storage;

namespace KODI::NETWORK
{
using MacAddress = std::array<uint8_t, 6>;

//! An IPv4 or IPv6 address.
class CIpAddress
{
public:
  enum class Family
  {
    IPV4,
    IPV6,
  };

  //! Parses dotted IPv4 or textual IPv6 notation.
  static std::optional<CIpAddress> Parse(std::string_view text);

  //! Reads a sockaddr_in or sockaddr_in6.
  static std::optional<CIpAddress> FromSockaddr(const sockaddr* address);

  //! \param bytes 4 bytes for IPv4 or 16 for IPv6, in network byte order
  static std::optional<CIpAddress> FromBytes(std::span<const uint8_t> bytes);

  //! \param address IPv4 address in network byte order
  static CIpAddress FromIPv4(uint32_t address);

  Family GetFamily() const { return m_family; }
  bool IsIPv4() const { return m_family == Family::IPV4; }

  bool IsAny() const;
  bool IsLoopback() const;
  bool IsLinkLocal() const;

  //! Whether the first prefixLength bits match those of network, which has the same family.
  bool InSubnet(const CIpAddress& network, unsigned int prefixLength) const;

  //! \return the IPv4 address in network byte order, or 0 for IPv6
  uint32_t ToIPv4() const;

  std::string ToString() const;

  //! Writes a sockaddr_in or sockaddr_in6 with port 0.
  //! \return the size of what was written
  size_t ToSockaddr(sockaddr_storage& storage) const;

  bool operator==(const CIpAddress& other) const = default;

private:
  CIpAddress(Family family, std::span<const uint8_t> bytes);

  std::span<const uint8_t> Bytes() const;

  Family m_family{Family::IPV4};
  //! In network byte order; IPv4 uses the first 4 bytes.
  std::array<uint8_t, 16> m_bytes{};
};

struct InterfaceAddress
{
  CIpAddress address;
  uint8_t prefixLength{0};

  bool operator==(const InterfaceAddress& other) const = default;
};

} // namespace KODI::NETWORK
