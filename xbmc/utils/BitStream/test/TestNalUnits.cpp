/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/BitStream/NalUnits.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::UTILS::BITSTREAM;

namespace
{
using Bytes = std::vector<uint8_t>;

struct ReadUnit
{
  Bytes data;
  size_t offset;
  uint8_t type;

  bool operator==(const ReadUnit&) const = default;
};

struct ReadResult
{
  std::vector<ReadUnit> units;
  bool error;
  size_t position;
};

ReadResult ReadAll(NalCodec codec, const Bytes& data, unsigned int lengthSize)
{
  ReadResult result;
  CNalUnitReader reader(codec, data, lengthSize);
  NalUnit unit;
  while (reader.Next(unit))
    result.units.push_back({{unit.data.begin(), unit.data.end()}, unit.offset, unit.type});
  result.error = reader.Error();
  result.position = reader.Position();
  return result;
}
} // namespace

TEST(TestNalUnits, StartCodes)
{
  // Three and four byte start codes, after leading bytes; a unit runs to the next start code
  const Bytes data{0xAA, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x00, 0x00,
                   0x01, 0x68, 0xCE, 0x00, 0x00, 0x01, 0x65, 0x88};
  const ReadResult result{ReadAll(NalCodec::H264, data, 0)};
  EXPECT_FALSE(result.error);
  EXPECT_EQ(result.units,
            (std::vector<ReadUnit>{
                {{0x67, 0x42, 0x00}, 1, 7}, {{0x68, 0xCE}, 7, 8}, {{0x65, 0x88}, 12, 5}}));
  EXPECT_EQ(result.position, data.size());
}

TEST(TestNalUnits, StartCodesWithoutAUnit)
{
  // A start code with no byte after it ends the data
  EXPECT_EQ(ReadAll(NalCodec::H264, {0x00, 0x00, 0x01, 0x65, 0x00, 0x00, 0x01}, 0).units,
            (std::vector<ReadUnit>{{{0x65}, 0, 5}}));

  // Two start codes in a row hold an empty unit
  EXPECT_EQ(ReadAll(NalCodec::H264, {0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x65}, 0).units,
            (std::vector<ReadUnit>{{{}, 0, 0}, {{0x65}, 3, 5}}));

  // Data without any start code can't be framed
  const ReadResult none{ReadAll(NalCodec::H264, {0x65, 0x88, 0x84, 0x00}, 0)};
  EXPECT_TRUE(none.units.empty());
  EXPECT_TRUE(none.error);
  EXPECT_EQ(none.position, 0u);

  // and nothing is nothing
  const ReadResult empty{ReadAll(NalCodec::H264, {}, 0)};
  EXPECT_TRUE(empty.units.empty());
  EXPECT_FALSE(empty.error);
}

TEST(TestNalUnits, Sizes)
{
  for (const unsigned int lengthSize : {1u, 2u, 3u, 4u})
  {
    // Units of 2 and 1 bytes, and one of none
    Bytes data;
    for (const Bytes& unit : {Bytes{0x67, 0x42}, Bytes{0x68}, Bytes{}})
    {
      data.insert(data.end(), lengthSize - 1, 0x00);
      data.push_back(static_cast<uint8_t>(unit.size()));
      data.insert(data.end(), unit.begin(), unit.end());
    }
    const ReadResult result{ReadAll(NalCodec::H264, data, lengthSize)};
    EXPECT_FALSE(result.error) << lengthSize;
    EXPECT_EQ(result.units,
              (std::vector<ReadUnit>{
                  {{0x67, 0x42}, 0, 7}, {{0x68}, lengthSize + 2, 8}, {{}, 2 * lengthSize + 3, 0}}))
        << lengthSize;

    // A size past the end stops reading there, as does a size cut short
    Bytes past{data};
    past.insert(past.end(), lengthSize - 1, 0x00);
    past.insert(past.end(), {0x02, 0x65});
    const ReadResult pastEnd{ReadAll(NalCodec::H264, past, lengthSize)};
    EXPECT_EQ(pastEnd.units.size(), 3u) << lengthSize;
    EXPECT_TRUE(pastEnd.error) << lengthSize;
    EXPECT_EQ(pastEnd.position, data.size()) << lengthSize;

    if (lengthSize > 1)
    {
      Bytes cut{data};
      cut.push_back(0x00);
      const ReadResult cutShort{ReadAll(NalCodec::H264, cut, lengthSize)};
      EXPECT_TRUE(cutShort.error) << lengthSize;
      EXPECT_EQ(cutShort.position, data.size()) << lengthSize;
    }
  }
}

TEST(TestNalUnits, HevcHeaders)
{
  // A prefix SEI of layer 0, temporal id 0; and an enhancement layer's slice (layer 1, temporal 2)
  const Bytes data{0x00, 0x00, 0x01, 0x4E, 0x01, 0x05, 0x00, 0x00, 0x01, 0x02, 0x0B, 0xAF};
  CNalUnitReader reader(NalCodec::HEVC, data, 0);
  NalUnit unit;
  ASSERT_TRUE(reader.Next(unit));
  EXPECT_EQ(unit.type, 39);
  EXPECT_EQ(unit.layerId, 0);
  EXPECT_EQ(unit.temporalIdPlus1, 1);
  EXPECT_FALSE(unit.forbiddenBit);
  ASSERT_TRUE(reader.Next(unit));
  EXPECT_EQ(unit.type, 1);
  EXPECT_EQ(unit.layerId, 1);
  EXPECT_EQ(unit.temporalIdPlus1, 3);

  // A unit too short for its header
  const Bytes shortUnit{0x00, 0x00, 0x01, 0xCE};
  CNalUnitReader shortReader(NalCodec::HEVC, shortUnit, 0);
  ASSERT_TRUE(shortReader.Next(unit));
  EXPECT_EQ(unit.type, 39);
  EXPECT_TRUE(unit.forbiddenBit);
  EXPECT_EQ(unit.layerId, 0);
  EXPECT_EQ(unit.temporalIdPlus1, 0);
}

TEST(TestNalUnits, StartCodeSearchIsFFmpegs)
{
  // The word-at-a-time search finds what a byte-by-byte one does, from every alignment: the first
  // start code with a byte after it
  std::mt19937 random(30867);
  std::uniform_int_distribution<int> byte(0, 3);
  for (int run = 0; run < 200; ++run)
  {
    Bytes data(static_cast<size_t>(1 + run % 40));
    for (uint8_t& value : data)
      value = static_cast<uint8_t>(byte(random) == 3 ? 1 : 0);
    for (size_t from = 0; from <= data.size(); ++from)
    {
      const uint8_t* const begin{data.data() + from};
      const uint8_t* const end{data.data() + data.size()};
      const uint8_t* expected{end};
      for (const uint8_t* p = begin; end - p >= 4; ++p)
      {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1)
        {
          expected = p;
          break;
        }
      }
      EXPECT_EQ(FindStartCode(begin, end), expected) << run << " " << from;
    }
  }
}

TEST(TestNalUnits, TrailingZeros)
{
  const Bytes data{0x4E, 0x01, 0x80, 0x00, 0x00};
  EXPECT_EQ(WithoutTrailingZeros(data).size(), 3u);
  EXPECT_TRUE(WithoutTrailingZeros(Bytes{0x00, 0x00}).empty());
}

TEST(TestNalUnits, KeyframeTypes)
{
  EXPECT_TRUE(IsIrap(NalCodec::H264, 5));
  EXPECT_FALSE(IsIrap(NalCodec::H264, 1));
  for (uint8_t type = 0; type < 64; ++type)
    EXPECT_EQ(IsIrap(NalCodec::HEVC, type), type >= 16 && type <= 23) << int{type};
}

TEST(TestNalUnits, RecordLengthSizes)
{
  EXPECT_EQ(AvcCLengthSize(Bytes{0x01, 0x64, 0x00, 0x28, 0xFD}), 2u);
  EXPECT_EQ(AvcCLengthSize(Bytes{0x01, 0x64, 0x00, 0x28}), std::nullopt);
  Bytes hvcC(23, 0x00);
  hvcC[21] = 0xFF;
  EXPECT_EQ(HvcCLengthSize(hvcC), 4u);
  hvcC.resize(21);
  EXPECT_EQ(HvcCLengthSize(hvcC), std::nullopt);
}

TEST(TestNalUnits, EmulationPrevention)
{
  // The header is kept; a 0x03 after two zero bytes goes, twice in a row too, and at the end
  const Bytes nal{0x4E, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x03};
  Bytes rbsp;
  RemoveEmulationPrevention(nal, 2, rbsp);
  EXPECT_EQ(rbsp, (Bytes{0x4E, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00}));

  // but not after one zero byte, nor once the bytes before it were a prevention byte's
  RemoveEmulationPrevention(Bytes{0x06, 0x00, 0x03, 0x00, 0x00, 0x03, 0x03}, 1, rbsp);
  EXPECT_EQ(rbsp, (Bytes{0x06, 0x00, 0x03, 0x00, 0x00, 0x03}));

  // Inserting them gives the unit back, in the unit's own memory where it has room for them
  Bytes again{0x4E, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x80};
  again.reserve(again.size() + 2);
  const uint8_t* const memory{again.data()};
  AddEmulationPrevention(again, 2);
  EXPECT_EQ(again, (Bytes{0x4E, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x80}));
  EXPECT_EQ(again.data(), memory);

  // and the two are each other's inverse for any RBSP
  std::mt19937 random(30257);
  std::uniform_int_distribution<int> byte(0, 4);
  for (int run = 0; run < 100; ++run)
  {
    Bytes original{0x06};
    for (int i = 0; i < run; ++i)
      original.push_back(static_cast<uint8_t>(byte(random)));
    original.push_back(0x80);
    Bytes coded{original};
    AddEmulationPrevention(coded, 1);
    EXPECT_EQ(std::ranges::search(coded, Bytes{0x00, 0x00, 0x01}).size(), 0u) << run;
    RemoveEmulationPrevention(coded, 1, rbsp);
    EXPECT_EQ(rbsp, original) << run;
  }
}
