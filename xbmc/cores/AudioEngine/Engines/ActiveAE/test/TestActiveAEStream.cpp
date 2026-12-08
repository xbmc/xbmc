/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEStream.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace ActiveAE;

namespace
{
// Gives the tests the stream's static helpers, a stream itself needs a running engine
struct StreamHelpers : public CActiveAEStream
{
  using CActiveAEStream::ForwardSpeed;
  using CActiveAEStream::RatioForSpeed;
};

constexpr unsigned int SAMPLE_RATE = 48000;
constexpr unsigned int CHUNK = 1024;
constexpr double ATEMPO_THRESHOLD = 0.02;

// Gives the tests the tempo of the atempo stage
struct CTestStreamBuffers : public CActiveAEStreamBuffers
{
  using CActiveAEStreamBuffers::CActiveAEStreamBuffers;
  float Tempo() const { return m_atempoBuffers->GetTempo(); }
};

// A stream's processing buffers fed with a tone as fast as they take it
class CToneBuffers
{
public:
  CToneBuffers() : m_input(Format()), m_buffers(Format(), OutputFormat(), AE_QUALITY_MID) {}

  // With fillPackets, packets are filled as with several streams or transcoding
  bool Create(bool fillPackets)
  {
    // As for a stream synced by resampling
    m_buffers.ForceResampler(true);
    if (fillPackets)
      m_buffers.FillBuffer();
    return m_input.Create(400) && m_buffers.Create(400, false, false);
  }

  // Feeds what the input takes, processes it once, and hands each output buffer to output
  void Process(const std::function<void(const CSampleBuffer&)>& output)
  {
    while (CSampleBuffer* in = m_input.GetFreeBuffer())
    {
      auto* samples = reinterpret_cast<float*>(in->pkt->data[0]);
      for (unsigned int j = 0; j < CHUNK; ++j)
      {
        const auto value = static_cast<float>(
            0.1 * std::sin(2.0 * std::numbers::pi * 440.0 * (m_frame + j) / SAMPLE_RATE));
        samples[2 * j] = value;
        samples[2 * j + 1] = value;
      }
      in->pkt->nb_samples = CHUNK;
      in->timestamp = static_cast<int64_t>(m_frame * 1000 / SAMPLE_RATE);
      in->pkt_start_offset = 0;
      m_frame += CHUNK;
      m_buffers.m_inputSamples.push_back(in);
    }

    m_buffers.ProcessBuffers();

    while (!m_buffers.m_outputSamples.empty())
    {
      CSampleBuffer* out = m_buffers.m_outputSamples.front();
      m_buffers.m_outputSamples.pop_front();
      output(*out);
      out->Return();
    }
  }

  CTestStreamBuffers& Buffers() { return m_buffers; }

private:
  static AEAudioFormat Format()
  {
    AEAudioFormat format;
    format.m_dataFormat = AE_FMT_FLOAT;
    format.m_sampleRate = SAMPLE_RATE;
    format.m_channelLayout = AE_CH_LAYOUT_2_0;
    format.m_frames = CHUNK;
    format.m_frameSize = format.m_channelLayout.Count() * sizeof(float);
    return format;
  }

  // The engine processes planar audio, so a stream's audio always goes through its resampler
  static AEAudioFormat OutputFormat()
  {
    AEAudioFormat format = Format();
    format.m_dataFormat = AE_FMT_FLOATP;
    format.m_frameSize = sizeof(float);
    return format;
  }

  CActiveAEBufferPool m_input;
  CTestStreamBuffers m_buffers;
  uint64_t m_frame{0};
};

// Processes a tone at fromSpeed, then at toSpeed, and returns the speeds the output after the
// change is stamped with
std::vector<double> SpeedsAfterAChange(double fromSpeed, double toSpeed, bool fillPackets = false)
{
  std::vector<double> speeds;
  CToneBuffers tone;
  if (!tone.Create(fillPackets))
  {
    ADD_FAILURE() << "creating the buffers failed";
    return speeds;
  }
  tone.Buffers().SetRR(1.0 / fromSpeed, ATEMPO_THRESHOLD);

  for (int i = 0; i < 100; ++i)
  {
    if (i == 50)
      tone.Buffers().SetRR(1.0 / toSpeed, ATEMPO_THRESHOLD);

    tone.Process(
        [&](const CSampleBuffer& out)
        {
          if (i >= 50)
            speeds.push_back(out.mediaSpeed);
        });
  }
  return speeds;
}

// Plays a minute of a tone at speed, with a sync correction of the ratio about every second as
// when the stream is in sync, and returns the delay of the buffers averaged over ten seconds after
// they have filled and over the last ten seconds, in seconds
std::pair<double, double> DelayWhileInSyncAt(double speed)
{
  CToneBuffers tone;
  if (!tone.Create(false))
  {
    ADD_FAILURE() << "creating the buffers failed";
    return {};
  }

  constexpr double SECONDS = 60.0;
  constexpr double SETTLE = 10.0;
  constexpr double WINDOW = 10.0;
  constexpr int MAX_IDLE_PASSES = 100;
  tone.Buffers().SetRR(1.0 / speed, ATEMPO_THRESHOLD);
  double played = 0.0;
  int idlePasses = 0;
  double nextCorrection = 0.0;
  int corrections = 0;
  double first = 0.0;
  double last = 0.0;
  int firstCount = 0;
  int lastCount = 0;
  while (played < SECONDS)
  {
    if (played >= nextCorrection)
    {
      // Corrections of a few tenths of a percent either way, well inside the atempo threshold
      const double correction = ((corrections++ % 3) - 1) * 0.003 * speed;
      tone.Buffers().SetRR(1.0 / (speed + correction), ATEMPO_THRESHOLD, true);
      nextCorrection += 1.0;
    }

    const double before = played;
    tone.Process([&](const CSampleBuffer& out)
                 { played += static_cast<double>(out.pkt->nb_samples) / SAMPLE_RATE; });
    idlePasses = played > before ? 0 : idlePasses + 1;
    if (idlePasses > MAX_IDLE_PASSES)
    {
      ADD_FAILURE() << "output stopped after " << played << " s at speed " << speed;
      return {};
    }

    const double delay = static_cast<double>(tone.Buffers().GetDelay());
    if (played >= SETTLE && played < SETTLE + WINDOW)
    {
      first += delay;
      ++firstCount;
    }
    else if (played >= SECONDS - WINDOW)
    {
      last += delay;
      ++lastCount;
    }
  }

  if (firstCount == 0 || lastCount == 0)
  {
    ADD_FAILURE() << "no delay measured";
    return {};
  }
  return {first / firstCount, last / lastCount};
}

// A filter that can't change its tempo in place drains at the old one before it changes, so the
// output after a change has to be stamped with the old speed until then
void ExpectTheOldSpeedUntilTheFilterChanges(double fromSpeed, double toSpeed)
{
  const std::vector<double> speeds = SpeedsAfterAChange(fromSpeed, toSpeed);
  const auto changed = std::find_if(speeds.begin(), speeds.end(),
                                    [&](double speed) { return std::abs(speed - toSpeed) < 1e-6; });
  EXPECT_GT(std::distance(speeds.begin(), changed), 0) << "buffers drained at the old speed";
  EXPECT_GT(std::distance(changed, speeds.end()), 0) << "buffers produced at the new speed";
  for (auto it = speeds.begin(); it != changed; ++it)
    EXPECT_NEAR(*it, fromSpeed, 1e-6);
  for (auto it = changed; it != speeds.end(); ++it)
    EXPECT_NEAR(*it, toSpeed, 1e-6);
}
} // namespace

TEST(TestActiveAEStream, StampsTheOldSpeedOnWhatIsLeftAtTheEndOfATempo)
{
  ExpectTheOldSpeedUntilTheFilterChanges(2.0, 1.0);
}

TEST(TestActiveAEStream, StampsAPacketFilledAcrossAChangeWithTheAverageSpeed)
{
  // The tempo changes in place, while a packet is being filled
  const std::vector<double> speeds = SpeedsAfterAChange(1.5, 1.8, true);
  ASSERT_FALSE(speeds.empty());
  for (const double speed : speeds)
  {
    EXPECT_GE(speed, 1.5 - 1e-6);
    EXPECT_LE(speed, 1.8 + 1e-6);
  }
  EXPECT_TRUE(std::any_of(speeds.begin(), speeds.end(),
                          [](double speed) { return speed > 1.5 + 1e-6 && speed < 1.8 - 1e-6; }))
      << "no packet holds output at both speeds";
}

TEST(TestActiveAEStream, DelayStaysPutWhileInSyncAtATempo)
{
  // With the atempo filter's tempo changed by each correction, the input it was counted as having
  // consumed drifted from what it took, by about 0.4% of the time played at 1.5x
  for (const double speed : {1.5, 0.973})
  {
    const auto [first, last] = DelayWhileInSyncAt(speed);
    EXPECT_NEAR(last, first, 0.02) << "speed " << speed;
  }
}

TEST(TestActiveAEStream, CorrectionKeepsTheTempo)
{
  CToneBuffers tone;
  ASSERT_TRUE(tone.Create(false));
  tone.Buffers().SetRR(1.0 / 1.5, ATEMPO_THRESHOLD);
  tone.Buffers().SetRR(1.0 / 1.503, ATEMPO_THRESHOLD, true);
  EXPECT_FLOAT_EQ(tone.Buffers().Tempo(), 1.5f);
  EXPECT_NEAR(tone.Buffers().GetRR(), 1.0 / 1.503, 1e-12);

  // Beyond the threshold, a correction changes the tempo too
  tone.Buffers().SetRR(1.0 / 1.6, ATEMPO_THRESHOLD, true);
  EXPECT_FLOAT_EQ(tone.Buffers().Tempo(), 1.6f);
}

TEST(TestActiveAEStream, ChangeOfSpeedWithinTheThresholdChangesTheTempo)
{
  // Left to the resampler, it would change the pitch
  CToneBuffers tone;
  ASSERT_TRUE(tone.Create(false));
  tone.Buffers().SetRR(1.0 / 1.5, ATEMPO_THRESHOLD);
  tone.Buffers().SetRR(1.0 / 1.52, ATEMPO_THRESHOLD);
  EXPECT_FLOAT_EQ(tone.Buffers().Tempo(), 1.52f);
}

TEST(TestActiveAEStream, NormalSpeedEndsTheTempo)
{
  CToneBuffers tone;
  ASSERT_TRUE(tone.Create(false));
  tone.Buffers().SetRR(1.0 / 0.973, ATEMPO_THRESHOLD);
  EXPECT_FLOAT_EQ(tone.Buffers().Tempo(), 0.973f);
  tone.Buffers().SetRR(1.0, ATEMPO_THRESHOLD);
  EXPECT_FLOAT_EQ(tone.Buffers().Tempo(), 1.0f);
  EXPECT_NEAR(tone.Buffers().GetRR(), 1.0, 1e-12);
}

TEST(TestActiveAEStream, ForwardSpeedKeepsAClockRunningForward)
{
  EXPECT_DOUBLE_EQ(StreamHelpers::ForwardSpeed(1.0), 1.0);
  EXPECT_DOUBLE_EQ(StreamHelpers::ForwardSpeed(0.8), 0.8);
  EXPECT_DOUBLE_EQ(StreamHelpers::ForwardSpeed(2.085), 2.085);
}

TEST(TestActiveAEStream, ForwardSpeedIsNormalWhileTheClockDoesNotRunForward)
{
  EXPECT_DOUBLE_EQ(StreamHelpers::ForwardSpeed(0.0), 1.0);
  EXPECT_DOUBLE_EQ(StreamHelpers::ForwardSpeed(-2.0), 1.0);
}

TEST(TestActiveAEStream, RatioFollowsTheClockWithoutCorrection)
{
  EXPECT_DOUBLE_EQ(StreamHelpers::RatioForSpeed(1.0, 0.0), 1.0);
  EXPECT_DOUBLE_EQ(StreamHelpers::RatioForSpeed(2.0, 0.0), 0.5);
  EXPECT_DOUBLE_EQ(StreamHelpers::RatioForSpeed(0.8, 0.0), 1.25);
}

TEST(TestActiveAEStream, RatioCatchesUpWithinTwiceTheClockSpeed)
{
  // 2x tempo with 23.976 fps on a 100 Hz display. Adding the correction to the ratio instead,
  // 1 / 2.085 + correction, reaches zero at a correction of about -0.48.
  const double clockSpeed = 2.085;
  for (double correction = 0.0; correction >= -5.0; correction -= 0.01)
  {
    const double ratio = StreamHelpers::RatioForSpeed(clockSpeed, correction);
    ASSERT_GT(ratio, 0.0) << "correction " << correction;
    EXPECT_GE(1.0 / ratio, clockSpeed - 1e-9) << "correction " << correction;
    EXPECT_LE(1.0 / ratio, 2.0 * clockSpeed + 1e-9) << "correction " << correction;
  }
  EXPECT_DOUBLE_EQ(StreamHelpers::RatioForSpeed(clockSpeed, -5.0), 1.0 / (2.0 * clockSpeed));
}

TEST(TestActiveAEStream, RatioSlowsDownToHalfTheClockSpeedAtMost)
{
  EXPECT_DOUBLE_EQ(StreamHelpers::RatioForSpeed(2.0, 0.5), 1.0 / 1.5);
  EXPECT_DOUBLE_EQ(StreamHelpers::RatioForSpeed(2.0, 5.0), 1.0);
}

TEST(TestActiveAEStream, RatioMatchesTheFormerCorrectionAtNormalSpeed)
{
  // Small corrections at 1x are what they were when added to the ratio
  for (const double correction : {-0.01, -0.001, 0.001, 0.01})
    EXPECT_NEAR(StreamHelpers::RatioForSpeed(1.0, correction), 1.0 + correction, 2e-4)
        << "correction " << correction;
}
