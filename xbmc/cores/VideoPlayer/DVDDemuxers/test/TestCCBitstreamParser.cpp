/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxCC.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxCC/CCBitstreamParserFactory.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxCC/CaptionBlock.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxCC/H264CCBitstreamParser.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using SlicePayload = std::array<uint8_t, 4>;
using Bytes = std::vector<uint8_t>;

// SEI messages: user_data_registered_itu_t_t35 with ATSC A/53 captions (GA94) of two cc_data
// triplets, and those triplets
const Bytes CAPTIONS_MESSAGE{0x04, 0x11, 0xB5, 0x00, 0x31, 'G',  'A',  '9',  '4', 0x03,
                             0x42, 0xFF, 0xFC, 0x94, 0x2C, 0xFD, 0x80, 0x80, 0xFF};
const Bytes CAPTIONS{0xFC, 0x94, 0x2C, 0xFD, 0x80, 0x80};
// pic_timing of two bytes
const Bytes PIC_TIMING_MESSAGE{0x01, 0x02, 0x12, 0x34};
// user_data_unregistered whose UUID happens to start as captions do
const Bytes UNREGISTERED_MESSAGE{0x05, 0x10, 0xB5, 0x00, 0x31, 'G',  'A',  '9',  '4',
                                 0x03, 0x42, 0xFF, 0xFC, 0x94, 0x2C, 0xFD, 0x80, 0x80};
const Bytes I_SLICE{0x65, 0x88, 0x80, 0x80, 0x80};

// An SEI NAL unit of messages, with its trailing bits
Bytes Sei(std::initializer_list<Bytes> messages)
{
  Bytes unit{0x06};
  for (const Bytes& message : messages)
    unit.insert(unit.end(), message.begin(), message.end());
  unit.push_back(0x80);
  return unit;
}

// NAL units with start codes, four bytes long for the first
Bytes AnnexB(const std::vector<Bytes>& units)
{
  Bytes data{0x00};
  for (const Bytes& unit : units)
  {
    data.insert(data.end(), {0x00, 0x00, 0x01});
    data.insert(data.end(), unit.begin(), unit.end());
  }
  return data;
}

// NAL units with big-endian sizes of lengthSize bytes
Bytes Sized(const std::vector<Bytes>& units, int lengthSize = 4)
{
  Bytes data;
  for (const Bytes& unit : units)
  {
    for (int i = lengthSize - 1; i >= 0; --i)
      data.push_back(static_cast<uint8_t>(unit.size() >> (8 * i)));
    data.insert(data.end(), unit.begin(), unit.end());
  }
  return data;
}

// The caption blocks a parser reads from a packet
std::vector<CCaptionBlock> ReadCaptions(ICCBitstreamParser& parser, Bytes data)
{
  DemuxPacket packet;
  packet.pData = data.data();
  packet.iSize = static_cast<int>(data.size());

  std::vector<CCaptionBlock> tempBuffer;
  std::vector<CCaptionBlock> reorderBuffer;
  parser.ParsePacket(&packet, tempBuffer, reorderBuffer);
  tempBuffer.insert(tempBuffer.end(), reorderBuffer.begin(), reorderBuffer.end());
  return tempBuffer;
}

// The NAL unit size of the parsers: 0 for start codes
constexpr unsigned int START_CODES{0};
constexpr unsigned int FOUR_BYTE_SIZES{4};

std::vector<CCaptionBlock> ReadCaptions(unsigned int lengthSize, Bytes data)
{
  CH264CCBitstreamParser parser(lengthSize);
  return ReadCaptions(parser, std::move(data));
}

void ExpectCaptionsOnce(const std::vector<CCaptionBlock>& blocks)
{
  ASSERT_EQ(blocks.size(), 1u);
  EXPECT_EQ(blocks[0].m_data, CAPTIONS);
}

CCPictureType Parse(std::vector<uint8_t>& data, unsigned int lengthSize)
{
  DemuxPacket packet;
  packet.pData = data.data();
  packet.iSize = static_cast<int>(data.size());

  std::vector<CCaptionBlock> tempBuffer;
  std::vector<CCaptionBlock> reorderBuffer;
  CH264CCBitstreamParser parser(lengthSize);
  return parser.ParsePacket(&packet, tempBuffer, reorderBuffer);
}

CCPictureType ParseAnnexB(uint8_t nalHeader, const SlicePayload& payload)
{
  std::vector<uint8_t> data{0x00, 0x00, 0x01, nalHeader};
  data.insert(data.end(), payload.begin(), payload.end());
  return Parse(data, START_CODES);
}

CCPictureType ParseAvcc(uint8_t nalHeader, const SlicePayload& payload)
{
  std::vector<uint8_t> data{0x00, 0x00, 0x00, 0x05, nalHeader};
  data.insert(data.end(), payload.begin(), payload.end());
  return Parse(data, FOUR_BYTE_SIZES);
}
} // namespace

// Each payload starts with first_mb_in_slice 0 (ue "1") followed by slice_type

TEST(TestCCBitstreamParser, ISlice)
{
  const SlicePayload payload{0x88, 0x80, 0x80, 0x80}; // slice_type 7
  EXPECT_EQ(ParseAnnexB(0x65, payload), CCPictureType::I_FRAME);
  EXPECT_EQ(ParseAvcc(0x65, payload), CCPictureType::I_FRAME);
}

TEST(TestCCBitstreamParser, PSlice)
{
  const SlicePayload payload{0x9A, 0x80, 0x80, 0x80}; // slice_type 5
  EXPECT_EQ(ParseAnnexB(0x41, payload), CCPictureType::P_FRAME);
  EXPECT_EQ(ParseAvcc(0x41, payload), CCPictureType::P_FRAME);
}

TEST(TestCCBitstreamParser, BSlice)
{
  const SlicePayload payload{0x9E, 0x80, 0x80, 0x80}; // slice_type 6
  EXPECT_EQ(ParseAnnexB(0x01, payload), CCPictureType::OTHER);
  EXPECT_EQ(ParseAvcc(0x01, payload), CCPictureType::OTHER);
}

TEST(TestCCBitstreamParser, MalformedSlice)
{
  const SlicePayload payload{0x00, 0x00, 0x00, 0x00}; // no Exp-Golomb stop bit
  EXPECT_EQ(ParseAnnexB(0x41, payload), CCPictureType::INVALID);
  EXPECT_EQ(ParseAvcc(0x41, payload), CCPictureType::INVALID);
}

TEST(TestCCBitstreamParser, ASliceAtTheEndOfAPacketIsRead)
{
  // With start codes, a slice header of two bytes at the very end of the packet
  Bytes slice{0x00, 0x00, 0x01, 0x65, 0x88, 0x80}; // slice_type 7
  EXPECT_EQ(Parse(slice, START_CODES), CCPictureType::I_FRAME);
}

TEST(TestCCBitstreamParser, AUnitWithTheForbiddenBitIsSkipped)
{
  // An I slice but for its forbidden_zero_bit, which FFmpeg's decoder skips, with either framing
  const SlicePayload payload{0x88, 0x80, 0x80, 0x80}; // slice_type 7
  EXPECT_EQ(ParseAnnexB(0xE5, payload), CCPictureType::OTHER);
  EXPECT_EQ(ParseAvcc(0xE5, payload), CCPictureType::OTHER);
}

TEST(TestCCBitstreamParser, CaptionsAreReadOnce)
{
  // In an SEI unit of their own after another SEI unit, and in one unit with the other message
  const std::vector<std::vector<Bytes>> accessUnits{
      {Sei({PIC_TIMING_MESSAGE}), Sei({CAPTIONS_MESSAGE}), I_SLICE},
      {Sei({PIC_TIMING_MESSAGE, CAPTIONS_MESSAGE}), I_SLICE}};
  for (const std::vector<Bytes>& units : accessUnits)
  {
    ExpectCaptionsOnce(ReadCaptions(START_CODES, AnnexB(units)));
    ExpectCaptionsOnce(ReadCaptions(FOUR_BYTE_SIZES, Sized(units)));
  }
}

TEST(TestCCBitstreamParser, CaptionsAreReadFromRegisteredUserDataOnly)
{
  // Bytes that look like captions in another kind of SEI message, or in a slice, aren't captions
  Bytes slice{I_SLICE};
  slice.insert(slice.end(), CAPTIONS_MESSAGE.begin() + 2, CAPTIONS_MESSAGE.end());
  const std::vector<std::vector<Bytes>> accessUnits{{Sei({UNREGISTERED_MESSAGE}), I_SLICE},
                                                    {Sei({PIC_TIMING_MESSAGE}), slice}};
  for (const std::vector<Bytes>& units : accessUnits)
  {
    EXPECT_TRUE(ReadCaptions(START_CODES, AnnexB(units)).empty());
    EXPECT_TRUE(ReadCaptions(FOUR_BYTE_SIZES, Sized(units)).empty());
  }
}

TEST(TestCCBitstreamParser, CaptionsAfterAnEmulationPreventionByteAreRead)
{
  // A pic_timing payload of 00 00 01 is coded 00 00 03 01; its size counts three bytes
  const Bytes picTiming{0x01, 0x03, 0x00, 0x00, 0x03, 0x01};
  const std::vector<Bytes> units{Sei({picTiming, CAPTIONS_MESSAGE}), I_SLICE};
  ExpectCaptionsOnce(ReadCaptions(START_CODES, AnnexB(units)));
  ExpectCaptionsOnce(ReadCaptions(FOUR_BYTE_SIZES, Sized(units)));
}

TEST(TestCCBitstreamParser, AvccNalUnitLengthsAreOfTheSizeTheRecordGives)
{
  const std::vector<Bytes> units{Sei({PIC_TIMING_MESSAGE, CAPTIONS_MESSAGE}), I_SLICE};
  for (const int lengthSize : {1, 2, 4})
  {
    // An avcC record without parameter sets, lengthSizeMinusOne in the low bits of its fifth byte
    const Bytes avcC{0x01, 0x64, 0x00, 0x28, static_cast<uint8_t>(0xFC | (lengthSize - 1)),
                     0xE0, 0x00};
    const auto parser{CCBitstreamParserFactory::CreateParser(AV_CODEC_ID_H264, avcC)};
    ASSERT_NE(parser, nullptr);
    ExpectCaptionsOnce(ReadCaptions(*parser, Sized(units, lengthSize)));
  }
}

TEST(TestCCBitstreamParser, MovingCaptionBlocksEmptiesTheSource)
{
  std::vector<CCaptionBlock> from;
  from.emplace_back(3).m_pts = 1.0;
  from.emplace_back(3).m_pts = 2.0;
  std::vector<CCaptionBlock> to;
  to.emplace_back(3).m_pts = 0.5;

  MoveCaptionBlocks(from, to);

  EXPECT_TRUE(from.empty());
  ASSERT_EQ(to.size(), 3u);
  EXPECT_EQ(to[1].m_pts, 2.0);
  EXPECT_EQ(to[2].m_pts, 1.0);
}

TEST(TestCCBitstreamParser, CaptionsMovedToTheReorderBufferLeaveTheTempBuffer)
{
  // A B slice, or a slice header that can't be read, sends the packet's captions to the reorder
  // buffer at once. Anything left in the temp buffer is moved again with every later packet.
  const Bytes bSlice{0x01, 0x9E, 0x80, 0x80, 0x80}; // slice_type 6
  const Bytes malformedSlice{0x41, 0x00, 0x00, 0x00, 0x00}; // no Exp-Golomb stop bit
  for (const Bytes& slice : {bSlice, malformedSlice})
  {
    const std::vector<Bytes> units{Sei({CAPTIONS_MESSAGE}), slice};
    for (const unsigned int lengthSize : {START_CODES, FOUR_BYTE_SIZES})
    {
      Bytes data{lengthSize == START_CODES ? AnnexB(units) : Sized(units)};
      DemuxPacket packet;
      packet.pData = data.data();
      packet.iSize = static_cast<int>(data.size());
      std::vector<CCaptionBlock> tempBuffer;
      std::vector<CCaptionBlock> reorderBuffer;
      CH264CCBitstreamParser parser(lengthSize);

      parser.ParsePacket(&packet, tempBuffer, reorderBuffer);

      EXPECT_TRUE(tempBuffer.empty()) << lengthSize;
      ExpectCaptionsOnce(reorderBuffer);
    }
  }
}

TEST(TestCCBitstreamParser, ReadEmptiesTheTempBuffer)
{
  class CDemuxCC : public CDVDDemuxCC
  {
  public:
    CDemuxCC() : CDVDDemuxCC(AV_CODEC_ID_H264, nullptr, 0) {}
    size_t TempBlocks() const { return m_ccTempBuffer.size(); }
  };
  CDemuxCC demux;

  // The captions before the I slice wait in the temp buffer until the next packet's Read(). That
  // packet has no slice, so only Read() moves them.
  const Bytes captions{AnnexB({Sei({CAPTIONS_MESSAGE}), I_SLICE})};
  const Bytes noSlice{AnnexB({Sei({PIC_TIMING_MESSAGE})})};
  for (Bytes data : {captions, noSlice})
  {
    DemuxPacket packet;
    packet.pData = data.data();
    packet.iSize = static_cast<int>(data.size());
    packet.pts = 0.0;
    EXPECT_EQ(demux.Read(&packet), nullptr);
  }

  EXPECT_EQ(demux.TempBlocks(), 0u);
}

TEST(TestCCBitstreamParser, CaptionsAreOfAtsc)
{
  // GA94 user data needs ATSC's country and provider codes before it, as FFmpeg's decoders read it
  for (const size_t byte : {2, 3, 4})
  {
    Bytes message{CAPTIONS_MESSAGE};
    message[byte] ^= 0x01;
    const std::vector<Bytes> units{Sei({message}), I_SLICE};
    EXPECT_TRUE(ReadCaptions(START_CODES, AnnexB(units)).empty()) << byte;
    EXPECT_TRUE(ReadCaptions(FOUR_BYTE_SIZES, Sized(units)).empty()) << byte;
  }
}
