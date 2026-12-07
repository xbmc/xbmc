/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecWebCodecsBitstream.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// OBUs with obu_has_size_field set and a one byte size
const std::vector<uint8_t> TEMPORAL_DELIMITER{0x12, 0x00};
const std::vector<uint8_t> SEQUENCE_HEADER{0x0A, 0x01, 0x00};
// seq_profile 0, still_picture 0, reduced_still_picture_header 1
const std::vector<uint8_t> REDUCED_SEQUENCE_HEADER{0x0A, 0x01, 0x08};
// show_existing_frame 0, frame_type KEY_FRAME
const std::vector<uint8_t> KEY_FRAME{0x32, 0x01, 0x00};
// show_existing_frame 0, frame_type INTER_FRAME
const std::vector<uint8_t> INTER_FRAME{0x32, 0x01, 0x20};
// show_existing_frame 1
const std::vector<uint8_t> EXISTING_FRAME{0x32, 0x01, 0x80};

std::vector<uint8_t> Concat(std::initializer_list<std::vector<uint8_t>> obus)
{
  std::vector<uint8_t> data;
  for (const auto& obu : obus)
    data.insert(data.end(), obu.begin(), obu.end());
  return data;
}

bool IsKeyFrame(std::vector<uint8_t> data, const std::vector<uint8_t>& extradata = {})
{
  CDVDStreamInfo hints;
  hints.codec = AV_CODEC_ID_AV1;
  if (!extradata.empty())
    hints.extradata = FFmpegExtraData(extradata.data(), extradata.size());

  DemuxPacket packet;
  packet.pData = data.data();
  packet.iSize = static_cast<int>(data.size());
  return WEBCODECS::PacketIsKeyFrame(hints, packet, 0);
}
} // namespace

TEST(TestWebCodecsBitstream, AV1KeyFrame)
{
  EXPECT_TRUE(IsKeyFrame(Concat({TEMPORAL_DELIMITER, SEQUENCE_HEADER, KEY_FRAME})));
}

TEST(TestWebCodecsBitstream, AV1InterFrame)
{
  EXPECT_FALSE(IsKeyFrame(Concat({TEMPORAL_DELIMITER, SEQUENCE_HEADER, INTER_FRAME})));
}

TEST(TestWebCodecsBitstream, AV1ShowExistingFrame)
{
  EXPECT_FALSE(IsKeyFrame(Concat({TEMPORAL_DELIMITER, EXISTING_FRAME})));
}

TEST(TestWebCodecsBitstream, AV1ReducedStillPictureHeader)
{
  EXPECT_TRUE(IsKeyFrame(Concat({REDUCED_SEQUENCE_HEADER, INTER_FRAME})));
}

TEST(TestWebCodecsBitstream, AV1SequenceHeaderInConfigObus)
{
  // av1C marker and version, then three bytes of the record, then the configOBUs
  const std::vector<uint8_t> av1C{Concat({{0x81, 0x00, 0x00, 0x00}, REDUCED_SEQUENCE_HEADER})};
  EXPECT_TRUE(IsKeyFrame(INTER_FRAME, av1C));
  EXPECT_FALSE(IsKeyFrame(INTER_FRAME));
}

TEST(TestWebCodecsBitstream, AV1ObuSizePastEnd)
{
  EXPECT_FALSE(IsKeyFrame({0x32, 0x05, 0x00}));
}

TEST(TestWebCodecsBitstream, AV1Leb128TooLong)
{
  EXPECT_FALSE(IsKeyFrame({0x32, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00}));
}

TEST(TestWebCodecsBitstream, AV1EmptyPacket)
{
  EXPECT_FALSE(IsKeyFrame({}));
}

TEST(TestWebCodecsBitstream, AV1ForbiddenBit)
{
  EXPECT_FALSE(IsKeyFrame({0xB2, 0x01, 0x00}));
}

namespace
{
bool IsKeyFrame(AVCodecID codec, std::vector<uint8_t> data, int nalLengthSize)
{
  CDVDStreamInfo hints;
  hints.codec = codec;

  DemuxPacket packet;
  packet.pData = data.data();
  packet.iSize = static_cast<int>(data.size());
  return WEBCODECS::PacketIsKeyFrame(hints, packet, nalLengthSize);
}

// NAL units with start codes, four bytes long for the first
std::vector<uint8_t> WithStartCodes(std::initializer_list<std::vector<uint8_t>> units)
{
  std::vector<uint8_t> data{0x00};
  for (const auto& unit : units)
  {
    data.insert(data.end(), {0x00, 0x00, 0x01});
    data.insert(data.end(), unit.begin(), unit.end());
  }
  return data;
}

// NAL units with two byte sizes
std::vector<uint8_t> WithSizes(std::initializer_list<std::vector<uint8_t>> units)
{
  std::vector<uint8_t> data;
  for (const auto& unit : units)
  {
    data.insert(data.end(),
                {static_cast<uint8_t>(unit.size() >> 8), static_cast<uint8_t>(unit.size())});
    data.insert(data.end(), unit.begin(), unit.end());
  }
  return data;
}

const std::vector<uint8_t> H264_SEI{0x06, 0x05, 0x01, 0x80, 0x80};
const std::vector<uint8_t> H264_IDR{0x65, 0x88, 0x84};
const std::vector<uint8_t> H264_NON_IDR{0x41, 0x9A, 0x02};
const std::vector<uint8_t> HEVC_SEI{0x4E, 0x01, 0x05, 0x01, 0x80, 0x80};
const std::vector<uint8_t> HEVC_CRA{0x2A, 0x01, 0xAC};
const std::vector<uint8_t> HEVC_BLA{0x20, 0x01, 0xAC};
const std::vector<uint8_t> HEVC_TRAIL{0x02, 0x01, 0xD0};
} // namespace

TEST(TestWebCodecsBitstream, H264KeyFrameIsAnIdrPicture)
{
  EXPECT_TRUE(IsKeyFrame(AV_CODEC_ID_H264, WithStartCodes({H264_SEI, H264_IDR}), 0));
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_H264, WithStartCodes({H264_SEI, H264_NON_IDR}), 0));
  EXPECT_TRUE(IsKeyFrame(AV_CODEC_ID_H264, WithSizes({H264_SEI, H264_IDR}), 2));
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_H264, WithSizes({H264_SEI, H264_NON_IDR}), 2));
}

TEST(TestWebCodecsBitstream, HevcKeyFrameIsAnIrapPicture)
{
  for (const auto& keyframe : {HEVC_CRA, HEVC_BLA})
  {
    EXPECT_TRUE(IsKeyFrame(AV_CODEC_ID_HEVC, WithStartCodes({HEVC_SEI, keyframe}), 0));
    EXPECT_TRUE(IsKeyFrame(AV_CODEC_ID_HEVC, WithSizes({HEVC_SEI, keyframe}), 2));
  }
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_HEVC, WithStartCodes({HEVC_SEI, HEVC_TRAIL}), 0));
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_HEVC, WithSizes({HEVC_SEI, HEVC_TRAIL}), 2));
}

TEST(TestWebCodecsBitstream, HevcUnitShorterThanItsHeaderIsNoKeyFrame)
{
  // The first byte of a CRA picture's two byte header alone, as a truncated sample may end
  const std::vector<uint8_t> cut{HEVC_CRA.front()};
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_HEVC, WithStartCodes({HEVC_SEI, cut}), 0));
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_HEVC, WithSizes({HEVC_SEI, cut}), 2));

  // nor that byte before the zero of the next unit's four byte start code
  std::vector<uint8_t> beforeFourByteStartCode{0x00, 0x00, 0x01, HEVC_CRA.front(),
                                               0x00, 0x00, 0x00, 0x01};
  beforeFourByteStartCode.insert(beforeFourByteStartCode.end(), HEVC_SEI.begin(), HEVC_SEI.end());
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_HEVC, beforeFourByteStartCode, 0));
}

TEST(TestWebCodecsBitstream, SizedNalUnitsEndAtASizeOf0OrPastTheEnd)
{
  // The keyframe's unit after a size of 0, or after one past the end, isn't reached
  std::vector<uint8_t> zeroSize{WithSizes({H264_SEI})};
  zeroSize.insert(zeroSize.end(), {0x00, 0x00});
  const std::vector<uint8_t> idr{WithSizes({H264_IDR})};
  zeroSize.insert(zeroSize.end(), idr.begin(), idr.end());
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_H264, zeroSize, 2));

  std::vector<uint8_t> pastTheEnd{WithSizes({H264_SEI})};
  pastTheEnd.insert(pastTheEnd.end(), {0x00, 0x09, 0x65, 0x88});
  EXPECT_FALSE(IsKeyFrame(AV_CODEC_ID_H264, pastTheEnd, 2));
}
