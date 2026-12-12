/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "network/Network.h"

#include <vector>

namespace KODI::PLATFORM::WINDOWS
{
//! The interfaces that GetAdaptersAddresses reports, of both families, except loopback.
std::vector<NETWORK::InterfaceInfo> GetAdapterInterfaces();
} // namespace KODI::PLATFORM::WINDOWS
