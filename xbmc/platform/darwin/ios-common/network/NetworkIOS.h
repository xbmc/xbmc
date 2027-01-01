/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include "platform/posix/network/bsd/KernelNetworkBsd.h"

#include <string>
#include <vector>

class CNetworkIOS : public CNetworkBase
{
public:
  CNetworkIOS();
  ~CNetworkIOS() override;

  // Ping remote host
  bool IcmpPing(unsigned long host,
                const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) override;

  // Get/set the nameserver(s)
  std::vector<std::string> GetNameServers() override;

protected:
  void UpdateInterfaces() override;

private:
  void queryInterfaceList();

  KODI::PLATFORM::POSIX::CKernelNetworkBsd m_kernel;
};
