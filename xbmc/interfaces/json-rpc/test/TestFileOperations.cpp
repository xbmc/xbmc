/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "interfaces/json-rpc/FileOperations.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#ifdef TARGET_POSIX
#include <filesystem>
#endif

#include <gtest/gtest.h>

using namespace JSONRPC;

namespace
{
CVariant ParamsWithProperties(std::initializer_list<std::string_view> properties)
{
  CVariant params(CVariant::VariantTypeObject);
  params["properties"] = CVariant(CVariant::VariantTypeArray);
  for (const std::string_view property : properties)
    params["properties"].append(std::string(property));
  return params;
}

class TestFileOperationsFillFileItemList : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_root = URIUtils::AddFileToFolder(CSpecialProtocol::TranslatePath("special://temp/"),
                                       "jsonrpc-file-operations/");
    XFILE::CDirectory::RemoveRecursive(m_root);
    ASSERT_TRUE(XFILE::CDirectory::Create(m_root));
  }

  void TearDown() override
  {
    g_directoryCache.ClearSubPaths(CURL(m_root));
    XFILE::CDirectory::RemoveRecursive(m_root);
  }

  void Touch(const std::string& relative)
  {
    const std::string path{URIUtils::AddFileToFolder(m_root, relative)};
    XFILE::CDirectory::Create(URIUtils::GetDirectory(path));
    XFILE::CFile file;
    ASSERT_TRUE(file.OpenForWrite(path, true)) << path;
    file.Close();
  }

  static CVariant DirectoryParams(const std::string& directory, bool recursive)
  {
    CVariant params(CVariant::VariantTypeObject);
    params["media"] = "files";
    params["directory"] = directory;
    params["recursive"] = recursive;
    return params;
  }

  static std::vector<std::string> Names(const CFileItemList& list)
  {
    std::vector<std::string> names;
    for (int i = 0; i < list.Size(); ++i)
      names.push_back(URIUtils::GetFileName(list[i]->GetPath()));
    return names;
  }

  std::string m_root;
};
} // unnamed namespace

TEST(TestFileOperations, MissingPropertiesDoesNotNeedLibraryLookup)
{
  const CVariant params(CVariant::VariantTypeObject);
  EXPECT_FALSE(CFileOperations::NeedsLibraryLookup(params));
}

TEST(TestFileOperations, BasicFilePropertiesDoNotNeedLibraryLookup)
{
  const CVariant params =
      ParamsWithProperties({"file", "filetype", "label", "mimetype", "size", "lastmodified"});
  EXPECT_FALSE(CFileOperations::NeedsLibraryLookup(params));
}

TEST(TestFileOperations, VideoPropertiesNeedLibraryLookup)
{
  EXPECT_TRUE(CFileOperations::NeedsLibraryLookup(ParamsWithProperties({"thumbnail"})));
  EXPECT_TRUE(CFileOperations::NeedsLibraryLookup(ParamsWithProperties({"cast"})));
  EXPECT_TRUE(CFileOperations::NeedsLibraryLookup(ParamsWithProperties({"file", "streamdetails"})));
}

TEST_F(TestFileOperationsFillFileItemList, AFalseRecursiveFlagDoesNotDescendIntoSubdirectories)
{
  Touch("a.txt");
  Touch("sub/d.txt");

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, false), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt"}), Names(list));
}

TEST_F(TestFileOperationsFillFileItemList, ARecursiveListingIncludesSubdirectoryFiles)
{
  Touch("a.txt");
  Touch("sub/d.txt");

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, true), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt", "d.txt"}), Names(list));
}

// A playlist is a file of the requested folder although it lists as a folder, so its
// entries are still expanded when the recursive flag is false, where a real subdirectory
// is not. The entries live in a subdirectory so they can only arrive through the playlist.
TEST_F(TestFileOperationsFillFileItemList, AFalseRecursiveFlagStillExpandsAFileFolder)
{
  Touch("sub/one.txt");
  Touch("sub/two.txt");

  const std::string playlist{URIUtils::AddFileToFolder(m_root, "songs.m3u")};
  const std::string entries{"sub/one.txt\nsub/two.txt\n"};
  XFILE::CFile file;
  ASSERT_TRUE(file.OpenForWrite(playlist, true)) << playlist;
  ASSERT_EQ(static_cast<ssize_t>(entries.size()), file.Write(entries.data(), entries.size()));
  file.Close();

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, false), list));

  EXPECT_EQ((std::vector<std::string>{"one.txt", "two.txt"}), Names(list));
}

// An audiobook is the finding's example: the chapters of a .mka beside no other file
// are the folder's only content, so nothing is listed unless the book is expanded.
TEST_F(TestFileOperationsFillFileItemList, AFalseRecursiveFlagStillExpandsAnAudioBook)
{
  const std::string book{URIUtils::AddFileToFolder(m_root, "chaptered.mka")};
  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH("xbmc/filesystem/test/data/audiobook/chaptered.mka"), book))
      << book;

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, false), list));

  EXPECT_EQ(3, list.Size());
}

// An archive expands one level: its files at the root are kept, but with the recursive
// flag false a real folder inside it is not descended into. arcade.zip holds 074-p1.p1
// and 074-c1.c1 at its root and 074-s1.s1 inside sub/.
TEST_F(TestFileOperationsFillFileItemList, AFalseRecursiveFlagExpandsAnArchiveOneLevel)
{
  const std::string archive{URIUtils::AddFileToFolder(m_root, "arcade.zip")};
  ASSERT_TRUE(XFILE::CFile::Copy(XBMC_REF_FILE_PATH("xbmc/games/library/test/arcade.zip"), archive))
      << archive;

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, false), list));

  EXPECT_EQ((std::vector<std::string>{"074-c1.c1", "074-p1.p1"}), Names(list));
}

// A real folder whose name ends in .xsp is not a smart playlist: a flat listing
// leaves its subfolders out, and only the recursive flag descends into them.
TEST_F(TestFileOperationsFillFileItemList, ARealFolderNamedLikeASmartPlaylistHonorsTheFlag)
{
  Touch("Best.xsp/sub/file.txt");

  CFileItemList flat;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root + "Best.xsp", false), flat));
  EXPECT_TRUE(flat.IsEmpty());

  CFileItemList recursive;
  ASSERT_TRUE(
      CFileOperations::FillFileItemList(DirectoryParams(m_root + "Best.xsp", true), recursive));
  EXPECT_EQ((std::vector<std::string>{"file.txt"}), Names(recursive));
}

// An archive inside an archive is a file of the listing at every depth, so the
// non-recursive flag still expands it; a real folder inside the archive stays out.
TEST_F(TestFileOperationsFillFileItemList, AFalseRecursiveFlagExpandsANestedArchive)
{
  const std::string archive{URIUtils::AddFileToFolder(m_root, "nested-archive.zip")};
  ASSERT_TRUE(XFILE::CFile::Copy(
      XBMC_REF_FILE_PATH("xbmc/interfaces/json-rpc/test/data/nested-archive.zip"), archive))
      << archive;

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, false), list));

  EXPECT_EQ((std::vector<std::string>{"rootfile.txt", "inner-a.txt", "inner-b.txt"}), Names(list));
}

// With the recursive flag true the folder inside the archive is descended into as well.
TEST_F(TestFileOperationsFillFileItemList, ARecursiveListingReachesInsideAnArchive)
{
  const std::string archive{URIUtils::AddFileToFolder(m_root, "arcade.zip")};
  ASSERT_TRUE(XFILE::CFile::Copy(XBMC_REF_FILE_PATH("xbmc/games/library/test/arcade.zip"), archive))
      << archive;

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(m_root, true), list));

  EXPECT_EQ((std::vector<std::string>{"074-c1.c1", "074-p1.p1", "074-s1.s1"}), Names(list));
}

// A link to an enclosing directory can list with that directory's own path. The listings are
// seeded into the directory cache, which CDirectory::GetDirectory consults before the filesystem.
TEST_F(TestFileOperationsFillFileItemList, ALinkToAnEnclosingDirectoryIsListedOnce)
{
  const std::string top{URIUtils::AddFileToFolder(m_root, "share/")};
  const std::string sub{URIUtils::AddFileToFolder(top, "sub/")};

  CFileItemList topItems;
  topItems.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(top, "a.txt"), false));
  topItems.Add(std::make_shared<CFileItem>(sub, true));
  g_directoryCache.SetDirectory(CURL(top), topItems, XFILE::CacheType::ALWAYS);

  CFileItemList subItems;
  subItems.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(sub, "b.txt"), false));
  subItems.Add(std::make_shared<CFileItem>(top, true));
  g_directoryCache.SetDirectory(CURL(sub), subItems, XFILE::CacheType::ALWAYS);

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(top, true), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt", "b.txt"}), Names(list));
}

#ifdef TARGET_POSIX
// A symlink to an enclosing directory lists under its own path, so only the resolved inode
// identifies the cycle.
TEST_F(TestFileOperationsFillFileItemList, ASymlinkToAnEnclosingDirectoryIsListedOnce)
{
  Touch("share/a.txt");
  Touch("share/sub/b.txt");

  const std::string top{URIUtils::AddFileToFolder(m_root, "share")};
  const std::string loop{URIUtils::AddFileToFolder(URIUtils::AddFileToFolder(top, "sub"), "loop")};
  const std::filesystem::path loopPath{CSpecialProtocol::TranslatePath(loop)};
  // RemoveRecursive follows the link, so the symlink itself has to go first.
  struct LinkGuard
  {
    ~LinkGuard()
    {
      std::error_code error;
      std::filesystem::remove(path, error);
    }
    std::filesystem::path path;
  };
  [[maybe_unused]] const LinkGuard guard{loopPath};

  std::error_code error;
  std::filesystem::create_directory_symlink(
      std::filesystem::path{CSpecialProtocol::TranslatePath(top)}, loopPath, error);
  ASSERT_FALSE(error) << error.message();

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(top, true), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt", "b.txt"}), Names(list));
}

// With path substitution the link target comparison has to resolve the substituted
// path: the one the user navigates need not exist on the device at all.
TEST_F(TestFileOperationsFillFileItemList, ALinkBehindPathSubstitutionIsListedOnce)
{
  Touch("share/a.txt");
  Touch("share/sub/b.txt");

  const std::string top{URIUtils::AddFileToFolder(m_root, "share")};
  const std::string loop{URIUtils::AddFileToFolder(URIUtils::AddFileToFolder(top, "sub"), "loop")};
  const std::filesystem::path loopPath{CSpecialProtocol::TranslatePath(loop)};
  // RemoveRecursive follows the link, so the symlink itself has to go first.
  struct LinkGuard
  {
    ~LinkGuard()
    {
      std::error_code error;
      std::filesystem::remove(path, error);
    }
    std::filesystem::path path;
  };
  [[maybe_unused]] const LinkGuard guard{loopPath};

  std::error_code error;
  std::filesystem::create_directory_symlink(
      std::filesystem::path{CSpecialProtocol::TranslatePath(top)}, loopPath, error);
  ASSERT_FALSE(error) << error.message();

  const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  struct SubstitutionGuard
  {
    ~SubstitutionGuard() { settings->m_pathSubstitutions.clear(); }
    std::shared_ptr<CAdvancedSettings> settings;
  };
  [[maybe_unused]] const SubstitutionGuard substitutionGuard{advancedSettings};
  advancedSettings->m_pathSubstitutions.emplace_back("/does-not-exist-xbmc-test/", m_root);

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(
      DirectoryParams("/does-not-exist-xbmc-test/share", true), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt", "b.txt"}), Names(list));
}

// A link back to the filesystem root is caught by the root's inode key even though
// stripping the trailing slash leaves no path text for it.
TEST_F(TestFileOperationsFillFileItemList, ALinkToTheFilesystemRootIsNotFollowed)
{
  const std::string loop{URIUtils::AddFileToFolder(m_root, "loop/")};
  // the link itself cannot carry a trailing slash
  const std::filesystem::path loopPath{
      CSpecialProtocol::TranslatePath(URIUtils::AddFileToFolder(m_root, "loop"))};
  // RemoveRecursive follows the link, so the symlink itself has to go first.
  struct LinkGuard
  {
    ~LinkGuard()
    {
      std::error_code error;
      std::filesystem::remove(path, error);
    }
    std::filesystem::path path;
  };
  [[maybe_unused]] const LinkGuard guard{loopPath};

  std::error_code error;
  std::filesystem::create_directory_symlink(std::filesystem::path{"/"}, loopPath, error);
  ASSERT_FALSE(error) << error.message();

  // Seed the listings so the recursion never enumerates the real root: / holds a file
  // and the link, the link holds a second file and the root again
  CFileItemList rootItems;
  rootItems.Add(std::make_shared<CFileItem>("/a.txt", false));
  rootItems.Add(std::make_shared<CFileItem>(loop, true));
  g_directoryCache.SetDirectory(CURL("/"), rootItems, XFILE::CacheType::ALWAYS);

  CFileItemList loopItems;
  loopItems.Add(std::make_shared<CFileItem>(URIUtils::AddFileToFolder(loop, "b.txt"), false));
  loopItems.Add(std::make_shared<CFileItem>(std::string{"/"}, true));
  g_directoryCache.SetDirectory(CURL(loop), loopItems, XFILE::CacheType::ALWAYS);

  struct CacheGuard
  {
    ~CacheGuard()
    {
      g_directoryCache.ClearDirectory(CURL("/"));
      g_directoryCache.ClearDirectory(CURL(loop));
    }
    std::string loop;
  };
  [[maybe_unused]] const CacheGuard cacheGuard{loop};

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams("/", true), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt"}), Names(list));
}

// Two sources pointing at the filesystem root both list: the root's path key has to be
// removed when its listing returns, which a key stripped to nothing never is.
TEST_F(TestFileOperationsFillFileItemList, ASecondSourceForTheFilesystemRootIsListed)
{
  const std::string parent{URIUtils::AddFileToFolder(m_root, "parent/")};
  const std::filesystem::path parentPath{
      CSpecialProtocol::TranslatePath(URIUtils::AddFileToFolder(m_root, "parent"))};
  std::error_code error;
  std::filesystem::create_directory(parentPath, error);
  ASSERT_FALSE(error) << error.message();

  CFileItemList parentItems;
  parentItems.Add(std::make_shared<CFileItem>(std::string{"/"}, true));
  parentItems.Add(std::make_shared<CFileItem>(std::string{"/"}, true));
  g_directoryCache.SetDirectory(CURL(parent), parentItems, XFILE::CacheType::ALWAYS);

  CFileItemList rootItems;
  rootItems.Add(std::make_shared<CFileItem>("/a.txt", false));
  g_directoryCache.SetDirectory(CURL("/"), rootItems, XFILE::CacheType::ALWAYS);

  struct CacheGuard
  {
    ~CacheGuard()
    {
      g_directoryCache.ClearDirectory(CURL(parent));
      g_directoryCache.ClearDirectory(CURL("/"));
    }
    std::string parent;
  };
  [[maybe_unused]] const CacheGuard cacheGuard{parent};

  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(DirectoryParams(parent, true), list));

  EXPECT_EQ((std::vector<std::string>{"a.txt", "a.txt"}), Names(list));
}

// Exclusions are matched against the path an item is reached through, so a sibling alias
// has to list even where an alias of the same directory was traversed before it.
TEST_F(TestFileOperationsFillFileItemList, ASiblingAliasIsListedWhenTheFirstAliasExcludesAFile)
{
  Touch("z/song.mp3");

  const std::string zed{URIUtils::AddFileToFolder(m_root, "z")};
  const std::string alias{URIUtils::AddFileToFolder(m_root, "a")};
  const std::filesystem::path aliasPath{CSpecialProtocol::TranslatePath(alias)};
  struct LinkGuard
  {
    ~LinkGuard()
    {
      std::error_code error;
      std::filesystem::remove(path, error);
    }
    std::filesystem::path path;
  };
  [[maybe_unused]] const LinkGuard linkGuard{aliasPath};

  std::error_code error;
  std::filesystem::create_directory_symlink(
      std::filesystem::path{CSpecialProtocol::TranslatePath(zed)}, aliasPath, error);
  ASSERT_FALSE(error) << error.message();

  CAdvancedSettings& advanced{*CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()};
  struct ExclusionsGuard
  {
    ~ExclusionsGuard() { advanced->m_audioExcludeFromListingRegExps = previous; }
    CAdvancedSettings* advanced;
    std::vector<std::string> previous;
  };
  const ExclusionsGuard exclusionsGuard{&advanced, advanced.m_audioExcludeFromListingRegExps};
  advanced.m_audioExcludeFromListingRegExps = {"/a/song[.]mp3$"};

  CVariant params{DirectoryParams(m_root, true)};
  params["media"] = "music";
  CFileItemList list;
  ASSERT_TRUE(CFileOperations::FillFileItemList(params, list));

  EXPECT_EQ((std::vector<std::string>{"song.mp3"}), Names(list));
}
#endif
