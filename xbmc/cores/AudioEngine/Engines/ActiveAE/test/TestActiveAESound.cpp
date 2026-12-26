/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "cores/AudioEngine/AESinkFactory.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Interfaces/AESound.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEDeviceInfo.h"
#include "filesystem/File.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
constexpr const char* DRIVER = "FAKESOUND";
constexpr const char* DEVICE = "speakers";
constexpr unsigned int SAMPLE_RATE = 48000;
constexpr unsigned int CHUNK = 1024;
constexpr unsigned int SOUND_FRAMES = SAMPLE_RATE / 10;

// With a planar sink the engine mixes in planar float while it has a stream, and in interleaved
// float while it has none
class CPlanarSink : public IAESink
{
public:
  // Frames played with the sound's levels, positive on the left and negative on the right
  static inline std::atomic<unsigned int> soundFrames{0};
  // Frames with a level of the other channel
  static inline std::atomic<unsigned int> wrongFrames{0};

  const char* GetName() override { return DRIVER; }

  bool Initialize(AEAudioFormat& format, std::string& device) override
  {
    format.m_dataFormat = AE_FMT_FLOATP;
    format.m_sampleRate = SAMPLE_RATE;
    format.m_channelLayout = AE_CH_LAYOUT_2_0;
    format.m_frames = CHUNK;
    format.m_frameSize = format.m_channelLayout.Count() * sizeof(float);
    return true;
  }

  void Deinitialize() override {}
  double GetCacheTotal() override { return 0.0; }

  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override
  {
    const float* left = reinterpret_cast<const float*>(data[0]) + offset;
    const float* right = reinterpret_cast<const float*>(data[1]) + offset;
    unsigned int sound = 0;
    for (unsigned int i = 0; i < frames; ++i)
    {
      if (left[i] < -0.1f || right[i] > 0.1f)
        ++wrongFrames;
      else if (left[i] > 0.1f && right[i] < -0.1f)
        ++sound;
    }
    soundFrames += sound;
    std::this_thread::sleep_for(std::chrono::microseconds(frames * 1000000ULL / SAMPLE_RATE));
    return frames;
  }

  void GetDelay(AEDelayStatus& status) override { status.SetDelay(0.0); }

  static void Register()
  {
    AE::AESinkRegEntry entry;
    entry.sinkName = DRIVER;
    entry.createFunc = [](std::string& device, AEAudioFormat& format) -> std::unique_ptr<IAESink>
    {
      auto sink = std::make_unique<CPlanarSink>();
      sink->Initialize(format, device);
      return sink;
    };
    entry.enumerateFunc = [](AEDeviceInfoList& list, bool force)
    {
      CAEDeviceInfo info;
      info.m_deviceName = DEVICE;
      info.m_displayName = DEVICE;
      info.m_deviceType = AE_DEVTYPE_PCM;
      info.m_channels = AE_CH_LAYOUT_2_0;
      info.m_sampleRates.push_back(SAMPLE_RATE);
      info.m_dataFormats.push_back(AE_FMT_FLOATP);
      info.m_wantsIECPassthrough = false;
      info.m_onlyPCM = true;
      list.clear();
      list.push_back(info);
    };
    entry.cleanupFunc = [] {};
    AE::CAESinkFactory::RegisterSink(entry);
  }
};

// A 16 bit stereo WAV file, at a constant positive level on the left and negative on the right
std::vector<uint8_t> MakeWav()
{
  std::vector<uint8_t> wav;
  const auto text = [&wav](const char* id) { wav.insert(wav.end(), id, id + 4); };
  const auto number = [&wav](uint32_t value, int bytes)
  {
    for (int i = 0; i < bytes; ++i)
      wav.push_back(static_cast<uint8_t>(value >> (8 * i)));
  };

  constexpr uint32_t dataSize = SOUND_FRAMES * 4;
  text("RIFF");
  number(36 + dataSize, 4);
  text("WAVE");
  text("fmt ");
  number(16, 4);
  number(1, 2); // PCM
  number(2, 2); // channels
  number(SAMPLE_RATE, 4);
  number(SAMPLE_RATE * 4, 4);
  number(4, 2); // bytes per frame
  number(16, 2); // bits per sample
  text("data");
  number(dataSize, 4);
  for (unsigned int i = 0; i < SOUND_FRAMES; ++i)
  {
    number(static_cast<uint16_t>(16000), 2);
    number(static_cast<uint16_t>(-16000), 2);
  }
  return wav;
}

class TestActiveAESound : public ::testing::Test
{
protected:
  void SetUp() override
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    m_savedDevice = settings->GetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE);
    m_savedSoundMode = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_GUISOUNDMODE);

    AE::CAESinkFactory::ClearSinks();
    CPlanarSink::Register();
    ASSERT_TRUE(settings->SetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE,
                                    std::string(DRIVER) + ":" + DEVICE));
    ASSERT_TRUE(settings->SetInt(CSettings::SETTING_AUDIOOUTPUT_GUISOUNDMODE, AE_SOUND_IDLE));

    CPlanarSink::wrongFrames = 0;
    m_engine = std::make_unique<ActiveAE::CActiveAE>();
    m_engine->Start();

    m_file = XBMC_CREATETEMPFILE(".wav");
    ASSERT_NE(m_file, nullptr);
    const std::vector<uint8_t> wav = MakeWav();
    ASSERT_EQ(m_file->Write(wav.data(), wav.size()), static_cast<ssize_t>(wav.size()));
    m_file->Close();
    m_sound = m_engine->MakeSound(XBMC_TEMPFILEPATH(m_file));
    ASSERT_TRUE(m_sound);
  }

  void TearDown() override
  {
    m_sound.reset();
    m_engine.reset();
    XBMC_DELETETEMPFILE(m_file);
    AE::CAESinkFactory::ClearSinks();

    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    settings->SetInt(CSettings::SETTING_AUDIOOUTPUT_GUISOUNDMODE, m_savedSoundMode);
    settings->SetString(CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE, m_savedDevice);
  }

  // Returns whether the sink played at least that many frames of the sound
  bool PlayAndListen(unsigned int frames)
  {
    CPlanarSink::soundFrames = 0;
    m_sound->Play();
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (CPlanarSink::soundFrames < frames && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(1ms);
    return CPlanarSink::soundFrames >= frames;
  }

  std::unique_ptr<ActiveAE::CActiveAE> m_engine;
  IAE::SoundPtr m_sound;
  XFILE::CFile* m_file{nullptr};
  std::string m_savedDevice;
  int m_savedSoundMode{AE_SOUND_IDLE};
};
} // namespace

TEST_F(TestActiveAESound, PlaysRightAfterAStreamOfAnotherFormat)
{
  // All of it, so that none is left to be heard below
  ASSERT_TRUE(PlayAndListen(SOUND_FRAMES));

  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_FLOAT;
  format.m_sampleRate = SAMPLE_RATE;
  format.m_channelLayout = AE_CH_LAYOUT_2_0;
  IAE::StreamPtr stream = m_engine->MakeStream(format);
  ASSERT_TRUE(stream);

  // Not finishing the stream makes the engine keep its format for another second
  stream.get_deleter().setFinish(false);
  stream.reset();
  EXPECT_TRUE(PlayAndListen(1));
  EXPECT_EQ(CPlanarSink::wrongFrames, 0u);
}
