/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "network/Network.h"
#include "network/NetworkUtils.h"

#include <chrono>
#include <future>
#include <initializer_list>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>

using namespace KODI;

using namespace std::chrono_literals;

class TestNetwork : public testing::Test
{
public:
  TestNetwork() = default;
  ~TestNetwork() = default;

  bool IcmpPing(const std::string& ip) const
  {
    static auto& network = CServiceBroker::GetNetwork();

    return network.IcmpPing(inet_addr(ip.c_str()), GetTimeout());
  }

  std::chrono::milliseconds GetTimeout() const { return m_timeout; }

private:
  std::chrono::milliseconds m_timeout{100ms};
};

TEST_F(TestNetwork, IcmpPing)
{
  EXPECT_TRUE(IcmpPing("127.0.0.1"));
  EXPECT_FALSE(IcmpPing("10.254.254.254"));
}

namespace
{
NETWORK::InterfaceInfo MakeInterface(bool connected,
                                     const std::string& ip,
                                     const std::string& gateway,
                                     uint8_t prefixLength = 24)
{
  NETWORK::InterfaceInfo iface;
  iface.name = "if-" + ip;
  iface.running = connected;
  iface.mac = NETWORK::MacAddress{0x02, 0, 0, 0, 0, static_cast<uint8_t>(ip.size())};
  iface.addresses.push_back({*NETWORK::CIpAddress::Parse(ip), prefixLength});
  if (!gateway.empty())
    iface.gateways.push_back(*NETWORK::CIpAddress::Parse(gateway));
  return iface;
}

CNetworkInterfaces::InterfaceList MakeInterfaces(
    std::initializer_list<std::tuple<bool, std::string, std::string>> specs)
{
  CNetworkInterfaces::InterfaceList list;
  for (const auto& [connected, ip, gateway] : specs)
    list.push_back(MakeInterface(connected, ip, gateway));
  return list;
}
} // namespace

TEST(TestNetworkInterfaces, PrefersConnectedInterfaceWithGateway)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(MakeInterfaces({{false, "192.0.2.1", "192.0.2.254"},
                                           {true, "198.51.100.1", ""},
                                           {true, "203.0.113.1", "203.0.113.254"}}));

  EXPECT_TRUE(interfaces.IsConnected());
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "203.0.113.1");
  EXPECT_EQ(interfaces.GetDefaultGateway(), "203.0.113.254");
  EXPECT_EQ(interfaces.GetMacAddress(), "02:00:00:00:00:0B");
}

TEST(TestNetworkInterfaces, IPv6GatewayDoesNotChooseTheInterface)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(MakeInterfaces(
      {{true, "2001:db8::1", "fe80::ff"}, {true, "198.51.100.1", "198.51.100.254"}}));

  EXPECT_EQ(interfaces.GetCurrentIPv4Address(), "198.51.100.1");
  EXPECT_EQ(interfaces.GetDefaultGateway(), "198.51.100.254");
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "198.51.100.1");
  EXPECT_EQ(interfaces.GetMacAddress(), "02:00:00:00:00:0C");
}

TEST(TestNetworkInterfaces, IPv4GettersSkipIPv6OnlyInterfaces)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(MakeInterfaces({{true, "2001:db8::1", ""}, {true, "198.51.100.1", ""}}));

  EXPECT_EQ(interfaces.GetCurrentIPv4Address(), "198.51.100.1");
  EXPECT_EQ(interfaces.GetNetmask(), "255.255.255.0");
}

TEST(TestNetworkInterfaces, FallsBackToConnectedInterfaceWithoutGateway)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(
      MakeInterfaces({{false, "192.0.2.1", "192.0.2.254"}, {true, "198.51.100.1", ""}}));

  EXPECT_TRUE(interfaces.IsConnected());
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "198.51.100.1");
}

TEST(TestNetworkInterfaces, NothingConnected)
{
  CNetworkInterfaces interfaces;
  EXPECT_FALSE(interfaces.IsAvailable());

  interfaces.SetInterfaces(MakeInterfaces({{false, "192.0.2.1", "192.0.2.254"}}));

  EXPECT_TRUE(interfaces.IsAvailable());
  EXPECT_FALSE(interfaces.IsConnected());
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "");
  char mac[6]{};
  EXPECT_FALSE(interfaces.GetMacAddressRaw(mac));
}

TEST(TestNetworkInterfaces, MatchesSubnetOfAnyConnectedInterface)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(MakeInterfaces({{true, "192.0.2.1", "192.0.2.254"},
                                           {true, "198.51.100.1", ""},
                                           {false, "203.0.113.1", ""}}));

  EXPECT_TRUE(interfaces.HasInterfaceForIP(ntohl(inet_addr("192.0.2.77"))));
  EXPECT_TRUE(interfaces.HasInterfaceForIP(ntohl(inet_addr("198.51.100.77"))));
  EXPECT_FALSE(interfaces.HasInterfaceForIP(ntohl(inet_addr("203.0.113.77"))));
  EXPECT_TRUE(interfaces.HasIPAddress("203.0.113.1"));
  EXPECT_FALSE(interfaces.HasIPAddress("203.0.113.2"));
}

TEST(TestNetworkInterfaces, DefaultInterfaceWins)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(MakeInterfaces({{true, "192.0.2.1", "192.0.2.254"}}));
  interfaces.SetDefaultInterface(MakeInterface(true, "198.51.100.1", ""));

  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "198.51.100.1");

  interfaces.SetDefaultInterface(std::nullopt);

  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "192.0.2.1");
}

TEST(TestNetworkInterfaces, DefaultInterfaceMustBeConnected)
{
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces(MakeInterfaces({{true, "192.0.2.1", "192.0.2.254"}}));
  interfaces.SetDefaultInterface(MakeInterface(false, "198.51.100.1", ""));

  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "192.0.2.1");

  interfaces.SetInterfaces({});
  EXPECT_FALSE(interfaces.IsConnected());
}

TEST(TestNetworkInterfaces, PrefersIPv4ThenGlobalIPv6)
{
  NETWORK::InterfaceInfo iface = MakeInterface(true, "fe80::1", "fe80::ff", 64);
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces({iface});
  EXPECT_FALSE(interfaces.IsConnected());

  iface.addresses.push_back({*NETWORK::CIpAddress::Parse("2001:db8::1"), 64});
  interfaces.SetInterfaces({iface});
  EXPECT_TRUE(interfaces.IsConnected());
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "2001:db8::1");
  EXPECT_EQ(interfaces.GetNetmask(), "");
  EXPECT_EQ(interfaces.GetDefaultGateway(), "");

  iface.addresses.push_back({*NETWORK::CIpAddress::Parse("192.0.2.1"), 24});
  iface.gateways.push_back(*NETWORK::CIpAddress::Parse("192.0.2.254"));
  interfaces.SetInterfaces({iface});
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "192.0.2.1");
  EXPECT_EQ(interfaces.GetNetmask(), "255.255.255.0");
  EXPECT_EQ(interfaces.GetDefaultGateway(), "192.0.2.254");
  EXPECT_TRUE(interfaces.HasIPAddress("2001:db8::1"));
  EXPECT_TRUE(interfaces.HasIPAddress("2001:DB8:0::1"));
}

TEST(TestNetworkInterfaces, IPv4AddressIgnoresIPv6)
{
  NETWORK::InterfaceInfo iface = MakeInterface(true, "2001:db8::1", "", 64);
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces({iface});
  EXPECT_TRUE(interfaces.IsConnected());
  EXPECT_EQ(interfaces.GetCurrentIPv4Address(), "");

  iface.addresses.push_back({*NETWORK::CIpAddress::Parse("169.254.1.1"), 16});
  iface.addresses.push_back({*NETWORK::CIpAddress::Parse("192.0.2.1"), 24});
  interfaces.SetInterfaces({iface});
  EXPECT_EQ(interfaces.GetCurrentIPv4Address(), "192.0.2.1");
  EXPECT_EQ(interfaces.GetNetmask(), "255.255.255.0");
}

TEST(TestNetworkInterfaces, PrefersGlobalIPv6OverLinkLocalIPv4)
{
  NETWORK::InterfaceInfo iface = MakeInterface(true, "169.254.1.1", "");
  CNetworkInterfaces interfaces;
  interfaces.SetInterfaces({iface});
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "169.254.1.1");

  iface.addresses.push_back({*NETWORK::CIpAddress::Parse("2001:db8::1"), 64});
  interfaces.SetInterfaces({iface});
  EXPECT_EQ(interfaces.GetCurrentIPAddress(), "2001:db8::1");
}

namespace
{
void ExpectInterfaceListLocked(std::mutex& mutex)
{
  EXPECT_FALSE(std::async(std::launch::async,
                          [&mutex]
                          {
                            std::unique_lock lock(mutex, std::try_to_lock);
                            return lock.owns_lock();
                          })
                   .get());
}

class CLockCheckingInterface : public CNetworkInterface
{
public:
  explicit CLockCheckingInterface(std::mutex& mutex) : m_mutex(mutex) {}

  bool IsEnabled() const override { return true; }
  bool IsConnected() const override
  {
    ExpectInterfaceListLocked(m_mutex);
    return true;
  }
  std::string GetMacAddress() const override { return {}; }
  void GetMacAddressRaw(char[6]) const override {}
  bool GetHostMacAddress(unsigned long, std::string&) const override { return false; }
  std::string GetCurrentIPAddress() const override
  {
    ExpectInterfaceListLocked(m_mutex);
    return "192.0.2.1";
  }
  std::string GetCurrentNetmask() const override
  {
    ExpectInterfaceListLocked(m_mutex);
    return "255.255.255.0";
  }
  std::string GetCurrentDefaultGateway() const override
  {
    ExpectInterfaceListLocked(m_mutex);
    return {};
  }

private:
  std::mutex& m_mutex;
};

class CLockCheckingNetwork : public CNetworkBase
{
public:
  std::unique_lock<std::mutex> LockInterfaceList() override { return std::unique_lock(m_mutex); }
  std::vector<CNetworkInterface*>& GetInterfaceList() override
  {
    ExpectInterfaceListLocked(m_mutex);
    return m_interfaces;
  }
  bool GetHostName(std::string&) override { return false; }
  bool IcmpPing(unsigned long, std::chrono::milliseconds) override { return false; }
  std::vector<std::string> GetNameServers() override { return {}; }

private:
  std::mutex m_mutex;
  CLockCheckingInterface m_interface{m_mutex};
  std::vector<CNetworkInterface*> m_interfaces{&m_interface};
};
} // namespace

TEST_F(TestNetwork, InterfaceListRemainsLockedDuringReads)
{
  CLockCheckingNetwork network;
  EXPECT_TRUE(network.IsAvailable());
  EXPECT_TRUE(network.IsLocalHost("192.0.2.1"));
  EXPECT_TRUE(network.HasInterfaceForIP(0xc0000202));
  EXPECT_NE(network.GetFirstConnectedInterface(), nullptr);
}

TEST(TestNetworkUtils, GetIpStr)
{
  sockaddr_in ipv4{};
  ipv4.sin_family = AF_INET;
  ASSERT_EQ(inet_pton(AF_INET, "192.0.2.1", &ipv4.sin_addr), 1);
  EXPECT_EQ(NETWORK::GetIpStr(reinterpret_cast<const sockaddr*>(&ipv4)), "192.0.2.1");

  sockaddr_in6 ipv6{};
  ipv6.sin6_family = AF_INET6;
  ASSERT_EQ(inet_pton(AF_INET6, "2001:db8::1", &ipv6.sin6_addr), 1);
  EXPECT_EQ(NETWORK::GetIpStr(reinterpret_cast<const sockaddr*>(&ipv6)), "2001:db8::1");

  sockaddr unknown{};
  unknown.sa_family = AF_UNSPEC;
  EXPECT_EQ(NETWORK::GetIpStr(&unknown), "");
  EXPECT_EQ(NETWORK::GetIpStr(nullptr), "");
}

TEST(TestNetworkUtils, GetMaskByPrefixLength)
{
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(0), "0.0.0.0");
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(1), "128.0.0.0");
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(8), "255.0.0.0");
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(23), "255.255.254.0");
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(24), "255.255.255.0");
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(32), "255.255.255.255");
  EXPECT_EQ(NETWORK::GetMaskByPrefixLength(33), "");
}

namespace
{
class CLocalInterface : public CNetworkInterface
{
public:
  bool IsEnabled() const override { return true; }
  bool IsConnected() const override { return true; }
  std::string GetMacAddress() const override { return {}; }
  void GetMacAddressRaw(char[6]) const override {}
  bool GetHostMacAddress(unsigned long, std::string&) const override { return false; }
  std::string GetCurrentIPAddress() const override { return "192.0.2.1"; }
  std::string GetCurrentNetmask() const override { return "255.255.255.0"; }
  std::string GetCurrentDefaultGateway() const override { return "192.0.2.254"; }
};

class CLocalNetwork : public CNetworkBase
{
public:
  std::vector<CNetworkInterface*>& GetInterfaceList() override { return m_interfaces; }
  bool GetHostName(std::string& hostname) override
  {
    hostname = "kodi-box";
    return true;
  }
  bool IcmpPing(unsigned long, std::chrono::milliseconds) override { return false; }
  std::vector<std::string> GetNameServers() override { return {}; }

private:
  CLocalInterface m_interface;
  std::vector<CNetworkInterface*> m_interfaces{&m_interface};
};
} // namespace

TEST(TestNetworkBase, IsLocalHost)
{
  CLocalNetwork network;
  EXPECT_FALSE(network.IsLocalHost(""));
  EXPECT_TRUE(network.IsLocalHost("127.0.0.1"));
  EXPECT_TRUE(network.IsLocalHost("127.1.2.3"));
  EXPECT_TRUE(network.IsLocalHost("::1"));
  EXPECT_TRUE(network.IsLocalHost("::1%lo"));
  EXPECT_TRUE(network.IsLocalHost("LocalHost"));
  EXPECT_TRUE(network.IsLocalHost("Kodi-Box"));
  EXPECT_TRUE(network.IsLocalHost("192.0.2.1"));
  EXPECT_FALSE(network.IsLocalHost("192.0.2.2"));
  EXPECT_FALSE(network.IsLocalHost("%lo"));
  EXPECT_FALSE(network.IsLocalHost("Kodi-Box%lo"));
  EXPECT_FALSE(network.IsLocalHost("example.com"));
}

namespace
{
class CFixedInterface : public CNetworkInterface
{
public:
  bool IsEnabled() const override { return true; }
  bool IsConnected() const override { return true; }
  std::string GetMacAddress() const override { return "00:11:22:33:44:55"; }
  void GetMacAddressRaw(char rawMac[6]) const override
  {
    for (int i = 0; i < 6; ++i)
      rawMac[i] = static_cast<char>(0x11 * i);
  }
  bool GetHostMacAddress(unsigned long host, std::string& mac) const override
  {
    if (host != 0x0100000a)
      return false;
    mac = "66:77:88:99:aa:bb";
    return true;
  }
  std::string GetCurrentIPAddress() const override { return "192.0.2.1"; }
  std::string GetCurrentNetmask() const override { return "255.255.255.0"; }
  std::string GetCurrentDefaultGateway() const override { return "192.0.2.254"; }
};

class CFixedNetwork : public CNetworkBase
{
public:
  explicit CFixedNetwork(bool withInterface)
  {
    if (withInterface)
      m_interfaces.push_back(&m_interface);
  }

  std::vector<CNetworkInterface*>& GetInterfaceList() override { return m_interfaces; }
  bool GetHostName(std::string&) override { return false; }
  bool IcmpPing(unsigned long, std::chrono::milliseconds) override { return false; }
  std::vector<std::string> GetNameServers() override { return {}; }

private:
  CFixedInterface m_interface;
  std::vector<CNetworkInterface*> m_interfaces;
};
} // namespace

TEST_F(TestNetwork, GettersOfConnectedInterface)
{
  CFixedNetwork network(true);
  EXPECT_TRUE(network.IsConnected());
  EXPECT_EQ(network.GetCurrentIPv4Address(), "192.0.2.1");
  EXPECT_EQ(network.GetNetmask(), "255.255.255.0");
  EXPECT_EQ(network.GetDefaultGateway(), "192.0.2.254");
  EXPECT_EQ(network.GetMacAddress(), "00:11:22:33:44:55");

  char mac[6]{};
  EXPECT_TRUE(network.GetMacAddressRaw(mac));
  EXPECT_EQ(mac[1], 0x11);
  EXPECT_EQ(mac[5], 0x55);

  std::string hostMac;
  EXPECT_TRUE(network.GetHostMacAddress(0x0100000a, hostMac));
  EXPECT_EQ(hostMac, "66:77:88:99:AA:BB");
  EXPECT_FALSE(network.GetHostMacAddress(1, hostMac));
}

TEST_F(TestNetwork, GettersWithoutInterface)
{
  CFixedNetwork network(false);
  EXPECT_FALSE(network.IsConnected());
  EXPECT_TRUE(network.GetCurrentIPv4Address().empty());
  EXPECT_TRUE(network.GetNetmask().empty());
  EXPECT_TRUE(network.GetDefaultGateway().empty());
  EXPECT_TRUE(network.GetMacAddress().empty());

  char mac[6]{};
  EXPECT_FALSE(network.GetMacAddressRaw(mac));

  std::string hostMac;
  EXPECT_FALSE(network.GetHostMacAddress(0x0100000a, hostMac));
}
