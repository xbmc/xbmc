/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/bluray/BitReader.h"
#include "filesystem/bluray/M2TSParser.h"
#include "filesystem/bluray/MPLSParser.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "test/TestUtils.h"
#include "utils/URIUtils.h"

#include <chrono>
#include <limits>
#include <map>
#include <ranges>
#include <string>

#include <gtest/gtest.h>

TEST(TestBitReader, General)
{
  std::vector<std::byte> data{std::byte{0xAA}, std::byte{0x55}, std::byte{0b00010010},
                              std::byte{0b00010010}, std::byte{0xFF}};
  BitReader br(data);
  EXPECT_EQ(br.ReadBits(4), 0xA);
  EXPECT_EQ(br.ReadBits(8), 0xA5);
  br.SkipBits(4);
  EXPECT_EQ(br.ReadUE(), 8); // 0001001b = 8
  br.ByteAlign();
  EXPECT_EQ(br.ReadSE(), -4); // 0001001b = -4
  br.ByteAlign();

  EXPECT_THROW(br.ReadBits(64), std::out_of_range); // max 32
  EXPECT_THROW(br.ReadBits(16), std::out_of_range); // only 8 bits left
}

TEST(TestBytes, General)
{
  std::vector<std::byte> data{std::byte{0xAA}, std::byte{0x55}, std::byte{0xAA}, std::byte{0x55},
                              std::byte{0xAA}, std::byte{0x55}, std::byte{0xAA}, std::byte{0x55}};

  EXPECT_EQ(GetByte(data, 0), 0xAA);
  EXPECT_EQ(GetWord(data, 0), 0xAA55);
  EXPECT_EQ(GetDWord(data, 0), 0xAA55AA55);
  EXPECT_EQ(GetQWord(data, 0), 0xAA55AA55AA55AA55);

  EXPECT_THROW(GetByte(data, 8), std::out_of_range);
  EXPECT_THROW(GetWord(data, 7), std::out_of_range);
  EXPECT_THROW(GetDWord(data, 5), std::out_of_range);
  EXPECT_THROW(GetQWord(data, 1), std::out_of_range);

  // An offset read from a file can name anything, including one that would wrap the check
  constexpr unsigned int top{std::numeric_limits<unsigned int>::max()};
  EXPECT_THROW(GetByte(data, top), std::out_of_range);
  EXPECT_THROW(GetWord(data, top - 1), std::out_of_range);
  EXPECT_THROW(GetDWord(data, top - 3), std::out_of_range);
  EXPECT_THROW(GetQWord(data, top - 7), std::out_of_range);
  EXPECT_THROW(GetString(data, top, 1), std::out_of_range);
  EXPECT_THROW(GetString(data, 0, top), std::out_of_range);

  EXPECT_EQ(GetBits(0x12345678, 24, 4), 3);
  EXPECT_EQ(GetBits(0x12345678, 32, 32), 0x12345678); // fast return
  EXPECT_EQ(GetBits64(0x123456789ABCDEF0, 56, 4), 3);
  EXPECT_EQ(GetBits64(0x123456789ABCDEF0, 64, 64), 0x123456789ABCDEF0); // fast return

  EXPECT_THROW(GetBits(0x12345678, 28, 32), std::out_of_range);
  EXPECT_THROW(GetBits(0x12345678, 36, 32), std::out_of_range);
  EXPECT_THROW(GetBits(0x12345678, 32, 0), std::out_of_range);
  EXPECT_THROW(GetBits64(0x12345678ABCDEF0, 60, 64), std::out_of_range);
  EXPECT_THROW(GetBits64(0x12345678ABCDEF0, 68, 64), std::out_of_range);
  EXPECT_THROW(GetBits64(0x12345678ABCDEF0, 64, 0), std::out_of_range);
}

TEST(TestMPLSParser, InvalidExtensionDataIsIgnored)
{
  // Léon (2in1 UHD), whose ExtensionData_start_address points into its sub-path
  CURL url;
  url.SetProtocol("bluray");
  url.SetHostName(XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/"));

  XFILE::BlurayPlaylistInformation playlist;
  std::map<unsigned int, XFILE::ClipInformation> clipCache;
  ASSERT_TRUE(
      XFILE::CMPLSParser::ReadMPLS(url, 888, playlist, clipCache, XFILE::StreamDetails::DEFER));
  EXPECT_EQ(playlist.playItems.size(), 9);
  EXPECT_EQ(playlist.subPlayItems.size(), 9);
  EXPECT_EQ(playlist.chapters.size(), 16);
  EXPECT_EQ(playlist.duration, std::chrono::milliseconds{6567556});
  EXPECT_TRUE(playlist.extensionSubPlayItems.empty());

  // As 888, but pointing past the end of the playlist rather than into it
  playlist = {};
  ASSERT_TRUE(
      XFILE::CMPLSParser::ReadMPLS(url, 889, playlist, clipCache, XFILE::StreamDetails::DEFER));
  EXPECT_EQ(playlist.playItems.size(), 9);
  EXPECT_TRUE(playlist.extensionSubPlayItems.empty());

  // As 888, but with an extension sub-path whose clip name is not a number
  playlist = {};
  ASSERT_TRUE(
      XFILE::CMPLSParser::ReadMPLS(url, 890, playlist, clipCache, XFILE::StreamDetails::DEFER));
  EXPECT_EQ(playlist.playItems.size(), 9);
  EXPECT_TRUE(playlist.extensionSubPlayItems.empty());
}

TEST(TestM2TSParser, General)
{
  XFILE::StreamMap streams;
  EXPECT_EQ(XFILE::CM2TSParser::GetStreamsFromFile(
                XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/"), 1, "M2TS", streams),
            true);
  if (!streams.empty())
  {
    const auto videoStreams{XFILE::CM2TSParser::GetVideoStreams(streams)};
    EXPECT_EQ(videoStreams.size(), 1);
    if (videoStreams.size() == 1)
    {
      const auto& v{videoStreams[0].get()};
      EXPECT_EQ(v.width, 3840);
      EXPECT_EQ(v.height, 2160);
      EXPECT_EQ(v.dolbyVision, true);
      EXPECT_EQ(v.streamType, XFILE::ENCODING_TYPE::VIDEO_HEVC);
    }
    const auto audioStreams{XFILE::CM2TSParser::GetAudioStreams(streams)};
    EXPECT_EQ(audioStreams.size(), 4);
    if (audioStreams.size() == 4)
    {
      auto& a{audioStreams[0].get()};
      EXPECT_EQ(a.isAtmos, true);
      EXPECT_EQ(a.streamType, XFILE::ENCODING_TYPE::AUDIO_TRUHD);
      a = audioStreams[1].get();
      EXPECT_EQ(a.channels, 2);
      EXPECT_EQ(a.isAtmos, false);
      EXPECT_EQ(a.streamType, XFILE::ENCODING_TYPE::AUDIO_AC3);
      a = audioStreams[2].get();
      EXPECT_EQ(a.channels, 6);
      EXPECT_EQ(a.isAtmos, false);
      EXPECT_EQ(a.streamType, XFILE::ENCODING_TYPE::AUDIO_AC3);
      a = audioStreams[3].get();
      EXPECT_EQ(a.channels, 6);
      EXPECT_EQ(a.isAtmos, false);
      EXPECT_EQ(a.streamType, XFILE::ENCODING_TYPE::AUDIO_AC3);
    }
    const auto subtitleStreams{XFILE::CM2TSParser::GetSubtitleStreams(streams)};
    EXPECT_EQ(subtitleStreams.size(), 4);
  }
}

TEST(TestM2TSParser, FmtsClipIsReadFromItsFmtsFile)
{
  const std::string disc{CSpecialProtocol::TranslatePath("special://temp/TestM2TSParser/Fmts/")};
  XFILE::CDirectory::RemoveRecursive(disc);
  const std::string stream{URIUtils::AddFileToFolder(disc, "BDMV", "STREAM")};
  ASSERT_TRUE(XFILE::CDirectory::Create(URIUtils::AddFileToFolder(disc, "BDMV")));
  ASSERT_TRUE(XFILE::CDirectory::Create(stream));
  ASSERT_TRUE(
      XFILE::CFile::Copy(XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/BDMV/STREAM/00001.m2ts"),
                         URIUtils::AddFileToFolder(stream, "00001.fmts")));
  {
    // Empty, so it gives no streams
    XFILE::CFile file;
    ASSERT_TRUE(file.OpenForWrite(URIUtils::AddFileToFolder(stream, "00001.m2ts"), true));
  }

  XFILE::StreamMap streams;
  const bool found{XFILE::CM2TSParser::GetStreamsFromFile(disc, 1, "FMTS", streams)};
  XFILE::CDirectory::RemoveRecursive(disc);

  EXPECT_TRUE(found);
  EXPECT_FALSE(streams.empty());
}

TEST(TestM2TSParser, FmtsClipWithoutAnFmtsFileIsReadFromItsM2tsFile)
{
  XFILE::StreamMap streams;
  EXPECT_TRUE(XFILE::CM2TSParser::GetStreamsFromFile(
      XBMC_REF_FILE_PATH("xbmc/utils/test/data/bluray/"), 1, "FMTS", streams));
  EXPECT_FALSE(streams.empty());
}
