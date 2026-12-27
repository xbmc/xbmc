/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "filesystem/File.h"
#include "music/tags/MusicInfoTag.h"
#include "music/tags/MusicInfoTagLoaderFFmpeg.h"
#include "test/TestUtils.h"

#include <string>

#include <gtest/gtest.h>

using namespace MUSIC_INFO;

TEST(TestMusicInfoTagLoaderFFmpeg, GivesUpOnAnEmptyFile)
{
  XFILE::CFile* file = XBMC_CREATETEMPFILE(".dsf");
  ASSERT_NE(nullptr, file);
  file->Close();

  CMusicInfoTag tag;
  CMusicInfoTagLoaderFFmpeg loader;
  EXPECT_FALSE(loader.Load(XBMC_TEMPFILEPATH(file), tag, nullptr));
  XBMC_DELETETEMPFILE(file);
}

TEST(TestMusicInfoTagLoaderFFmpeg, FindsNoTagsWithoutAStream)
{
  // an MPEG-PS pack header and a video packet, which FFmpeg opens without adding a stream
  std::string data{"\x00\x00\x01\xba\x44\x00\x04\x00\x04\x01\x01\x89\xc3\xf8"
                   "\x00\x00\x01\xe0\x00\x22\x80\x00\x00",
                   23};
  data.append(31, '\xff');

  XFILE::CFile* file = XBMC_CREATETEMPFILE(".dsf");
  ASSERT_NE(nullptr, file);
  ASSERT_EQ(static_cast<ssize_t>(data.size()), file->Write(data.data(), data.size()));
  file->Close();

  CMusicInfoTag tag;
  CMusicInfoTagLoaderFFmpeg loader;
  EXPECT_TRUE(loader.Load(XBMC_TEMPFILEPATH(file), tag, nullptr));
  EXPECT_FALSE(tag.Loaded());
  XBMC_DELETETEMPFILE(file);
}
