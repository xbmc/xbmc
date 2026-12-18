/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Utils/AEDeviceInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"

#include <deque>
#include <set>

#include <androidjni/AudioTrack.h>

class CAESinkAUDIOTRACK : public IAESink
{
public:
  const char* GetName() override { return "AUDIOTRACK"; }

  CAESinkAUDIOTRACK();
  ~CAESinkAUDIOTRACK() override;

  bool Initialize(AEAudioFormat& format, std::string& device) override;
  void Deinitialize() override;
  bool IsInitialized();

  void GetDelay(AEDelayStatus& status) override;
  double GetLatency() override;
  double GetCacheTotal() override;
  unsigned int AddPackets(uint8_t** data, unsigned int frames, unsigned int offset) override;
  void AddPause(unsigned int millis) override;
  void Drain() override;
  void Flush() override;
  // HW A/V sync: a paused track holds the tunneled video, an emptied or released one lets it run on
  bool HoldsPausedOutput() override { return m_hwSyncSession > 0; }
  void SetPresentationTime(double ms) override;
  static void          EnumerateDevicesEx(AEDeviceInfoList &list, bool force = false);
  static void Register();
  static std::unique_ptr<IAESink> Create(std::string& device, AEAudioFormat& desiredFormat);

protected:
  static jni::CJNIAudioTrack* CreateAudioTrack(
      int stream, int sampleRate, int channelMask, int encoding, int bufferSize, int hwSyncSession);
  static bool IsSupported(int sampleRateInHz, int channelConfig, int audioFormat);
  static bool VerifySinkConfiguration(int sampleRate,
                                      int channelMask,
                                      int encoding,
                                      bool isRaw = false);
  static void UpdateAvailablePCMCapabilities();
  static void UpdateAvailablePassthroughCapabilities(bool isRaw = false);

  int AudioTrackWrite(char* audioData, int offsetInBytes, int sizeInBytes);
  int AudioTrackWrite(char* audioData, int sizeInBytes, int64_t timestamp);
  bool UpdateHwSync();
  int TunnelSession() const;
  void ResetPositions();

private:
  jni::CJNIAudioTrack  *m_at_jni;
  int     m_jniAudioFormat;

  double                m_duration_written;
  unsigned int          m_min_buffer_size;
  uint64_t              m_headPos;
  uint64_t m_headPosOld;
  uint32_t m_stuckCounter;
  bool m_stuckIndicator = false;
  uint64_t m_timestampPos = 0;
  int64_t m_timestampFramePos = 0;
  int64_t m_timestampNanoTime = 0;
  int64_t m_flushTime = 0;
  bool m_rawNeedsFlush = false;
  bool m_timestampValid = false;
  // Moving Average computes the weighted average delay over
  // a fixed size of delay values - current size: 20 values
  double                GetMovingAverageDelay(double newestdelay);
  double GetRawStartupDelay();

  // We maintain our linear weighted average delay counter in here
  // The n-th value (timely oldest value) is weighted with 1/n
  // the newest value gets a weight of 1
  std::deque<double>   m_linearmovingaverage;

  static CAEDeviceInfo m_info;
  static CAEDeviceInfo m_info_raw;
  static CAEDeviceInfo m_info_iec;
  static bool m_hasIEC;
  static std::set<unsigned int>       m_sink_sampleRates;
  static bool m_sinkSupportsFloat;
  static bool m_sinkSupportsMultiChannelFloat;
  static bool m_passthrough_use_eac3;

  AEAudioFormat      m_format;
  int16_t           *m_alignedS16;
  unsigned int       m_sink_frameSize;
  unsigned int       m_sink_sampleRate;
  bool               m_passthrough;
  double             m_audiotrackbuffer_sec;
  double m_audiotrackbuffer_sec_orig;
  int                m_encoding;
  double m_pause_ms = 0.0;
  double m_delay = 0.0;
  double m_hw_delay = 0.0;
  bool m_startPending = true;
  int64_t m_startWriteCounter = 0;
  double m_startLag = 0.0;
  bool m_rawLatencyWarned = false;
  CJNIAudioTimestamp m_timestamp;
  XbmcThreads::EndTime<> m_stampTimer;
  bool m_superviseAudioDelay = false;

  // tunneled playback: AudioTrack bound to the decoder's audio session with FLAG_HW_AV_SYNC
  int m_atChannelMask = 0;
  // RAW passthrough AudioTrack size without tunneling, and its playing time
  unsigned int m_rawBaseBufferSize = 0;
  double m_rawBaseSec = 0.0;
  double m_rawByteRate = 0.0; // bytes per second of the RAW stream where known (AC3, E-AC3)
  unsigned int RawBufferSize(int hwSyncSession) const;
  void RestoreRawBufferSize();
  double RawBufferSeconds(unsigned int bytes) const;
  int m_tunnelSession = 0; // session requested by the decoder when the track was built
  int m_hwSyncSession = 0; // session the track is actually bound to (0 = no HW A/V sync)
  double m_ptsAnchorMs = 0.0;
  double m_lastPtsMs = 0.0;
  bool m_lastPtsSet = false;
  bool m_ptsValid = false;
  double m_hwSyncPauseMs = 0.0; // HW A/V sync: engine pause since the last write
  int64_t m_resumeStampPos = 0; // HW sync: timestamp position when the track was resumed
};
