/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "cores/VideoPlayer/VideoRenderers/RenderInfo.h"
#include "cores/VideoSettings.h"
#include "threads/CriticalSection.h"

#include <array>
#include <atomic>
#include <chrono>
#include <list>
#include <map>
#include <string>

class CProcessInfo;
class CDataCacheCore;

using CreateProcessControl = CProcessInfo* (*)();

class CProcessInfo
{
public:
  static CProcessInfo* CreateInstance();
  static void RegisterProcessControl(const std::string& id, CreateProcessControl createFunc);
  virtual ~CProcessInfo() = default;
  void SetDataCache(CDataCacheCore *cache);

  // player video
  void ResetVideoCodecInfo();
  void SetVideoDecoderName(const std::string &name, bool isHw);
  std::string GetVideoDecoderName();
  bool IsVideoHwDecoder();
  void SetVideoDeintMethod(const std::string &method);
  std::string GetVideoDeintMethod();
  void SetVideoPixelFormat(const std::string &pixFormat);
  std::string GetVideoPixelFormat();
  void SetVideoStereoMode(const std::string &mode);
  std::string GetVideoStereoMode();
  void SetVideoDimensions(int width, int height);
  void GetVideoDimensions(int &width, int &height);
  void SetVideoFps(float fps);
  float GetVideoFps();
  void SetVideoDAR(float dar);
  float GetVideoDAR();
  void SetVideoLiveBitRate(int bitRate);
  int GetVideoLiveBitRate();
  void SetVideoQueueLevel(int level);
  int GetVideoQueueLevel();
  void SetVideoQueueDataLevel(int level);
  int GetVideoQueueDataLevel();
  void SetVideoInterlaced(bool interlaced);
  bool GetVideoInterlaced();
  void AddVideoFrameSize(uint32_t size, char type, double time);
  void AddAudioPacketSize(uint32_t size, double time);
  //! Start over, when flushed after a seek with a mark at the next packet, else without the
  //! events from before
  void ResetVideoFrameSizes(bool flushed);
  //! Forget the audio packet sizes, e.g. after a seek, so replayed packets aren't counted twice
  void ResetAudioPacketSizes();
  void GetVideoFrameSizes(DEBUG_INFO_FRAMES& info);
  virtual EINTERLACEMETHOD GetFallbackDeintMethod();
  virtual void SetSwDeinterlacingMethods();
  void UpdateDeinterlacingMethods(std::list<EINTERLACEMETHOD> &methods);
  bool Supports(EINTERLACEMETHOD method) const;
  void SetDeinterlacingMethodDefault(EINTERLACEMETHOD method);
  EINTERLACEMETHOD GetDeinterlacingMethodDefault() const;
  CVideoBufferManager& GetVideoBufferManager();
  std::vector<AVPixelFormat> GetPixFormats();
  void SetPixFormats(std::vector<AVPixelFormat> &formats);

  // player audio info
  void ResetAudioCodecInfo();
  void SetAudioDecoderName(const std::string &name);
  std::string GetAudioDecoderName();
  void SetAudioChannels(const std::string &channels);
  std::string GetAudioChannels();
  void SetAudioSampleRate(int sampleRate);
  int GetAudioSampleRate();
  void SetAudioBitsPerSample(int bitsPerSample);
  int GetAudioBitsPerSample();
  void SetAudioLiveBitRate(int bitRate);
  int GetAudioLiveBitRate();
  void SetAudioQueueLevel(int level);
  int GetAudioQueueLevel();
  void SetAudioQueueDataLevel(int level);
  int GetAudioQueueDataLevel();
  virtual bool AllowDTSHDDecode();
  virtual bool WantsRawPassthrough() { return false; }

  // subtitle info
  void ResetSubtitleCodecInfo();
  void SetSubtitleDecoderName(const std::string& name);
  std::string GetSubtitleDecoderName();

  // render info
  void SetRenderClockSync(bool enabled);
  bool IsRenderClockSync();
  void UpdateRenderInfo(CRenderInfo &info);
  void UpdateRenderBuffers(int queued, int discard, int free);
  void GetRenderBuffers(int &queued, int &discard, int &free);
  virtual std::vector<AVPixelFormat> GetRenderFormats();
  virtual bool WantsDolbyVisionRpu() { return false; }

  // player states
  /*!
   * @brief Notifies that a seek operation has finished
   * @param offset - the seek offset
  */
  void SeekFinished(int64_t offset);

  void SetStateSeeking(bool active);
  bool IsSeeking();
  void SetStateRealtime(bool state);
  bool IsRealtimeStream();
  void SetRealtimeAudioPassthrough(bool allowed);
  bool IsRealtimeAudioPassthroughAllowed();
  void SetStateStreaming(bool isStreaming);
  bool IsStreaming();
  void SetSpeed(float speed);
  void SetNewSpeed(float speed);
  float GetNewSpeed();
  void SetFrameAdvance(bool fa);
  bool IsFrameAdvance();
  void SetTempo(float tempo);
  void SetNewTempo(float tempo);
  float GetNewTempo();
  bool IsTempoAllowed(float tempo);
  void SetLevelVQ(int level);
  int GetLevelVQ();
  void SetGuiRender(bool gui);
  bool GetGuiRender();
  void SetVideoRender(bool video);
  bool GetVideoRender();
  unsigned int GetMaxPassthroughOffSyncDuration() const;

  void SetPlayTimes(time_t start, int64_t current, int64_t min, int64_t max);
  int64_t GetMaxTime();

  // settings
  CVideoSettings GetVideoSettings();
  void SetVideoSettings(CVideoSettings &settings);
  CVideoSettingsLocked& GetVideoSettingsLocked();

protected:
  CProcessInfo();

  virtual float MinTempoPlatform();
  virtual float MaxTempoPlatform();

  static std::map<std::string, CreateProcessControl> m_processControls;
  CDataCacheCore *m_dataCache = nullptr;

  // player video info
  bool m_videoIsHWDecoder;
  std::string m_videoDecoderName;
  std::string m_videoDeintMethod;
  std::string m_videoPixelFormat;
  std::string m_videoStereoMode;
  int m_videoWidth;
  int m_videoHeight;
  float m_videoFPS;
  float m_videoDAR;
  int m_videoLiveBitRate = 0;
  int m_videoQueueLevel = 0;
  int m_videoQueueDataLevel = 0;
  bool m_videoIsInterlaced;
  std::list<EINTERLACEMETHOD> m_deintMethods;
  EINTERLACEMETHOD m_deintMethodDefault;
  mutable CCriticalSection m_videoCodecSection;
  CCriticalSection m_videoFramesSection;
  std::vector<DEBUG_INFO_FRAME> m_videoFrames;
  uint64_t m_videoFrameCount{0};
  uint64_t m_videoFrameRestarts{0};
  bool m_videoFrameSeek{false}; //!< the next packet is the first one after a seek
  uint8_t m_videoFrameEvents{0}; //!< taken, but not at a packet yet
  uint64_t m_videoFrameSerial{0}; //!< changes with the frames and the audio packets
  struct AudioSlot
  {
    int64_t slot{INT64_MIN};
    uint32_t bytes{0};
  };
  std::array<AudioSlot, 4096> m_audioSlots; //!< audio bytes per 50 ms, by time stamp
  bool m_audioSlotsUsed{false};
  // The audio is known without gaps from the first to the last slot. A slot in between can be
  // empty, as packets can be longer than a slot.
  int64_t m_audioFirstSlot{0};
  int64_t m_audioLastSlot{0};
  CVideoBufferManager m_videoBufferManager;
  std::vector<AVPixelFormat> m_pixFormats;

  // player audio info
  std::string m_audioDecoderName;
  std::string m_audioChannels;
  int m_audioSampleRate;
  int m_audioBitsPerSample;
  int m_audioLiveBitRate = 0;
  int m_audioQueueLevel = 0;
  int m_audioQueueDataLevel = 0;
  CCriticalSection m_audioCodecSection;

  // player subtitle info
  std::string m_subtitleDecoderName;
  CCriticalSection m_subtitleCodecSection;

  // render info
  CCriticalSection m_renderSection;
  bool m_isClockSync = false;
  CRenderInfo m_renderInfo;
  int m_renderBufQueued = 0;
  int m_renderBufFree = 0;
  int m_renderBufDiscard = 0;

  // player states
  CCriticalSection m_stateSection;
  bool m_stateSeeking;
  std::atomic_int m_levelVQ;
  std::atomic_bool m_renderGuiLayer;
  std::atomic_bool m_renderVideoLayer;
  float m_tempo;
  float m_newTempo;
  float m_speed;
  float m_newSpeed;
  bool m_frameAdvance;
  time_t m_startTime;
  int64_t m_time;
  int64_t m_timeMax;
  int64_t m_timeMin;
  bool m_realTimeStream;
  bool m_realtimeAudioPassthrough{false};
  bool m_isStreaming{false};

  // settings
  CCriticalSection m_settingsSection;
  CVideoSettings m_videoSettings;
  std::unique_ptr<CVideoSettingsLocked> m_videoSettingsLocked;
};
