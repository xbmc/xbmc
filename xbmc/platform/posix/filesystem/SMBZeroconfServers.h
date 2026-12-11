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
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace XFILE
{
//! The SMB port, for a server that announces none
constexpr int SMB_DEFAULT_PORT = 445;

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
 * \brief Choose the resolved servers to add to the smb:// list.
 *
 * A server is skipped if its address and port are listed already, by WS-Discovery or by an
 * earlier server. Its name isn't compared, as it needn't match a WS-Discovery computer name.
 * A server is also skipped if its address is link-local IPv6 or scoped, as a URL can't carry
 * the scope.
 *
 * \param[in,out] listed The endpoints listed already, the chosen servers are added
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
 */
class CSMBZeroconfServers
{
public:
  //! Resolves every announced SMB service, can block for a while
  using Resolver = std::function<std::vector<SMBZeroconfServer>()>;
  //! Runs the work on another thread, or drops it
  using Runner = std::function<void(std::function<void()>)>;

  CSMBZeroconfServers(Resolver resolve, Runner run, std::function<void()> changed);

  /*!
   * \brief Get the servers found so far, and start a new pass in the background.
   * \return The servers the last finished pass found, sorted
   */
  std::vector<SMBZeroconfServer> GetServers();

private:
  struct State;

  Runner m_run;
  // Shared with a running pass, so the pass can outlive this object
  std::shared_ptr<State> m_state;
};
} // namespace XFILE
