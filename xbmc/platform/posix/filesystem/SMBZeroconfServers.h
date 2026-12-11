/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <compare>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace XFILE
{
//! The SMB port, for a server that announces none
constexpr int SMB_DEFAULT_PORT = 445;

//! An SMB service announced over mDNS/DNS-SD (_smb._tcp), before it is resolved
struct SMBZeroconfService
{
  std::string name;
  std::string domain;

  auto operator<=>(const SMBZeroconfService&) const = default;
};

//! An SMB server announced over mDNS/DNS-SD (_smb._tcp) and resolved
struct SMBZeroconfServer
{
  std::string name;
  std::string ip;
  int port = 0;

  auto operator<=>(const SMBZeroconfServer&) const = default;
};

//! An IP address (or host) and port listed under smb://
using SMBEndpoint = std::pair<std::string, int>;

/*!
 * \brief Add a host WS-Discovery listed to the endpoints listed under smb://.
 *
 * A computer is listed by the address WS-Discovery found it at only, as an mDNS server's name
 * needn't match the computer name, and an unrelated service can have the same name. Another
 * host, such as a host name in WS-Discovery XAddrs, is listed by its name in lower case, and by
 * its cached address if there is one: that can be another address of the server than mDNS
 * gives, such as an IPv6 address.
 *
 * \param[in,out] listed The endpoints listed already
 * \param host The host in the listed URL
 * \param port The port in the listed URL, or SMB_DEFAULT_PORT
 * \param computer Whether host is the name of a computer WS-Discovery found
 * \param address For a computer, the address WS-Discovery found it at; for another host, the
 *                address cached for it. Empty if there is none.
 */
void AddListedHost(std::set<SMBEndpoint>& listed,
                   const std::string& host,
                   int port,
                   bool computer,
                   const std::string& address);

/*!
 * \brief Choose the resolved servers to add to the smb:// list.
 *
 * A server is skipped if its address and port are listed already, by WS-Discovery or by an
 * earlier server. Its name is only compared with the host names listed by AddListedHost. A
 * server is also skipped if its address is link-local IPv6 or scoped, as a URL can't carry the
 * scope.
 *
 * \param[in,out] listed The endpoints listed already, host names in lower case. The chosen
 *                       servers are added.
 * \param servers The resolved servers
 * \return The servers to list, with a port of 0 replaced by SMB_DEFAULT_PORT
 */
std::vector<SMBZeroconfServer> SelectNewSMBServers(std::set<SMBEndpoint>& listed,
                                                   const std::vector<SMBZeroconfServer>& servers);

/*!
 * \brief The SMB servers announced over mDNS, resolved in the background.
 *
 * Resolving can take up to a timeout per service, so listing smb:// must not wait for it.
 * GetServers() returns the servers the last pass found and starts a new pass, unless one is
 * running. When a pass finds different servers, the changed callback runs, so an open list
 * can be refreshed.
 *
 * A pass resolves the announced services it has no address for, and drops the services that
 * are no longer announced. A service keeps its address while it stays announced, so it is
 * resolved once: on Android 13 and older, a resolve that gets no answer never ends, and the
 * system refuses every other resolve until it does.
 */
class CSMBZeroconfServers
{
public:
  //! Gets the announced SMB services
  using Finder = std::function<std::vector<SMBZeroconfService>()>;
  //! Resolves one service, can block up to a timeout, nullopt if it fails
  using Resolver = std::function<std::optional<SMBZeroconfServer>(const SMBZeroconfService&)>;
  //! Runs the work on another thread, or drops it
  using Runner = std::function<void(std::function<void()>)>;

  CSMBZeroconfServers(Finder find, Resolver resolve, Runner run, std::function<void()> changed);

  /*!
   * \brief Get the servers found so far, and start a new pass in the background.
   * \return The servers the last finished pass found, by name
   */
  std::vector<SMBZeroconfServer> GetServers();

  /*!
   * \brief Start a new pass in the background, for a change of the announced services.
   *
   * If a pass is running, another one runs after it, as the running one may have missed the
   * change.
   */
  void Refresh();

private:
  struct State;

  void StartPass();

  Runner m_run;
  // Shared with a running pass, so the pass can outlive this object
  std::shared_ptr<State> m_state;
};
} // namespace XFILE
