/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebEngineProgram.h"

#include <string>
#include <utility>

namespace KODI::WEB
{

std::vector<std::string> BuildProgramEnvironment(char** inherited,
                                                 const std::map<std::string, std::string>& extra)
{
  std::vector<std::string> env;
  for (char** entry = inherited; entry && *entry; ++entry)
  {
    std::string pair = *entry;
    const std::string name = pair.substr(0, pair.find('='));
    if (name == "WAYLAND_DISPLAY" || name == "WAYLAND_SOCKET" || extra.count(name))
      continue;
    env.push_back(std::move(pair));
  }
  for (const auto& [name, value] : extra)
    env.push_back(name + "=" + value);
  return env;
}

} // namespace KODI::WEB
