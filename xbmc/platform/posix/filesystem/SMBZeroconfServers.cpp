/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SMBZeroconfServers.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <map>
#include <mutex>
#include <string_view>
#include <system_error>
#include <utility>

using namespace XFILE;

namespace
{
bool IsLinkLocalIPv6(std::string_view ip)
{
  // fe80::/10, in the first group of an IPv6 address
  const size_t colon = ip.find(':');
  if (colon == std::string_view::npos || colon == 0 || colon > 4)
    return false;

  unsigned int group = 0;
  const auto [end, error] = std::from_chars(ip.data(), ip.data() + colon, group, 16);
  return error == std::errc{} && end == ip.data() + colon && (group & 0xffc0) == 0xfe80;
}

std::string ToLower(std::string text)
{
  std::ranges::transform(text, text.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}
} // unnamed namespace

namespace XFILE
{
void AddListedHost(std::set<SMBEndpoint>& listed,
                   const std::string& host,
                   int port,
                   bool computer,
                   const std::string& address)
{
  if (!computer)
    listed.emplace(ToLower(host), port);
  if (!address.empty())
    listed.emplace(address, port);
}

std::vector<SMBZeroconfServer> SelectNewSMBServers(std::set<SMBEndpoint>& listed,
                                                   const std::vector<SMBZeroconfServer>& servers)
{
  const auto portOf = [](const SMBZeroconfServer& server)
  { return server.port > 0 ? server.port : SMB_DEFAULT_PORT; };

  // A server with the name of a listed host is that host, so its address is listed too, also
  // for the other services at that address
  for (const auto& server : servers)
  {
    if (listed.contains({ToLower(server.name), portOf(server)}))
      listed.emplace(server.ip, portOf(server));
  }

  std::vector<SMBZeroconfServer> selected;
  for (SMBZeroconfServer server : servers)
  {
    server.port = portOf(server);

    if (server.ip.empty() || server.ip.find('%') != std::string::npos ||
        IsLinkLocalIPv6(server.ip) || !listed.emplace(server.ip, server.port).second)
      continue;

    selected.emplace_back(std::move(server));
  }
  return selected;
}

struct CSMBZeroconfServers::State
{
  Finder find;
  Resolver resolve;
  std::function<void()> changed;

  std::mutex mutex;
  std::vector<SMBZeroconfServer> servers;
  bool resolving = false;
  bool again = false;

  // Only used by the running pass
  std::map<SMBZeroconfService, SMBZeroconfServer> resolved;

  void Pass();
};

void CSMBZeroconfServers::State::Pass()
{
  std::map<SMBZeroconfService, SMBZeroconfServer> current;
  for (const auto& service : find())
  {
    if (current.contains(service))
      continue;

    if (const auto known = resolved.find(service); known != resolved.end())
      current.emplace(service, known->second);
    else if (std::optional<SMBZeroconfServer> server = resolve(service))
      current.emplace(service, std::move(*server));
  }
  resolved = std::move(current);

  // In the order of the services, so by name
  std::vector<SMBZeroconfServer> found;
  found.reserve(resolved.size());
  for (const auto& [service, server] : resolved)
    found.emplace_back(server);
  {
    std::lock_guard lock(mutex);
    if (found == servers)
      return;
    servers = std::move(found);
  }
  changed();
}

CSMBZeroconfServers::CSMBZeroconfServers(Finder find,
                                         Resolver resolve,
                                         Runner run,
                                         std::function<void()> changed)
  : m_run(std::move(run)),
    m_state(std::make_shared<State>())
{
  m_state->find = std::move(find);
  m_state->resolve = std::move(resolve);
  m_state->changed = std::move(changed);
}

std::vector<SMBZeroconfServer> CSMBZeroconfServers::GetServers()
{
  std::vector<SMBZeroconfServer> servers;
  {
    std::lock_guard lock(m_state->mutex);
    servers = m_state->servers;
    if (m_state->resolving)
      return servers;
    m_state->resolving = true;
  }
  StartPass();
  return servers;
}

void CSMBZeroconfServers::Refresh()
{
  {
    std::lock_guard lock(m_state->mutex);
    if (m_state->resolving)
    {
      m_state->again = true;
      return;
    }
    m_state->resolving = true;
  }
  StartPass();
}

void CSMBZeroconfServers::StartPass()
{
  // Allows the next pass if the work is dropped without running
  struct Guard
  {
    explicit Guard(std::shared_ptr<State> passState) : state(std::move(passState)) {}
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

    std::shared_ptr<State> state;
    bool ran = false;

    ~Guard()
    {
      if (ran)
        return;
      std::lock_guard lock(state->mutex);
      state->resolving = false;
      state->again = false;
    }
  };
  const auto guard = std::make_shared<Guard>(m_state);

  m_run(
      [guard]
      {
        guard->ran = true;
        const std::shared_ptr<State>& state = guard->state;
        while (true)
        {
          state->Pass();

          // Checked and ended under one lock, so a Refresh() in between can't get lost
          std::lock_guard lock(state->mutex);
          if (!std::exchange(state->again, false))
          {
            state->resolving = false;
            break;
          }
        }
      });
}
} // namespace XFILE
