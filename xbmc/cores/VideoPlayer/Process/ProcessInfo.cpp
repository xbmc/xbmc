/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProcessInfo.h"

#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/VideoRenderers/DebugEvents.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"

#include <cmath>
#include <memory>
#include <mutex>
#include <utility>

CCriticalSection createSection;
std::map<std::string, CreateProcessControl> CProcessInfo::m_processControls;

void CProcessInfo::RegisterProcessControl(const std::string& id, CreateProcessControl createFunc)
{
  std::unique_lock lock(createSection);

  m_processControls.clear();
  m_processControls[id] = createFunc;
}

CProcessInfo* CProcessInfo::CreateInstance()
{
  std::unique_lock lock(createSection);

  CProcessInfo *ret = nullptr;
  for (auto &info : m_processControls)
  {
    ret = info.second();
    if (ret)
      return ret;
  }
  return new CProcessInfo();
}

CProcessInfo::CProcessInfo()
{
  m_videoSettingsLocked =
      std::make_unique<CVideoSettingsLocked>(m_videoSettings, m_settingsSection);
}

void CProcessInfo::SetDataCache(CDataCacheCore *cache)
{
  m_dataCache = cache;

  ResetVideoCodecInfo();
  m_renderGuiLayer = false;
  m_renderVideoLayer = false;
  m_dataCache->SetGuiRender(m_renderGuiLayer);
  m_dataCache->SetVideoRender(m_renderVideoLayer);

  std::unique_lock lock(m_renderSection);
  m_isClockSync = false;
  m_dataCache->SetRenderClockSync(false);
}

//******************************************************************************
// video codec
//******************************************************************************
void CProcessInfo::ResetVideoCodecInfo()
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoIsHWDecoder = false;
  m_videoDecoderName = "unknown";
  m_videoDeintMethod = "unknown";
  m_videoPixelFormat = "unknown";
  m_videoStereoMode.clear();
  m_videoWidth = 0;
  m_videoHeight = 0;
  m_videoFPS = 0.0;
  m_videoDAR = 0.0;
  m_videoLiveBitRate = 0;
  m_videoQueueLevel = 0;
  m_videoQueueDataLevel = 0;
  m_videoIsInterlaced = false;
  m_deintMethods.clear();
  m_deintMethods.push_back(EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE);
  m_deintMethodDefault = EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
  m_stateSeeking = false;

  if (m_dataCache)
  {
    m_dataCache->SetVideoDecoderName(m_videoDecoderName, m_videoIsHWDecoder);
    m_dataCache->SetVideoDeintMethod(m_videoDeintMethod);
    m_dataCache->SetVideoPixelFormat(m_videoPixelFormat);
    m_dataCache->SetVideoDimensions(m_videoWidth, m_videoHeight);
    m_dataCache->SetVideoFps(m_videoFPS);
    m_dataCache->SetVideoDAR(m_videoDAR);
    m_dataCache->SetStateSeeking(m_stateSeeking);
    m_dataCache->SetVideoStereoMode(m_videoStereoMode);
    m_dataCache->SetVideoLiveBitRate(m_videoLiveBitRate);
    m_dataCache->SetVideoQueueLevel(m_videoQueueLevel);
    m_dataCache->SetVideoQueueDataLevel(m_videoQueueDataLevel);
  }

  std::unique_lock framesLock(m_videoFramesSection);
  m_videoFrames.clear();
  m_videoFrameCount = 0;
  m_videoFrameRestarts++;
  // Events from before belong to no packet
  KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::FRAME_SIZES);
  m_videoFrameSerial++;
}

void CProcessInfo::SetVideoDecoderName(const std::string &name, bool isHw)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoIsHWDecoder = isHw;
  m_videoDecoderName = name;

  if (m_dataCache)
    m_dataCache->SetVideoDecoderName(m_videoDecoderName, m_videoIsHWDecoder);
}

std::string CProcessInfo::GetVideoDecoderName()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoDecoderName;
}

bool CProcessInfo::IsVideoHwDecoder()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoIsHWDecoder;
}

void CProcessInfo::SetVideoDeintMethod(const std::string &method)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoDeintMethod = method;

  if (m_dataCache)
    m_dataCache->SetVideoDeintMethod(m_videoDeintMethod);
}

std::string CProcessInfo::GetVideoDeintMethod()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoDeintMethod;
}

void CProcessInfo::SetVideoPixelFormat(const std::string &pixFormat)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoPixelFormat = pixFormat;

  if (m_dataCache)
    m_dataCache->SetVideoPixelFormat(m_videoPixelFormat);
}

std::string CProcessInfo::GetVideoPixelFormat()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoPixelFormat;
}

void CProcessInfo::SetVideoStereoMode(const std::string &mode)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoStereoMode = mode;

  if (m_dataCache)
    m_dataCache->SetVideoStereoMode(m_videoStereoMode);
}

std::string CProcessInfo::GetVideoStereoMode()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoStereoMode;
}

void CProcessInfo::SetVideoDimensions(int width, int height)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoWidth = width;
  m_videoHeight = height;

  if (m_dataCache)
    m_dataCache->SetVideoDimensions(m_videoWidth, m_videoHeight);
}

void CProcessInfo::GetVideoDimensions(int &width, int &height)
{
  std::unique_lock lock(m_videoCodecSection);

  width = m_videoWidth;
  height = m_videoHeight;
}

void CProcessInfo::SetVideoLiveBitRate(int bitRate)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoLiveBitRate = bitRate;

  if (m_dataCache)
    m_dataCache->SetVideoLiveBitRate(m_videoLiveBitRate);
}

int CProcessInfo::GetVideoLiveBitRate()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoLiveBitRate;
}

void CProcessInfo::SetVideoQueueLevel(int level)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoQueueLevel = level;

  if (m_dataCache)
    m_dataCache->SetVideoQueueLevel(m_videoQueueLevel);
}

int CProcessInfo::GetVideoQueueLevel()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoQueueLevel;
}

void CProcessInfo::SetVideoQueueDataLevel(int level)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoQueueDataLevel = level;

  if (m_dataCache)
    m_dataCache->SetVideoQueueDataLevel(m_videoQueueDataLevel);
}

int CProcessInfo::GetVideoQueueDataLevel()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoQueueDataLevel;
}

void CProcessInfo::SetVideoFps(float fps)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoFPS = fps;

  if (m_dataCache)
    m_dataCache->SetVideoFps(m_videoFPS);
}

float CProcessInfo::GetVideoFps()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoFPS;
}

void CProcessInfo::SetVideoDAR(float dar)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoDAR = dar;

  if (m_dataCache)
    m_dataCache->SetVideoDAR(m_videoDAR);
}

float CProcessInfo::GetVideoDAR()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoDAR;
}

void CProcessInfo::SetVideoInterlaced(bool interlaced)
{
  std::unique_lock lock(m_videoCodecSection);

  m_videoIsInterlaced = interlaced;

  if (m_dataCache)
    m_dataCache->SetVideoInterlaced(interlaced);
}

bool CProcessInfo::GetVideoInterlaced()
{
  std::unique_lock lock(m_videoCodecSection);

  return m_videoIsInterlaced;
}

namespace
{
constexpr double AUDIO_SLOT_SECONDS = 0.05;
constexpr int64_t AUDIO_SLOTS_PER_SECOND = 20;

int64_t TimeToAudioSlot(double time)
{
  return static_cast<int64_t>(std::floor(time / AUDIO_SLOT_SECONDS));
}
} // namespace

void CProcessInfo::AddVideoFrameSize(uint32_t size, char type, double time)
{
  std::unique_lock lock(m_videoFramesSection);

  // A packet from before the flush can come after the seek's event, so the seek waits for the flush
  m_videoFrameEvents |= KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::FRAME_SIZES);
  uint8_t events = m_videoFrameEvents & ~static_cast<uint8_t>(KODI::DEBUG_EVENTS::SEEK);
  m_videoFrameEvents &= KODI::DEBUG_EVENTS::SEEK;
  if (std::exchange(m_videoFrameSeek, false))
    events |= KODI::DEBUG_EVENTS::SEEK;

  if (m_videoFrames.size() < DEBUG_INFO_FRAMES_MAX)
    m_videoFrames.push_back({size, type, events, time});
  else
    m_videoFrames[m_videoFrameCount % DEBUG_INFO_FRAMES_MAX] = {size, type, events, time};

  m_videoFrameCount++;
  m_videoFrameSerial++;
}

void CProcessInfo::ResetVideoFrameSizes(bool flushed)
{
  std::unique_lock lock(m_videoFramesSection);

  // Not every flush belongs to a seek, e.g. not those of live streams that have to buffer
  m_videoFrameEvents |= KODI::DEBUG_EVENTS::Take(KODI::DEBUG_EVENTS::Graph::FRAME_SIZES);
  if (m_videoFrameEvents & KODI::DEBUG_EVENTS::SEEK)
    m_videoFrameSeek = true;
  m_videoFrameEvents &= ~static_cast<uint8_t>(KODI::DEBUG_EVENTS::SEEK);
  if (!flushed)
  {
    m_videoFrameSeek = false;
    m_videoFrameEvents = 0;
  }
  m_videoFrames.clear();
  m_videoFrameCount = 0;
  m_videoFrameRestarts++;
  m_videoFrameSerial++;
}

void CProcessInfo::AddAudioPacketSize(uint32_t size, double time)
{
  if (std::isnan(time))
    return;

  std::unique_lock lock(m_videoFramesSection);

  const int64_t slot = TimeToAudioSlot(time);
  auto& entry = m_audioSlots[static_cast<size_t>(slot) % m_audioSlots.size()];
  if (entry.slot != slot)
    entry = {slot, 0};
  entry.bytes += size;

  if (!m_audioSlotsUsed || slot > m_audioLastSlot + AUDIO_SLOTS_PER_SECOND)
  {
    m_audioFirstSlot = slot;
    m_audioLastSlot = slot;
  }
  m_audioFirstSlot = std::min(m_audioFirstSlot, slot);
  m_audioLastSlot = std::max(m_audioLastSlot, slot);
  m_audioSlotsUsed = true;
  m_videoFrameSerial++;
}

void CProcessInfo::ResetAudioPacketSizes()
{
  std::unique_lock lock(m_videoFramesSection);

  m_audioSlots.fill({});
  m_audioSlotsUsed = false;
  m_videoFrameSerial++;
}

void CProcessInfo::GetVideoFrameSizes(DEBUG_INFO_FRAMES& info)
{
  const float fps = GetVideoFps();

  std::unique_lock lock(m_videoFramesSection);

  // The graph stays as it is until the first packet after a seek
  if (info.serial == m_videoFrameSerial || m_videoFrames.empty())
    return;

  // m_videoFrames is a ring buffer once full, return it oldest first
  const size_t start =
      m_videoFrames.size() < DEBUG_INFO_FRAMES_MAX ? 0 : m_videoFrameCount % DEBUG_INFO_FRAMES_MAX;
  info.frames.assign(m_videoFrames.begin() + start, m_videoFrames.end());
  info.frames.insert(info.frames.end(), m_videoFrames.begin(), m_videoFrames.begin() + start);
  info.count = m_videoFrameCount;
  info.restarts = m_videoFrameRestarts;
  info.serial = m_videoFrameSerial;
  info.fps = fps;

  info.audioRates.clear();
  if (!m_audioSlotsUsed)
    return;

  // Audio and video are matched by time stamp, as they are decoded independently.
  // Frames whose audio has not been decoded yet get no value, rather than a dip.
  info.audioRates.reserve(info.frames.size());
  for (const auto& frame : info.frames)
  {
    float rate = NAN;
    if (!std::isnan(frame.time))
    {
      const int64_t last = TimeToAudioSlot(frame.time);
      // The whole second must still be in the ring, or the sum would be too low
      const int64_t oldest = m_audioLastSlot - static_cast<int64_t>(m_audioSlots.size()) + 1;
      if (last >= m_audioFirstSlot && last <= m_audioLastSlot &&
          last - AUDIO_SLOTS_PER_SECOND + 1 >= oldest)
      {
        uint64_t bytes = 0;
        for (int64_t slot = last - AUDIO_SLOTS_PER_SECOND + 1; slot <= last; ++slot)
        {
          const auto& entry = m_audioSlots[static_cast<size_t>(slot) % m_audioSlots.size()];
          if (entry.slot == slot)
            bytes += entry.bytes;
        }
        rate = static_cast<float>(static_cast<double>(bytes) * 8 / 1e6);
      }
    }
    info.audioRates.push_back(rate);
  }
}

EINTERLACEMETHOD CProcessInfo::GetFallbackDeintMethod()
{
  return VS_INTERLACEMETHOD_DEINTERLACE;
}

void CProcessInfo::SetSwDeinterlacingMethods()
{
  std::list<EINTERLACEMETHOD> methods;
  methods.push_back(EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE);
  methods.push_back(EINTERLACEMETHOD::VS_INTERLACEMETHOD_DEINTERLACE);
  methods.push_back(EINTERLACEMETHOD::VS_INTERLACEMETHOD_DEINTERLACE_HALF);

  UpdateDeinterlacingMethods(methods);
  SetDeinterlacingMethodDefault(EINTERLACEMETHOD::VS_INTERLACEMETHOD_DEINTERLACE);
}

void CProcessInfo::UpdateDeinterlacingMethods(std::list<EINTERLACEMETHOD> &methods)
{
  std::unique_lock lock(m_videoCodecSection);

  m_deintMethods = methods;

  for (auto &deint : m_renderInfo.m_deintMethods)
  {
    if (!Supports(deint))
      m_deintMethods.push_back(deint);
  }

  if (!Supports(EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE))
    m_deintMethods.push_front(EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE);
}

bool CProcessInfo::Supports(EINTERLACEMETHOD method) const
{
  std::unique_lock lock(m_videoCodecSection);

  auto it = std::ranges::find(m_deintMethods, method);
  if (it != m_deintMethods.end())
    return true;

  return false;
}

void CProcessInfo::SetDeinterlacingMethodDefault(EINTERLACEMETHOD method)
{
  std::unique_lock lock(m_videoCodecSection);

  m_deintMethodDefault = method;
}

EINTERLACEMETHOD CProcessInfo::GetDeinterlacingMethodDefault() const
{
  std::unique_lock lock(m_videoCodecSection);

  return m_deintMethodDefault;
}

CVideoBufferManager& CProcessInfo::GetVideoBufferManager()
{
  return m_videoBufferManager;
}

std::vector<AVPixelFormat> CProcessInfo::GetPixFormats()
{
  std::unique_lock lock(m_videoCodecSection);

  if (m_pixFormats.empty())
  {
    return GetRenderFormats();
  }
  return m_pixFormats;
}

void CProcessInfo::SetPixFormats(std::vector<AVPixelFormat> &formats)
{
  std::unique_lock lock(m_videoCodecSection);

  m_pixFormats = formats;
}

//******************************************************************************
// player audio info
//******************************************************************************
void CProcessInfo::ResetAudioCodecInfo()
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioDecoderName = "unknown";
  m_audioChannels = "unknown";
  m_audioSampleRate = 0;;
  m_audioBitsPerSample = 0;
  m_audioLiveBitRate = 0;
  m_audioQueueLevel = 0;
  m_audioQueueDataLevel = 0;

  if (m_dataCache)
  {
    m_dataCache->SetAudioDecoderName(m_audioDecoderName);
    m_dataCache->SetAudioChannels(m_audioChannels);
    m_dataCache->SetAudioSampleRate(m_audioSampleRate);
    m_dataCache->SetAudioBitsPerSample(m_audioBitsPerSample);
    m_dataCache->SetAudioLiveBitRate(m_audioLiveBitRate);
    m_dataCache->SetAudioQueueLevel(m_audioQueueLevel);
    m_dataCache->SetAudioQueueDataLevel(m_audioQueueDataLevel);
  }
}

void CProcessInfo::SetAudioDecoderName(const std::string &name)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioDecoderName = name;

  if (m_dataCache)
    m_dataCache->SetAudioDecoderName(m_audioDecoderName);
}

std::string CProcessInfo::GetAudioDecoderName()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioDecoderName;
}

void CProcessInfo::SetAudioChannels(const std::string &channels)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioChannels = channels;

  if (m_dataCache)
    m_dataCache->SetAudioChannels(m_audioChannels);
}

std::string CProcessInfo::GetAudioChannels()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioChannels;
}

void CProcessInfo::SetAudioSampleRate(int sampleRate)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioSampleRate = sampleRate;

  if (m_dataCache)
    m_dataCache->SetAudioSampleRate(m_audioSampleRate);
}

int CProcessInfo::GetAudioSampleRate()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioSampleRate;
}

void CProcessInfo::SetAudioBitsPerSample(int bitsPerSample)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioBitsPerSample = bitsPerSample;

  if (m_dataCache)
    m_dataCache->SetAudioBitsPerSample(m_audioBitsPerSample);
}

int CProcessInfo::GetAudioBitsPerSample()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioBitsPerSample;
}

void CProcessInfo::SetAudioLiveBitRate(int bitRate)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioLiveBitRate = bitRate;

  if (m_dataCache)
    m_dataCache->SetAudioLiveBitRate(m_audioLiveBitRate);
}

int CProcessInfo::GetAudioLiveBitRate()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioLiveBitRate;
}

void CProcessInfo::SetAudioQueueLevel(int level)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioQueueLevel = level;

  if (m_dataCache)
    m_dataCache->SetAudioQueueLevel(m_audioQueueLevel);
}

int CProcessInfo::GetAudioQueueLevel()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioQueueLevel;
}

void CProcessInfo::SetAudioQueueDataLevel(int level)
{
  std::unique_lock lock(m_audioCodecSection);

  m_audioQueueDataLevel = level;

  if (m_dataCache)
    m_dataCache->SetAudioQueueDataLevel(m_audioQueueDataLevel);
}

int CProcessInfo::GetAudioQueueDataLevel()
{
  std::unique_lock lock(m_audioCodecSection);

  return m_audioQueueDataLevel;
}

bool CProcessInfo::AllowDTSHDDecode()
{
  return true;
}

//******************************************************************************
// player subtitle info
//******************************************************************************

void CProcessInfo::ResetSubtitleCodecInfo()
{
  std::unique_lock lock(m_subtitleCodecSection);

  m_subtitleDecoderName.clear();

  if (m_dataCache)
  {
    m_dataCache->SetSubtitleDecoderName(m_subtitleDecoderName);
  }
}

void CProcessInfo::SetSubtitleDecoderName(const std::string& name)
{
  std::unique_lock lock(m_subtitleCodecSection);

  m_subtitleDecoderName = name;

  if (m_dataCache)
    m_dataCache->SetSubtitleDecoderName(m_subtitleDecoderName);
}

std::string CProcessInfo::GetSubtitleDecoderName()
{
  std::unique_lock lock(m_subtitleCodecSection);

  return m_subtitleDecoderName;
}

void CProcessInfo::SetRenderClockSync(bool enabled)
{
  std::unique_lock lock(m_renderSection);

  if (m_isClockSync == enabled)
    return;

  m_isClockSync = enabled;

  if (m_dataCache)
    m_dataCache->SetRenderClockSync(enabled);
}

bool CProcessInfo::IsRenderClockSync()
{
  std::unique_lock lock(m_renderSection);

  return m_isClockSync;
}

void CProcessInfo::UpdateRenderInfo(CRenderInfo &info)
{
  std::unique_lock lock(m_renderSection);

  m_renderInfo = info;

  for (auto &deint : m_renderInfo.m_deintMethods)
  {
    if (!Supports(deint))
      m_deintMethods.push_back(deint);
  }
}

void CProcessInfo::UpdateRenderBuffers(int queued, int discard, int free)
{
  std::unique_lock lock(m_renderSection);
  m_renderBufQueued = queued;
  m_renderBufDiscard = discard;
  m_renderBufFree = free;
}

void CProcessInfo::GetRenderBuffers(int &queued, int &discard, int &free)
{
  std::unique_lock lock(m_renderSection);
  queued = m_renderBufQueued;
  discard = m_renderBufDiscard;
  free = m_renderBufFree;
}

std::vector<AVPixelFormat> CProcessInfo::GetRenderFormats()
{
  std::vector<AVPixelFormat> formats;
  formats.push_back(AV_PIX_FMT_YUV420P);
  return formats;
}

//******************************************************************************
// player states
//******************************************************************************
void CProcessInfo::SeekFinished(int64_t offset)
{
  std::unique_lock lock(m_stateSection);
  if (m_dataCache)
    m_dataCache->SeekFinished(offset);
}

void CProcessInfo::SetStateSeeking(bool active)
{
  std::unique_lock lock(m_renderSection);

  m_stateSeeking = active;

  if (m_dataCache)
    m_dataCache->SetStateSeeking(active);
}

bool CProcessInfo::IsSeeking()
{
  std::unique_lock lock(m_stateSection);

  return m_stateSeeking;
}

void CProcessInfo::SetStateRealtime(bool state)
{
  std::unique_lock lock(m_stateSection);

  m_realTimeStream = state;
}

bool CProcessInfo::IsRealtimeStream()
{
  std::unique_lock lock(m_stateSection);

  return m_realTimeStream;
}

void CProcessInfo::SetRealtimeAudioPassthrough(bool allowed)
{
  std::unique_lock lock(m_stateSection);

  m_realtimeAudioPassthrough = allowed;
}

bool CProcessInfo::IsRealtimeAudioPassthroughAllowed()
{
  std::unique_lock lock(m_stateSection);

  return m_realtimeAudioPassthrough;
}

void CProcessInfo::SetStateStreaming(bool isStreaming)
{
  std::unique_lock lock(m_stateSection);

  m_isStreaming = isStreaming;
}

bool CProcessInfo::IsStreaming()
{
  std::unique_lock lock(m_stateSection);

  return m_isStreaming;
}

void CProcessInfo::SetSpeed(float speed)
{
  std::unique_lock lock(m_stateSection);

  m_speed = speed;
  m_newSpeed = speed;

  if (m_dataCache)
    m_dataCache->SetSpeed(m_newTempo, speed);
}

void CProcessInfo::SetNewSpeed(float speed)
{
  std::unique_lock lock(m_stateSection);

  m_newSpeed = speed;

  if (m_dataCache)
    m_dataCache->SetSpeed(m_tempo, speed);
}

float CProcessInfo::GetNewSpeed()
{
  std::unique_lock lock(m_stateSection);

  return m_newSpeed;
}

void CProcessInfo::SetFrameAdvance(bool fa)
{
  std::unique_lock lock(m_stateSection);

  m_frameAdvance = fa;

  if (m_dataCache)
    m_dataCache->SetFrameAdvance(fa);
}

bool CProcessInfo::IsFrameAdvance()
{
  std::unique_lock lock(m_stateSection);

  return m_frameAdvance;
}

void CProcessInfo::SetTempo(float tempo)
{
  std::unique_lock lock(m_stateSection);

  m_tempo = tempo;
  m_newTempo = tempo;

  if (m_dataCache)
    m_dataCache->SetSpeed(tempo, m_newSpeed);
}

void CProcessInfo::SetNewTempo(float tempo)
{
  std::unique_lock lock(m_stateSection);

  m_newTempo = tempo;

  if (m_dataCache)
    m_dataCache->SetSpeed(tempo, m_speed);
}

float CProcessInfo::GetNewTempo()
{
  std::unique_lock lock(m_stateSection);

  return m_newTempo;
}

float CProcessInfo::MinTempoPlatform()
{
  return 0.75f;
}

float CProcessInfo::MaxTempoPlatform()
{
  return 1.55f;
}

bool CProcessInfo::IsTempoAllowed(float tempo)
{
  if ((tempo > MinTempoPlatform() ||
       tempo > CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_minTempo - 0.05f) &&
      (tempo < MaxTempoPlatform() ||
       tempo < CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_maxTempo + 0.05f))
    return true;

  return false;
}

unsigned int CProcessInfo::GetMaxPassthroughOffSyncDuration() const
{
  return CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()
      ->m_maxPassthroughOffSyncDuration;
}

void CProcessInfo::SetLevelVQ(int level)
{
  m_levelVQ = level;
}

int CProcessInfo::GetLevelVQ()
{
  return m_levelVQ;
}

void CProcessInfo::SetGuiRender(bool gui)
{
  std::unique_lock lock(m_stateSection);

  bool change = (m_renderGuiLayer != gui);
  m_renderGuiLayer = gui;
  if (change)
  {
    if (m_dataCache)
        m_dataCache->SetGuiRender(gui);
  }
}

bool CProcessInfo::GetGuiRender()
{
  std::unique_lock lock(m_stateSection);

  return m_renderGuiLayer;
}

void CProcessInfo::SetVideoRender(bool video)
{
  std::unique_lock lock(m_stateSection);

  bool change = (m_renderVideoLayer != video);
  m_renderVideoLayer = video;
  if (change)
  {
    if (m_dataCache)
      m_dataCache->SetVideoRender(video);
  }
}

bool CProcessInfo::GetVideoRender()
{
  std::unique_lock lock(m_stateSection);

  return m_renderVideoLayer;
}

void CProcessInfo::SetPlayTimes(time_t start, int64_t current, int64_t min, int64_t max)
{
  std::unique_lock lock(m_stateSection);
  m_startTime = start;
  m_time = current;
  m_timeMin = min;
  m_timeMax = max;

  if (m_dataCache)
  {
    m_dataCache->SetPlayTimes(start, current, min, max);
  }
}

int64_t CProcessInfo::GetMaxTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeMax;
}

//******************************************************************************
// settings
//******************************************************************************
CVideoSettings CProcessInfo::GetVideoSettings()
{
  std::unique_lock lock(m_settingsSection);
  return m_videoSettings;
}

CVideoSettingsLocked& CProcessInfo::GetVideoSettingsLocked()
{
  std::unique_lock lock(m_settingsSection);
  return *m_videoSettingsLocked;
}

void CProcessInfo::SetVideoSettings(CVideoSettings &settings)
{
  std::unique_lock lock(m_settingsSection);
  m_videoSettings = settings;
}
