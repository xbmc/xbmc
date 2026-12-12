/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SMBZeroconfServers.h"

#include <algorithm>
#include <charconv>
#include <mutex>
#include <string_view>
#include <system_error>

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
} // unnamed namespace

namespace XFILE
{
std::vector<SMBZeroconfServer> SelectNewSMBServers(std::set<SMBEndpoint>& listed,
                                                   const std::vector<SMBZeroconfServer>& servers)
{
  std::vector<SMBZeroconfServer> selected;
  for (SMBZeroconfServer server : servers)
  {
    if (server.port <= 0)
      server.port = SMB_DEFAULT_PORT;

    if (server.ip.empty() || server.ip.find('%') != std::string::npos ||
        IsLinkLocalIPv6(server.ip) || !listed.emplace(server.ip, server.port).second)
      continue;

    selected.emplace_back(std::move(server));
  }
  return selected;
}

struct CSMBZeroconfServers::State
{
  Resolver resolve;
  std::function<void()> changed;

  std::mutex mutex;
  std::vector<SMBZeroconfServer> servers;
  bool resolving = false;
};

CSMBZeroconfServers::CSMBZeroconfServers(Resolver resolve,
                                         Runner run,
                                         std::function<void()> changed)
  : m_run(std::move(run)),
    m_state(std::make_shared<State>())
{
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

  // Allows the next pass once the work is destroyed, whether it ran or was dropped. Until then
  // the GetServers() call of a refresh triggered by changed() doesn't start another pass.
  const std::shared_ptr<void> pass(nullptr,
                                   [state = m_state](void*)
                                   {
                                     std::lock_guard lock(state->mutex);
                                     state->resolving = false;
                                   });

  m_run(
      [state = m_state, pass]
      {
        std::vector<SMBZeroconfServer> resolved = state->resolve();
        std::ranges::sort(resolved);
        {
          std::lock_guard lock(state->mutex);
          if (resolved == state->servers)
            return;
          state->servers = std::move(resolved);
        }
        state->changed();
      });

  return servers;
}
} // namespace XFILE
