/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItemList.h"
#include "URL.h"
#include "addons/binary-addons/AddonDll.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/SpecialProtocol.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

#include <gtest/gtest.h>

#if defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
namespace
{
class ExposedAddonDll : public ADDON::CAddonDll
{
public:
  using CAddonDll::GetDllPath;
};

class TestAddonDll : public testing::Test
{
protected:
  void SetUp() override
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    m_root =
        std::filesystem::temp_directory_path() / ("kodi-test-addondll-" + std::to_string(stamp));
    ASSERT_TRUE(std::filesystem::create_directory(m_root));

    m_oldXbmc = CSpecialProtocol::TranslatePath("special://xbmc/");
    m_oldXbmcBin = CSpecialProtocol::TranslatePath("special://xbmcbin/");
    m_oldAltBin = CSpecialProtocol::TranslatePath("special://xbmcaltbinaddons/");

    CSpecialProtocol::SetXBMCPath((m_root / "share").string());
    CSpecialProtocol::SetXBMCBinPath((m_root / "lib").string());
    CSpecialProtocol::SetXBMCAltBinAddonPath("");
    m_pathsSet = true;
  }

  void TearDown() override
  {
    if (!m_pathsSet)
      return;

    g_directoryCache.ClearDirectory(CURL{""});
    CSpecialProtocol::SetXBMCPath(m_oldXbmc);
    CSpecialProtocol::SetXBMCBinPath(m_oldXbmcBin);
    CSpecialProtocol::SetXBMCAltBinAddonPath(m_oldAltBin);
    std::error_code ec;
    std::filesystem::remove_all(m_root, ec);
  }

  std::filesystem::path m_root;
  std::string m_oldXbmc;
  std::string m_oldXbmcBin;
  std::string m_oldAltBin;
  bool m_pathsSet{false};
};

TEST_F(TestAddonDll, EmptyCachedAlternativeDoesNotHideBinaryLibrary)
{
  const auto installed = m_root / "lib/addons/inputstream.test/inputstream.test.so";
  ASSERT_TRUE(std::filesystem::create_directories(installed.parent_path()));
  std::ofstream(installed) << "synthetic library placeholder";

  // Kodi can cache a directory listing for the empty URL. An alternative binary path
  // is not configured on this system, so its existence result must not select an empty path.
  CFileItemList items;
  g_directoryCache.SetDirectory(CURL{""}, items, XFILE::CacheType::ONCE);

  const auto requested = m_root / "share/addons/inputstream.test/inputstream.test.so";
  EXPECT_EQ(installed.string(), ExposedAddonDll::GetDllPath(requested.string()));
}
} // namespace
#endif
