/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "games/dialogs/osd/VideoFilterList.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::GAME;

namespace
{
constexpr const char* ADDON_DATA = "special://profile/addon_data/game.shader.presets/";
constexpr const char* ADDON_PRESETS = "special://home/addons/game.shader.presets/resources/";

class TestVideoFilterList : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_TRUE(CreateFolder(ADDON_PRESETS));
    ASSERT_TRUE(Write(Base(), "shaders = \"1\"\n"));
  }

  void TearDown() override
  {
    XFILE::CDirectory::RemoveRecursive(ADDON_DATA);
    XFILE::CDirectory::RemoveRecursive("special://home/addons/game.shader.presets/");
  }

  static std::string Base() { return std::string{ADDON_PRESETS} + "geom.glslp"; }
  static std::string Saved(const std::string& name)
  {
    return std::string{ADDON_DATA} + "filters/" + name + ".glslp";
  }

  static bool CreateFolder(const std::string& path)
  {
    std::error_code error;
    std::filesystem::create_directories(CSpecialProtocol::TranslatePath(path), error);
    return !error;
  }

  static bool Write(const std::string& path, const std::string& content)
  {
    XFILE::CFile file;
    return file.OpenForWrite(path, true) &&
           file.Write(content.data(), content.size()) == static_cast<ssize_t>(content.size());
  }

  static std::string Read(const std::string& path)
  {
    std::vector<uint8_t> data;
    if (XFILE::CFile().LoadFile(path, data) < 0)
      return "";
    return {data.begin(), data.end()};
  }

  // The preset a saved one references, which has to be a file
  static std::string Referenced(const std::string& path)
  {
    const std::vector<std::string> parts = StringUtils::Split(Read(path), '"');
    if (parts.size() < 2)
      return "";
    if (XFILE::CFile::Exists(parts[1]))
      return parts[1];
    return URIUtils::AddFileToFolder(CSpecialProtocol::TranslatePath(URIUtils::GetDirectory(path)),
                                     parts[1]);
  }
};
} // namespace

TEST_F(TestVideoFilterList, SavesValuesOverAReference)
{
  ASSERT_TRUE(CVideoFilterList::WritePreset(
      Saved("a"), Base(), {{"BIG", 1234567.0f}, {"FINE", 1e-7f}, {"MASK", 0.35f}}));

  EXPECT_TRUE(CVideoFilterList::IsSavedPreset(Saved("a")));
  EXPECT_EQ(Read(Referenced(Saved("a"))), Read(Base()));

  const std::string preset = Read(Saved("a"));
  EXPECT_NE(preset.find("BIG = \"1234567\"\n"), std::string::npos) << preset;
  EXPECT_NE(preset.find("FINE = \"1e-07\"\n"), std::string::npos) << preset;
  EXPECT_NE(preset.find("MASK = \"0.35\"\n"), std::string::npos) << preset;
}

TEST_F(TestVideoFilterList, ReferencesTheAddOnsPresetFromTheSavedOnesFolder)
{
  // The tests' own profile isn't in Kodi's folder
  const std::string profile = CSpecialProtocol::TranslatePath("special://profile/");
  CSpecialProtocol::SetProfilePath(CSpecialProtocol::TranslatePath("special://home/userdata/"));

  EXPECT_TRUE(CVideoFilterList::WritePreset(Saved("a"), Base(), {}));
  const std::string preset = Read(Saved("a"));
  const std::string referenced = Read(Referenced(Saved("a")));

  // Saving it again finds the add-on's preset from there
  EXPECT_TRUE(CVideoFilterList::WritePreset(Saved("a"), Saved("a"), {}));
  const std::string again = Read(Saved("a"));

  XFILE::CDirectory::RemoveRecursive(ADDON_DATA);
  CSpecialProtocol::SetProfilePath(profile);

  // So that it's still found once Kodi's folder has moved
  EXPECT_TRUE(preset.starts_with("#reference \"../../../../addons/")) << preset;
  EXPECT_EQ(referenced, Read(Base()));
  EXPECT_EQ(again, preset);
}

TEST_F(TestVideoFilterList, SavingAgainKeepsTheReference)
{
  ASSERT_TRUE(CVideoFilterList::WritePreset(Saved("a"), Base(), {{"MASK", 0.5f}}));
  const std::string first = Read(Saved("a"));

  ASSERT_TRUE(CVideoFilterList::WritePreset(Saved("a"), Saved("a"), {{"MASK", 0.5f}}));
  EXPECT_EQ(Read(Saved("a")), first);

  ASSERT_TRUE(CVideoFilterList::CopyPreset(Saved("b"), Saved("a")));
  EXPECT_EQ(Read(Saved("b")), first);
}

TEST_F(TestVideoFilterList, KeepsAUrlReference)
{
  const std::string preset = "#reference \"smb://nas/shaders/my.glslp\"\nMASK = \"0.5\"\n";
  ASSERT_TRUE(CreateFolder(std::string{ADDON_DATA} + "filters/"));
  ASSERT_TRUE(Write(Saved("a"), preset));

  ASSERT_TRUE(CVideoFilterList::WritePreset(Saved("a"), Saved("a"), {{"MASK", 0.5f}}));
  EXPECT_EQ(Read(Saved("a")), preset);
}

TEST_F(TestVideoFilterList, DoesNotTakeAPlayersOwnPresetForASavedOne)
{
  ASSERT_TRUE(CreateFolder(std::string{ADDON_DATA} + "filters/"));

  for (const std::string preset :
       {"shaders = \"1\"\nshader0 = \"a.glsl\"\n", "#reference \"a.glslp\"\nshader0 = \"b.glsl\"\n",
        "MASK = \"0.5\"\n", ""})
  {
    ASSERT_TRUE(Write(Saved("own"), preset));
    EXPECT_FALSE(CVideoFilterList::IsSavedPreset(Saved("own"))) << preset;
  }
}

TEST_F(TestVideoFilterList, ListsASavedPresetUnderOnePath)
{
  EXPECT_EQ(
      CVideoFilterList::MakeListPath(CSpecialProtocol::TranslatePath(Saved("a")), ADDON_PRESETS),
      Saved("a"));
  EXPECT_EQ(CVideoFilterList::MakeListPath(CSpecialProtocol::TranslatePath(Base()), ADDON_PRESETS),
            "geom.glslp");
  EXPECT_EQ(CVideoFilterList::MakeListPath("/elsewhere/my.glslp", ADDON_PRESETS),
            "/elsewhere/my.glslp");
}

TEST_F(TestVideoFilterList, PutsAListItCannotReadAside)
{
  for (const char* name :
       {"ShaderPresetsGLSLP.xml", "ShaderPresetsGLSLP_GLES.xml", "ShaderPresetsHLSLP.xml"})
  {
    ASSERT_TRUE(
        Write(std::string{ADDON_PRESETS} + name,
              "<presets><preset><path>geom.glslp</path><name>Geom</name></preset></presets>"));
    ASSERT_TRUE(CreateFolder(ADDON_DATA));
    ASSERT_TRUE(Write(std::string{ADDON_DATA} + name, "<presets><preset>"));
  }

  CVideoFilterList list;
  ASSERT_TRUE(list.Load());
  ASSERT_EQ(list.GetEntries().size(), 1u);
  list.GetEntries()[0].name = "Renamed";
  ASSERT_TRUE(list.Save());

  CVideoFilterList saved;
  ASSERT_TRUE(saved.Load());
  ASSERT_EQ(saved.GetEntries().size(), 1u);
  EXPECT_EQ(saved.GetEntries()[0].name, "Renamed");

  std::string aside;
  for (const char* name :
       {"ShaderPresetsGLSLP.xml", "ShaderPresetsGLSLP_GLES.xml", "ShaderPresetsHLSLP.xml"})
    aside += Read(std::string{ADDON_DATA} + name + ".bak");
  EXPECT_EQ(aside, "<presets><preset>");
}
