/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include "platform/posix/utils/FileHandle.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <thread>
#include <utility>
#include <vector>

struct sockaddr;

namespace KODI::PLATFORM::POSIX
{
/*!
 * \brief The interfaces and routes the kernel reports, and its notifications of changes to them.
 *
 * Reading the routing table, watching it and the address layouts that differ between kernels are
 * left to a derived class for each kernel interface.
 */
class CKernelNetwork
{
public:
  virtual ~CKernelNetwork();

  //! All interfaces, with their gateways, or nothing if getifaddrs fails. complete is set to false
  //! if the interfaces or their gateways couldn't be read.
  std::optional<std::vector<NETWORK::InterfaceInfo>> QueryInterfaces(
      bool* complete = nullptr) const;

  //! The MAC address of an IPv4 host on a local link, from the kernel's neighbour table.
  virtual std::optional<NETWORK::MacAddress> LookupNeighbour(
      const NETWORK::CIpAddress& host) const = 0;

  /*!
   * \brief Calls onChange from a thread of its own whenever the kernel reports a change.
   * StopWatching() must be called before the derived class is destroyed.
   * \return false if the kernel can't be watched
   */
  bool StartWatching(std::function<void()> onChange);
  void StopWatching();

  //! False if watching wasn't started, or stopped on an error.
  bool IsWatching() const { return m_watching; }

protected:
  //! A socket that receives the kernel's change notifications.
  virtual UTILS::POSIX::CFileHandle OpenWatchSocket() const = 0;

  //! Whether a notification read from the watch socket calls for a requery.
  virtual bool IsChange(std::span<const char> message) const { return true; }

  virtual std::optional<NETWORK::CIpAddress> ReadAddress(const sockaddr* address) const;
  virtual uint8_t GetPrefixLength(const sockaddr* netmask,
                                  NETWORK::CIpAddress::Family family) const;
  virtual std::optional<NETWORK::MacAddress> ReadMacAddress(const sockaddr* address) const = 0;

  //! The default gateways of both families, with the index of their interface, or nothing if they
  //! couldn't be read.
  virtual std::optional<std::vector<std::pair<unsigned int, NETWORK::CIpAddress>>>
  GetDefaultGateways() const = 0;

  //! The address bytes of a netmask of the family.
  static std::span<const uint8_t> GetNetmaskBytes(const sockaddr* netmask,
                                                  NETWORK::CIpAddress::Family family);
  static uint8_t CountBits(std::span<const uint8_t> bytes);

private:
  void Watch();

  std::function<void()> m_onChange;
  UTILS::POSIX::CFileHandle m_watchSocket;
  UTILS::POSIX::CFileHandle m_stopReader;
  UTILS::POSIX::CFileHandle m_stopWriter;
  std::atomic_bool m_watching{false};
  std::thread m_watcher;
};
} // namespace KODI::PLATFORM::POSIX
