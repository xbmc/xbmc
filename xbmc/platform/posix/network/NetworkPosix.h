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

#include <memory>

class CNetworkPosix : public CNetworkBase
{
protected:
  explicit CNetworkPosix(std::unique_ptr<KODI::PLATFORM::POSIX::CKernelNetwork> kernel);

  void UpdateInterfaces() override;
  std::optional<KODI::NETWORK::MacAddress> LookupHostMacAddress(
      const KODI::NETWORK::CIpAddress& host) override;

private:
  void QueryInterfaces();

  std::unique_ptr<KODI::PLATFORM::POSIX::CKernelNetwork> m_kernel;
};
