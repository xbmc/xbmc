/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace WSDiscovery
{
// These are the only actions we concern ourselves with for our WS-D implementation
inline const std::string WSD_ACT_HELLO = "http://schemas.xmlsoap.org/ws/2005/04/discovery/Hello";
inline const std::string WSD_ACT_BYE = "http://schemas.xmlsoap.org/ws/2005/04/discovery/Bye";
inline const std::string WSD_ACT_PROBEMATCH =
    "http://schemas.xmlsoap.org/ws/2005/04/discovery/ProbeMatches";
inline const std::string WSD_ACT_PROBE = "http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe";
inline const std::string WSD_ACT_RESOLVE =
    "http://schemas.xmlsoap.org/ws/2005/04/discovery/Resolve";
inline const std::string WSD_ACT_RESOLVEMATCHES =
    "http://schemas.xmlsoap.org/ws/2005/04/discovery/ResolveMatches";

struct wsd_req_info
{
  std::string action; // ToDo: Action probably isn't required to be stored
  std::string msgid;
  std::string types;
  std::string address;
  std::string xaddrs;
  std::string xaddrs_host;
  std::string computer;
  //! The metadata request failed, so computer being empty doesn't show this isn't a computer
  bool metadata_failed = false;

  bool operator==(const wsd_req_info& item) const
  {
    return ((item.xaddrs == xaddrs) && (item.address == address));
  }
};

/*!
 * \brief Choose the transport address to use from a WS-Discovery XAddrs value.
 *
 * XAddrs is a space separated list of URLs, for example one per IP address of the device.
 * Kodi's WS-Discovery client is IPv4 only, so the first URL with an IPv4 host is chosen.
 *
 * \param xaddrs Content of the wsd:XAddrs element
 * \return The first URL with an IPv4 host, else the first URL, else empty
 */
std::string SelectXAddr(std::string_view xaddrs);

/*!
 * \brief Get the host of a transport address URL.
 *
 * \param xaddr A single URL, e.g. "http://192.168.1.2:5357/uuid"
 * \return The host, or empty if the URL has no scheme or an IPv6 host
 */
std::string GetXAddrHost(std::string_view xaddr);

/*!
 * \brief Check whether a WS-Discovery device is a computer, so it can have SMB shares.
 *
 * Printers and scanners also answer a probe for wsdp:Device.
 *
 * \param types Content of the wsd:Types element, e.g. "wsdp:Device pub:Computer"
 * \param computer The pub:Computer value from the device metadata, empty if unknown
 * \return True if types has a Computer type (any namespace prefix) or computer is set
 */
bool IsComputer(std::string_view types, std::string_view computer);

/*!
 * \brief Get the computer name from the metadata of a device.
 *
 * \param metadata The response to a metadata Get
 * \return The content of the Computer element (any namespace prefix), e.g.
 *         "NAME/Workgroup:WORKGROUP", or empty if there is none
 */
std::string FindComputer(std::string_view metadata);

/*!
 * \brief Whether to send a Resolve for a message without XAddrs.
 *
 * A Hello or ProbeMatches can leave XAddrs out, and a Resolve asks the device for them. A
 * ResolveMatches is the answer to a Resolve, so one without XAddrs isn't resolved again: some
 * devices answer every Resolve without them, which would repeat for as long as Kodi runs.
 *
 * \param action The action of the message
 * \return True to send a Resolve for the endpoint address of the message
 */
bool NeedsResolve(std::string_view action);

enum class DeviceUpdate
{
  NONE,
  ADDED,
  UPDATED,
};

/*!
 * \brief Add the device from a Hello, ProbeMatches or ResolveMatches message.
 *
 * A device is known by its endpoint address and XAddrs. A new device gets its computer name
 * from getComputer. Types are optional in ResolveMatches, so a known device takes the Types of
 * the message if it had none, or if they show it is a computer and its own didn't.
 *
 * \param devices The known devices
 * \param device The device from the message, with xaddrs and xaddrs_host set
 * \param getComputer Fetches the pub:Computer value of a new device: empty if the metadata has
 *                    none, nullopt if the request failed
 * \return What changed in devices
 */
DeviceUpdate AddDevice(
    std::vector<wsd_req_info>& devices,
    wsd_req_info device,
    const std::function<std::optional<std::string>(const wsd_req_info&)>& getComputer);

/*!
 * \brief Remove the device a Bye message is for.
 *
 * \param devices The known devices
 * \param address The endpoint address of the device
 * \return True if a device was removed
 */
bool RemoveDevice(std::vector<wsd_req_info>& devices, std::string_view address);

/*!
 * \brief Get the hosts to list under smb:// for the known devices.
 *
 * Computers are listed by computer name, else by the IPv4 address they were found at. Other
 * devices are hidden, but only if their Types or metadata show what they are: a device with
 * no Types whose metadata request failed is listed by address.
 *
 * \param devices The known devices
 * \return One host per listed device
 */
std::vector<std::string> GetServerHosts(const std::vector<wsd_req_info>& devices);
} // namespace WSDiscovery
