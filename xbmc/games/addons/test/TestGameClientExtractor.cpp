/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "games/GameUtils.h"
#include "games/addons/GameClientExtractor.h"
#include "test/TestUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI;
using namespace GAME;

namespace
{
std::string Archive()
{
  return XBMC_REF_FILE_PATH("xbmc/games/addons/test/testdata/archived-games.zip");
}

std::string ExtractFrom(const std::string& archive,
                        const std::string& pathInArchive,
                        bool supportsFolders = false)
{
  return CGameClientExtractor(supportsFolders, true)
      .Extract(URIUtils::CreateArchivePath("zip", CURL(archive), pathInArchive).Get());
}

std::string Extract(const std::string& pathInArchive, bool supportsFolders = false)
{
  return ExtractFrom(Archive(), pathInArchive, supportsFolders);
}

std::string CopiesFolder(const std::string& archive)
{
  return CGameUtils::GetGameFolder(archive) + "_extracted/";
}

std::string Read(const std::string& path)
{
  std::vector<uint8_t> data;
  if (XFILE::CFile().LoadFile(path, data) < 0)
    return "";
  return std::string(data.begin(), data.end());
}

bool Write(const std::string& path, const std::string& content)
{
  XFILE::CFile file;
  return file.OpenForWrite(path, true) &&
         file.Write(content.data(), content.size()) == static_cast<ssize_t>(content.size());
}
} // namespace

TEST(TestGameClientExtractor, KeepsFilesOfTheSameNameApart)
{
  const std::string first = Extract("A/disk.hdm");
  const std::string second = Extract("B/disk.hdm");

  EXPECT_NE(first, second);
  EXPECT_EQ(Read(first), "disk A");
  EXPECT_EQ(Read(second), "disk B");
}

TEST(TestGameClientExtractor, CopiesBesideTheGameFolders)
{
  std::string game = Extract("A/disk.hdm");

  EXPECT_TRUE(game.starts_with(CSpecialProtocol::TranslatePath(CopiesFolder(Archive()))));
  StringUtils::Replace(game, '\\', '/'); // Windows
  EXPECT_TRUE(game.ends_with("/A/disk.hdm")) << game;
}

TEST(TestGameClientExtractor, TellsAReplacedArchiveFromTheOldOne)
{
  XFILE::CFile* const file = XBMC_CREATETEMPFILE(".zip");
  ASSERT_NE(file, nullptr);
  file->Close();
  const std::string archive = XBMC_TEMPFILEPATH(file);

  // The files in the archive aren't compressed, so one can be changed in place
  std::string content = Read(Archive());
  ASSERT_TRUE(Write(archive, content));
  const std::string old = ExtractFrom(archive, "A/disk.hdm");
  EXPECT_EQ(Read(old), "disk A");

  // The game saves onto its disk, which must not make it another archive's
  ASSERT_TRUE(Write(old, "saved"));
  EXPECT_EQ(ExtractFrom(archive, "A/disk.hdm"), old);
  EXPECT_EQ(Read(old), "saved");

  const size_t disk = content.find("disk A");
  ASSERT_NE(disk, std::string::npos);
  content.replace(disk, 6, "disk C");
  ASSERT_TRUE(Write(archive, content));
  const std::string replaced = ExtractFrom(archive, "A/disk.hdm");
  EXPECT_NE(replaced, old);
  EXPECT_EQ(Read(replaced), "disk C");
  EXPECT_EQ(Read(old), "saved");

  XFILE::CDirectory::RemoveRecursive(CopiesFolder(archive));
  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}

TEST(TestGameClientExtractor, ListsAReplacedArchiveAgain)
{
  // Unpacked whole, and copied alone as a cartridge is
  for (const bool supportsFolders : {true, false})
  {
    XFILE::CFile* const file = XBMC_CREATETEMPFILE(".zip");
    ASSERT_NE(file, nullptr);
    file->Close();
    const std::string archive = XBMC_TEMPFILEPATH(file);

    ASSERT_TRUE(Write(archive, Read(Archive())));
    EXPECT_FALSE(ExtractFrom(archive, "A/disk.hdm", supportsFolders).empty());

    // Replaced by one that holds another file, in place of the ones listed before
    ASSERT_TRUE(Write(archive, Read(XBMC_REF_FILE_PATH("xbmc/filesystem/test/reffile.txt.zip"))));
    // A change within the same second would go unnoticed
    std::filesystem::last_write_time(archive, std::filesystem::last_write_time(archive) +
                                                  std::chrono::seconds(2));
    const std::string game = ExtractFrom(archive, "reffile.txt", supportsFolders);
    ASSERT_FALSE(game.empty()) << supportsFolders;
    EXPECT_EQ(Read(game).size(), 1616u);
    EXPECT_FALSE(
        XFILE::CDirectory::Exists(URIUtils::AddFileToFolder(URIUtils::GetDirectory(game), "A/")));

    XFILE::CDirectory::RemoveRecursive(CopiesFolder(archive));
    EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
  }
}

TEST(TestGameClientExtractor, CutsALongArchiveNameShort)
{
  XFILE::CFile* const file = XBMC_CREATETEMPFILE(".zip");
  ASSERT_NE(file, nullptr);
  file->Close();
  // The 40th byte is inside the second character of "\xC3\xA9"
  const std::string start(39, 'n');
  const std::string archive =
      URIUtils::AddFileToFolder(URIUtils::GetDirectory(XBMC_TEMPFILEPATH(file)),
                                start + "\xC3\xA9" + std::string(60, 'n') + ".zip");
  ASSERT_TRUE(Write(archive, Read(Archive())));

  const std::string game = ExtractFrom(archive, "A/disk.hdm");
  EXPECT_EQ(Read(game), "disk A");
  EXPECT_NE(game.find(start + "_"), std::string::npos) << game;

  XFILE::CFile::Delete(archive);
  XFILE::CDirectory::RemoveRecursive(
      URIUtils::GetParentPath(URIUtils::GetParentPath(URIUtils::GetDirectory(game))));
  EXPECT_TRUE(XBMC_DELETETEMPFILE(file));
}

TEST(TestGameClientExtractor, ListsADiskWhoseNameStartsLikeAComment)
{
  const std::string game = Extract("hash/#1 Game.dsk");

  EXPECT_EQ(Read(game), "./#1 Game.dsk\n./#2 Game.dsk\n");
}

TEST(TestGameClientExtractor, ReplacesWhatAnInterruptedCopyLeft)
{
  XFILE::CDirectory::RemoveRecursive(CopiesFolder(Archive()));
  const std::string game = Extract("A/disk.hdm");
  ASSERT_FALSE(game.empty());

  const std::string partial = CopiesFolder(Archive()) + "copy.partial";
  ASSERT_TRUE(XFILE::CFile::Delete(game));
  ASSERT_TRUE(Write(partial, "cut short by a power cut"));

  EXPECT_EQ(Extract("A/disk.hdm"), game);
  EXPECT_EQ(Read(game), "disk A");
  EXPECT_FALSE(XFILE::CFile::Exists(partial));
}

TEST(TestGameClientExtractor, CopiesTheTracksOfACueSheet)
{
  const std::string game = Extract("cd/game.cue");

  ASSERT_TRUE(URIUtils::HasExtension(game, ".cue"));
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(URIUtils::GetDirectory(game), "game.bin")), "track 1");
}

TEST(TestGameClientExtractor, CopiesTheDisksOfAPlaylist)
{
  const std::string game = Extract("set/game.m3u");

  EXPECT_EQ(Read(game), "disc1.chd\ndisc2.chd\n");
  const std::string folder = URIUtils::GetDirectory(game);
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(folder, "disc1.chd")), "disc 1");
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(folder, "disc2.chd")), "disc 2");
}

TEST(TestGameClientExtractor, CopiesOneCartridgeOfSeveral)
{
  XFILE::CDirectory::RemoveRecursive(CopiesFolder(Archive()));
  const std::string game = Extract("carts/Game (USA).pce");

  EXPECT_EQ(URIUtils::GetFileName(game), "Game (USA).pce");
  EXPECT_EQ(Read(game), "usa");
  EXPECT_FALSE(XFILE::CFile::Exists(
      URIUtils::AddFileToFolder(URIUtils::GetDirectory(game), "Game (Japan).pce")));
}

TEST(TestGameClientExtractor, CopiesTheOtherDiscImages)
{
  const std::string game = Extract("isos/Disc 2.iso");

  EXPECT_EQ(Read(game), "Disc 2.iso\nDisc 1.iso\n");
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(URIUtils::GetDirectory(game), "Disc 1.iso")), "iso 1");
}

TEST(TestGameClientExtractor, LeavesTheArchivesOwnPlaylistAlone)
{
  const std::string game = Extract("discs/game.cue");

  EXPECT_EQ(Read(game), "game.cue\ngame2.cue\n");
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(URIUtils::GetDirectory(game), "game.m3u")),
            "game2.cue\ngame.cue\n");
}

TEST(TestGameClientExtractor, KeepsAFileNamedLikeACopyInProgress)
{
  // Copies are kept, so start from nothing for the clash to show
  XFILE::CDirectory::RemoveRecursive(CopiesFolder(Archive()));

  const std::string game = Extract("dos/GAME.EXE", true);
  ASSERT_FALSE(game.empty());
  const std::string dos = URIUtils::GetDirectory(game);
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(dos, "GAME.DAT.tmp")), "saved data");
  EXPECT_EQ(Read(URIUtils::AddFileToFolder(dos, "GAME.DAT")), "game data");
  EXPECT_EQ(Read(game), "program");
}

TEST(TestGameClientExtractor, CopiesAFileWithALongName)
{
  // A name with little room left under the 255-byte limit most filesystems set
  const std::string game = Extract("long/" + std::string(220, 'L') + ".bin");
#if defined(TARGET_WINDOWS)
  // Too long a path for an emulator to open
  EXPECT_TRUE(game.empty());
#else
  EXPECT_EQ(Read(game), "long name");
#endif

  // The copy's path is longer than the test environment's own clean-up can
  // remove on Windows, so the VFS removes it
  XFILE::CDirectory::RemoveRecursive(CopiesFolder(Archive()));
}
