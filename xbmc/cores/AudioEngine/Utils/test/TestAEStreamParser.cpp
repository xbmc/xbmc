/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEStreamInfo.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
constexpr unsigned int CORE_SIZE = 2012;
constexpr unsigned int HD_SIZE = 1000;
//! Bytes handed to the parser per call, smaller than any frame here. The parser buffers what it is
//! given and hands out one frame per call, so a stream given in one call yields only its first
//! frame and the rest are never checked.
constexpr size_t PACKET_SIZE = 1000;

//! A 16-bit big-endian DTS core frame: 512 samples, 48 kHz, 5.1.
std::vector<uint8_t> CoreFrame()
{
  std::vector<uint8_t> frame(CORE_SIZE, 0);
  const uint8_t header[] = {0x7F, 0xFE, 0x80, 0x01, 0x00, 0x3C, 0x7D, 0xB2, 0x77, 0x00, 0x02};
  std::copy(std::begin(header), std::end(header), frame.begin());
  return frame;
}

//! A DTS-HD extension substream carrying XLL, so the frame is DTS-HD MA.
std::vector<uint8_t> HdExtension()
{
  std::vector<uint8_t> ext(HD_SIZE, 0);
  const uint8_t header[] = {0x64, 0x58, 0x20, 0x25, 0x00, 0x01, 0xE0, 0x7C, 0xE0};
  std::copy(std::begin(header), std::end(header), ext.begin());
  const uint8_t xll[] = {0x41, 0xA2, 0x95, 0x47};
  std::copy(std::begin(xll), std::end(xll), ext.begin() + 16);
  return ext;
}

//! A DTS-HD extension substream whose asset starts with no sync the parser knows.
std::vector<uint8_t> UnknownExtension()
{
  std::vector<uint8_t> ext = HdExtension();
  const uint8_t unknown[] = {0xF0, 0xC7, 0x89, 0x11};
  std::copy(std::begin(unknown), std::end(unknown), ext.begin() + 16);
  return ext;
}

//! A DTS-HD MA extension at peak bit rate, where an XLL frame straddles the substream frame: the
//! word after the header is XLL payload, here one that happens to read as the XCH sync.
std::vector<uint8_t> StraddlingExtension()
{
  std::vector<uint8_t> ext = HdExtension();
  const uint8_t xchLookalike[] = {0x5A, 0x5A, 0x5A, 0x5A};
  std::copy(std::begin(xchLookalike), std::end(xchLookalike), ext.begin() + 16);
  return ext;
}

std::vector<uint8_t> StraddlingFrame()
{
  std::vector<uint8_t> frame = CoreFrame();
  const std::vector<uint8_t> ext = StraddlingExtension();
  frame.insert(frame.end(), ext.begin(), ext.end());
  return frame;
}

std::vector<uint8_t> MaFrame()
{
  std::vector<uint8_t> frame = CoreFrame();
  const std::vector<uint8_t> ext = HdExtension();
  frame.insert(frame.end(), ext.begin(), ext.end());
  return frame;
}

void Append(std::vector<uint8_t>& stream, const std::vector<uint8_t>& bytes)
{
  stream.insert(stream.end(), bytes.begin(), bytes.end());
}

//! The type the parser reported for every frame it handed out, fed at most \p chunk bytes a call.
std::vector<CAEStreamInfo::DataType> Parse(std::vector<uint8_t> stream,
                                           size_t chunk = SIZE_MAX,
                                           bool knownMa = false)
{
  CAEStreamParser parser;
  parser.SetDTSHDMA(knownMa);
  std::vector<CAEStreamInfo::DataType> types;
  size_t pos = 0;
  while (pos < stream.size())
  {
    uint8_t* out = nullptr;
    unsigned int outSize = 0;
    const size_t available = std::min(chunk, stream.size() - pos);
    const int used =
        parser.AddData(stream.data() + pos, static_cast<unsigned int>(available), &out, &outSize);
    // AddData() hands each frame out in a buffer allocated with new[], which the caller owns.
    const std::unique_ptr<uint8_t[]> packet(out);
    if (outSize > 0)
      types.push_back(parser.GetDataType());
    if (used <= 0 && outSize == 0)
      break;
    pos += used;
  }
  return types;
}
} // namespace

//! After a flush the first bytes can hold a core frame cut from its extension. Taking it as a
//! plain DTS stream reconfigures the output twice - to DTS, then back to DTS-HD MA - and the
//! receiver has to acquire the format again for nothing.
TEST(TestAEStreamParser, ACoreFrameNotFollowedByASyncIsNotTakenAsTheStream)
{
  std::vector<uint8_t> stream = CoreFrame();
  Append(stream, {0x1C, 0x4A, 0x40, 0xA6, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88});
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, PACKET_SIZE);

  ASSERT_EQ(4u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

//! After a lost sync there is no previous type to fall back on, and a stream without a type has no
//! frame duration, which ActiveAE cannot buffer.
TEST(TestAEStreamParser, AnExtensionWithAnUnknownAssetIsNotTakenAsTheStream)
{
  std::vector<uint8_t> stream = CoreFrame();
  Append(stream, UnknownExtension());
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, PACKET_SIZE);

  ASSERT_EQ(4u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

TEST(TestAEStreamParser, AnExtensionSplitBeforeItsAssetIsStillDetected)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + 12);

  ASSERT_EQ(4u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

TEST(TestAEStreamParser, ADtsHdMaStreamIsDetectedFromItsFirstFrame)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, PACKET_SIZE);

  ASSERT_EQ(4u, types.size());
  EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, types.front());
}

TEST(TestAEStreamParser, ACoreOnlyStreamIsStillDts)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, CoreFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, PACKET_SIZE);

  // The last frame is held until the bytes after it show whether DTS-HD follows.
  ASSERT_EQ(3u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTS_512, type);
}

//! At peak bit rate the word after an MA extension header can be XLL payload that reads as the XCH
//! sync. Taking such frames as DTS-HD HRA packs 8320-byte MA frames into 8192-byte HRA bursts.
TEST(TestAEStreamParser, AnMaStreamStaysMaThroughXllPayloadThatLooksLikeXch)
{
  std::vector<uint8_t> stream = MaFrame();
  for (int i = 0; i < 4; ++i)
    Append(stream, StraddlingFrame());
  Append(stream, MaFrame());

  // One frame per call, as the demuxer delivers them.
  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + HD_SIZE);

  ASSERT_EQ(6u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

//! A resume or chapter jump can start inside a straddling run, before any XLL sync is seen. The
//! codec knows the stream is MA from the demuxer's profile and tells the parser.
TEST(TestAEStreamParser, AKnownMaStreamStartingInsideAStraddlingRunIsMa)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, StraddlingFrame());
  Append(stream, MaFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + HD_SIZE, true);

  ASSERT_EQ(5u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD_MA, type);
}

//! The MA latch must not catch a real DTS-HD HRA stream, which never carries an XLL sync.
TEST(TestAEStreamParser, ADtsHdHraStreamIsStillHra)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, StraddlingFrame());

  const std::vector<CAEStreamInfo::DataType> types = Parse(stream, CORE_SIZE + HD_SIZE);

  ASSERT_EQ(4u, types.size());
  for (const CAEStreamInfo::DataType type : types)
    EXPECT_EQ(CAEStreamInfo::STREAM_TYPE_DTSHD, type);
}

namespace
{
//! A plain 48 kHz 5.1 640 kbps AC-3 frame (2560 bytes) with a valid CRC-16.
std::vector<uint8_t> Ac3Frame640k()
{
  std::vector<uint8_t> frame(2560, 0);
  frame[0] = 0x0B;
  frame[1] = 0x77;
  frame[4] = 0x24; // fscod=0 (48 kHz), frmsizecod=36 (640 kbps -> 1280 words = 2560 bytes)
  frame[5] = 0x40; // bsid=8 (plain AC-3)
  frame[6] = 0xE1; // acmod=7 (3/2), lfeon=1 (5.1)
  // CRC-16-ANSI (0x8005) over bytes [2..2557] so TrySyncAC3()'s full-frame CRC check passes
  frame[frame.size() - 2] = 0x95;
  frame[frame.size() - 1] = 0xF2;
  return frame;
}

//! An E-AC-3 frame (48 kHz, 6 blocks, 5.1), either independent (strmtyp=0) or dependent (strmtyp=1).
std::vector<uint8_t> Eac3Frame(unsigned int bytes, bool dependent)
{
  std::vector<uint8_t> frame(bytes, 0);
  const unsigned int words = bytes / 2 - 1;
  frame[0] = 0x0B;
  frame[1] = 0x77;
  frame[2] = static_cast<uint8_t>((dependent ? 0x40 : 0x00) | ((words >> 8) & 0x07));
  frame[3] = static_cast<uint8_t>(words & 0xFF);
  frame[4] = 0x3F; // fscod=0 (48 kHz), numblkscod=3 (6 blocks), acmod=7, lfeon=1
  frame[5] = 0x80; // bsid=16 (E-AC-3)
  return frame;
}
//! Packet size and reported frame size for every packet, fed PACKET_SIZE bytes a call.
std::vector<std::pair<unsigned int, unsigned int>> FrameSizes(const std::vector<uint8_t>& stream,
                                                              CAEStreamInfo::DataType expectedType)
{
  CAEStreamParser parser;
  std::vector<std::pair<unsigned int, unsigned int>> sizes;
  std::vector<uint8_t> data = stream;
  size_t pos = 0;
  while (pos < data.size())
  {
    uint8_t* out = nullptr;
    unsigned int outSize = 0;
    const size_t available = std::min(PACKET_SIZE, data.size() - pos);
    const int used =
        parser.AddData(data.data() + pos, static_cast<unsigned int>(available), &out, &outSize);
    const std::unique_ptr<uint8_t[]> packet(out);
    if (outSize > 0)
    {
      EXPECT_EQ(expectedType, parser.GetDataType());
      sizes.emplace_back(outSize, parser.GetStreamInfo().m_frameSize);
    }
    if (used <= 0 && outSize == 0)
      break;
    pos += used;
  }
  return sizes;
}
} // namespace

TEST(TestAEStreamParser, PlainAc3FrameSizeIsNotDoubled)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, Ac3Frame640k());

  const auto sizes = FrameSizes(stream, CAEStreamInfo::STREAM_TYPE_AC3);
  ASSERT_GE(sizes.size(), 3u);
  for (const auto& [packetSize, frameSize] : sizes)
  {
    EXPECT_EQ(2560u, packetSize);
    EXPECT_EQ(2560u, frameSize);
  }
}

TEST(TestAEStreamParser, IndependentEac3FrameSizeIsNotDoubled)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
    Append(stream, Eac3Frame(3072, false));

  const auto sizes = FrameSizes(stream, CAEStreamInfo::STREAM_TYPE_EAC3);
  ASSERT_GE(sizes.size(), 3u);
  for (const auto& [packetSize, frameSize] : sizes)
  {
    EXPECT_EQ(3072u, packetSize);
    EXPECT_EQ(3072u, frameSize);
  }
}

TEST(TestAEStreamParser, Eac3WithDependentSubstreamCombinesBothFrameSizes)
{
  std::vector<uint8_t> stream;
  for (int i = 0; i < 4; ++i)
  {
    Append(stream, Eac3Frame(3072, false));
    Append(stream, Eac3Frame(512, true));
  }

  const auto sizes = FrameSizes(stream, CAEStreamInfo::STREAM_TYPE_EAC3);
  ASSERT_GE(sizes.size(), 3u);
  for (const auto& [packetSize, frameSize] : sizes)
  {
    EXPECT_EQ(3584u, packetSize);
    EXPECT_EQ(3584u, frameSize);
  }
}
