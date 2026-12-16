/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "interfaces/json-rpc/FileOperations.h"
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
#endif
