/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/posix/filesystem/SMBWSDiscoveryUtils.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace WSDiscovery;

TEST(TestSMBWSDiscoveryUtils, SelectXAddrSingleUrl)
{
  EXPECT_EQ("http://192.0.2.21:5357/d70f62b4-fd3a-0e13-9407-40cbd549fd52",
            SelectXAddr("http://192.0.2.21:5357/d70f62b4-fd3a-0e13-9407-40cbd549fd52"));
}

TEST(TestSMBWSDiscoveryUtils, SelectXAddrPrefersIPv4)
{
  // As sent by a printer: one URL per address
  EXPECT_EQ("http://192.0.2.20:3911/",
            SelectXAddr("http://192.0.2.20:3911/ http://[2001:db8::20]:3911/ "
                        "http://[fe80::20]:3911/"));
  EXPECT_EQ("http://192.0.2.20:3911/",
            SelectXAddr("http://[2001:db8::20]:3911/ http://192.0.2.20:3911/"));
  EXPECT_EQ("http://192.0.2.20/", SelectXAddr("http://printer.local/ http://192.0.2.20/"));
}

TEST(TestSMBWSDiscoveryUtils, SelectXAddrFallsBackToFirstUrl)
{
  EXPECT_EQ("http://[2001:db8::20]:3911/",
            SelectXAddr("http://[2001:db8::20]:3911/ http://[fe80::20]:3911/"));
  EXPECT_EQ("http://server.local:5357/", SelectXAddr("http://server.local:5357/"));
}

TEST(TestSMBWSDiscoveryUtils, SelectXAddrIgnoresSurroundingWhitespace)
{
  EXPECT_EQ("http://192.0.2.21:5357/", SelectXAddr("\n  http://192.0.2.21:5357/\t\r\n"));
  EXPECT_EQ("http://192.0.2.21:5357/",
            SelectXAddr("http://[2001:db8::21]:5357/\n\thttp://192.0.2.21:5357/"));
}

TEST(TestSMBWSDiscoveryUtils, SelectXAddrEmpty)
{
  EXPECT_EQ("", SelectXAddr(""));
  EXPECT_EQ("", SelectXAddr(" \t\r\n"));
}

TEST(TestSMBWSDiscoveryUtils, GetXAddrHost)
{
  EXPECT_EQ("192.0.2.20", GetXAddrHost("http://192.0.2.20:3911/"));
  EXPECT_EQ("192.0.2.21", GetXAddrHost("http://192.0.2.21/d70f62b4"));
  EXPECT_EQ("192.0.2.21", GetXAddrHost("http://192.0.2.21"));
  EXPECT_EQ("server.local", GetXAddrHost("https://server.local:5358/uuid"));
  EXPECT_EQ("", GetXAddrHost("http://[2001:db8::20]:3911/"));
  EXPECT_EQ("", GetXAddrHost("192.0.2.20:3911"));
  EXPECT_EQ("", GetXAddrHost(""));
}

TEST(TestSMBWSDiscoveryUtils, IsComputerFromTypes)
{
  EXPECT_TRUE(IsComputer("wsdp:Device pub:Computer", ""));
  EXPECT_TRUE(IsComputer("pub:Computer wsdp:Device", ""));
  // The namespace prefix is chosen by the sender
  EXPECT_TRUE(IsComputer("d:Device c:Computer", ""));
  EXPECT_TRUE(IsComputer("Computer", ""));
  EXPECT_TRUE(IsComputer("\twsdp:Device\n pub:Computer ", ""));
}

TEST(TestSMBWSDiscoveryUtils, IsComputerRejectsOtherDevices)
{
  EXPECT_FALSE(IsComputer("wsdp:Device wprt:PrintDeviceType wscn:ScanDeviceType", ""));
  EXPECT_FALSE(IsComputer("wsdp:Device", ""));
  EXPECT_FALSE(IsComputer("wsdp:Device pub:ComputerSystem", ""));
  EXPECT_FALSE(IsComputer("", ""));
}

TEST(TestSMBWSDiscoveryUtils, IsComputerFromMetadata)
{
  // Types are optional in ResolveMatches, the metadata names the computer
  EXPECT_TRUE(IsComputer("", "SERVER/Workgroup:WORKGROUP"));
  EXPECT_TRUE(IsComputer("wsdp:Device", "SERVER/Domain:example.com"));
}

TEST(TestSMBWSDiscoveryUtils, FindComputer)
{
  // As in wsdd's metadata response
  EXPECT_EQ("SERVER/Workgroup:WORKGROUP",
            FindComputer("<wsdp:Relationship Type=\"http://schemas.xmlsoap.org/ws/2006/02/devprof/"
                         "host\"><wsdp:Host><wsa:EndpointReference><wsa:Address>urn:uuid:2"
                         "</wsa:Address></wsa:EndpointReference><wsdp:Types>pub:Computer"
                         "</wsdp:Types><wsdp:ServiceId>urn:uuid:2</wsdp:ServiceId>"
                         "<pub:Computer>SERVER/Workgroup:WORKGROUP</pub:Computer></wsdp:Host>"
                         "</wsdp:Relationship>"));
  // The namespace prefix is chosen by the sender
  EXPECT_EQ("SERVER/Domain:example.com",
            FindComputer("<c:Computer>SERVER/Domain:example.com</c:Computer>"));
  EXPECT_EQ("SERVER/Workgroup:WORKGROUP",
            FindComputer("<pub:Computer xmlns:pub=\"http://schemas.microsoft.com/windows/pub/"
                         "2005/07\">SERVER/Workgroup:WORKGROUP</pub:Computer>"));
  EXPECT_EQ("SERVER", FindComputer("<Computer>SERVER</Computer>"));
  EXPECT_EQ("SERVER", FindComputer("<pub:Computer note='>'>SERVER</pub:Computer >"));
  EXPECT_EQ("SERVER", FindComputer("<pub:Computer/><pub:Computer>SERVER</pub:Computer>"));
}

TEST(TestSMBWSDiscoveryUtils, FindComputerSkipsCommentsAndCData)
{
  EXPECT_EQ("SERVER", FindComputer("<!-- user's host --><pub:Computer>SERVER</pub:Computer>"));
  EXPECT_EQ("SERVER", FindComputer("<!-- <pub:Computer>OLD</pub:Computer> -->"
                                   "<pub:Computer>SERVER</pub:Computer>"));
  EXPECT_EQ("SERVER", FindComputer("<x><![CDATA[ it's <pub:Computer>OLD</pub:Computer>]]></x>"
                                   "<pub:Computer>SERVER</pub:Computer>"));
  EXPECT_EQ("SERVER", FindComputer("<?note it's > 1?><pub:Computer>SERVER</pub:Computer>"));
  EXPECT_EQ("", FindComputer("<!-- <pub:Computer>OLD</pub:Computer>"));
}

TEST(TestSMBWSDiscoveryUtils, FindComputerLargeValue)
{
  // The metadata comes from any host on the network, so its size has no limit
  const std::string name(1024 * 1024, 'A');
  EXPECT_EQ(name, FindComputer("<pub:Computer>" + name + "</pub:Computer>"));
  EXPECT_EQ("", FindComputer("<pub:Computer>" + name));
}

TEST(TestSMBWSDiscoveryUtils, FindComputerWithoutComputerElement)
{
  EXPECT_EQ("", FindComputer("<wsdp:FriendlyName>Printer</wsdp:FriendlyName>"));
  // A type name is not the element
  EXPECT_EQ("", FindComputer("<wsd:Types>wsdp:Device pub:Computer</wsd:Types>"));
  EXPECT_EQ("", FindComputer("<pub:ComputerName>SERVER</pub:ComputerName>"));
  EXPECT_EQ("", FindComputer("<pub:MyComputer>SERVER</pub:MyComputer>"));
  EXPECT_EQ("", FindComputer("<pub:Computer/>SERVER</pub:Computer>"));
  EXPECT_EQ("", FindComputer("<a:Computer>SERVER</b:Computer>"));
  EXPECT_EQ("", FindComputer("<pub:Computer><x>SERVER</x></pub:Computer>"));
  EXPECT_EQ("", FindComputer("<pub:Computer note=\"SERVER>"));
  EXPECT_EQ("", FindComputer(""));
}

TEST(TestSMBWSDiscoveryUtils, NeedsResolveOnlyBeforeResolveMatches)
{
  EXPECT_TRUE(NeedsResolve(WSD_ACT_HELLO));
  EXPECT_TRUE(NeedsResolve(WSD_ACT_PROBEMATCH));
  // Some devices answer every Resolve without XAddrs, so their answer isn't resolved again
  EXPECT_FALSE(NeedsResolve(WSD_ACT_RESOLVEMATCHES));
  EXPECT_FALSE(NeedsResolve(WSD_ACT_BYE));
}

namespace
{
wsd_req_info Device(std::string types, std::string address, std::string host)
{
  wsd_req_info device;
  device.types = std::move(types);
  device.address = std::move(address);
  device.xaddrs = "http://" + host + ":5357/" + device.address;
  device.xaddrs_host = std::move(host);
  return device;
}

// Default: the metadata request fails
struct GetComputer
{
  std::optional<std::string> computer;
  int calls = 0;

  std::optional<std::string> operator()(const wsd_req_info&)
  {
    ++calls;
    return computer;
  }
};
} // unnamed namespace

TEST(TestSMBWSDiscoveryUtils, ServerHostsListComputersOnly)
{
  std::vector<wsd_req_info> devices;
  GetComputer named{"SERVER/Workgroup:WORKGROUP"};
  GetComputer failed;

  // A printer whose metadata has no computer name
  AddDevice(devices, Device("wsdp:Device wprt:PrintDeviceType", "urn:uuid:1", "192.0.2.20"),
            std::ref(failed));
  AddDevice(devices, Device("wsdp:Device pub:Computer", "urn:uuid:2", "192.0.2.21"),
            std::ref(named));
  // A computer whose metadata request failed is listed by IP
  AddDevice(devices, Device("wsdp:Device pub:Computer", "urn:uuid:3", "192.0.2.22"),
            std::ref(failed));
  // A computer with no IPv4 address can't be listed
  AddDevice(devices, Device("wsdp:Device pub:Computer", "urn:uuid:4", ""), std::ref(failed));

  EXPECT_EQ((std::vector<std::string>{"SERVER", "192.0.2.22"}), GetServerHosts(devices));
}

TEST(TestSMBWSDiscoveryUtils, AddDeviceFetchesComputerOnce)
{
  std::vector<wsd_req_info> devices;
  GetComputer named{"SERVER/Workgroup:WORKGROUP"};
  const wsd_req_info device = Device("wsdp:Device pub:Computer", "urn:uuid:2", "192.0.2.21");

  EXPECT_EQ(DeviceUpdate::ADDED, AddDevice(devices, device, std::ref(named)));
  EXPECT_EQ(DeviceUpdate::NONE, AddDevice(devices, device, std::ref(named)));
  EXPECT_EQ(1, named.calls);
  EXPECT_EQ(1U, devices.size());
  EXPECT_EQ("SERVER/Workgroup:WORKGROUP", devices.front().computer);
}

TEST(TestSMBWSDiscoveryUtils, AddDeviceListsUnknownDeviceByAddress)
{
  // A Hello with Types but no XAddrs only triggers a Resolve. Its ResolveMatches has no Types,
  // and the metadata request fails, so nothing shows this isn't a computer.
  std::vector<wsd_req_info> devices;
  GetComputer failed;
  EXPECT_EQ(DeviceUpdate::ADDED,
            AddDevice(devices, Device("", "urn:uuid:2", "192.0.2.21"), std::ref(failed)));
  EXPECT_EQ((std::vector<std::string>{"192.0.2.21"}), GetServerHosts(devices));
  EXPECT_EQ(DeviceUpdate::NONE,
            AddDevice(devices, Device("", "urn:uuid:2", "192.0.2.21"), std::ref(failed)));

  // Metadata without a Computer element does show it
  GetComputer none{""};
  AddDevice(devices, Device("", "urn:uuid:3", "192.0.2.22"), std::ref(none));
  EXPECT_EQ((std::vector<std::string>{"192.0.2.21"}), GetServerHosts(devices));
}

TEST(TestSMBWSDiscoveryUtils, AddDeviceListsComputerFromLaterTypes)
{
  std::vector<wsd_req_info> devices;
  GetComputer none{""};

  // A ResolveMatches without Types, and metadata without a Computer element
  EXPECT_EQ(DeviceUpdate::ADDED,
            AddDevice(devices, Device("", "urn:uuid:2", "192.0.2.21"), std::ref(none)));
  EXPECT_TRUE(GetServerHosts(devices).empty());

  // A later Hello for the same endpoint has them
  EXPECT_EQ(DeviceUpdate::UPDATED,
            AddDevice(devices, Device("wsdp:Device pub:Computer", "urn:uuid:2", "192.0.2.21"),
                      std::ref(none)));
  EXPECT_EQ(1, none.calls);
  EXPECT_EQ((std::vector<std::string>{"192.0.2.21"}), GetServerHosts(devices));
}

TEST(TestSMBWSDiscoveryUtils, AddDeviceHidesUnknownDeviceFromLaterTypes)
{
  std::vector<wsd_req_info> devices;
  GetComputer failed;
  AddDevice(devices, Device("", "urn:uuid:1", "192.0.2.20"), std::ref(failed));

  EXPECT_EQ(DeviceUpdate::UPDATED,
            AddDevice(devices,
                      Device("wsdp:Device wprt:PrintDeviceType", "urn:uuid:1", "192.0.2.20"),
                      std::ref(failed)));
  EXPECT_TRUE(GetServerHosts(devices).empty());
}

TEST(TestSMBWSDiscoveryUtils, AddDeviceKeepsOtherDevicesHidden)
{
  std::vector<wsd_req_info> devices;
  GetComputer failed;
  const wsd_req_info printer =
      Device("wsdp:Device wprt:PrintDeviceType", "urn:uuid:1", "192.0.2.20");

  EXPECT_EQ(DeviceUpdate::ADDED, AddDevice(devices, printer, std::ref(failed)));
  EXPECT_EQ(DeviceUpdate::NONE, AddDevice(devices, printer, std::ref(failed)));
  EXPECT_EQ(DeviceUpdate::NONE,
            AddDevice(devices, Device("", "urn:uuid:1", "192.0.2.20"), std::ref(failed)));
  EXPECT_TRUE(GetServerHosts(devices).empty());
}

TEST(TestSMBWSDiscoveryUtils, RemoveDeviceByAddress)
{
  std::vector<wsd_req_info> devices;
  GetComputer named{"SERVER/Workgroup:WORKGROUP"};
  AddDevice(devices, Device("wsdp:Device pub:Computer", "urn:uuid:2", "192.0.2.21"),
            std::ref(named));

  EXPECT_FALSE(RemoveDevice(devices, "urn:uuid:9"));
  EXPECT_EQ(1U, devices.size());
  EXPECT_TRUE(RemoveDevice(devices, "urn:uuid:2"));
  EXPECT_TRUE(devices.empty());
  EXPECT_TRUE(GetServerHosts(devices).empty());
}
