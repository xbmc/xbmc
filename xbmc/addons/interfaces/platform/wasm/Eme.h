/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

namespace ADDON
{

struct Interface_WasmEme
{
  static void Register();
  static void* Get(const std::string& name, const std::string& version);
};

} // namespace ADDON
