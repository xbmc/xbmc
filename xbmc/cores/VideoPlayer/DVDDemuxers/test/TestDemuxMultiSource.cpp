/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"
#include "cores/VideoPlayer/DVDDemuxers/DemuxMultiSource.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamFile.h"
#include "cores/VideoPlayer/DVDInputStreams/InputStreamMultiSource.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "utils/URIUtils.h"

#include <memory>
#include <set>
#include <string>

#include <gtest/gtest.h>

namespace
{
std::string TestFile(const std::string& name)
{
  return URIUtils::AddFileToFolder("special://xbmc/xbmc/cores/VideoPlayer/test/testdata", name);
}

//! A file that can't be seeked in, as one in an archive that vfs.libarchive opens
class CFileThatCantBeSeeked : public CDVDInputStreamFile
{
public:
  explicit CFileThatCantBeSeeked(const std::string& path)
    : CDVDInputStreamFile(CFileItem{path, false}, 0)
  {
  }

  int64_t Seek(int64_t offset, int whence) override
  {
    return whence == DVDSTREAM_SEEK_POSSIBLE ? 0 : CDVDInputStreamFile::Seek(offset, whence);
  }
};

//! The test MKV, which can be seeked in
std::shared_ptr<CDVDInputStream> SeekableVideo()
{
  return std::make_shared<CDVDInputStreamFile>(CFileItem{TestFile("h264_8bit_320x240.mkv"), false},
                                               0);
}

//! A video played with another file beside it, as with its external audio
class CVideoWithAnExternalFile : public CInputStreamMultiSource
{
public:
  explicit CVideoWithAnExternalFile(const std::shared_ptr<CDVDInputStream>& video)
    : CInputStreamMultiSource(nullptr, CFileItem{video->GetFileName(), false}, {})
  {
    m_InputStreams = {video, std::make_shared<CDVDInputStreamFile>(
                                 CFileItem{TestFile("letterbox_320x240_bars40.mp4"), false}, 0)};
    for (const auto& input : m_InputStreams)
      input->Open();
  }
};

//! The demuxers of the first packets read. A file that ends gives no packet, and the others are
//! read on.
std::set<int64_t> DemuxersRead(CDemuxMultiSource& demuxer)
{
  std::set<int64_t> demuxers;
  for (int i = 0; i < 50; ++i)
  {
    DemuxPacket* packet{demuxer.Read()};
    if (!packet)
      continue;
    if (packet->iStreamId >= 0)
      demuxers.insert(packet->demuxerId);
    CDVDDemuxUtils::FreeDemuxPacket(packet);
  }
  return demuxers;
}
} // namespace

// Where the video can't go, the files played with it stay with it
TEST(TestDemuxMultiSource, AVideoThatCantBeSeekedInIsStillReadAfterASeek)
{
  CDemuxMultiSource demuxer;
  ASSERT_TRUE(demuxer.Open(std::make_shared<CVideoWithAnExternalFile>(
      std::make_shared<CFileThatCantBeSeeked>(TestFile("h264_8bit_320x240.mkv")))));

  double start{0};
  EXPECT_FALSE(demuxer.SeekTime(500, false, &start));
  EXPECT_EQ(2u, DemuxersRead(demuxer).size());
}

// Past the end every file ends, and none plays on from where it was
TEST(TestDemuxMultiSource, NothingIsReadAfterASeekPastTheEnd)
{
  CDemuxMultiSource demuxer;
  ASSERT_TRUE(demuxer.Open(std::make_shared<CVideoWithAnExternalFile>(SeekableVideo())));

  double start{0};
  demuxer.SeekTime(3600000, false, &start);
  EXPECT_TRUE(DemuxersRead(demuxer).empty());
}

// Before the start every file goes back to it and is read on
TEST(TestDemuxMultiSource, EveryFileIsReadAfterASeekBeforeTheStart)
{
  CDemuxMultiSource demuxer;
  ASSERT_TRUE(demuxer.Open(std::make_shared<CVideoWithAnExternalFile>(SeekableVideo())));

  double start{0};
  EXPECT_TRUE(demuxer.SeekTime(-1000, false, &start));
  EXPECT_EQ(2u, DemuxersRead(demuxer).size());
}

// A seek is offered as the video's file allows, whatever the files played with it allow
TEST(TestDemuxMultiSource, ASeekIsOfferedWhereTheVideoCanBeSeekedIn)
{
  CDemuxMultiSource seekable;
  ASSERT_TRUE(seekable.Open(std::make_shared<CVideoWithAnExternalFile>(SeekableVideo())));
  EXPECT_TRUE(seekable.CanSeek());

  CDemuxMultiSource notSeekable;
  ASSERT_TRUE(notSeekable.Open(std::make_shared<CVideoWithAnExternalFile>(
      std::make_shared<CFileThatCantBeSeeked>(TestFile("h264_8bit_320x240.mkv")))));
  EXPECT_FALSE(notSeekable.CanSeek());
}
