/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "IpAddress.h"

#include <algorithm>
#include <bit>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

using namespace KODI::NETWORK;

CIpAddress::CIpAddress(Family family, std::span<const uint8_t> bytes) : m_family(family)
{
  std::ranges::copy(bytes, m_bytes.begin());
}

std::optional<CIpAddress> CIpAddress::Parse(std::string_view text)
{
  const std::string address(text);

  std::array<uint8_t, 16> bytes{};
  if (inet_pton(AF_INET, address.c_str(), bytes.data()) == 1)
    return CIpAddress(Family::IPV4, std::span(bytes).first(4));
  if (inet_pton(AF_INET6, address.c_str(), bytes.data()) == 1)
    return CIpAddress(Family::IPV6, bytes);

  return {};
}

std::optional<CIpAddress> CIpAddress::FromSockaddr(const sockaddr* address)
{
  if (!address)
    return {};

  switch (address->sa_family)
  {
    case AF_INET:
    {
      const auto& in = reinterpret_cast<const sockaddr_in*>(address)->sin_addr;
      return CIpAddress(Family::IPV4, std::span(reinterpret_cast<const uint8_t*>(&in), 4));
    }
    case AF_INET6:
    {
      const auto& in6 = reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr;
      return CIpAddress(Family::IPV6, std::span(reinterpret_cast<const uint8_t*>(&in6), 16));
    }
    default:
      return {};
  }
}

std::optional<CIpAddress> CIpAddress::FromBytes(std::span<const uint8_t> bytes)
{
  if (bytes.size() == 4)
    return CIpAddress(Family::IPV4, bytes);
  if (bytes.size() == 16)
    return CIpAddress(Family::IPV6, bytes);
  return {};
}

CIpAddress CIpAddress::FromIPv4(uint32_t address)
{
  return CIpAddress(Family::IPV4, std::bit_cast<std::array<uint8_t, 4>>(address));
}

std::span<const uint8_t> CIpAddress::Bytes() const
{
  return std::span(m_bytes).first(IsIPv4() ? 4 : 16);
}

bool CIpAddress::IsAny() const
{
  return std::ranges::all_of(Bytes(), [](uint8_t byte) { return byte == 0; });
}

bool CIpAddress::IsLoopback() const
{
  if (IsIPv4())
    return m_bytes[0] == 127;

  static constexpr std::array<uint8_t, 16> loopback{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
  return m_bytes == loopback;
}

bool CIpAddress::IsLinkLocal() const
{
  if (IsIPv4())
    return m_bytes[0] == 169 && m_bytes[1] == 254;

  // fe80::/10
  return m_bytes[0] == 0xfe && (m_bytes[1] & 0xc0) == 0x80;
}

bool CIpAddress::InSubnet(const CIpAddress& network, unsigned int prefixLength) const
{
  if (m_family != network.m_family || prefixLength > Bytes().size() * 8)
    return false;

  const unsigned int fullBytes = prefixLength / 8;
  if (!std::equal(m_bytes.begin(), m_bytes.begin() + fullBytes, network.m_bytes.begin()))
    return false;

  const unsigned int remainingBits = prefixLength % 8;
  if (remainingBits == 0)
    return true;

  const uint8_t mask = static_cast<uint8_t>(0xff << (8 - remainingBits));
  return (m_bytes[fullBytes] & mask) == (network.m_bytes[fullBytes] & mask);
}

uint32_t CIpAddress::ToIPv4() const
{
  if (!IsIPv4())
    return 0;

  std::array<uint8_t, 4> address;
  std::ranges::copy(Bytes(), address.begin());
  return std::bit_cast<uint32_t>(address);
}

std::string CIpAddress::ToString() const
{
  std::array<char, INET6_ADDRSTRLEN> text{};
  if (!inet_ntop(IsIPv4() ? AF_INET : AF_INET6, m_bytes.data(), text.data(), text.size()))
    return {};
  return text.data();
}

size_t CIpAddress::ToSockaddr(sockaddr_storage& storage) const
{
  storage = {};
  if (IsIPv4())
  {
    auto& in = reinterpret_cast<sockaddr_in&>(storage);
    in.sin_family = AF_INET;
    std::ranges::copy(Bytes(), reinterpret_cast<uint8_t*>(&in.sin_addr));
    return sizeof(sockaddr_in);
  }

  auto& in6 = reinterpret_cast<sockaddr_in6&>(storage);
  in6.sin6_family = AF_INET6;
  std::ranges::copy(Bytes(), reinterpret_cast<uint8_t*>(&in6.sin6_addr));
  return sizeof(sockaddr_in6);
}
