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
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"

#include "platform/posix/filesystem/SMBDirectory.h"
#include "platform/posix/filesystem/SMBFile.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <libsmbclient.h>
#include <unistd.h>

using namespace XFILE;

/*
 Against a real SMB server, where KODI_TEST_SMB_ROOT names a folder of a share that the tests may
 write to, as smb://user:password@server/share/folder/. Each test works in a folder of its own
 there, which it removes.
*/
namespace
{
constexpr size_t FILES = 6;
constexpr size_t FILE_SIZE = 300 * 1024 + 17;

std::string Root()
{
  const char* root = std::getenv("KODI_TEST_SMB_ROOT");
  return root ? root : "";
}

uint8_t ByteOf(size_t file, size_t offset)
{
  return static_cast<uint8_t>((offset * 31 + file * 7 + offset / 4096) & 0xff);
}

class TestSMBServer : public testing::Test
{
protected:
  void SetUp() override
  {
    if (Root().empty())
      GTEST_SKIP() << "KODI_TEST_SMB_ROOT names no share folder to test in";

    // a folder of this run's own, removed only by it
    const std::string folder = URIUtils::AddFileToFolder(
        Root(), StringUtils::Format("kodi-test-{}-{}", StringUtils::CreateUUID(),
                                    testing::UnitTest::GetInstance()->current_test_info()->name()));
    ASSERT_TRUE(MakeFolder(folder)) << CURL::GetRedacted(folder) << " can't be made, or exists";
    m_folder = folder;
    URIUtils::AddSlashAtEnd(m_folder);

    for (size_t file = 0; file < FILES; ++file)
    {
      std::vector<uint8_t> content(FILE_SIZE);
      for (size_t offset = 0; offset < FILE_SIZE; ++offset)
        content[offset] = ByteOf(file, offset);
      CSMBFile writer;
      ASSERT_TRUE(writer.OpenForWrite(CURL{FilePath(file)}, true));
      size_t written = 0;
      while (written < content.size())
      {
        const ssize_t result = writer.Write(content.data() + written,
                                            std::min<size_t>(64 * 1024, FILE_SIZE - written));
        ASSERT_GT(result, 0);
        written += static_cast<size_t>(result);
      }
    }
  }

  void TearDown() override
  {
    if (m_folder.empty())
      return;
    CSMBFile file;
    for (size_t index = 0; index < FILES; ++index)
      file.Delete(CURL{FilePath(index)});
    CSMBDirectory directory;
    EXPECT_TRUE(directory.Remove(CURL{m_folder}));
  }

  // Makes folder, and fails where it exists, which CSMBDirectory::Create() takes for made
  static bool MakeFolder(const std::string& folder)
  {
    const CURL url = CSMB::GetResolvedUrl(CURL{folder});
    const std::string encoded = smb.URLEncode(url);
    const CSmbContextLease context = smb.GetContext(url);
    if (!context)
      return false;
    int result = -1;
    smb.Call(*context,
             [&](SMBCCTX* c) { result = smbc_getFunctionMkdir(c)(c, encoded.c_str(), 0); });
    return result == 0;
  }

  std::string FilePath(size_t file) const
  {
    return URIUtils::AddFileToFolder(m_folder, StringUtils::Format("file{}.bin", file));
  }

  //! Reads a file whole in chunks of chunkSize, and says whether it holds what was written
  static ::testing::AssertionResult ReadsBack(const std::string& path,
                                              size_t file,
                                              size_t chunkSize)
  {
    CSMBFile reader;
    if (!reader.Open(CURL{path}))
      return ::testing::AssertionFailure() << "can't open " << CURL::GetRedacted(path);
    if (reader.GetLength() != static_cast<int64_t>(FILE_SIZE))
      return ::testing::AssertionFailure() << "length " << reader.GetLength();

    std::vector<uint8_t> buffer(chunkSize);
    size_t offset = 0;
    while (true)
    {
      const ssize_t result = reader.Read(buffer.data(), buffer.size());
      if (result < 0)
        return ::testing::AssertionFailure() << "read failed at " << offset << ", errno " << errno;
      if (result == 0)
        break;
      for (ssize_t i = 0; i < result; ++i, ++offset)
        if (buffer[i] != ByteOf(file, offset))
          return ::testing::AssertionFailure() << "wrong byte at " << offset;
    }
    if (offset != FILE_SIZE)
      return ::testing::AssertionFailure() << "read " << offset << " bytes";
    return ::testing::AssertionSuccess();
  }

  std::string m_folder;
};
} // namespace

TEST_F(TestSMBServer, AFolderWrittenIsListedStatedAndReadBack)
{
  CSMBDirectory directory;
  CFileItemList items;
  ASSERT_TRUE(directory.GetDirectory(CURL{m_folder}, items));
  ASSERT_EQ(static_cast<int>(FILES), items.Size());

  std::map<std::string, int64_t> listed;
  for (const auto& item : items)
    listed[item->GetLabel()] = item->GetSize();
  for (size_t file = 0; file < FILES; ++file)
  {
    const std::string name = StringUtils::Format("file{}.bin", file);
    ASSERT_TRUE(listed.contains(name)) << name;
    EXPECT_EQ(static_cast<int64_t>(FILE_SIZE), listed[name]);

    CSMBFile stat;
    struct __stat64 info = {};
    ASSERT_EQ(0, stat.Stat(CURL{FilePath(file)}, &info));
    EXPECT_EQ(static_cast<int64_t>(FILE_SIZE), info.st_size);
    EXPECT_TRUE(stat.Exists(CURL{FilePath(file)}));

    EXPECT_TRUE(ReadsBack(FilePath(file), file, 64 * 1024));
  }

  EXPECT_TRUE(directory.Exists(CURL{m_folder}));
  CSMBFile missing;
  EXPECT_FALSE(missing.Exists(CURL{URIUtils::AddFileToFolder(m_folder, "missing.bin")}));
}

TEST_F(TestSMBServer, AFileSeeksAndReadsWhereItWasTold)
{
  CSMBFile reader;
  ASSERT_TRUE(reader.Open(CURL{FilePath(2)}));
  std::array<uint8_t, 1000> buffer{};
  for (const int64_t offset : {int64_t{200000}, int64_t{12}, int64_t{FILE_SIZE - 1000}})
  {
    ASSERT_EQ(offset, reader.Seek(offset, SEEK_SET));
    ASSERT_EQ(static_cast<ssize_t>(buffer.size()), reader.Read(buffer.data(), buffer.size()));
    for (size_t i = 0; i < buffer.size(); ++i)
      ASSERT_EQ(ByteOf(2, offset + i), buffer[i]) << "at " << offset + i;
  }
  EXPECT_EQ(0, reader.Read(buffer.data(), buffer.size()));
}
