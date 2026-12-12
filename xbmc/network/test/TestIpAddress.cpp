/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "network/IpAddress.h"

#include <array>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>

using namespace KODI;

TEST(TestIpAddress, ParseAndFormat)
{
  EXPECT_EQ(NETWORK::CIpAddress::Parse("192.0.2.1")->ToString(), "192.0.2.1");
  EXPECT_EQ(NETWORK::CIpAddress::Parse("2001:DB8:0:0::1")->ToString(), "2001:db8::1");
  EXPECT_FALSE(NETWORK::CIpAddress::Parse("example.com"));
  EXPECT_FALSE(NETWORK::CIpAddress::Parse(""));

  const auto ipv4 = NETWORK::CIpAddress::FromIPv4(inet_addr("192.0.2.1"));
  EXPECT_EQ(ipv4.ToString(), "192.0.2.1");
  EXPECT_EQ(ipv4.ToIPv4(), inet_addr("192.0.2.1"));
  EXPECT_EQ(ipv4, *NETWORK::CIpAddress::Parse("192.0.2.1"));

  for (const char* text : {"192.0.2.1", "2001:db8::1"})
  {
    sockaddr_storage storage;
    NETWORK::CIpAddress::Parse(text)->ToSockaddr(storage);
    EXPECT_EQ(NETWORK::CIpAddress::FromSockaddr(reinterpret_cast<const sockaddr*>(&storage)),
              NETWORK::CIpAddress::Parse(text));
  }
}

TEST(TestIpAddress, FromBytes)
{
  constexpr std::array<uint8_t, 4> ipv4{192, 0, 2, 1};
  EXPECT_EQ(NETWORK::CIpAddress::FromBytes(ipv4), NETWORK::CIpAddress::Parse("192.0.2.1"));

  constexpr std::array<uint8_t, 16> ipv6{0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0,
                                         0,    0,    0,    0,    0, 0, 0, 1};
  EXPECT_EQ(NETWORK::CIpAddress::FromBytes(ipv6), NETWORK::CIpAddress::Parse("2001:db8::1"));

  EXPECT_FALSE(NETWORK::CIpAddress::FromBytes(std::span(ipv4).first(3)));
}

TEST(TestIpAddress, Classify)
{
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("127.0.0.1")->IsLoopback());
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("::1")->IsLoopback());
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("169.254.1.1")->IsLinkLocal());
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("fe80::1")->IsLinkLocal());
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("febf::1")->IsLinkLocal());
  EXPECT_FALSE(NETWORK::CIpAddress::Parse("fec0::1")->IsLinkLocal());
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("0.0.0.0")->IsAny());
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("::")->IsAny());
}

TEST(TestIpAddress, InSubnet)
{
  const auto network4 = *NETWORK::CIpAddress::Parse("192.0.2.0");
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("192.0.2.77")->InSubnet(network4, 24));
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("192.0.3.77")->InSubnet(network4, 23));
  EXPECT_FALSE(NETWORK::CIpAddress::Parse("192.0.3.77")->InSubnet(network4, 24));
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("203.0.113.1")->InSubnet(network4, 0));
  EXPECT_FALSE(NETWORK::CIpAddress::Parse("192.0.2.1")->InSubnet(network4, 33));

  const auto network6 = *NETWORK::CIpAddress::Parse("2001:db8:1::");
  EXPECT_TRUE(NETWORK::CIpAddress::Parse("2001:db8:1::5")->InSubnet(network6, 64));
  EXPECT_FALSE(NETWORK::CIpAddress::Parse("2001:db8:2::5")->InSubnet(network6, 64));
  EXPECT_FALSE(NETWORK::CIpAddress::Parse("192.0.2.1")->InSubnet(network6, 0));
}
