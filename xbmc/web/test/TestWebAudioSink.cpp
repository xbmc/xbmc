/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPackIEC61937.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "web/wayland/WebAudioSink.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{

constexpr bool NATIVE_BIG_ENDIAN = std::endian::native == std::endian::big;
constexpr int64_t MS = 1000000;
constexpr unsigned int STEREO_S16_FRAME = 4;
// 100 ms of stereo S16 at 48 kHz
constexpr size_t PCM_MESSAGE = 4800 * STEREO_S16_FRAME;
// a nanosecond, the resolution of the sink's clock
constexpr double PLAYED_ERROR = 1e-9;
// Unpack() looks for a burst's preamble only where all of it fits, so the last bytes of a buffer
// wait for the next one
constexpr size_t UNSCANNED_TAIL = IEC61937_DATA_OFFSET;
// the time of those bytes at E-AC3's 768000 bytes a second
constexpr double BURST_ERROR = 1e-5;

struct TargetState
{
  bool opens{true};
  bool raw{false};
  bool open{false};
  bool paused{false};
  unsigned int space{std::numeric_limits<unsigned int>::max()};
  int flushes{0};
  int openCalls{0};
  AEAudioFormat format;
  AEAudioFormat rawAsked;
  std::vector<uint8_t> data;
};

class CTarget : public IWebAudioTarget
{
public:
  explicit CTarget(TargetState& state) : m_state(state) {}

  bool SupportsRaw(AEAudioFormat& format) override
  {
    m_state.rawAsked = format;
    return m_state.raw;
  }
  bool Open(AEAudioFormat& format) override
  {
    ++m_state.openCalls;
    m_state.format = format;
    m_state.open = m_state.opens;
    m_state.paused = false;
    return m_state.open;
  }
  void Close() override { m_state.open = false; }
  bool IsOpen() const override { return m_state.open; }
  unsigned int AddData(const uint8_t* data, unsigned int frames) override
  {
    const unsigned int taken = std::min(frames, m_state.space);
    const size_t bytes = static_cast<size_t>(taken) *
                         (m_state.format.m_dataFormat == AE_FMT_RAW
                              ? m_state.format.m_frameSize
                              : m_state.format.m_channelLayout.Count() *
                                    (CAEUtil::DataFormatToBits(m_state.format.m_dataFormat) / 8));
    m_state.data.insert(m_state.data.end(), data, data + bytes);
    return taken;
  }
  void Pause() override { m_state.paused = true; }
  void Resume() override { m_state.paused = false; }
  void Flush() override { ++m_state.flushes; }
  double GetDelay() override { return 0.25; }

private:
  TargetState& m_state;
};

// a whole burst repetition period when padded, which is 32 ms of a 48 kHz stream
std::vector<uint8_t> MakeEac3Burst(bool padded = false)
{
  std::vector<uint8_t> frame(520, 0);
  frame[0] = 0x0b;
  frame[1] = 0x77;
  frame[2] = 0x40;
  frame[3] = 0xff;
  frame[4] = 0x24;
  frame[5] = 0x80;
  std::vector<uint8_t> packet(MAX_IEC61937_PACKET, 0);
  const int burst = CAEPackIEC61937::PackEAC3(frame.data(), frame.size(), packet.data());
  packet.resize(padded ? burst : IEC61937_DATA_OFFSET + frame.size());
  return packet;
}

class TestWebAudioSink : public testing::Test, public IWebAudioSinkObserver
{
protected:
  void OnWebAudioConsumed() override { ++m_consumed; }

  static WebAudioFormat Stereo(WebAudioEncoding encoding, bool bigEndian)
  {
    WebAudioFormat format;
    format.encoding = encoding;
    format.bigEndian = bigEndian;
    format.sampleRate = 48000;
    format.channels = {AE_CH_FL, AE_CH_FR};
    return format;
  }

  void WriteAt(int64_t now, const std::vector<uint8_t>& data)
  {
    m_now = now;
    m_sink.Write(data.data(), data.size());
  }

  // what a sink reports as played: the time of what it consumed less what is still to be heard
  double Played(unsigned int bytesPerSecond) const
  {
    return static_cast<double>(m_sink.GetConsumed()) / bytesPerSecond - m_sink.GetDelay();
  }

  TargetState m_target;
  int m_consumed{0};
  int64_t m_now{0};
  CWebAudioSink m_sink{std::make_unique<CTarget>(m_target), *this, [this] { return m_now; }};
};

TEST_F(TestWebAudioSink, DirectEncodingsAreThoseInNativeOrder)
{
  EXPECT_TRUE(CWebAudioSink::IsDirect(WebAudioEncoding::U8, false));
  EXPECT_TRUE(CWebAudioSink::IsDirect(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN));
  EXPECT_FALSE(CWebAudioSink::IsDirect(WebAudioEncoding::S16, !NATIVE_BIG_ENDIAN));
  EXPECT_TRUE(CWebAudioSink::IsDirect(WebAudioEncoding::F32, NATIVE_BIG_ENDIAN));
  EXPECT_FALSE(CWebAudioSink::IsDirect(WebAudioEncoding::S24, NATIVE_BIG_ENDIAN));
  EXPECT_FALSE(CWebAudioSink::IsDirect(WebAudioEncoding::S24_32, NATIVE_BIG_ENDIAN));
  EXPECT_FALSE(CWebAudioSink::IsDirect(WebAudioEncoding::AC3, false));
}

TEST_F(TestWebAudioSink, PcmFormatOpensTheTarget)
{
  EXPECT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));

  EXPECT_TRUE(m_target.open);
  EXPECT_EQ(m_target.format.m_dataFormat, AE_FMT_S16NE);
  EXPECT_EQ(m_target.format.m_sampleRate, 48000u);
  ASSERT_EQ(m_target.format.m_channelLayout.Count(), 2u);
  EXPECT_EQ(m_target.format.m_channelLayout[0], AE_CH_FL);
  EXPECT_EQ(m_target.format.m_channelLayout[1], AE_CH_FR);
  EXPECT_TRUE(m_sink.IsPlaying());
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.25);
}

TEST_F(TestWebAudioSink, FormatIsRefusedWithoutChannelsOrEncoding)
{
  WebAudioFormat format = Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN);
  format.channels.clear();
  EXPECT_FALSE(m_sink.SetFormat(format));
  EXPECT_FALSE(m_target.open);
  EXPECT_FALSE(m_sink.IsPlaying());
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.0);

  EXPECT_FALSE(m_sink.SetFormat(Stereo(WebAudioEncoding::UNKNOWN, false)));
}

TEST_F(TestWebAudioSink, PcmTheTargetTakesNoStreamOfIsConsumedAtItsOwnRate)
{
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  EXPECT_FALSE(m_target.open);
  EXPECT_TRUE(m_sink.IsPlaying());
  const std::vector<uint8_t> message(PCM_MESSAGE, 1);
  const unsigned int rate = 48000 * STEREO_S16_FRAME;

  WriteAt(0, message);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_EQ(m_sink.GetConsumed(), PCM_MESSAGE);
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.1);
  EXPECT_FALSE(m_sink.GetDeadline());

  WriteAt(10 * MS, message);
  const int openCalls = m_target.openCalls;
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_EQ(m_sink.GetConsumed(), PCM_MESSAGE);
  EXPECT_EQ(m_sink.GetDeadline(), 100 * MS);
  EXPECT_NEAR(Played(rate), 0.01, PLAYED_ERROR);
  EXPECT_EQ(m_target.openCalls, openCalls);

  m_now = 100 * MS;
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_EQ(m_sink.GetConsumed(), 2 * PCM_MESSAGE);
  EXPECT_FALSE(m_sink.GetDeadline());
  EXPECT_NEAR(Played(rate), 0.1, PLAYED_ERROR);
  EXPECT_EQ(m_target.openCalls, openCalls + 1);

  m_now = 150 * MS;
  EXPECT_NEAR(Played(rate), 0.15, PLAYED_ERROR);
  EXPECT_TRUE(m_target.data.empty());
}

TEST_F(TestWebAudioSink, SilentPcmAfterAGapPlaysFromItsArrival)
{
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> message(PCM_MESSAGE, 1);
  const unsigned int rate = 48000 * STEREO_S16_FRAME;
  WriteAt(0, message);
  m_sink.Feed();

  WriteAt(300 * MS, message);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.1);
  EXPECT_NEAR(Played(rate), 0.1, PLAYED_ERROR);

  m_now = 350 * MS;
  EXPECT_NEAR(Played(rate), 0.15, PLAYED_ERROR);
}

TEST_F(TestWebAudioSink, PauseHoldsWhatIsLeftOfSilentAudio)
{
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> message(PCM_MESSAGE, 1);
  WriteAt(0, message);
  m_sink.Feed();
  WriteAt(60 * MS, message);
  m_sink.Feed();

  m_sink.SetPaused(true);
  EXPECT_FALSE(m_sink.IsPlaying());
  m_now = 1000 * MS;
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.04);
  EXPECT_FALSE(m_sink.GetDeadline());

  m_sink.SetPaused(false);
  EXPECT_TRUE(m_sink.IsPlaying());
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.04);
  EXPECT_EQ(m_sink.GetDeadline(), 1040 * MS);
}

TEST_F(TestWebAudioSink, FlushDropsWhatIsLeftOfSilentAudio)
{
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> message(PCM_MESSAGE, 1);
  WriteAt(0, message);
  m_sink.Feed();
  WriteAt(10 * MS, message);
  m_sink.Feed();

  m_sink.Flush();
  EXPECT_EQ(m_sink.GetConsumed(), 0u);
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.0);
  EXPECT_FALSE(m_sink.GetDeadline());

  WriteAt(20 * MS, message);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_EQ(m_sink.GetConsumed(), PCM_MESSAGE);
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.1);
}

TEST_F(TestWebAudioSink, SilentPcmIsHeardOnceItHasPlayedAndTheTargetTakesIt)
{
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> silent(PCM_MESSAGE, 1);
  const std::vector<uint8_t> heard(PCM_MESSAGE, 2);
  WriteAt(0, silent);
  m_sink.Feed();
  WriteAt(50 * MS, heard);

  m_target.opens = true;
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_FALSE(m_target.open);

  m_now = 100 * MS;
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.0);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_TRUE(m_target.open);
  EXPECT_EQ(m_target.data, heard);
  EXPECT_EQ(m_sink.GetConsumed(), 2 * PCM_MESSAGE);
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.25);
}

TEST_F(TestWebAudioSink, FormatSetWhilePausedOpensPaused)
{
  m_sink.SetPaused(true);
  EXPECT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));

  EXPECT_TRUE(m_target.paused);
  EXPECT_FALSE(m_sink.IsPlaying());

  m_sink.SetPaused(false);
  EXPECT_FALSE(m_target.paused);
  EXPECT_TRUE(m_sink.IsPlaying());
}

TEST_F(TestWebAudioSink, NativeSamplesPassUnchanged)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> frames{1, 2, 3, 4, 5, 6, 7, 8};

  m_sink.Write(frames.data(), frames.size());
  EXPECT_TRUE(m_sink.IsFeedable());
  EXPECT_FALSE(m_sink.Feed());

  EXPECT_EQ(m_target.data, frames);
  EXPECT_EQ(m_sink.GetConsumed(), 8u);
  EXPECT_EQ(m_consumed, 1);
  EXPECT_FALSE(m_sink.IsFeedable());
}

TEST_F(TestWebAudioSink, SwappedSamplesAreReordered)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, !NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> frames{1, 2, 3, 4};

  m_sink.Write(frames.data(), frames.size());
  EXPECT_FALSE(m_sink.Feed());

  EXPECT_EQ(m_target.data, (std::vector<uint8_t>{2, 1, 4, 3}));
  EXPECT_EQ(m_sink.GetConsumed(), 4u);
}

TEST_F(TestWebAudioSink, PackedSamplesOf24BitsFillTheTopOfWords)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S24, false)));
  EXPECT_EQ(m_target.format.m_dataFormat, AE_FMT_S24NE4MSB);
  const std::vector<uint8_t> frame{0x11, 0x22, 0x33, 0xaa, 0xbb, 0xcc};

  m_sink.Write(frame.data(), frame.size());
  EXPECT_FALSE(m_sink.Feed());

  ASSERT_EQ(m_target.data.size(), 8u);
  int32_t samples[2];
  memcpy(samples, m_target.data.data(), sizeof(samples));
  EXPECT_EQ(static_cast<uint32_t>(samples[0]), 0x33221100u);
  EXPECT_EQ(static_cast<uint32_t>(samples[1]), 0xccbbaa00u);
  EXPECT_EQ(m_sink.GetConsumed(), 6u);
}

TEST_F(TestWebAudioSink, PaddedSamplesOf24BitsFillTheTopOfWords)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S24_32, true)));
  const std::vector<uint8_t> frame{0x00, 0x11, 0x22, 0x33, 0x00, 0xaa, 0xbb, 0xcc};

  m_sink.Write(frame.data(), frame.size());
  EXPECT_FALSE(m_sink.Feed());

  ASSERT_EQ(m_target.data.size(), 8u);
  int32_t samples[2];
  memcpy(samples, m_target.data.data(), sizeof(samples));
  EXPECT_EQ(static_cast<uint32_t>(samples[0]), 0x11223300u);
  EXPECT_EQ(static_cast<uint32_t>(samples[1]), 0xaabbcc00u);
  EXPECT_EQ(m_sink.GetConsumed(), 8u);
}

TEST_F(TestWebAudioSink, FullTargetLeavesTheRestToFeed)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> frames{1, 2, 3, 4, 5, 6, 7, 8, 9};
  m_target.space = 1;

  m_sink.Write(frames.data(), frames.size());
  EXPECT_TRUE(m_sink.Feed());
  EXPECT_EQ(m_sink.GetConsumed(), 4u);
  EXPECT_TRUE(m_sink.IsFeedable());

  EXPECT_FALSE(m_sink.Feed());
  EXPECT_EQ(m_sink.GetConsumed(), 8u);
  EXPECT_EQ(m_target.data, (std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 7, 8}));
  EXPECT_EQ(m_consumed, 2);
}

TEST_F(TestWebAudioSink, FlushDropsWhatWaitsAndWhatWasCounted)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> frames{1, 2, 3, 4, 5, 6, 7, 8};
  m_target.space = 1;
  m_sink.Write(frames.data(), frames.size());
  EXPECT_TRUE(m_sink.Feed());

  m_sink.Flush();

  EXPECT_EQ(m_target.flushes, 1);
  EXPECT_EQ(m_sink.GetConsumed(), 0u);
  EXPECT_FALSE(m_sink.IsFeedable());
  EXPECT_TRUE(m_target.open);
}

TEST_F(TestWebAudioSink, PassthroughAsksTheTargetForTheStreamType)
{
  m_target.raw = true;
  EXPECT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::EAC3, false)));

  EXPECT_EQ(m_target.rawAsked.m_dataFormat, AE_FMT_RAW);
  EXPECT_EQ(m_target.rawAsked.m_streamInfo.m_type, CAEStreamInfo::STREAM_TYPE_EAC3);
  EXPECT_EQ(m_target.rawAsked.m_streamInfo.m_sampleRate, 48000u);
  EXPECT_FALSE(m_target.open);

  m_target.raw = false;
  EXPECT_FALSE(m_sink.SupportsPassthrough(WebAudioEncoding::AC3, 48000));
  EXPECT_FALSE(m_sink.SupportsPassthrough(WebAudioEncoding::S16, 48000));
}

TEST_F(TestWebAudioSink, DataAfterARefusedFirstPcmFormatIsDropped)
{
  WebAudioFormat format = Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN);
  format.channels.clear();
  ASSERT_FALSE(m_sink.SetFormat(format));
  const std::vector<uint8_t> frames{1, 2, 3, 4};

  m_sink.Write(frames.data(), frames.size());
  EXPECT_FALSE(m_sink.Feed());

  EXPECT_TRUE(m_target.data.empty());
  EXPECT_EQ(m_sink.GetConsumed(), 0u);
  EXPECT_FALSE(m_sink.IsFeedable());
}

TEST_F(TestWebAudioSink, ARefusedFormatEndsTheStreamAndDropsLaterData)
{
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::S16, NATIVE_BIG_ENDIAN)));
  const std::vector<uint8_t> frames{1, 2, 3, 4};
  m_sink.Write(frames.data(), frames.size());
  EXPECT_FALSE(m_sink.Feed());
  ASSERT_EQ(m_target.data, frames);
  ASSERT_TRUE(m_target.open);

  WebAudioFormat format = Stereo(WebAudioEncoding::S32, NATIVE_BIG_ENDIAN);
  format.channels.clear();
  EXPECT_FALSE(m_sink.SetFormat(format));
  EXPECT_FALSE(m_target.open);
  EXPECT_FALSE(m_sink.IsPlaying());

  m_sink.Write(frames.data(), frames.size());
  EXPECT_FALSE(m_sink.IsFeedable());
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_EQ(m_target.data, frames);
  EXPECT_FALSE(m_target.open);
  EXPECT_EQ(m_sink.GetConsumed(), 0u);
}

TEST_F(TestWebAudioSink, DataAfterARefusedPassthroughFormatIsDropped)
{
  ASSERT_FALSE(m_sink.SetFormat(Stereo(WebAudioEncoding::AC3, false)));
  const std::vector<uint8_t> burst(64, 0);

  m_sink.Write(burst.data(), burst.size());
  EXPECT_FALSE(m_sink.IsFeedable());
  EXPECT_FALSE(m_sink.Feed());

  EXPECT_FALSE(m_target.open);
  EXPECT_TRUE(m_target.data.empty());
  EXPECT_EQ(m_sink.GetConsumed(), 0u);
}

TEST_F(TestWebAudioSink, ARefusedRawStreamOpensOnceItsBurstPlayedAndTheEngineTakesIt)
{
  m_target.raw = true;
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::EAC3, false)));
  const std::vector<uint8_t> burst = MakeEac3Burst();

  WriteAt(0, burst);
  EXPECT_FALSE(m_sink.Feed());
  ASSERT_EQ(m_target.openCalls, 1);
  ASSERT_FALSE(m_target.open);
  EXPECT_EQ(m_sink.GetConsumed(), burst.size());

  m_target.opens = true;
  WriteAt(0, burst);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_FALSE(m_target.open);
  ASSERT_TRUE(m_sink.GetDeadline());

  m_now = *m_sink.GetDeadline();
  m_sink.Feed();
  EXPECT_TRUE(m_target.open);
  EXPECT_FALSE(m_target.data.empty());
  EXPECT_EQ(m_sink.GetConsumed(), 2 * burst.size());
}

TEST_F(TestWebAudioSink, APassedThroughBurstCountsWithItsPadding)
{
  m_target.raw = true;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::EAC3, false)));
  const std::vector<uint8_t> burst = MakeEac3Burst(true);

  WriteAt(0, burst);
  EXPECT_FALSE(m_sink.Feed());

  EXPECT_TRUE(m_target.open);
  EXPECT_GE(m_sink.GetConsumed(), burst.size() - UNSCANNED_TAIL);
  EXPECT_LE(m_sink.GetConsumed(), burst.size());
  EXPECT_DOUBLE_EQ(m_sink.GetDelay(), 0.25);
}

TEST_F(TestWebAudioSink, BurstsTheTargetTakesNoStreamOfAreConsumedAtTheirRate)
{
  m_target.raw = true;
  m_target.opens = false;
  ASSERT_TRUE(m_sink.SetFormat(Stereo(WebAudioEncoding::EAC3, false)));
  const std::vector<uint8_t> burst = MakeEac3Burst(true);

  WriteAt(0, burst);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_GE(m_sink.GetConsumed(), burst.size() - UNSCANNED_TAIL);
  EXPECT_NEAR(m_sink.GetDelay(), 0.032, BURST_ERROR);

  WriteAt(1 * MS, burst);
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_LE(m_sink.GetConsumed(), burst.size());
  ASSERT_TRUE(m_sink.GetDeadline());
  EXPECT_NEAR(static_cast<double>(*m_sink.GetDeadline()) / (1000 * MS), 0.032, BURST_ERROR);
  EXPECT_NEAR(m_sink.GetDelay(), 0.031, BURST_ERROR);

  m_now = *m_sink.GetDeadline();
  EXPECT_FALSE(m_sink.Feed());
  EXPECT_GE(m_sink.GetConsumed(), 2 * burst.size() - UNSCANNED_TAIL);
  EXPECT_NEAR(m_sink.GetDelay(), 0.032, BURST_ERROR);
  EXPECT_FALSE(m_sink.GetDeadline());
  EXPECT_TRUE(m_target.data.empty());
}

} // unnamed namespace
