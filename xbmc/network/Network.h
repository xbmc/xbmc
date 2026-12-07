/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/IpAddress.h"
#include "settings/lib/ISettingCallback.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "PlatformDefs.h"

namespace KODI::NETWORK
{
//! What a platform reports about one of its network interfaces.
struct InterfaceInfo
{
  std::string name;
  //! Up and running.
  bool running{false};
  bool loopback{false};
  std::optional<MacAddress> mac;
  //! Addresses of both families and all scopes.
  std::vector<InterfaceAddress> addresses;
  //! Default routes through this interface.
  std::vector<CIpAddress> gateways;
  //! Only filled where the platform knows them per interface.
  std::vector<std::string> nameServers;

  //! Running, not loopback, and with an IPv4 address or an IPv6 address that isn't link-local.
  bool IsConnected() const;

  //! An IPv4 address, else an IPv6 address, else a link-local IPv4 address; never a link-local
  //! IPv6 address.
  const InterfaceAddress* GetPrimaryAddress() const;

  //! An IPv4 address, a link-local one only if there is no other.
  const InterfaceAddress* GetIPv4Address() const;
};
} // namespace KODI::NETWORK

/*!
 * \brief The interfaces of a network, which owns them.
 *
 * The list is replaced as a whole, so it can be requeried while other threads read it, and an
 * interface stays valid while a lookup still uses it. No pointer to an interface leaves this class.
 */
class CNetworkInterfaces
{
public:
  using InterfaceList = std::vector<KODI::NETWORK::InterfaceInfo>;

  /*!
   * \brief Replaces the interfaces, the preferred ones first.
   */
  void SetInterfaces(InterfaceList interfaces);

  /*!
   * \brief Sets the interface preferred for the values below while it is connected, or clears it.
   */
  void SetDefaultInterface(std::optional<KODI::NETWORK::InterfaceInfo> info);

  //! A snapshot of all interfaces.
  std::shared_ptr<const InterfaceList> GetAll() const;

  bool IsAvailable() const;
  bool IsConnected() const;

  //! The values of the default interface if set and connected, else of the first connected
  //! interface, preferring one with an IPv4 default gateway. The IPv4 getters only consider
  //! interfaces that have an IPv4 address.
  //!@{
  std::string GetCurrentIPAddress() const;
  std::string GetCurrentIPv4Address() const;
  std::string GetMacAddress() const;
  bool GetMacAddressRaw(char rawMac[6]) const;
  std::string GetNetmask() const;
  std::string GetDefaultGateway() const;
  std::vector<std::string> GetNameServers() const;
  //!@}

  //! \brief Whether an interface has the given address.
  bool HasIPAddress(std::string_view address) const;

  //! \brief Whether a connected interface is on the same subnet as the address.
  bool HasInterfaceForIP(unsigned long address) const;

private:
  struct State
  {
    std::shared_ptr<const InterfaceList> interfaces{std::make_shared<const InterfaceList>()};
    std::shared_ptr<const KODI::NETWORK::InterfaceInfo> defaultInterface;
  };

  State GetState() const;
  static const KODI::NETWORK::InterfaceInfo* GetFirstConnectedInterface(const State& state,
                                                                        bool needsIPv4 = false);

  mutable std::mutex m_mutex;
  State m_state;
};

/*!
 * \brief An interface of a platform that still reports its interfaces through this class.
 * \deprecated Platforms report CNetworkInterfaces' InterfaceInfo instead.
 */
class CNetworkInterface
{
public:
   virtual ~CNetworkInterface() = default;

   virtual bool IsEnabled(void) const = 0;
   virtual bool IsConnected(void) const = 0;

   virtual std::string GetMacAddress(void) const = 0;
   virtual void GetMacAddressRaw(char rawMac[6]) const = 0;

   virtual bool GetHostMacAddress(unsigned long host, std::string& mac) const = 0;

   virtual std::string GetCurrentIPAddress() const = 0;
   virtual std::string GetCurrentNetmask() const = 0;
   virtual std::string GetCurrentDefaultGateway(void) const = 0;
};

class CSettings;
class CNetworkServices;

class CNetworkBase
{
public:
  enum EMESSAGE
  {
    SERVICES_UP,
    SERVICES_DOWN
  };

  static std::unique_ptr<CNetworkBase> GetNetwork();

  CNetworkBase();
  virtual ~CNetworkBase();

  // Get network services
  CNetworkServices& GetServices() { return *m_services; }

  // Return our hostname
  virtual bool GetHostName(std::string& hostname);

  // Return the list of interfaces of a platform that does not report InterfaceInfo
  virtual std::vector<CNetworkInterface*>& GetInterfaceList(void);

  // Hold this guard throughout access to GetInterfaceList(). Platforms can override
  // it to synchronize those reads with interface-list refreshes.
  [[nodiscard]] virtual std::unique_lock<std::mutex> LockInterfaceList() { return {}; }

  // Return the first interface which is active
  virtual CNetworkInterface* GetFirstConnectedInterface(void);

  // Values of the first connected interface, empty if there is none
  // The IPv4 address only, for callers that can't handle an IPv6 one
  std::string GetCurrentIPv4Address();
  std::string GetMacAddress();
  bool GetMacAddressRaw(char rawMac[6]);
  std::string GetNetmask();
  std::string GetDefaultGateway();

  // Return true if the MAC address of the host is known
  bool GetHostMacAddress(unsigned long host, std::string& mac);

  // Return true if there is a interface for the same network as address
  bool HasInterfaceForIP(unsigned long address);

  // Return true if there's at least one defined network interface
  bool IsAvailable(void);

  // Return true if there's at least one interface which is connected
  bool IsConnected(void);

  // Return true if the magic packet was send
  bool WakeOnLan(const char* mac);

  // Return true if host replies to ping
  bool PingHost(unsigned long host,
                unsigned short port,
                unsigned int timeout_ms = 2000,
                bool readability_check = false);
  virtual bool IcmpPing(
      unsigned long host,
      const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) = 0;

  // Get/set the nameserver(s)
  virtual std::vector<std::string> GetNameServers(void) = 0;

  // callback from application controlled thread to handle any setup
  void NetworkMessage(EMESSAGE message, int param);

  static int ParseHex(char* str, unsigned char* addr);

  // Return true if given name or ip address corresponds to localhost
  bool IsLocalHost(const std::string& hostname);

  // Waits for the first network interface to become available
  void WaitForNet();

  std::unique_ptr<CNetworkServices> m_services;

protected:
  /*!
   * \brief Runs before the interfaces are looked up.
   *
   * Platforms that are not told when interfaces change requery them here. The default reads
   * the interfaces that GetInterfaceList() returns.
   */
  virtual void UpdateInterfaces();

  //! The MAC address of a host on a local network, if the platform can find it. The default asks
  //! the interfaces that GetInterfaceList() returns.
  virtual std::optional<KODI::NETWORK::MacAddress> LookupHostMacAddress(
      const KODI::NETWORK::CIpAddress& host);

  CNetworkInterfaces& GetInterfaces() { return m_interfaces; }

private:
  CNetworkInterfaces m_interfaces;
};

//creates, binds and listens tcp sockets on the desired port. Set bindLocal to
//true to bind to localhost only.
std::vector<SOCKET> CreateTCPServerSocket(const int port, const bool bindLocal, const int backlog, const char *callerName);

