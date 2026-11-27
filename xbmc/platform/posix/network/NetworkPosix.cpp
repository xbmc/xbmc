/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "NetworkPosix.h"

#include "utils/log.h"

#include <utility>

using namespace KODI;

CNetworkPosix::CNetworkPosix(std::unique_ptr<PLATFORM::POSIX::CKernelNetwork> kernel)
  : m_kernel(std::move(kernel))
{
  // Query after subscribing, so that a change in between isn't missed.
  if (!m_kernel->StartWatching([this] { QueryInterfaces(); }))
    CLog::LogF(LOGWARNING, "Requerying the interfaces on every lookup instead");
  QueryInterfaces();
}

CNetworkPosix::~CNetworkPosix()
{
  m_kernel->StopWatching();
}

void CNetworkPosix::QueryInterfaces()
{
  std::unique_lock lock(m_queryMutex);
  bool complete = false;
  std::optional<std::vector<NETWORK::InterfaceInfo>> interfaces =
      m_kernel->QueryInterfaces(&complete);
  m_queryFailed = !complete;
  if (!interfaces)
    return;

  // Loopback and tunnels, which have no MAC address, are left out.
  std::erase_if(*interfaces, [](const auto& iface) { return !iface.mac; });

  GetInterfaces().SetInterfaces(std::move(*interfaces));
}

std::optional<NETWORK::MacAddress> CNetworkPosix::LookupHostMacAddress(
    const NETWORK::CIpAddress& host)
{
  return m_kernel->LookupNeighbour(host);
}

// Without a watcher, requery on every lookup, as the interfaces are a snapshot. A failed query
// isn't followed by a notification, so it is retried here too.
void CNetworkPosix::UpdateInterfaces()
{
  if (!m_kernel->IsWatching() || m_queryFailed)
    QueryInterfaces();
}
