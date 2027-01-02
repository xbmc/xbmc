/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderInfo.h"
#include "cores/VideoSettings.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <list>
#include <map>
#include <string>

extern "C"
{
#include <libavcodec/codec_id.h>
}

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
  /*!
   * @brief Whether the platform can present video tunneled against the given audio stream.
   */
  virtual bool SupportsAudioTunneling(AVCodecID codecId) { return false; }
  //! Tunneled playback: whether output held while paused was lost, cleared when a pause starts
  virtual bool TunnelOutputLost() const { return false; }
  virtual void ResetTunnelOutputLost() {}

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
  /*!
   * @brief Whether the video decoder may present the video itself, synchronized by the platform
   * to the audio output (tunneled playback). Set by the player before it opens the video.
   */
  void SetTunnelingAllowed(bool allowed);
  bool IsTunnelingAllowed();
  /*!
   * @brief Set by a video decoder while it presents the video itself (tunneled playback)
   */
  void SetVideoTunneled(bool tunneled);
  bool IsVideoTunneled();
  /*!
   * @brief Set by a video decoder that cannot drop pre-target frames on accurate seeks
   * (e.g. tunneled MediaCodec on Android < 14 without BUFFER_FLAG_DECODE_ONLY).
   */
  void SetVideoSeekToKeyFrame(bool keyFrame);
  bool VideoSeekToKeyFrame();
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
  bool m_tunnelingAllowed{false};
  bool m_videoTunneled{false};
  bool m_videoSeekToKeyFrame{false};
  bool m_isStreaming{false};

  // settings
  CCriticalSection m_settingsSection;
  CVideoSettings m_videoSettings;
  std::unique_ptr<CVideoSettingsLocked> m_videoSettingsLocked;
};
