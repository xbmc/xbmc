/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"

#include <string>

#include <Neptune/Source/Core/NptFile.h>
#include <gtest/gtest.h>

namespace
{
class TestNptXbmcFile : public testing::Test
{
protected:
  TestNptXbmcFile() { m_substitutions.clear(); }
  ~TestNptXbmcFile() override { m_substitutions = m_previous; }

  CAdvancedSettings::StringMapping& m_substitutions{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_pathSubstitutions};
  const CAdvancedSettings::StringMapping m_previous{m_substitutions};
};
} // namespace

TEST_F(TestNptXbmcFile, OpenUsesSubstitutedProtocol)
{
  const std::string local = XBMC_REF_FILE_PATH("/xbmc/filesystem/test/reffile.txt");
  // library:// is not supported by CFileFactory. Unlike an NFS or SMB URL,
  // this exercises the protocol change without requiring a network service.
  const char* const source = "library://fixture/reffile.txt";
  m_substitutions.emplace_back(source, local);

  NPT_FileInfo info;
  ASSERT_EQ(NPT_SUCCESS, NPT_File::GetInfo(source, &info));
  ASSERT_GT(info.m_Size, 5u);

  NPT_File file(source);
  ASSERT_EQ(NPT_SUCCESS, file.Open(NPT_FILE_OPEN_MODE_READ));
  NPT_InputStreamReference stream;
  ASSERT_EQ(NPT_SUCCESS, file.GetInputStream(stream));
  char buffer[5]{};
  NPT_Size read = 0;
  ASSERT_EQ(NPT_SUCCESS, stream->Read(buffer, sizeof(buffer), &read));
  ASSERT_EQ(sizeof(buffer), read);
  EXPECT_EQ("About", std::string(buffer, sizeof(buffer)));
}

TEST_F(TestNptXbmcFile, OpenWithoutSubstitution)
{
  const std::string local = XBMC_REF_FILE_PATH("/xbmc/filesystem/test/reffile.txt");
  NPT_File file(local.c_str());
  EXPECT_EQ(NPT_SUCCESS, file.Open(NPT_FILE_OPEN_MODE_READ));

  NPT_File unsupported("library://fixture/reffile.txt");
  EXPECT_EQ(NPT_ERROR_NO_SUCH_FILE, unsupported.Open(NPT_FILE_OPEN_MODE_READ));
}
