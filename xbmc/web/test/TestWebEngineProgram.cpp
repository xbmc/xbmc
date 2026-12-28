/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebEngineProgram.h"

#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{

//! An environment of entries, held until the call that uses it returns
struct Envp
{
  explicit Envp(std::vector<std::string> entries)
  {
    m_entries = std::move(entries);
    for (std::string& entry : m_entries)
      m_envp.push_back(entry.data());
    m_envp.push_back(nullptr);
  }

  char** Data() { return m_envp.data(); }

  std::vector<std::string> m_entries;
  std::vector<char*> m_envp;
};

} // namespace

TEST(TestWebEngineProgram, ReplacesInheritedEntriesNamedInExtra)
{
  Envp inherited{{"PATH=/usr/bin", "XDG_DATA_HOME=/inherited/data",
                  "XDG_CONFIG_HOME=/inherited/config", "XDG_STATE_HOME=/inherited/state",
                  "XDG_CACHE_HOME=/inherited/cache", "WAYLAND_DISPLAY=wayland-1",
                  "WAYLAND_SOCKET=5"}};

  const std::map<std::string, std::string> extra{
      {"XDG_DATA_HOME", "/kodi/data"},   {"XDG_CONFIG_HOME", "/kodi/config"},
      {"XDG_STATE_HOME", "/kodi/state"}, {"XDG_CACHE_HOME", "/kodi/cache"},
      {"KODI_WEB_CDM_DIR", "/cdm"},      {"KODI_WEB_CHANNEL", "4"},
      {"WAYLAND_SOCKET", "3"}};

  const std::vector<std::string> env = BuildProgramEnvironment(inherited.Data(), extra);

  EXPECT_EQ(env,
            (std::vector<std::string>{"PATH=/usr/bin", "KODI_WEB_CDM_DIR=/cdm",
                                      "KODI_WEB_CHANNEL=4", "WAYLAND_SOCKET=3",
                                      "XDG_CACHE_HOME=/kodi/cache", "XDG_CONFIG_HOME=/kodi/config",
                                      "XDG_DATA_HOME=/kodi/data", "XDG_STATE_HOME=/kodi/state"}));
}

TEST(TestWebEngineProgram, KeepsInheritedEntriesNotNamedInExtra)
{
  Envp inherited{{"XDG_CONFIG_HOME=/inherited/config", "XDG_STATE_HOME=/inherited/state",
                  "WAYLAND_DISPLAY=wayland-1"}};

  const std::map<std::string, std::string> extra{{"KODI_WEB_CDM_DIR", "/cdm"},
                                                 {"KODI_WEB_CHANNEL", "4"},
                                                 {"WAYLAND_SOCKET", "3"}};

  const std::vector<std::string> env = BuildProgramEnvironment(inherited.Data(), extra);

  EXPECT_EQ(env, (std::vector<std::string>{"XDG_CONFIG_HOME=/inherited/config",
                                           "XDG_STATE_HOME=/inherited/state",
                                           "KODI_WEB_CDM_DIR=/cdm", "KODI_WEB_CHANNEL=4",
                                           "WAYLAND_SOCKET=3"}));
}
