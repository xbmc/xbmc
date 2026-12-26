/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESink.h"
#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEDeviceInfo.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "threads/Event.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace ActiveAE;

namespace
{
constexpr const char* DRIVER = "TESTFALLBACK";

class CDummyPassthroughSink : public IAESink
{
public:
  const char* GetName() override { return DRIVER; }

  bool Initialize(AEAudioFormat& format, std::string& device) override
  {
    format.m_dataFormat = AE_FMT_S16NE;
    format.m_frames = 256;
    format.m_frameSize = format.m_channelLayout.Count() * sizeof(int16_t);
    return true;
  }

  void Deinitialize() override {}
  double GetCacheTotal() override { return 0.1; }
  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override
  {
    return frames;
  }
  void GetDelay(AEDelayStatus& status) override { status.SetDelay(0.0); }
};

class CTestActiveAESink : public CActiveAESink
{
public:
  explicit CTestActiveAESink(CEvent* inMsgEvent) : CActiveAESink(inMsgEvent) {}

  void ConfigureAndOpen(const std::string& device,
                        const AEAudioFormat& format,
                        std::vector<AE::AESinkInfo> sinkInfoList)
  {
    m_device = device;
    m_requestedFormat = format;
    m_sinkInfoList = std::move(sinkInfoList);
    m_extError = false;
    m_extFallback = false;
    m_extReserved = false;
    OpenSink();
  }

  bool HasSink() const { return m_sink != nullptr; }
  bool HasError() const { return m_extError; }
  bool IsFallbackNull() const { return m_extFallback; }
  const std::string& OpenedDevice() const { return m_device; }
};

CAEDeviceInfo MakeDevice(const std::string& name, bool wantsIec)
{
  CAEDeviceInfo info;
  info.m_deviceName = name;
  info.m_displayName = name;
  info.m_deviceType = AE_DEVTYPE_HDMI;
  info.m_channels = AE_CH_LAYOUT_7_1;
  info.m_sampleRates = {48000, 192000};
  info.m_dataFormats = {AE_FMT_RAW, AE_FMT_S16NE};
  info.m_streamTypes = {CAEStreamInfo::STREAM_TYPE_AC3, CAEStreamInfo::STREAM_TYPE_TRUEHD};
  info.m_wantsIECPassthrough = wantsIec;
  return info;
}

AEAudioFormat MakeRawFormat(CAEStreamInfo::DataType type)
{
  AEAudioFormat fmt;
  fmt.m_dataFormat = AE_FMT_RAW;
  fmt.m_sampleRate = 48000;
  fmt.m_channelLayout = AE_CH_LAYOUT_2_0;
  fmt.m_streamInfo.m_type = type;
  fmt.m_streamInfo.m_sampleRate = 48000;
  fmt.m_streamInfo.m_frameSize = 1536;
  return fmt;
}

class TestActiveAESinkFallback : public ::testing::Test
{
protected:
  void SetUp() override
  {
    AE::CAESinkFactory::ClearSinks();
    s_attempts.clear();
    s_failDevice.clear();

    AE::AESinkRegEntry entry;
    entry.sinkName = DRIVER;
    entry.createFunc = [](std::string& device, AEAudioFormat& format) -> std::unique_ptr<IAESink>
    {
      s_attempts.push_back(device);
      if (device == s_failDevice)
        return {};
      auto sink = std::make_unique<CDummyPassthroughSink>();
      if (!sink->Initialize(format, device))
        return {};
      return sink;
    };
    entry.enumerateFunc = [](AEDeviceInfoList&, bool) {};
    entry.cleanupFunc = [] {};
    AE::CAESinkFactory::RegisterSink(entry);
  }

  void TearDown() override { AE::CAESinkFactory::ClearSinks(); }

  static inline std::vector<std::string> s_attempts;
  static inline std::string s_failDevice;
};

} // namespace

TEST_F(TestActiveAESinkFallback, RawPassthroughDoesNotFallBackToIecDevice)
{
  s_failDevice = "raw";

  AE::AESinkInfo sinkInfo;
  sinkInfo.m_sinkName = DRIVER;
  sinkInfo.m_deviceInfoList = {MakeDevice("iec", true), MakeDevice("raw", false)};

  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureAndOpen(std::string(DRIVER) + ":raw",
                        MakeRawFormat(CAEStreamInfo::STREAM_TYPE_TRUEHD), {sinkInfo});

  EXPECT_TRUE(sink.HasSink());
  EXPECT_FALSE(sink.HasError());
  EXPECT_TRUE(sink.IsFallbackNull());
  EXPECT_TRUE(sink.NeedIecPack());
  EXPECT_EQ(s_attempts, (std::vector<std::string>{"raw"}));
}

TEST_F(TestActiveAESinkFallback, IecPassthroughDoesNotFallBackToRawDevice)
{
  s_failDevice = "iec";

  AE::AESinkInfo sinkInfo;
  sinkInfo.m_sinkName = DRIVER;
  sinkInfo.m_deviceInfoList = {MakeDevice("raw", false), MakeDevice("iec", true)};

  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureAndOpen(std::string(DRIVER) + ":iec", MakeRawFormat(CAEStreamInfo::STREAM_TYPE_AC3),
                        {sinkInfo});

  EXPECT_TRUE(sink.HasSink());
  EXPECT_FALSE(sink.HasError());
  EXPECT_TRUE(sink.IsFallbackNull());
  EXPECT_TRUE(sink.NeedIecPack());
  EXPECT_EQ(s_attempts, (std::vector<std::string>{"iec"}));
}

TEST_F(TestActiveAESinkFallback, IecPassthroughFallsBackToMatchingIecDevice)
{
  s_failDevice = "iec1";

  AE::AESinkInfo sinkInfo;
  sinkInfo.m_sinkName = DRIVER;
  sinkInfo.m_deviceInfoList = {MakeDevice("iec0", true), MakeDevice("iec1", true)};

  CEvent event;
  CTestActiveAESink sink(&event);
  sink.ConfigureAndOpen(std::string(DRIVER) + ":iec1",
                        MakeRawFormat(CAEStreamInfo::STREAM_TYPE_AC3), {sinkInfo});

  EXPECT_TRUE(sink.HasSink());
  EXPECT_FALSE(sink.HasError());
  EXPECT_FALSE(sink.IsFallbackNull());
  EXPECT_TRUE(sink.NeedIecPack());
  EXPECT_EQ(sink.OpenedDevice(), std::string(DRIVER) + ":iec0");
  EXPECT_EQ(s_attempts, (std::vector<std::string>{"iec1", "iec0"}));
}
