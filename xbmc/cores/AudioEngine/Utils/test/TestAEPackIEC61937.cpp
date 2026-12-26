/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPackIEC61937.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// The packer pads to the burst size, so give it room past MAX_IEC61937_PACKET to see an overrun.
constexpr unsigned int GUARD = 8192;
constexpr uint8_t CANARY = 0xA5;
} // namespace

TEST(TestAEPackIEC61937, ADtsHdFrameThatFitsItsBurstIsPacked)
{
  std::vector<uint8_t> frame(8000, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(8192, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 2048));
}

//! A DTS-HD MA frame at peak bit rate taken for HRA: 8320 bytes into an 8192-byte burst. The
//! padding length went negative and memset ran for about 4 GB.
TEST(TestAEPackIEC61937, ADtsHdFrameLargerThanItsBurstIsDropped)
{
  std::vector<uint8_t> frame(8320, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(0, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 2048));
  for (unsigned int i = 0; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written";
}

//! A period of 16384 is a 65536-byte burst, larger than the MAX_IEC61937_PACKET destination.
TEST(TestAEPackIEC61937, ABurstLargerThanTheDestinationBufferIsDropped)
{
  std::vector<uint8_t> frame(1000, 0x11);
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET + GUARD, CANARY);

  EXPECT_EQ(0, CAEPackIEC61937::PackDTSHD(frame.data(), frame.size(), dest.data(), 16384));
  for (unsigned int i = MAX_IEC61937_PACKET; i < dest.size(); ++i)
    ASSERT_EQ(CANARY, dest[i]) << "byte " << i << " written past the destination buffer";
}

TEST(TestAEPackIEC61937, OddSizedFramesDoNotReadPastInputBuffer)
{
  std::vector<uint8_t> oddFrame{0x11, 0x22, 0x33, 0x44, 0x55};
  std::vector<uint8_t> dest(MAX_IEC61937_PACKET, CANARY);

  // Short AC-3 (< 6 bytes) and odd lengths must not read past oddFrame.size()
  EXPECT_GT(CAEPackIEC61937::PackAC3(oddFrame.data(), oddFrame.size(), dest.data()), 0);
  EXPECT_GT(CAEPackIEC61937::PackEAC3(oddFrame.data(), oddFrame.size(), dest.data()), 0);
  EXPECT_GT(CAEPackIEC61937::PackTrueHD(oddFrame.data(), oddFrame.size(), dest.data()), 0);
  EXPECT_EQ(8192, CAEPackIEC61937::PackDTSHD(oddFrame.data(), oddFrame.size(), dest.data(), 2048));
}

TEST(TestAEPackIEC61937, PackDtsHdPrefixMatchesStagingBuffer)
{
  constexpr std::array<uint8_t, 10> START_CODE{0x01, 0x00, 0x00, 0x00, 0x00,
                                               0x00, 0x00, 0x00, 0xfe, 0xfe};
  for (const size_t payloadSize : {size_t{16}, size_t{17}})
  {
    std::vector<uint8_t> payload(payloadSize);
    for (size_t i = 0; i < payloadSize; ++i)
      payload[i] = static_cast<uint8_t>(0x30 + i);

    std::vector<uint8_t> staged(START_CODE.begin(), START_CODE.end());
    staged.push_back(static_cast<uint8_t>((payloadSize >> 8) & 0xFF));
    staged.push_back(static_cast<uint8_t>(payloadSize & 0xFF));
    staged.insert(staged.end(), payload.begin(), payload.end());

    std::vector<uint8_t> expected(MAX_IEC61937_PACKET, CANARY);
    std::vector<uint8_t> actual(MAX_IEC61937_PACKET, CANARY);

    const int expectedSize =
        CAEPackIEC61937::PackDTSHD(staged.data(), staged.size(), expected.data(), 2048);
    const std::array<uint16_t, 6> prefix{0x0100, 0,      0,
                                         0,      0xfefe, static_cast<uint16_t>(payloadSize)};
    const int actualSize =
        CAEPackIEC61937::PackDTSHD(payload.data(), payload.size(), actual.data(), 2048, prefix);

    EXPECT_EQ(expectedSize, actualSize);
    EXPECT_EQ(expected, actual);
  }
}
