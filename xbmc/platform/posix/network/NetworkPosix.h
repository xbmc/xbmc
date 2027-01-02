/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include "platform/posix/network/KernelNetwork.h"

#include <atomic>
#include <memory>
#include <mutex>

class CNetworkPosix : public CNetworkBase
{
public:
  ~CNetworkPosix() override;

protected:
  //! Queries the interfaces, then requeries them whenever the kernel reports a change, or on
  //! every lookup if it can't be watched, or after a failed query until one succeeds.
  explicit CNetworkPosix(std::unique_ptr<KODI::PLATFORM::POSIX::CKernelNetwork> kernel);

  void UpdateInterfaces() override;
  std::optional<KODI::NETWORK::MacAddress> LookupHostMacAddress(
      const KODI::NETWORK::CIpAddress& host) override;

private:
  void QueryInterfaces();

  std::unique_ptr<KODI::PLATFORM::POSIX::CKernelNetwork> m_kernel;

  //! Keeps an older query from being published over a newer one.
  std::mutex m_queryMutex;

  std::atomic<bool> m_queryFailed{false};
};
