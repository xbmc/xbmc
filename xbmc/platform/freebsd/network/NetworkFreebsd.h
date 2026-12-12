/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/posix/network/NetworkPosix.h"

#include <string>
#include <vector>

class CNetworkFreebsd : public CNetworkPosix
{
public:
  CNetworkFreebsd();

  bool IcmpPing(unsigned long host,
                const std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) override;
  std::vector<std::string> GetNameServers() override;
};
