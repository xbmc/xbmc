/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

#include <gtest/gtest.h>

extern "C"
{
#include <libavcodec/version.h>
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
}

using namespace std::chrono_literals;

struct TestAVChapter
{
  int timebasenum;
  int timebaseden;
  int64_t start;
  int64_t end;
  std::string title;
};

struct TestChapter
{
  std::vector<TestAVChapter> input;
  std::vector<ChapterFFmpeg> expected;
};

// So that the case sitting on the boundary keeps testing the boundary if the tolerance moves.
constexpr auto Tolerance = CDVDDemuxUtils::KEYFRAME_OFFSET_LIMIT;
constexpr int64_t ToleranceMs = std::chrono::milliseconds{Tolerance}.count();

// clang-format off
const TestChapter testChapters[] = {
  {{{{1, 1, 0, 1, "A"}, {1, 1, 1, 2, "B"}}},
    {{{0s, 1s, "A"}, {1s, 2s, "B"}}}},
  // Test timebase
  {{{{1, 1000, 0, 10000, "A"}, {20, 500, 250, 500, "B"}}},
    {{{0s, 10s, "A"}, {10s, 20s, "B"}}}},
  // Overlapping chapters
  {{{{1, 1, 0, 11, "A"}, {1, 1, 10, 20, "B"}}},
    {{{0s, 11s, "A"}, {10s, 20s, "B"}}}},
  // Chapter markers
  {{{{1, 1, 0, 0, "A"}, {1, 1, 10, 10, "B"}}},
    {{{0s, 0s, "A"}, {10s, 10s, "B"}}}},
  {{{{1, 1, 0, 0, "A"}, {1, 1, 10, 0, "B"}}},
    {{{0s, 0s, "A"}, {10s, 0s, "B"}}}},
  // Out of order chapters
  {{{{1, 1, 10, 20, "B"}, {1, 1, 0, 10, "A"}}},
    {{{0s, 10s, "A"}, {10s, 20s, "B"}}}},
  // 1st chapter on an early keyframe is tolerated and snapped to 00:00:00
  {{{{1, 1000, 80, 2000, "A"}}},
    {{{0s, 2s, "A"}}}},
  // ... and only the 1st chapter is snapped
  {{{{1, 1000, 80, 2000, "A"}, {1, 1000, 2080, 4000, "B"}}},
    {{{0s, 2s, "A"}, {2080ms, 4s, "B"}}}},
  // ... and a chapter marker stays a marker
  {{{{1, 1000, 80, 80, "A"}}},
    {{{0s, 0s, "A"}}}},
  // First chapter timestamp past tolerance
  {{{{1, 1000, ToleranceMs, ToleranceMs * 2, "A"}}},
    {{{0s, 0s, ""}, {Tolerance, Tolerance * 2, "A"}}}},
};
// clang-format on

class ChapterLoaderTester : public testing::Test, public testing::WithParamInterface<TestChapter>
{
};

TEST_P(ChapterLoaderTester, LoadChapters)
{
  auto& param = GetParam();

  // Build a temporary AVChapter**, as it would be found in AVFormatContext::chapters
  std::vector<AVChapter> avChapters;
  avChapters.reserve(param.input.size());

  std::ranges::transform(param.input, std::back_inserter(avChapters),
                         [](const TestAVChapter& c)
                         {
                           AVChapter avc{.id = 0,
                                         .time_base{.num = c.timebasenum, .den = c.timebaseden},
                                         .start = c.start,
                                         .end = c.end,
                                         .metadata = nullptr};
                           av_dict_set(&avc.metadata, "title", c.title.c_str(), 0);
                           return avc;
                         });

  std::vector<AVChapter*> ptrAvChapters;
  ptrAvChapters.reserve(avChapters.size());

  std::ranges::transform(avChapters, std::back_inserter(ptrAvChapters),
                         [](AVChapter& c) { return &c; });

  std::vector<ChapterFFmpeg> actual =
      CDVDDemuxUtils::LoadChapters(std::span<AVChapter*>{ptrAvChapters});

  EXPECT_EQ(param.expected, actual);

  // Cleanup ffmpeg allocated memory
  std::ranges::for_each(avChapters, [](AVChapter& c) { av_dict_free(&c.metadata); });
}

INSTANTIATE_TEST_SUITE_P(TestDVDDemuxUtils, ChapterLoaderTester, testing::ValuesIn(testChapters));

TEST(TestDVDDemuxUtils, ReadChaptersInvalid)
{
  AVChapter** noChapters = nullptr;
  std::vector<ChapterFFmpeg> output =
      CDVDDemuxUtils::LoadChapters(std::span<AVChapter*>{noChapters, 1});
  EXPECT_TRUE(output.empty());

  AVChapter avc;
  AVChapter* avcptr = &avc;
  output = CDVDDemuxUtils::LoadChapters(std::span<AVChapter*>{&avcptr, 0});
  EXPECT_TRUE(output.empty());
}

struct TestSnapRate
{
  int inRate;
  int inScale;
  double hintFps;
  bool expectSnapped;
  int expectRate;
  int expectScale;
};

// clang-format off
const TestSnapRate testSnapRates[] = {
  // Missing statistics cannot distinguish fractional and integer rates.
  {500, 21, 0.0, false, 500, 21},
  // statistics resolve the 42ms tie in either direction
  {500, 21, 23.976, true, 24000, 1001},
  {500, 21, 24.0001, true, 24, 1},
  // statistics contradicting every candidate: leave the rate alone
  {500, 21, 30.0, false, 500, 21},
  {500, 21, 23.80, false, 500, 21},
  // 33ms sibling (29.97/30) and 17ms sibling (59.94/60)
  {1000, 33, 0.0, false, 1000, 33},
  {1000, 33, 30.0001, true, 30, 1},
  {1000, 17, 0.0, false, 1000, 17},
  {1000, 17, 59.9401, true, 60000, 1001},
  {1000, 33, 29.97003, true, 30000, 1001},
  {1000, 17, 60.0001, true, 60, 1},
  // Rates between candidates or far from both are not evidence of either cadence.
  {500, 21, 23.988, false, 500, 21},
  {1000, 33, 29.985, false, 1000, 33},
  {1000, 17, 59.97, false, 1000, 17},
  {500, 21, -1.0, false, 500, 21},
  {500, 21, std::numeric_limits<double>::quiet_NaN(), false, 500, 21},
  {500, 21, std::numeric_limits<double>::infinity(), false, 500, 21},
  {0, 21, 24.0, false, 0, 21},
  {500, 0, 24.0, false, 500, 0},
  {-500, 21, 24.0, false, -500, 21},
  // PAL rates quantise to whole milliseconds exactly: already standard
  {25, 1, 25.0, false, 25, 1},
  {50, 1, 50.0, false, 50, 1},
  // exact and float-rounded declarations are not 1000/N shaped
  {24000, 1001, 23.976, false, 24000, 1001},
  {23976, 1000, 23.976, false, 23976, 1000},
  // near-standard but not millisecond-quantised: not the muxer fingerprint
  {2497, 100, 25.0, false, 2497, 100},
  // legitimate non-standard rates
  {48, 1, 48.0, false, 48, 1},
  {120, 1, 120.0, false, 120, 1},
  // whole-millisecond durations that map to no standard rate
  {1000, 41, 24.0, false, 1000, 41},
  {1000, 8, 120.0, false, 1000, 8},
  {20, 1, 20.0, false, 20, 1},
};
// clang-format on

class SnapRateTester : public testing::WithParamInterface<TestSnapRate>, public testing::Test
{
};

TEST_P(SnapRateTester, TestSnapMsQuantisedFrameRate)
{
  const TestSnapRate& param = GetParam();
  int rate = param.inRate;
  int scale = param.inScale;
  EXPECT_EQ(param.expectSnapped,
            CDVDDemuxUtils::SnapMsQuantisedFrameRate(rate, scale, param.hintFps));
  EXPECT_EQ(param.expectRate, rate);
  EXPECT_EQ(param.expectScale, scale);
}

INSTANTIATE_TEST_SUITE_P(TestDVDDemuxUtils, SnapRateTester, testing::ValuesIn(testSnapRates));

TEST(TestDVDDemuxUtils, FrameRateFromStatistics)
{
  EXPECT_DOUBLE_EQ(24.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:00:10.000000000"));
  EXPECT_NEAR(24000.0 / 1001.0,
              CDVDDemuxUtils::FrameRateFromStatistics("24000", "00:16:41.000000000"), 1e-12);
  EXPECT_DOUBLE_EQ(25.0, CDVDDemuxUtils::FrameRateFromStatistics("90000", "01:00:00.000000000"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("", "00:00:10"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("0", "00:00:10"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("-240", "00:00:10"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240junk", "00:00:10"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("9223372036854775808", "00:00:10"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", ""));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:00:00"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:00:10junk"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "-01:00:10"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:60:00"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:00:60"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:00:nan"));
  EXPECT_DOUBLE_EQ(0.0, CDVDDemuxUtils::FrameRateFromStatistics("240", "00:00:inf"));
  EXPECT_DOUBLE_EQ(0.0,
                   CDVDDemuxUtils::FrameRateFromStatistics("240", "9223372036854775808:00:10"));
}

#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 10, 100)
TEST(TestDVDDemuxUtils, MatroskaCropUsesBoundedDecodedFrameCoordinates)
{
  const auto freeCodec = [](AVCodecParameters* p) { avcodec_parameters_free(&p); };
  std::unique_ptr<AVCodecParameters, decltype(freeCodec)> codec(avcodec_parameters_alloc(),
                                                                freeCodec);
  ASSERT_TRUE(codec);
  codec->width = 384;
  codec->height = 216;
  EXPECT_TRUE(CDVDDemuxUtils::GetMatroskaCrop(*codec).IsEmpty());

  auto* side = av_packet_side_data_new(&codec->coded_side_data, &codec->nb_coded_side_data,
                                       AV_PKT_DATA_FRAME_CROPPING, 16, 0);
  ASSERT_NE(side, nullptr);
  std::memset(side->data, 0, side->size);
  EXPECT_TRUE(CDVDDemuxUtils::GetMatroskaCrop(*codec).IsEmpty());
  AV_WL32(side->data, 10);
  AV_WL32(side->data + 4, 14);
  AV_WL32(side->data + 8, 24);
  AV_WL32(side->data + 12, 72);
  EXPECT_EQ(CDVDDemuxUtils::GetMatroskaCrop(*codec), CRectInt(24, 10, 312, 202));

  AV_WL32(side->data + 12, std::numeric_limits<uint32_t>::max());
  EXPECT_TRUE(CDVDDemuxUtils::GetMatroskaCrop(*codec).IsEmpty());
  AV_WL32(side->data + 12, 72);
  side->size = 15;
  EXPECT_TRUE(CDVDDemuxUtils::GetMatroskaCrop(*codec).IsEmpty());
}
#endif
