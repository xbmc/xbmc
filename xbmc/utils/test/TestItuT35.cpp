/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "utils/ItuT35.h"

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::UTILS::BITSTREAM;

namespace
{
// clang-format off
// FATE's hevc/hdr10_plus_h265_sample.hevc (https://fate-suite.ffmpeg.org): the HDR10+ metadata of
// its prefix SEI, from the country code on
const std::vector<uint8_t> HDR10PLUS = {
    0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40, 0x00, 0x0C, 0x80, 0x1A,
    0x18, 0x0B, 0x36, 0x05, 0x50, 0x00, 0x7F, 0xA4, 0x08, 0x00, 0x78, 0x28,
    0x2D, 0xF0, 0x50, 0x03, 0xFC, 0xC8, 0x01, 0x19, 0x90, 0x14, 0xF2, 0x58,
    0x19, 0x02, 0xD0, 0x1C, 0xEA, 0xF8, 0x1E, 0x7B, 0x18, 0x2D, 0xF0, 0x01,
    0x40, 0x00, 0x00, 0x24, 0x66, 0x33, 0x53, 0x36, 0x6A, 0x00, 0x99, 0xAC,
    0xDC, 0xCF, 0x9A, 0x40,
};
// clang-format on

// ATSC A/53 captions: user_data_type_code 3, flags and em_data, and two cc_data triplets
const std::vector<uint8_t> CAPTIONS{0xB5, 0x00, 0x31, 'G',  'A',  '9',  '4',  0x03, 0x42,
                                    0xFF, 0xFC, 0x94, 0x2C, 0xFD, 0x80, 0x80, 0xFF};

// Dolby Vision metadata, as AV1 carries it: the identifying bytes and the start of the EMDF
// container
const std::vector<uint8_t> DOLBY_VISION{0xB5, 0x00, 0x3B, 0x00, 0x00, 0x08, 0x00, 0x37, 0xCD};

std::vector<uint8_t> Payload(const T35Message& message)
{
  return {message.payload.begin(), message.payload.end()};
}
} // namespace

TEST(TestItuT35, TheKindsFFmpegTellsApartAreRead)
{
  const T35Message hdr10Plus{ReadT35(HDR10PLUS)};
  EXPECT_EQ(hdr10Plus.kind, T35Kind::HDR10_PLUS);
  EXPECT_EQ(hdr10Plus.countryCode, 0xB5);
  EXPECT_EQ(hdr10Plus.providerCode, 0x003C);
  EXPECT_EQ(hdr10Plus.applicationVersion, 1);
  EXPECT_EQ(Payload(hdr10Plus), std::vector<uint8_t>(HDR10PLUS.begin() + 6, HDR10PLUS.end()));

  const T35Message captions{ReadT35(CAPTIONS)};
  EXPECT_EQ(captions.kind, T35Kind::ATSC_A53);
  EXPECT_EQ(captions.applicationVersion, std::nullopt);
  EXPECT_EQ(Payload(captions), std::vector<uint8_t>(CAPTIONS.begin() + 7, CAPTIONS.end()));

  const T35Message dolbyVision{ReadT35(DOLBY_VISION)};
  EXPECT_EQ(dolbyVision.kind, T35Kind::DOLBY_VISION);
  EXPECT_EQ(Payload(dolbyVision), (std::vector<uint8_t>{0x37, 0xCD}));
}

TEST(TestItuT35, OtherMessagesAreOfNoKind)
{
  // FATE's hevc/hdr_vivid_h265_sample.hevc: HDR Vivid, of China
  EXPECT_EQ(ReadT35(std::vector<uint8_t>{0x26, 0x00, 0x04, 0x00, 0x05, 0x01, 0x00, 0x0B}).kind,
            T35Kind::OTHER);

  // Samsung's of another application, or another provider oriented code
  std::vector<uint8_t> message{HDR10PLUS};
  message[5] = 0x05;
  EXPECT_EQ(ReadT35(message).kind, T35Kind::OTHER);
  message = HDR10PLUS;
  message[4] = 0x02;
  EXPECT_EQ(ReadT35(message).kind, T35Kind::OTHER);

  // ATSC's active format description, not captions
  EXPECT_EQ(ReadT35(std::vector<uint8_t>{0xB5, 0x00, 0x31, 'D', 'T', 'G', '1', 0x41, 0x08}).kind,
            T35Kind::OTHER);

  // A country code extension: 0xFF and a second byte
  message = HDR10PLUS;
  message.insert(message.begin(), 0xFF);
  EXPECT_EQ(ReadT35(message).kind, T35Kind::OTHER);
}

TEST(TestItuT35, AMessageCutShort)
{
  // Short of its identifying bytes, a message is of no kind
  for (size_t size = 0; size < 6; ++size)
    EXPECT_EQ(ReadT35(std::span(HDR10PLUS).first(size)).kind, T35Kind::OTHER) << size;

  // With them but nothing after, it is HDR10+, without a version or metadata libavutil reads
  const T35Message identified{ReadT35(std::span(HDR10PLUS).first(6))};
  EXPECT_EQ(identified.kind, T35Kind::HDR10_PLUS);
  EXPECT_EQ(identified.applicationVersion, std::nullopt);
  EXPECT_TRUE(identified.payload.empty());
  EXPECT_FALSE(Hdr10PlusParses(identified));
}

TEST(TestItuT35, Hdr10PlusParsesAsLibavutilReadsIt)
{
  EXPECT_TRUE(Hdr10PlusParses(ReadT35(HDR10PLUS)));

  // of any version
  std::vector<uint8_t> message{HDR10PLUS};
  message[6] = 0x02;
  const T35Message version2{ReadT35(message)};
  EXPECT_EQ(version2.applicationVersion, 2);
  EXPECT_TRUE(Hdr10PlusParses(version2));

  // but not without processing windows
  message = HDR10PLUS;
  message[7] = 0x00;
  EXPECT_FALSE(Hdr10PlusParses(ReadT35(message)));

  // and only for HDR10+
  EXPECT_FALSE(Hdr10PlusParses(ReadT35(CAPTIONS)));
}
