/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDFactoryInputStream.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStream.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamFile.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/URIUtils.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace
{
//! A test file by a path with a protocol, as a file on a share is
std::string PathWithProtocol(const std::string& name)
{
  return URIUtils::AddFileToFolder("special://xbmc/xbmc/cores/VideoPlayer/test/testdata", name);
}

//! The URL FFmpeg is given for a file opened, for its details (a probe) or to play it
std::string UrlGivenToFFmpeg(const std::shared_ptr<CDVDInputStream>& input, bool fileinfo)
{
  if (!input || !input->Open())
    return "(not opened)";

  CDVDDemuxFFmpeg demuxer;
  if (!demuxer.Open(input, fileinfo) || !demuxer.m_pFormatContext || !demuxer.m_pFormatContext->url)
    return "(not demuxed)";

  return demuxer.m_pFormatContext->url;
}

std::string UrlGivenToFFmpeg(const std::string& path, bool fileinfo)
{
  return UrlGivenToFFmpeg(
      CDVDFactoryInputStream::CreateInputStream(nullptr, CFileItem{path, false}), fileinfo);
}

//! The test MP4, read by the path a file on a share with user details has
class CMp4OnAShare : public CDVDInputStreamFile
{
public:
  CMp4OnAShare()
    : CDVDInputStreamFile(CFileItem{PathWithProtocol("letterbox_320x240_bars40.mp4"), false}, 0)
  {
  }

  std::string GetFileName() override { return "smb://user:password@server/share/file.mp4"; }
};

//! 3 s of H.264 at 10 fps, with a keyframe every second
class CTransportStreamFile : public CDVDInputStreamFile
{
public:
  CTransportStreamFile()
    : CDVDInputStreamFile(CFileItem{PathWithProtocol("h264_64x64_start_50000.7.ts"), false}, 0)
  {
  }

  // the demuxer can't rewind to play a file that it has buffered whole
  int GetBlockSize() override { return 4096; }

  int64_t Seek(int64_t offset, int whence) override
  {
    return m_lost ? -1 : CDVDInputStreamFile::Seek(offset, whence);
  }
  int64_t GetLength() override { return m_lost ? -1 : CDVDInputStreamFile::GetLength(); }
  void Close() override
  {
    m_closed = true;
    CDVDInputStreamFile::Close();
  }

  bool m_lost{false};
  bool m_closed{false};
};

//! The DTS of the next packet with data, in seconds
double NextDts(CDVDDemuxFFmpeg& demuxer)
{
  double dts = DVD_NOPTS_VALUE;
  for (int i = 0; i < 100 && dts == DVD_NOPTS_VALUE; ++i)
  {
    DemuxPacket* packet = demuxer.Read();
    if (!packet)
      break;
    if (packet->iSize > 0)
      dts = packet->dts;
    CDVDDemuxUtils::FreeDemuxPacket(packet);
  }
  return dts / DVD_TIME_BASE;
}
} // namespace

TEST(TestDVDDemuxFFmpeg, AnMp4ProbedByAPathWithAProtocolIsGivenToFFmpegAsALocalFile)
{
  const std::string url{UrlGivenToFFmpeg(PathWithProtocol("letterbox_320x240_bars40.mp4"), true)};

  EXPECT_EQ("//xbmc/xbmc/cores/VideoPlayer/test/testdata/letterbox_320x240_bars40.mp4", url);
  // so that FFmpeg doesn't walk the file's index to size its buffers for a network protocol
  EXPECT_STREQ("file", avio_find_protocol_name(url.c_str()));

  // and without user details
  EXPECT_EQ("//server/share/file.mp4", UrlGivenToFFmpeg(std::make_shared<CMp4OnAShare>(), true));
}

TEST(TestDVDDemuxFFmpeg, AnMp4OpenedToPlayOrAnotherFormatProbedKeepsItsPath)
{
  const std::string mp4{PathWithProtocol("letterbox_320x240_bars40.mp4")};
  EXPECT_EQ(mp4, UrlGivenToFFmpeg(mp4, false));

  const std::string mkv{PathWithProtocol("h264_8bit_320x240.mkv")};
  EXPECT_EQ(mkv, UrlGivenToFFmpeg(mkv, true));
}

TEST(TestDVDDemuxFFmpeg, ATransportStreamStartsAtZeroAndSeeksToTheTimeAskedFor)
{
  const auto input = std::make_shared<CTransportStreamFile>();
  ASSERT_TRUE(input->Open());
  CDVDDemuxFFmpeg demuxer;
  ASSERT_TRUE(demuxer.Open(input, false));

  EXPECT_NEAR(0.0, NextDts(demuxer), 0.001);

  ASSERT_TRUE(demuxer.SeekTime(1500, true));
  EXPECT_NEAR(1.5, NextDts(demuxer), 0.001);
}

TEST(TestDVDDemuxFFmpeg, AFailedSeekInATransportStreamIsTheEndOnlyPastItsDuration)
{
  const auto input = std::make_shared<CTransportStreamFile>();
  ASSERT_TRUE(input->Open());
  CDVDDemuxFFmpeg demuxer;
  ASSERT_TRUE(demuxer.Open(input, false));
  ASSERT_NEAR(0.0, NextDts(demuxer), 0.001);
  input->m_lost = true;
  input->m_closed = false;

  EXPECT_FALSE(demuxer.SeekTime(1500, true));
  EXPECT_FALSE(input->m_closed);

  EXPECT_FALSE(demuxer.SeekTime(4000, true));
  EXPECT_TRUE(input->m_closed);
}
