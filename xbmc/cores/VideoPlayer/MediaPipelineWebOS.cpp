/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MediaPipelineWebOS.h"

#include "AudioBypassWebOS.h"
#include "Buffers/VideoBufferStarfish.h"
#include "CompileInfo.h"
#include "DVDCodecs/Audio/DVDAudioCodecFFmpeg.h"
#include "DVDCodecs/Audio/DVDAudioCodecPassthrough.h"
#include "DVDCodecs/DVDCodecs.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDOverlayContainer.h"
#include "Interface/TimingConstants.h"
#include "Process/ProcessInfo.h"
#include "ServiceBroker.h"
#include "VideoRenderers/RenderManager.h"
#include "application/ApplicationVolumeHandling.h"
#include "cores/AudioEngine/Encoders/AEEncoderFFmpeg.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoPlayer/Interface/DemuxCrypto.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/Base64.h"
#include "utils/BitStream/BitstreamConverter.h"
#include "utils/ComponentContainer.h"
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/SystemInfo.h"
#include "utils/log.h"
#include "windowing/wayland/WinSystemWaylandWebOS.h"

#include "platform/linux/WebOSTVPlatformConfig.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <map>
#include <ranges>
#include <ratio>
#include <string_view>
#include <utility>
#include <vector>

#include <appswitching-control-block/AcbAPI.h>
#include <glib-object.h>
#include <player-factory/custompipeline.hpp>
#include <player-factory/customplayer.hpp>
#include <starfish-media-pipeline/StarfishMediaAPIs.h>

extern "C"
{
#include <libavcodec/defs.h>
#include <libavutil/opt.h>
}

using namespace std::chrono_literals;

namespace
{
constexpr unsigned int AC3_MAX_SYNC_FRAME_SIZE = 3840;
constexpr unsigned int EAC3_MAX_SYNC_FRAME_SIZE = 6144;
constexpr int RESAMPLED_STREAM_ID = -1000;
constexpr int CONVERTED_STREAM_ID = -2000;
constexpr unsigned int MIN_AUDIO_RESAMPLE_BUFFER_SIZE = 4096;

constexpr unsigned int PRE_BUFFER_BYTES = 0;
constexpr unsigned int MAX_QUEUE_BUFFER_LEVEL = 0; // no additional queue
constexpr unsigned int MIN_BUFFER_LEVEL = 0;
constexpr unsigned int MAX_BUFFER_LEVEL = 0;
constexpr unsigned int MIN_SRC_BUFFER_LEVEL_AUDIO = 0 * 1024 * 1024; // 0 MB
constexpr unsigned int MIN_SRC_BUFFER_LEVEL_VIDEO = 0 * 1024 * 1024; // 0 MB
constexpr unsigned int MAX_SRC_BUFFER_LEVEL_AUDIO = 2 * 1024 * 1024; // 2 MB
constexpr unsigned int MAX_SRC_BUFFER_LEVEL_VIDEO = 8 * 1024 * 1024; // 8 MB
constexpr std::chrono::nanoseconds MAX_FEED_AHEAD_TIME = 1600ms;
constexpr std::chrono::nanoseconds AUDIO_SEEK_PREROLL = 1s;
constexpr std::chrono::nanoseconds MAX_VIDEO_AUDIO_DELTA = 1s;
constexpr std::chrono::nanoseconds PLAYBACK_POSITION_TOLERANCE = 100ms;
constexpr std::chrono::milliseconds SEEK_STATE_TIMEOUT = 1s;

constexpr unsigned int SVP_VERSION_30 = 30;
constexpr unsigned int SVP_VERSION_40 = 40;

auto ms_codecMap = std::map<AVCodecID, std::string_view>({{AV_CODEC_ID_VP8, "VP8"},
                                                          {AV_CODEC_ID_VP9, "VP9"},
                                                          {AV_CODEC_ID_AVS, "H264"},
                                                          {AV_CODEC_ID_CAVS, "H264"},
                                                          {AV_CODEC_ID_H264, "H264"},
                                                          {AV_CODEC_ID_HEVC, "H265"},
                                                          {AV_CODEC_ID_AV1, "AV1"},
                                                          {AV_CODEC_ID_AC3, "AC3"},
                                                          {AV_CODEC_ID_EAC3, "AC3 PLUS"},
                                                          {AV_CODEC_ID_AC4, "AC4"},
                                                          {AV_CODEC_ID_OPUS, "OPUS"},
                                                          {AV_CODEC_ID_MP3, "MP3"},
                                                          {AV_CODEC_ID_AAC, "AAC"},
                                                          {AV_CODEC_ID_AAC_LATM, "AAC"}});

const auto ms_hdrInfoMap = std::map<AVColorTransferCharacteristic, std::string_view>({
    {AVCOL_TRC_SMPTE2084, "HDR10"},
    {AVCOL_TRC_ARIB_STD_B67, "HLG"},
});

unsigned int SelectTranscodingSampleRate(const unsigned int sampleRate)
{
  switch (sampleRate)
  {
    case 11025:
    case 22050:
    case 44100:
    case 88200:
    case 176400:
    case 352800:
      return 44100;
    case 32000:
      return 32000;
    default:
      return 48000;
  }
}

bool UsesAudioBypass(const CDVDStreamInfo& hint)
{
  return CAudioBypassWebOS::GetPassthroughType(hint) || CAudioBypassWebOS::GetPCMFormat(hint);
}

unsigned int ParseAACSampleRate(const uint8_t* data, const size_t size)
{
  if (size < 2)
    return 0;

  // see ff_mpeg4audio_sample_rates
  static const unsigned int sampleRates[16] = {96000, 88200, 64000, 48000, 44100, 32000,
                                               24000, 22050, 16000, 12000, 11025, 8000,
                                               7350,  0,     0,     0};

  constexpr unsigned int AAC_AOT_AAC_LC = 2;
  constexpr unsigned int AAC_AOT_SBR = 5;
  constexpr unsigned int AAC_AOT_PS = 29;
  constexpr size_t MIN_SIZE_FOR_SBR = 5;
  constexpr unsigned int MAX_SAMPLE_INDEX = 15;

  // Read the Audio Object Type (AOT)
  const unsigned int aot = (data[0] >> 3) & 0x1F;

  // Read the sampling_frequency_index
  const unsigned int srIndex = ((data[0] & 0x07) << 1) | (data[1] >> 7);
  unsigned int sampleRate = (srIndex <= MAX_SAMPLE_INDEX) ? sampleRates[srIndex] : 0;

  // HE-AAC / HE-AACv2 (PS) check
  if ((aot == AAC_AOT_AAC_LC || aot == AAC_AOT_SBR || aot == AAC_AOT_PS) &&
      size >= MIN_SIZE_FOR_SBR)
  {
    // Check if SBR or PS extension is present
    const unsigned int extAot = (data[2] >> 3) & 0x1F;
    if (extAot == AAC_AOT_SBR || extAot == AAC_AOT_PS)
    {
      // Read the extension sampling frequency index
      const unsigned int extSrIndex = ((data[2] & 0x07) << 1) | (data[3] >> 7);
      if (extSrIndex <= MAX_SAMPLE_INDEX)
        sampleRate = sampleRates[extSrIndex]; // effective HE-AAC / HE-AACv2 rate
    }
  }

  return sampleRate;
}
} // namespace

CMediaPipelineWebOS::CMediaPipelineWebOS(CProcessInfo& processInfo,
                                         CRenderManager& renderManager,
                                         CDVDClock& clock,
                                         CDVDMessageQueue& parent,
                                         CDVDOverlayContainer& overlay,
                                         const bool hasAudio)
  : CThread("MediaPipelineWebOS"),
    m_mediaAPIs(std::make_unique<StarfishMediaAPIs>()),
    m_messageQueueAudio("audio"),
    m_messageQueueVideo("video"),
    m_messageQueueParent(parent),
    m_processInfo(processInfo),
    m_renderManager(renderManager),
    m_clock(clock),
    m_overlayContainer(overlay),
    m_hasAudio(hasAudio)
{
  m_messageQueueAudio.Init();
  m_messageQueueVideo.Init();
  const int tenthsSeconds = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_QUEUETIMESIZE);
  m_messageQueueAudio.SetMaxTimeSize(tenthsSeconds / 10.0);
  m_messageQueueVideo.SetMaxTimeSize(tenthsSeconds / 10.0);

  // allows max bitrate of 18 Mbit/s (TrueHD max peak) during m_messageQueueTimeSize seconds
  // matches the value in CVideoPlayerAudio
  const int sizeMB = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_QUEUEDATASIZE);
  m_messageQueueAudio.SetMaxDataSize(18 * (tenthsSeconds / 10.0) / 8 * 1024 * 1024);
  m_messageQueueVideo.SetMaxDataSize(sizeMB * 1024 * 1024);

  m_picture.Reset();
  m_picture.videoBuffer = new CStarfishVideoBuffer();

  m_webOSVersion = WebOSTVPlatformConfig::GetWebOSVersion();
  if (WebOSTVPlatformConfig::SupportsDTS())
    ms_codecMap.emplace(AV_CODEC_ID_DTS, "DTS");
  m_processInfo.GetVideoBufferManager().ReleasePools();
}

CMediaPipelineWebOS::~CMediaPipelineWebOS()
{
  Unload(false);
  RequestAudioDevice(false);
  if (const auto buffer = static_cast<CStarfishVideoBuffer*>(m_picture.videoBuffer))
    buffer->ResetAcbHandle();
}

int CMediaPipelineWebOS::GetVideoBitrate() const
{
  return static_cast<int>(m_videoStats.GetBitrate());
}

void CMediaPipelineWebOS::RequestAudioDevice(const bool pipelineOwns)
{
  std::unique_lock lock(m_audioDeviceMutex);

  if (!m_hasAudio || m_ownsAudioDevice == pipelineOwns)
    return;

  IAE* const activeAE = CServiceBroker::GetActiveAE();
  if (!activeAE)
    return;

  if (!(pipelineOwns ? activeAE->YieldDevice() : activeAE->ReclaimDevice()))
  {
    CLog::LogF(LOGERROR, "Failed to {} the audio device", pipelineOwns ? "acquire" : "release");
    return;
  }

  m_ownsAudioDevice = pipelineOwns;
}

std::string CMediaPipelineWebOS::GetAudioInfo() const
{
  const unsigned int level = GetQueueLevel(StreamType::AUDIO);
  const double kb = m_messageQueueAudio.GetDataSize() / 1024.0;
  const double ts = m_messageQueueAudio.GetTimeSize();
  const double kbps = m_audioStats.GetBitrate() / 1024.0;

  std::string transcodedInfo;
  if (m_audioEncoder)
  {
    transcodedInfo = fmt::format(
        ", transcoded {}", (m_audioEncoder->GetCodecID() == AV_CODEC_ID_EAC3) ? "eac3" : "ac3");
  }

  return fmt::format("aq:{:02}% {:.3f}s {:.3f}Kb, Kb/s:{:.2f}{}", level, ts, kb, kbps,
                     transcodedInfo);
}

std::string CMediaPipelineWebOS::GetVideoInfo() const
{
  const int level = m_processInfo.GetLevelVQ();
  const double ts = m_messageQueueVideo.GetTimeSize();
  const double mb = m_messageQueueVideo.GetDataSize() / 1024.0 / 1024.0;
  const double mbps = static_cast<double>(GetVideoBitrate()) / (1024.0 * 1024.0);
  double fps = 0.0;

  if (m_videoHint.fpsrate && m_videoHint.fpsscale)
    fps = static_cast<double>(m_videoHint.fpsrate) / static_cast<double>(m_videoHint.fpsscale);

  return fmt::format("vq:{:02}% {:.3f}s, {:.3f}Mb, Mb/s:{:.2f}, fr:{:.3f}, drop:{}", level, ts, mb,
                     mbps, fps, m_droppedFrames);
}

bool CMediaPipelineWebOS::Supports(const CDVDStreamInfo& hint)
{
  if ((hint.codec == AV_CODEC_ID_H264 || hint.codec == AV_CODEC_ID_AVS ||
       hint.codec == AV_CODEC_ID_CAVS) &&
      hint.profile == AV_PROFILE_H264_HIGH_10)
    return false;

  // Starfish is configured from channels, profile and sample rate only; the sample rate can be
  // recovered from extradata. Realtime streams skip stream probing, so these can be unknown.
  if ((hint.codec == AV_CODEC_ID_AAC || hint.codec == AV_CODEC_ID_AAC_LATM) &&
      (!hint.channels || hint.profile == AV_PROFILE_UNKNOWN ||
       (!hint.samplerate && !hint.extradata)))
    return false;

  return ms_codecMap.contains(hint.codec);
}

void CMediaPipelineWebOS::AcbCallback(
    long acbId, long taskId, long eventType, long appState, long playState, const char* reply)
{
  CLog::LogF(LOGDEBUG, "acbId={}, taskId={}, eventType={}, appState={}, playState={}, reply={}",
             acbId, taskId, eventType, appState, playState, reply);
}

void CMediaPipelineWebOS::FlushVideoMessages()
{
  m_processInfo.SetLevelVQ(0);
  m_messageQueueVideo.Flush();
}

void CMediaPipelineWebOS::FlushAudioMessages()
{
  m_messageQueueAudio.Flush();
}

void CMediaPipelineWebOS::PrepareForNewFile()
{
  const CWorkerGate::Lock videoLock(m_videoGate);
  const CWorkerGate::Lock audioLock(m_audioGate);
  m_pendingInitialPosition = true;
}

void CMediaPipelineWebOS::SetFeedingPaused(const bool paused)
{
  if (m_feedingPaused == paused)
    return;

  if (paused)
  {
    const CWorkerGate::Lock videoLock(m_videoGate);
    const CWorkerGate::Lock audioLock(m_audioGate);
    m_feedingPaused = true;
  }
  else
    m_feedingPaused = false;

  CLog::LogF(LOGDEBUG, "{} packet feeding", paused ? "Pausing" : "Resuming");
}

void CMediaPipelineWebOS::Close(const bool sync)
{
  Unload(sync);
  FlushAudioMessages();
  FlushVideoMessages();
  m_audioHint = CDVDStreamInfo();
  m_videoHint = CDVDStreamInfo();
  m_audioClosed = true;
  m_videoClosed = true;
  m_feedingPaused = false;
  m_mediaAPIs = std::make_unique<StarfishMediaAPIs>();
}

void CMediaPipelineWebOS::OpenAudioBypass(CDVDStreamInfo& audioHint)
{
  m_audioBypass = nullptr;
  m_audioCodec = nullptr;
  m_audioEncoder = nullptr;
  m_audioResample = nullptr;
  m_encoderBuffers = nullptr;
  if (const auto type = CAudioBypassWebOS::GetPassthroughType(audioHint);
      type && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                  CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH))
    m_audioBypass = std::make_unique<CAudioBypassWebOS>(m_processInfo, *type, audioHint.profile);
  else if (const auto format = CAudioBypassWebOS::GetPCMFormat(audioHint))
  {
    m_audioCodec = std::make_unique<CDVDAudioCodecFFmpeg>(m_processInfo);
    if (CDVDCodecOptions options; m_audioCodec->Open(audioHint, options))
      m_audioBypass = std::make_unique<CAudioBypassWebOS>(*format);
    else
      m_audioCodec = nullptr;
  }
}

void CMediaPipelineWebOS::UpdateAudioBypass()
{
  if (!m_audioBypass)
  {
    if (!m_paused && !std::exchange(m_audioBypassable, UsesAudioBypass(m_audioHint)) &&
        m_audioBypassable)
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_RESTART);
    return;
  }

  if (m_audioBypass->IsBitstream() || m_audioBypass->IsDecoding())
  {
    const bool passthrough = CAudioBypassWebOS::GetPassthroughType(m_audioHint).has_value();
    if (m_audioBypass->IsDecoding() && passthrough)
    {
      m_audioCodec = nullptr;
      m_audioResample = nullptr;
      m_encoderBuffers = nullptr;
      m_audioBypass->Bitstream();
      m_processInfo.SetAudioDecoderName(m_audioBypass->GetName());
    }
    else if (m_audioBypass->IsBitstream() && !passthrough)
    {
      auto codec = std::make_unique<CDVDAudioCodecFFmpeg>(m_processInfo);
      if (CDVDCodecOptions options; codec->Open(m_audioHint, options))
      {
        m_audioCodec = std::move(codec);
        m_audioBypass->Decode();
      }
    }
  }
  bool started = false;
  {
    const std::lock_guard lock(m_timingMutex);
    started = !m_timing.settling;
  }
  m_audioBypass->Update(started);
}

bool CMediaPipelineWebOS::OpenAudioStream(CDVDStreamInfo& audioHint)
{
  m_audioHint = audioHint;
  m_hasAudio = true;

  if (m_loaded)
  {
    const bool bypassed = m_audioBypass != nullptr;
    if (bypassed && m_pipeline)
    {
      const CWorkerGate::Lock audioLock(m_audioGate);
      {
        const std::lock_guard lock(m_timingMutex);
        m_timing.audio = {};
      }
      OpenAudioBypass(audioHint);
      FlushAudioMessages();
      if (m_audioBypass)
      {
        m_audioBypass->Attach(static_cast<GstElement*>(m_pipeline->pipeline),
                              static_cast<GstElement*>(m_pipeline->videoSink),
                              m_mediaAPIs->getMediaID());
        m_processInfo.SetAudioChannels(CAEUtil::GetAEChannelLayout(audioHint.channellayout));
        m_processInfo.SetAudioSampleRate(audioHint.samplerate);
        m_processInfo.SetAudioBitsPerSample(audioHint.bitspersample);
        m_processInfo.SetAudioDecoderName(m_audioBypass->GetName());
        m_audioClosed = false;
        return true;
      }
    }

    if (m_webOSVersion >= 6 && !bypassed && !UsesAudioBypass(audioHint))
    {
      const CWorkerGate::Lock audioLock(m_audioGate);
      {
        const std::lock_guard lock(m_timingMutex);
        m_timing.audio = {};
      }
      CVariant optInfo = CVariant::VariantTypeObject;
      const std::string codecName = SetupAudio(audioHint, optInfo);

      if (codecName.empty())
        return false;

      std::string output;
      CJSONVariantWriter::Write(optInfo, output, true);
      CLog::LogF(LOGDEBUG, "changeAudioCodec: {}", output);
      if (!m_mediaAPIs->changeAudioCodec(codecName, output))
        CLog::LogF(LOGERROR, "Failed to change audio codec to {}", codecName);
      FlushAudioMessages();

      RequestAudioDevice(true);

      m_processInfo.SetAudioChannels(CAEUtil::GetAEChannelLayout(audioHint.channellayout));
      m_processInfo.SetAudioSampleRate(audioHint.samplerate);
      m_processInfo.SetAudioBitsPerSample(audioHint.bitspersample);
      if (Supports(audioHint))
        m_processInfo.SetAudioDecoderName("starfish-" +
                                          std::string(ms_codecMap.at(audioHint.codec).data()));
      else if (m_audioEncoder)
      {
        m_processInfo.SetAudioDecoderName((m_audioEncoder->GetCodecID() == AV_CODEC_ID_EAC3)
                                              ? "starfish-EAC3 (transcoding)"
                                              : "starfish-AC3 (transcoding)");
      }
      m_audioClosed = false;
      return true;
    }
    // API introduced in webOS 6.0, so we need to handle older versions differently
    Unload(true);

    m_mediaAPIs = std::make_unique<StarfishMediaAPIs>();
    m_audioClosed = false;
  }

  if (m_audioHint.codec && m_videoHint.codec)
    return Load(m_videoHint, m_audioHint);
  return true;
}

bool CMediaPipelineWebOS::OpenVideoStream(CDVDStreamInfo hint)
{
  if (!Supports(hint))
  {
    CLog::LogF(LOGERROR, "Unsupported codec: {}", hint.codec);
    return false;
  }

  if (m_loaded)
  {
    {
      const std::lock_guard lock(m_timingMutex);
      m_timing.fedVideoPts = NO_PTS;
    }
    m_videoClosed = false;
    if (m_videoHint.codec == hint.codec && m_videoHint.hdrType == hint.hdrType)
    {
      CWorkerGate::Lock videoLock(m_videoGate);
      SetupBitstreamConverter(hint);
      m_videoHint = hint;

      m_processInfo.SetVideoInterlaced(hint.interlaced);
      m_processInfo.SetVideoDimensions(hint.width, hint.height);
      m_processInfo.SetVideoDAR(static_cast<float>(hint.aspect));
      double fps = 0.0;
      if (m_videoHint.fpsrate && m_videoHint.fpsscale)
      {
        fps = static_cast<double>(hint.fpsrate) / static_cast<double>(hint.fpsscale);
        m_processInfo.SetVideoFps(static_cast<float>(fps));
      }
      else
      {
        m_processInfo.SetVideoFps(1.0);
      }

      return ConfigureRenderer(hint, fps);
    }

    // Different codec => unload the current stream
    Unload(true);

    m_mediaAPIs = std::make_unique<StarfishMediaAPIs>();
  }

  m_videoHint = hint;

  if ((m_audioHint.codec || !m_hasAudio) && m_videoHint.codec)
    return Load(m_videoHint, m_audioHint);
  return true;
}

void CMediaPipelineWebOS::CloseAudioStream()
{
  m_audioClosed = true;
  const std::lock_guard lock(m_timingMutex);
  m_timing.audio = {};
}

void CMediaPipelineWebOS::CloseVideoStream()
{
  m_videoClosed = true;
  const std::lock_guard lock(m_timingMutex);
  m_timing.fedVideoPts = NO_PTS;
}

void CMediaPipelineWebOS::Flush(bool sync)
{
  CWorkerGate::Lock videoLock(m_videoGate);
  CWorkerGate::Lock audioLock(m_audioGate);

  if (!m_mediaAPIs->flush())
    CLog::LogF(LOGDEBUG, "Failed to flush media APIs");
  ResetBuffers();
  // Without a seek target, the next video packet starts a new segment.
  m_pendingInitialPosition = true;
}

void CMediaPipelineWebOS::Seek(const std::chrono::nanoseconds pts)
{
  const CWorkerGate::Lock videoLock(m_videoGate);
  const CWorkerGate::Lock audioLock(m_audioGate);
  ResetBuffers();
  if (m_loaded)
    SeekPipeline(pts);
  else
    m_pendingSeekPosition = pts;
}

void CMediaPipelineWebOS::SeekPipeline(const std::chrono::nanoseconds pts)
{
  // Starfish Seek uses milliseconds; Feed timestamps use nanoseconds.
  const auto position = std::chrono::duration_cast<std::chrono::milliseconds>(pts);
  {
    const std::lock_guard lock(m_timingMutex);
    m_timing.feedPosition = position;
    m_timing.settling = true;
    // Set before seeking: SEEKDONE can arrive before Seek() returns.
    m_timing.seek = SeekState::PENDING;
    m_timing.seekStart = std::chrono::steady_clock::now();
    m_pts = position;
    m_pendingSeekPosition = position;
  }
  const std::string timestamp = std::to_string(position.count());
  CLog::LogF(LOGDEBUG, "Seeking media pipeline to {} ms", position.count());
  if (!m_mediaAPIs->Seek(timestamp.c_str()))
  {
    {
      const std::lock_guard lock(m_timingMutex);
      m_timing.seek = SeekState::NONE;
    }
    CLog::LogF(LOGWARNING, "Failed to seek media pipeline to {} ms; falling back to decode time",
               position.count());
    if (!m_mediaAPIs->flush())
      CLog::LogF(LOGWARNING, "Failed to flush media pipeline before setting decode time");
    SetDecodePosition(position);
  }
  m_pendingInitialPosition = false;
}

void CMediaPipelineWebOS::PreparePlaybackPosition(const std::chrono::nanoseconds pts)
{
  const auto target = m_pendingSeekPosition.load();
  if (target == NO_PTS && !m_pendingInitialPosition)
    return;

  const CWorkerGate::Lock audioLock(m_audioGate);
  // A late demux landing must not consume the allowance before decoding starts.
  if (target != NO_PTS && pts - target > MAX_FEED_AHEAD_TIME)
  {
    CLog::LogF(LOGDEBUG, "Correcting media pipeline seek from {} ns to first video {} ns",
               target.count(), pts.count());
    SeekPipeline(pts);
  }
  else if (m_pendingInitialPosition)
  {
    SetDecodePosition(pts);

    const std::lock_guard lock(m_timingMutex);
    m_timing.feedPosition = pts;
    m_pts = pts;
  }
  m_pendingSeekPosition = NO_PTS;
  m_pendingInitialPosition = false;
}

void CMediaPipelineWebOS::ResetTiming()
{
  const std::lock_guard lock(m_timingMutex);
  m_timing = {};
  m_lastRenderPts = NO_PTS;
  m_pendingSeekPosition = NO_PTS;
}

void CMediaPipelineWebOS::ResetBuffers()
{
  if (m_audioBypass)
    m_audioBypass->Flush();
  FlushAudioMessages();
  FlushVideoMessages();
  if (m_bitstream)
    m_bitstream->ResetStartDecode();
  ResetTiming();
  m_pendingStart = true;
}

void CMediaPipelineWebOS::SendStartedMessages() const
{
  SStartMsg msg{.timestamp = GetCurrentPts(),
                .player = VideoPlayer_VIDEO,
                .cachetime = DVD_MSEC_TO_TIME(50),
                .cachetotal = DVD_MSEC_TO_TIME(100)};
  m_messageQueueParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));
  msg.player = VideoPlayer_AUDIO;
  m_messageQueueParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));
}

bool CMediaPipelineWebOS::AcceptsAudioData() const
{
  return !m_messageQueueAudio.IsFull();
}

bool CMediaPipelineWebOS::AcceptsVideoData() const
{
  return !m_messageQueueVideo.IsFull();
}

bool CMediaPipelineWebOS::HasAudioData() const
{
  if (!m_pipeline)
    return false;

  return GetQueuedBytes(StreamType::AUDIO) > 0;
}

bool CMediaPipelineWebOS::HasVideoData() const
{
  if (!m_pipeline)
    return false;

  return GetQueuedBytes(StreamType::VIDEO) > 0;
}

bool CMediaPipelineWebOS::IsAudioInited() const
{
  return m_messageQueueAudio.IsInited();
}

bool CMediaPipelineWebOS::IsVideoInited() const
{
  return m_messageQueueVideo.IsInited();
}

int CMediaPipelineWebOS::GetAudioLevel() const
{
  if (!m_pipeline)
    return 0;

  const unsigned int level = GetQueueLevel(StreamType::AUDIO);
  return std::min(99, static_cast<int>(level));
}

bool CMediaPipelineWebOS::IsStalled() const
{
  return m_stalled;
}

void CMediaPipelineWebOS::SendAudioMessage(const std::shared_ptr<CDVDMsg>& msg, const int priority)
{
  m_messageQueueAudio.Put(msg, priority);
}

void CMediaPipelineWebOS::SendVideoMessage(const std::shared_ptr<CDVDMsg>& msg, const int priority)
{
  m_messageQueueVideo.Put(msg, priority);
  if (m_pipeline)
  {
    const unsigned int level = GetQueueLevel(StreamType::VIDEO);
    m_processInfo.SetLevelVQ(static_cast<int>(level));
  }
}

void CMediaPipelineWebOS::SetSpeed(const int speed)
{
  if (!m_loaded)
    return;

  m_paused = speed == DVD_PLAYSPEED_PAUSE;
  if (m_audioBypass)
    m_audioBypass->SetPlaying(speed == DVD_PLAYSPEED_NORMAL);

  if (speed == DVD_PLAYSPEED_PAUSE)
  {
    if (!m_mediaAPIs->Pause())
      CLog::LogF(LOGERROR, "Pause failed");
    return;
  }

  RequestAudioDevice(true);

  if (speed == DVD_PLAYSPEED_NORMAL)
  {
    if (!m_mediaAPIs->Play())
    {
      CLog::LogF(LOGERROR, "Play failed");
      RequestAudioDevice(false);
    }
  }

  CVariant payload;
  payload["audioOutput"] = std::abs(speed) <= 2000;
  payload["playRate"] = speed / 1000.0;
  std::string output;
  CJSONVariantWriter::Write(payload, output, true);

  if (!m_mediaAPIs->SetPlayRate(output.c_str()))
    CLog::LogF(LOGERROR, "SetPlayRate failed");
}

double CMediaPipelineWebOS::GetCurrentPts() const
{
  using dvdTime = std::ratio<1, DVD_TIME_BASE>;
  return std::chrono::duration_cast<std::chrono::duration<double, dvdTime>>(m_pts.load()).count();
}

void CMediaPipelineWebOS::EnableSubtitle(const bool enable)
{
  m_subtitle = enable;
  // Redraw overlays even if the position does not change, such as while paused.
  m_lastRenderPts = NO_PTS;
}

bool CMediaPipelineWebOS::IsSubtitleEnabled() const
{
  return m_subtitle;
}

double CMediaPipelineWebOS::GetSubtitleDelay() const
{
  return m_subtitleDelay;
}

void CMediaPipelineWebOS::SetSubtitleDelay(const double delay)
{
  m_subtitleDelay = delay;
  m_lastRenderPts = NO_PTS;
}

bool CMediaPipelineWebOS::Load(CDVDStreamInfo videoHint, CDVDStreamInfo audioHint)
{
  CWorkerGate::Lock videoLock(m_videoGate);
  CWorkerGate::Lock audioLock(m_audioGate);

  m_pendingInitialPosition = true;

  CVariant p;

  if (videoHint.cryptoSession || audioHint.cryptoSession)
  {
    const CryptoSessionSystem keySystem = videoHint.cryptoSession
                                              ? videoHint.cryptoSession->keySystem
                                              : audioHint.cryptoSession->keySystem;

    const int svpVersion = m_webOSVersion > 4 ? SVP_VERSION_40 : SVP_VERSION_30;

    switch (keySystem)
    {
      case CRYPTO_SESSION_SYSTEM_NONE:
        break;
      case CRYPTO_SESSION_SYSTEM_CLEARKEY:
        break;
      case CRYPTO_SESSION_SYSTEM_WIDEVINE:
        CLog::Log(LOGDEBUG, "Setting drm type to WIDEVINE_MODULAR with svpVersion {}", svpVersion);
        p["option"]["externalStreamingInfo"]["svpVersion"] = svpVersion;
        p["option"]["drm"]["type"] = "WIDEVINE_MODULAR";
        break;
      case CRYPTO_SESSION_SYSTEM_PLAYREADY:
        CLog::Log(LOGDEBUG, "Setting drm type to PLAYREADY with svpVersion {}", svpVersion);
        p["option"]["externalStreamingInfo"]["svpVersion"] = svpVersion;
        p["option"]["drm"]["type"] = "PLAYREADY";
        break;
      default:
        if (audioHint.cryptoSession && !videoHint.cryptoSession)
          CLog::LogF(LOGERROR, "CryptoSession (audio) unsupported: {}",
                     audioHint.cryptoSession->keySystem);
        else if (videoHint.cryptoSession)
          CLog::LogF(LOGERROR, "CryptoSession (video) unsupported: {}",
                     videoHint.cryptoSession->keySystem);
        return false;
    }
  }

  if (!videoHint.width || !videoHint.height)
  {
    CLog::LogF(LOGERROR, "{}", "null size, cannot handle");
    return false;
  }

  CLog::LogF(LOGDEBUG,
             "hints: Width {} x Height {}, Fpsrate {} / Fpsscale {}, "
             "CodecID {}, Level {}, Profile {}, PTS_invalid {}, Tag {}, Extradata-Size: {}",
             videoHint.width, videoHint.height, videoHint.fpsrate, videoHint.fpsscale,
             videoHint.codec, videoHint.level, videoHint.profile, videoHint.ptsinvalid,
             videoHint.codec_tag, videoHint.extradata.GetSize());

  if (!ms_codecMap.contains(videoHint.codec))
  {
    CLog::LogF(LOGDEBUG, "Unsupported video hints.codec({})", videoHint.codec);
    return false;
  }

  SetupBitstreamConverter(videoHint);
  CVariant& contents = p["option"]["externalStreamingInfo"]["contents"];
  if (videoHint.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    contents["DolbyHdrInfo"]["encryptionType"] = videoHint.cryptoSession ? "all" : "clear";
    contents["DolbyHdrInfo"]["profileId"] = videoHint.dovi.dv_profile;
    contents["DolbyHdrInfo"]["trackType"] = videoHint.dovi.el_present_flag ? "dual" : "single";
  }

  using namespace KODI::WINDOWING::WAYLAND;
  const auto winSystem = dynamic_cast<CWinSystemWaylandWebOS*>(CServiceBroker::GetWinSystem());
  if (winSystem->SupportsExportedWindow())
  {
    p["option"]["windowId"] = winSystem->GetExportedWindowName();
  }
  else
  {
    auto buffer = static_cast<CStarfishVideoBuffer*>(m_picture.videoBuffer);
    if (!buffer->GetAcbHandle())
    {
      const std::unique_ptr<AcbHandle>& acb = buffer->CreateAcbHandle();
      if (acb->Id())
      {
        if (!AcbAPI_initialize(acb->Id(), PLAYER_TYPE_MSE, getenv("APPID"), &AcbCallback))
        {
          buffer->ResetAcbHandle();
        }
      }
    }
  }

  p["option"]["appId"] = CCompileInfo::GetPackage();
  contents["codec"]["video"] = ms_codecMap.at(videoHint.codec).data();

  OpenAudioBypass(audioHint);

  if (audioHint.codec == AV_CODEC_ID_NONE || m_audioBypass)
    p["option"]["needAudio"] = false;
  else
  {
    const std::string audioCodec = SetupAudio(audioHint, contents);
    if (audioCodec.empty())
      return false;

    contents["codec"]["audio"] = audioCodec;
  }

  if (audioHint.codec == AV_CODEC_ID_EAC3 && audioHint.profile == AV_PROFILE_EAC3_DDP_ATMOS)
    contents["immersive"] = "ATMOS";

  contents["format"] = "RAW";
  p["mediaTransportType"] = "BUFFERSTREAM";
  contents["provider"] = CCompileInfo::GetPackage();
  p["option"]["transmission"]["contentsType"] = "LIVE";
  p["option"]["transmission"]["trickType"] = "client-side";
  p["option"]["seekMode"] = "keep-rate";
  p["option"]["useDroppedFrameEvent"] = true;
  p["option"]["externalStreamingInfo"]["streamQualityInfo"] = true;
  p["option"]["externalStreamingInfo"]["streamQualityInfoNonFlushable"] = true;
  p["option"]["externalStreamingInfo"]["streamQualityInfoCorruptedFrame"] = true;

  CVariant& esInfo = contents["esInfo"];
  esInfo["pauseAtDecodeTime"] = true;
  esInfo["seperatedPTS"] = true;
  esInfo["ptsToDecode"] = m_pts.load().count();
  esInfo["videoWidth"] = videoHint.width;
  esInfo["videoHeight"] = videoHint.height;
  if (videoHint.fpsrate && videoHint.fpsscale)
  {
    esInfo["videoFpsValue"] = videoHint.fpsrate;
    esInfo["videoFpsScale"] = videoHint.fpsscale;
  }

  CVariant& bufferingCtrInfo = p["option"]["externalStreamingInfo"]["bufferingCtrInfo"];
  bufferingCtrInfo["preBufferByte"] = PRE_BUFFER_BYTES;
  bufferingCtrInfo["bufferMinLevel"] = MIN_BUFFER_LEVEL;
  bufferingCtrInfo["bufferMaxLevel"] = MAX_BUFFER_LEVEL;
  bufferingCtrInfo["qBufferLevelVideo"] = MAX_QUEUE_BUFFER_LEVEL;
  bufferingCtrInfo["srcBufferLevelVideo"]["minimum"] = MIN_SRC_BUFFER_LEVEL_VIDEO;
  bufferingCtrInfo["srcBufferLevelVideo"]["maximum"] = MAX_SRC_BUFFER_LEVEL_VIDEO;
  bufferingCtrInfo["qBufferLevelAudio"] = MAX_QUEUE_BUFFER_LEVEL;
  bufferingCtrInfo["srcBufferLevelAudio"]["minimum"] = MIN_SRC_BUFFER_LEVEL_AUDIO;
  bufferingCtrInfo["srcBufferLevelAudio"]["maximum"] = MAX_SRC_BUFFER_LEVEL_AUDIO;

  int32_t maxWidth = 0;
  int32_t maxHeight = 0;
  int32_t maxFramerate = 0;
  if (GetMaxVideoResolution(ms_codecMap.at(videoHint.codec).data(), maxWidth, maxHeight,
                            maxFramerate))
  {
    p["option"]["adaptiveStreaming"]["adaptiveResolution"] = true;
    p["option"]["adaptiveStreaming"]["maxWidth"] = maxWidth;
    p["option"]["adaptiveStreaming"]["maxHeight"] = maxHeight;
    p["option"]["adaptiveStreaming"]["maxFrameRate"] = maxFramerate;
  }
  else
    CLog::LogF(LOGERROR, "Failed to get max resolution");

  CVariant payloadArgs;
  payloadArgs["args"] = CVariant(CVariant::VariantTypeArray);
  payloadArgs["args"].push_back(std::move(p));

  std::string payload;
  CJSONVariantWriter::Write(payloadArgs, payload, true);

  RequestAudioDevice(true);

  if (!m_mediaAPIs->notifyForeground())
    CLog::LogF(LOGERROR, "notifyForeground failed");
  CLog::LogFC(LOGDEBUG, LOGVIDEO, "Sending Load payload {}", payload);
  if (!m_mediaAPIs->Load(payload.c_str(), &CMediaPipelineWebOS::PlayerCallback, this))
  {
    CLog::LogF(LOGERROR, "Load failed");
    RequestAudioDevice(false);
    m_messageQueueParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
    return false;
  }

  SetHDR(videoHint);

  double fps = 0.0;
  if (videoHint.fpsrate && videoHint.fpsscale)
  {
    fps = static_cast<double>(videoHint.fpsrate) / static_cast<double>(videoHint.fpsscale);
    m_clock.UpdateFramerate(fps);
    m_picture.iDuration = 1000.0 / fps;
  }
  if (!ConfigureRenderer(videoHint, fps))
    return false;

  std::unique_lock lock(m_eventMutex);
  if (!m_eventCondition.wait_for(lock, 1s, [this] { return m_loaded == true; }))
  {
    CLog::LogF(LOGERROR, "Pipeline did not load");
    m_messageQueueParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
    return false;
  }

  m_droppedFrames = 0;
  std::string formatName = fmt::format(
      "starfish-{}{}", videoHint.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION ? "d" : "",
      StringUtils::ToLower(ms_codecMap.at(videoHint.codec)));
  m_processInfo.SetVideoDecoderName(formatName, true);
  m_processInfo.SetVideoPixelFormat("Surface");
  m_processInfo.SetVideoDimensions(videoHint.width, videoHint.height);
  m_processInfo.SetVideoInterlaced(videoHint.interlaced);
  m_processInfo.SetVideoDeintMethod("hardware");
  m_processInfo.SetVideoDAR(static_cast<float>(videoHint.aspect));
  m_processInfo.SetVideoFps(static_cast<float>(fps));
  if (audioHint.codec != AV_CODEC_ID_NONE)
  {
    if (audioHint.channellayout)
      m_processInfo.SetAudioChannels(CAEUtil::GetAEChannelLayout(audioHint.channellayout));
    else
      m_processInfo.SetAudioChannels(CAEUtil::GuessChLayout(audioHint.channels));
    m_processInfo.SetAudioSampleRate(audioHint.samplerate);
    m_processInfo.SetAudioBitsPerSample(audioHint.bitspersample);
    if (m_audioBypass)
      m_processInfo.SetAudioDecoderName(m_audioBypass->GetName());
    else if (Supports(audioHint))
      m_processInfo.SetAudioDecoderName(std::string("starfish-") +
                                        ms_codecMap.at(audioHint.codec).data());
    else if (m_audioEncoder)
    {
      m_processInfo.SetAudioDecoderName((m_audioEncoder->GetCodecID() == AV_CODEC_ID_EAC3)
                                            ? "starfish-EAC3 (transcoding)"
                                            : "starfish-AC3 (transcoding)");
    }
  }

  const auto seekPosition = m_pendingSeekPosition.load();
  ResetTiming();
  if (seekPosition != NO_PTS)
    SeekPipeline(seekPosition);

  m_videoClosed = false;
  if (m_hasAudio)
    m_audioClosed = false;
  m_renderManager.ShowVideo(true);
  return true;
}

bool CMediaPipelineWebOS::ConfigureRenderer(const CDVDStreamInfo& videoHint, const double fps)
{
  m_picture.iWidth = videoHint.width;
  m_picture.iHeight = videoHint.height;
  m_picture.iDisplayWidth = videoHint.width;
  m_picture.iDisplayHeight = videoHint.height;
  m_picture.stereoMode = videoHint.stereo_mode;
  m_picture.hdrType = videoHint.hdrType;
  m_picture.color_transfer = videoHint.colorTransferCharacteristic;

  // apply forced aspect
  if (videoHint.forced_aspect && videoHint.aspect > 0.0)
  {
    m_picture.iDisplayWidth = std::lround(m_picture.iDisplayHeight * videoHint.aspect);
    if (m_picture.iDisplayWidth > m_picture.iWidth)
    {
      m_picture.iDisplayWidth = m_picture.iWidth;
      m_picture.iDisplayHeight = std::lround(m_picture.iDisplayWidth / videoHint.aspect);
    }
  }

  const int sorient = m_processInfo.GetVideoSettings().m_Orientation;
  const int orientation =
      sorient != 0 ? (sorient + videoHint.orientation) % 360 : videoHint.orientation;

  if (!m_renderManager.Configure(m_picture, static_cast<float>(fps), orientation))
  {
    CLog::LogF(LOGERROR, "RenderManager configure failed");
    m_messageQueueParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_ABORT));
    return false;
  }
  return true;
}

void CMediaPipelineWebOS::Unload(const bool sync)
{
  CThread::StopThread(true);
  if (m_audioThread.joinable())
    m_audioThread.join();
  m_audioBypass = nullptr;

  if (!m_mediaAPIs->Unload())
    CLog::LogF(LOGERROR, "Unload failed");

  ResetTiming();

  if (sync)
  {
    // wait until m_loaded is false
    std::unique_lock lock(m_eventMutex);
    if (!m_eventCondition.wait_for(lock, 1s, [this] { return !m_loaded; }))
    {
      CLog::LogF(LOGERROR, "Timeout waiting for m_loaded to be false");
    }
  }
}

std::string CMediaPipelineWebOS::SetupAudio(CDVDStreamInfo& audioHint, CVariant& optInfo)
{
  m_audioCodec = nullptr;
  m_audioEncoder = nullptr;
  m_audioResample = nullptr;
  m_encoderBuffers = nullptr;

  auto setAC3PlusInfo = [&](const CDVDStreamInfo& hint, CVariant& optInfo)
  {
    optInfo["ac3PlusInfo"]["channels"] = hint.channels;
    optInfo["ac3PlusInfo"]["frequency"] = hint.samplerate / 1000.0;
    if (hint.profile == AV_PROFILE_EAC3_DDP_ATMOS)
      optInfo["ac3PlusInfo"]["channels"] = hint.channels + 2;
  };

  std::string codecName = "AC3";
  const bool allowPassthrough = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                                    CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH) ||
                                audioHint.cryptoSession;
  const bool supported = Supports(audioHint);

  if (!supported && audioHint.cryptoSession)
  {
    CLog::LogF(LOGERROR, "Cannot transcode encrypted audio stream");
    return "";
  }

  if (!supported || !allowPassthrough)
  {
    m_audioCodec = std::make_unique<CDVDAudioCodecFFmpeg>(m_processInfo);
    if (CDVDCodecOptions options; !m_audioCodec->Open(audioHint, options))
    {
      CLog::LogF(LOGERROR, "Failed to open audio codec for transcoding");
      m_audioCodec = nullptr;
      return "";
    }
    m_audioEncoder = std::make_unique<CAEEncoderFFmpeg>();

    if (WebOSTVPlatformConfig::SupportsEAC3())
    {
      codecName = "AC3 PLUS";
      setAC3PlusInfo(audioHint, optInfo);
    }

    return codecName;
  }

  codecName = ms_codecMap.at(audioHint.codec);
  if (audioHint.codec == AV_CODEC_ID_EAC3)
  {
    setAC3PlusInfo(audioHint, optInfo);
  }
  if (audioHint.codec == AV_CODEC_ID_AC4)
  {
    optInfo["ac4Info"]["channels"] = audioHint.channels;
    optInfo["ac4Info"]["frequency"] = audioHint.samplerate / 1000.0;
  }
  else if (audioHint.codec == AV_CODEC_ID_DTS)
  {
    optInfo["dtsInfo"]["channels"] = audioHint.channels;
    optInfo["dtsInfo"]["frequency"] = audioHint.samplerate / 1000.0;

    if (audioHint.profile == AV_PROFILE_DTS_ES)
      codecName = "DTSE";
    if (audioHint.profile == AV_PROFILE_DTS_HD_MA_X ||
        audioHint.profile == AV_PROFILE_DTS_HD_MA_X_IMAX)
      codecName = "DTSX";
  }
  else if (audioHint.codec == AV_CODEC_ID_OPUS)
  {
    optInfo["opusInfo"]["channels"] = audioHint.channels;
    optInfo["opusInfo"]["frequency"] = audioHint.samplerate / 1000.0;
    optInfo["opusInfo"]["streamHeader"] =
        Base64::Encode(reinterpret_cast<const char*>(audioHint.extradata.GetData()),
                       audioHint.extradata.GetSize());
  }
  else if (audioHint.codec == AV_CODEC_ID_AAC || audioHint.codec == AV_CODEC_ID_AAC_LATM)
  {
    optInfo["aacInfo"]["channels"] = audioHint.channels;
    optInfo["aacInfo"]["profile"] = audioHint.profile + 1;
    optInfo["aacInfo"]["format"] = audioHint.extradata ? "raw" : "adts";

    const uint8_t* data = audioHint.extradata.GetData();
    const size_t size = audioHint.extradata.GetSize();

    if (data && size > 0)
    {
      // ParseAACSampleRate is used to determine the actual sample rate from extradata
      // cannot use avpriv_mpeg4audio_get_config2 as not exposed in FFmpeg public API
      unsigned int parsedRate = ParseAACSampleRate(data, size);
      if (parsedRate > 0)
        audioHint.samplerate = parsedRate;
    }

    optInfo["aacInfo"]["frequency"] = audioHint.samplerate / 1000.0;
  }

  return codecName;
}

void CMediaPipelineWebOS::SetupBitstreamConverter(CDVDStreamInfo& hint)
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool convertDovi =
      hint.dovi.el_present_flag || settings->GetBool(CSettings::SETTING_VIDEOPLAYER_CONVERTDOVI);
  const bool doviZeroLevel5 = settings->GetBool(CSettings::SETTING_VIDEOPLAYER_DOVIZEROLEVEL5);

  const std::shared_ptr allowedHdrFormatsSetting(std::dynamic_pointer_cast<CSettingList>(
      settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_ALLOWEDHDRFORMATS)));
  const bool removeDovi = !CSettingUtils::FindIntInList(
      allowedHdrFormatsSetting, CSettings::VIDEOPLAYER_ALLOWED_HDR_TYPE_DOLBY_VISION);

  if (hint.codec == AV_CODEC_ID_AVS || hint.codec == AV_CODEC_ID_CAVS ||
      hint.codec == AV_CODEC_ID_H264 || hint.codec == AV_CODEC_ID_HEVC)
  {
    if (hint.extradata && !hint.cryptoSession)
    {
      m_bitstream = std::make_unique<CBitstreamConverter>();
      if (m_bitstream->Open(hint.codec, hint.extradata.GetData(),
                            static_cast<int>(hint.extradata.GetSize())))
      {
        if (hint.codec == AV_CODEC_ID_HEVC)
        {
          m_bitstream->SetRemoveDovi(removeDovi);
          m_bitstream->SetDoviZeroLevel5(doviZeroLevel5);

          // webOS doesn't support HDR10+ and it can cause issues
          m_bitstream->SetRemoveHdr10Plus(true);

          // Only set for profile 7, container hint allows to skip parsing unnecessarily
          // set profile 8 and single layer when converting
          if (!removeDovi && convertDovi && hint.dovi.dv_profile == 7)
          {
            m_bitstream->SetConvertDovi(true);
            hint.dovi.dv_profile = 8;
            hint.dovi.el_present_flag = false;
          }

          bool isDvhe = hint.codec_tag == MKTAG('d', 'v', 'h', 'e');
          bool isDvh1 = hint.codec_tag == MKTAG('d', 'v', 'h', '1');

          // some files don't have dvhe or dvh1 tag set up but have Dolby Vision side data
          if (!isDvhe && !isDvh1 && hint.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
          {
            // page 10, table 2 from https://professional.dolby.com/siteassets/content-creation/dolby-vision-for-content-creators/dolby-vision-streams-within-the-http-live-streaming-format-v2.0-13-november-2018.pdf
            if (hint.codec_tag == MKTAG('h', 'v', 'c', '1'))
              isDvh1 = true;
            else
              isDvhe = true;
          }

          if (removeDovi && (isDvhe || isDvh1))
            hint.hdrType = StreamHdrType::HDR_TYPE_HDR10;
        }
      }
      else
      {
        m_bitstream.reset();
      }
    }
  }
}

void CMediaPipelineWebOS::SetHDR(const CDVDStreamInfo& hint) const
{
  if (hint.hdrType == StreamHdrType::HDR_TYPE_NONE)
    return;

  CVariant hdrData;
  CVariant sei;

  if (ms_hdrInfoMap.contains(hint.colorTransferCharacteristic))
    hdrData["hdrType"] = std::string(ms_hdrInfoMap.at(hint.colorTransferCharacteristic));
  else
    hdrData["hdrType"] = "none";

  if (hint.masteringMetadata)
  {
    if (hint.masteringMetadata->has_primaries)
    {
      // for more information, see CTA+861.3-A standard document
      constexpr int maxChromaticity = 50000;
      // expected input is in gbr order
      sei["displayPrimariesX0"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->display_primaries[1][0]) * maxChromaticity));
      sei["displayPrimariesY0"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->display_primaries[1][1]) * maxChromaticity));
      sei["displayPrimariesX1"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->display_primaries[2][0]) * maxChromaticity));
      sei["displayPrimariesY1"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->display_primaries[2][1]) * maxChromaticity));
      sei["displayPrimariesX2"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->display_primaries[0][0]) * maxChromaticity));
      sei["displayPrimariesY2"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->display_primaries[0][1]) * maxChromaticity));
      sei["whitePointX"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->white_point[0]) * maxChromaticity));
      sei["whitePointY"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->white_point[1]) * maxChromaticity));
    }

    if (hint.masteringMetadata->has_luminance)
    {
      constexpr int maxLuminance = 10000;
      sei["minDisplayMasteringLuminance"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->min_luminance) * maxLuminance));
      sei["maxDisplayMasteringLuminance"] = static_cast<int>(
          std::round(av_q2d(hint.masteringMetadata->max_luminance) * maxLuminance));
    }
  }

  // we can have HDR content that does not provide content light level metadata
  if (hint.contentLightMetadata)
  {
    sei["maxContentLightLevel"] = hint.contentLightMetadata->MaxCLL;
    sei["maxPicAverageLightLevel"] = hint.contentLightMetadata->MaxFALL;
  }

  // Some TVs crash on a hdr info message without SEI information
  // This data is often not available from ffmpeg from the stream (av_stream_get_side_data)
  // So return here early and let the TV detect the presence of HDR metadata on its own
  if (sei.empty())
    return;
  hdrData[m_webOSVersion < 5 ? "mediaSei" : "sei"] = sei;

  CVariant vui;
  vui["transferCharacteristics"] = hint.colorTransferCharacteristic;
  vui["colorPrimaries"] = hint.colorPrimaries;
  vui["matrixCoeffs"] = hint.colorSpace;
  vui["videoFullRangeFlag"] = hint.colorRange == AVCOL_RANGE_JPEG;
  hdrData[m_webOSVersion < 5 ? "mediaVui" : "vui"] = vui;

  std::string payload;
  CJSONVariantWriter::Write(hdrData, payload, true);

  CLog::LogFC(LOGDEBUG, LOGVIDEO, "Setting HDR data payload {}", payload);
  if (!m_mediaAPIs->setHdrInfo(payload.c_str()))
    CLog::LogF(LOGERROR, "setHdrInfo failed");
}

bool CMediaPipelineWebOS::CanFeedAudio() const
{
  // Establish the startup or corrected seek position before submitting audio.
  if (m_pendingInitialPosition || m_pendingSeekPosition.load() != NO_PTS)
    return false;

  const std::lock_guard lock(m_timingMutex);
  // Late-starting audio needs to buffer before the playback clock can advance.
  const auto position = std::max(m_timing.feedPosition, m_timing.audio.firstPts);
  const auto audioPts = m_timing.audio.fedPts;
  return position == NO_PTS || audioPts == NO_PTS || audioPts - position <= MAX_FEED_AHEAD_TIME;
}

bool CMediaPipelineWebOS::CanFeedVideo() const
{
  const std::lock_guard lock(m_timingMutex);
  const auto position = m_timing.feedPosition;
  const auto videoPts = m_timing.fedVideoPts;
  if (position == NO_PTS || videoPts == NO_PTS)
    return true;

  if (m_hasAudio && !m_audioClosed)
  {
    // Starfish may hold its clock until audio arrives, and the demuxer may need to read past
    // the video limit to reach late-starting audio.
    const auto audioPts = m_timing.audio.fedPts;
    return audioPts == NO_PTS || videoPts - std::max(position, audioPts) <= MAX_VIDEO_AUDIO_DELTA;
  }

  return videoPts - position <= MAX_FEED_AHEAD_TIME;
}

bool CMediaPipelineWebOS::UpdatePlaybackPosition(const std::chrono::nanoseconds pts)
{
  const std::lock_guard lock(m_timingMutex);
  if (m_timing.seek != SeekState::NONE)
  {
    if (std::chrono::steady_clock::now() - m_timing.seekStart < SEEK_STATE_TIMEOUT)
    {
      CLog::LogF(LOGDEBUG, "Ignoring playback position {} ns until the seek completes",
                 pts.count());
      return false;
    }
    CLog::LogF(LOGWARNING, "No playback state update after seek, accepting positions");
    m_timing.seek = SeekState::NONE;
  }

  const auto position = m_timing.feedPosition;
  const auto videoPts = m_timing.fedVideoPts;
  // Position queries can still report the preceding segment while a seek takes effect.
  // Audio can play on past the last video frame.
  if (position == NO_PTS || videoPts == NO_PTS || pts < position - PLAYBACK_POSITION_TOLERANCE ||
      (m_timing.settling && pts > videoPts + PLAYBACK_POSITION_TOLERANCE))
  {
    CLog::LogF(LOGDEBUG, "Ignoring playback position {} ns (reference {} ns, fed video {} ns)",
               pts.count(), position.count(), videoPts.count());
    return false;
  }

  m_timing.feedPosition = std::max(position, pts);
  m_timing.settling = false;
  m_pts = pts;
  m_clock.Discontinuity(GetCurrentPts());
  return true;
}

void CMediaPipelineWebOS::FinishSeekOnStateUpdate()
{
  const std::lock_guard lock(m_timingMutex);
  if (m_timing.seek == SeekState::DONE)
    m_timing.seek = SeekState::NONE;
}

void CMediaPipelineWebOS::PollPlaybackPosition()
{
  if (!m_loaded || m_videoClosed || !m_mediaAPIs->player)
    return;

  const auto player = static_cast<mediapipeline::CustomPlayer*>(m_mediaAPIs->player.get());
  const auto pipeline = player->getPipeline();
  if (!pipeline)
    return;

  int64_t nanoPts = -1;
  const auto status =
      static_cast<mediapipeline::CustomPipeline*>(pipeline.get())->GetPlayInfo(&nanoPts);

  if (status != 0 || nanoPts < 0)
    return;

  const std::chrono::nanoseconds position{nanoPts};
  if (position == m_lastRenderPts.load() || !UpdatePlaybackPosition(position))
    return;

  const double pts = GetCurrentPts();
  ProcessOverlays(pts);
  m_picture.dts = pts;
  m_picture.pts = pts;
  if (m_renderManager.AddVideoPicture(m_picture, m_bStop, VS_INTERLACEMETHOD_AUTO, false))
    m_lastRenderPts = position;
}

bool CMediaPipelineWebOS::FeedAudioData(const std::shared_ptr<CDVDMsg>& msg, const bool queueFull)
{
  if (m_feedingPaused)
    return false;

  DemuxPacket* packet = std::static_pointer_cast<CDVDMsgDemuxerPacket>(msg)->GetPacket();

  const auto pts = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::duration<double, std::ratio<1, DVD_TIME_BASE>>(packet->pts));

  if (pts < 0ns)
    return true;

  // Consume early audio so a full queue cannot prevent demuxing the first video packet.
  const auto seekPosition = m_pendingSeekPosition.load();
  if (seekPosition != NO_PTS && pts < seekPosition - AUDIO_SEEK_PREROLL)
  {
    CLog::LogFC(LOGDEBUG, LOGVIDEO, "Discarding audio preroll at {} ns before seek to {} ns",
                pts.count(), seekPosition.count());
    return true;
  }

  // Only discard when the demuxer has not yet reached the first video packet.
  if (queueFull && (m_pendingInitialPosition || seekPosition != NO_PTS) &&
      m_messageQueueVideo.GetPacketCount(CDVDMsg::DEMUXER_PACKET) == 0)
  {
    CLog::LogFC(LOGDEBUG, LOGVIDEO, "Discarding audio at {} ns to reach the first video packet",
                pts.count());
    return true;
  }

  if (!CanFeedAudio())
    return false;

  if (m_audioBypass)
  {
    if (packet->iStreamId == RESAMPLED_STREAM_ID && m_audioBypass->IsBitstream())
      return true;

    if (!m_audioBypass->AddPacket(*packet))
      return false;

    {
      const std::lock_guard lock(m_timingMutex);
      if (m_timing.audio.fedPts == NO_PTS)
      {
        m_timing.audio.firstPts = pts;
        CLog::LogF(LOGDEBUG, "First audio timestamp: {} ns (reference {} ns)", pts.count(),
                   m_timing.feedPosition.count());
      }
      m_timing.audio.fedPts = std::max(m_timing.audio.fedPts, pts);
      if (m_timing.feedPosition == NO_PTS)
        m_timing.feedPosition = pts;
    }
    m_audioStats.AddSampleBytes(packet->iSize);
    return true;
  }

  CVariant payload;
  payload["bufferAddr"] = fmt::format("{:#x}", reinterpret_cast<std::uintptr_t>(packet->pData));
  payload["bufferSize"] = packet->iSize;
  payload["pts"] = pts.count();
  payload["esData"] = 2;

  std::string json;
  CJSONVariantWriter::Write(payload, json, true);
  CLog::LogFC(LOGDEBUG, LOGVIDEO, "{}", json);

  const std::string result = m_mediaAPIs->Feed(json.c_str());

  if (result.find("Ok") != std::string::npos)
  {
    {
      const std::lock_guard lock(m_timingMutex);
      if (m_timing.audio.fedPts == NO_PTS)
      {
        m_timing.audio.firstPts = pts;
        CLog::LogF(LOGDEBUG, "First audio timestamp: {} ns (reference {} ns)", pts.count(),
                   m_timing.feedPosition.count());
      }
      m_timing.audio.fedPts = std::max(m_timing.audio.fedPts, pts);
      if (m_timing.feedPosition == NO_PTS)
        m_timing.feedPosition = pts;
    }
    m_audioStats.AddSampleBytes(packet->iSize);
    return true;
  }

  if (result.find("BufferFull") != std::string::npos)
    return false;

  CLog::LogF(LOGWARNING, "Buffer submit returned error: {}", result);
  return true;
}

void CMediaPipelineWebOS::SetDecodePosition(const std::chrono::nanoseconds pts) const
{
  CVariant time;
  time["position"] = pts.count();
  std::string payload;
  CJSONVariantWriter::Write(time, payload, true);
  CLog::LogF(LOGDEBUG, "Setting media pipeline decode position to {} ns", pts.count());

  const auto player = static_cast<mediapipeline::CustomPlayer*>(m_mediaAPIs->player.get());
  const auto pipeline = static_cast<mediapipeline::CustomPipeline*>(player->getPipeline().get());
  if (!m_mediaAPIs->setTimeToDecode(payload.c_str()))
  {
    CLog::LogF(LOGDEBUG, "setTimeToDecode failed");
    if (m_webOSVersion < 11)
    {
      MEDIA_CUSTOM_CONTENT_INFO_T contentInfo{};
      if (pipeline->loadSpi_getInfo(&contentInfo))
      {
        contentInfo.ptsToDecode = pts.count();
        pipeline->setContentInfo(MEDIA_CUSTOM_SRC_TYPE_ES, &contentInfo);
      }
      else
        CLog::LogF(LOGERROR, "Failed to read initial media content info");
    }
  }
  pipeline->sendSegmentEvent();
}

bool CMediaPipelineWebOS::FeedVideoData(const std::shared_ptr<CDVDMsg>& msg)
{
  if (m_feedingPaused)
    return false;

  DemuxPacket* packet = std::static_pointer_cast<CDVDMsgDemuxerPacket>(msg)->GetPacket();

  auto pts = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::duration<double, std::ratio<1, DVD_TIME_BASE>>(packet->pts));
  auto dts = std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::duration<double, std::ratio<1, DVD_TIME_BASE>>(packet->dts));

  if (packet->dts == DVD_NOPTS_VALUE)
    dts = 0ns;

  if (m_videoHint.ptsinvalid)
    pts = dts;

  if (pts < 0ns)
    return true;

  uint8_t* data = packet->pData;
  size_t size = packet->iSize;

  // we have an input buffer, fill it.
  if (data && m_bitstream)
  {
    if (packet->iStreamId != CONVERTED_STREAM_ID)
    {
      m_bitstream->Convert(data, static_cast<int>(size));
      // change the stream id here so we do not convert again if the packet is put back
      packet->iStreamId = CONVERTED_STREAM_ID;
    }

    if (!m_bitstream->CanStartDecode())
    {
      CLog::LogF(LOGDEBUG, "Waiting for keyframe (bitstream)");
      return true;
    }

    size = m_bitstream->GetConvertSize();
    data = m_bitstream->GetConvertBuffer();
  }

  if (!data || size == 0)
    return true;

  PreparePlaybackPosition(pts);

  if (m_pendingStart)
  {
    {
      const std::lock_guard lock(m_timingMutex);
      if (m_timing.feedPosition == NO_PTS)
        m_timing.feedPosition = pts;
      m_pts = m_timing.feedPosition;
    }

    SendStartedMessages();
    m_pendingStart = false;
  }

  if (!CanFeedVideo())
    return false;

  const auto feedPts = pts - std::chrono::milliseconds(m_renderManager.GetDelay());
  CVariant payload;
  payload["bufferAddr"] = fmt::format("{:#x}", reinterpret_cast<std::uintptr_t>(data));
  payload["bufferSize"] = size;
  payload["pts"] = feedPts.count();
  payload["esData"] = 1;

  std::string json;
  CJSONVariantWriter::Write(payload, json, true);
  CLog::LogFC(LOGDEBUG, LOGVIDEO, "{}", json);

  const std::string result = m_mediaAPIs->Feed(json.c_str());

  if (result.find("Ok") != std::string::npos)
  {
    {
      const std::lock_guard lock(m_timingMutex);
      if (m_timing.fedVideoPts == NO_PTS)
        CLog::LogF(LOGDEBUG, "First video timestamp: {} ns (reference {} ns)", feedPts.count(),
                   m_timing.feedPosition.count());
      m_timing.fedVideoPts = std::max(m_timing.fedVideoPts, feedPts);
    }
    m_videoStats.AddSampleBytes(packet->iSize);
    const unsigned int level = GetQueueLevel(StreamType::VIDEO);
    m_processInfo.SetLevelVQ(static_cast<int>(level));
    return true;
  }

  if (result.find("BufferFull") != std::string::npos)
    return false;

  CLog::LogF(LOGWARNING, "Buffer submit returned error: {}", result);
  return true;
}

void CMediaPipelineWebOS::ProcessOverlays(const double pts) const
{
  // remove any overlays that are out of time
  m_overlayContainer.CleanUp(pts - m_subtitleDelay);

  std::vector<std::shared_ptr<CDVDOverlay>> overlays;
  std::scoped_lock<CCriticalSection> lock(m_overlayContainer);

  // Check all overlays and render those that should be rendered, based on time and forced
  // Both forced and subs should check timing
  for (const std::shared_ptr<CDVDOverlay>& overlay : *m_overlayContainer.GetOverlays())
  {
    if (!overlay->bForced && !m_subtitle)
      continue;

    const double pts2 = overlay->bForced ? pts : pts - m_subtitleDelay;

    if (overlay->iPTSStartTime <= pts2 &&
        (overlay->iPTSStopTime > pts2 || overlay->iPTSStopTime == 0LL))
    {
      if (overlay->IsOverlayType(DVDOVERLAY_TYPE_GROUP))
        overlays.insert(overlays.end(), static_cast<CDVDOverlayGroup&>(*overlay).m_overlays.begin(),
                        static_cast<CDVDOverlayGroup&>(*overlay).m_overlays.end());
      else
        overlays.push_back(overlay);
    }
  }

  for (const std::shared_ptr<CDVDOverlay>& overlay : overlays)
  {
    const double pts2 = overlay->bForced ? pts : pts - m_subtitleDelay;
    m_renderManager.AddOverlay(overlay, pts2);
  }
}

unsigned int CMediaPipelineWebOS::GetQueueCapacity(const StreamType type) const
{
  if (type == StreamType::VIDEO)
    return MAX_SRC_BUFFER_LEVEL_VIDEO + m_messageQueueVideo.GetMaxDataSize();
  if (type == StreamType::AUDIO)
  {
    if (m_audioHint.codec == AV_CODEC_ID_NONE)
      return 0;
    return MAX_SRC_BUFFER_LEVEL_AUDIO + m_messageQueueAudio.GetMaxDataSize();
  }
  return 0;
}

unsigned int CMediaPipelineWebOS::GetQueuedBytes(const StreamType type) const
{
  if (type == StreamType::AUDIO && m_audioHint.codec == AV_CODEC_ID_NONE)
    return 0;

  const CDVDMessageQueue* queue = nullptr;
  uint64_t queuedSrcBytes = 0;
  uint32_t queuedBytes = 0;
  uint32_t queuedSinkBytes = 0;

  if (type == StreamType::AUDIO)
  {
    queue = &m_messageQueueAudio;
    if (m_pipeline)
    {
      if (m_pipeline->audioSrc)
        g_object_get(m_pipeline->audioSrc, "current-level-bytes", &queuedSrcBytes, nullptr);
      if (m_pipeline->audioQueue)
        g_object_get(m_pipeline->audioQueue, "current-level-bytes", &queuedBytes, nullptr);
      if (m_pipeline->audioSinkQueue)
        g_object_get(m_pipeline->audioSinkQueue, "current-level-bytes", &queuedSinkBytes, nullptr);
    }
    if (m_audioBypass)
      queuedSrcBytes += m_audioBypass->GetQueuedBytes();
  }
  else if (type == StreamType::VIDEO)
  {
    queue = &m_messageQueueVideo;
    if (m_pipeline)
    {
      if (m_pipeline->videoSrc)
        g_object_get(m_pipeline->videoSrc, "current-level-bytes", &queuedSrcBytes, nullptr);
      if (m_pipeline->videoQueue)
        g_object_get(m_pipeline->videoQueue, "current-level-bytes", &queuedBytes, nullptr);
      if (m_pipeline->videoSinkQueue)
        g_object_get(m_pipeline->videoSinkQueue, "current-level-bytes", &queuedSinkBytes, nullptr);
    }
  }

  if (!queue)
    return 0;

  int bytes = queue->GetDataSize();
  // If the message queue is not data-based, we calculate hypothetical bytes based on the time size
  if (!queue->IsDataBased())
  {
    bytes = std::lround(queue->GetTimeSize() / queue->GetMaxTimeSize() * queue->GetMaxDataSize());
  }

  return bytes + queuedSrcBytes + queuedSinkBytes + queuedBytes;
}

unsigned int CMediaPipelineWebOS::GetQueueLevel(const StreamType type) const
{
  if (type == StreamType::VIDEO)
    return std::min(99, m_messageQueueVideo.GetLevel());

  if (type == StreamType::AUDIO && m_audioHint.codec != AV_CODEC_ID_NONE)
    return std::min(99, m_messageQueueAudio.GetLevel());

  return 0;
}

void CMediaPipelineWebOS::SetDynamicRangeCompression(const long drc)
{
  m_audioLimiter.SetAmplification(std::pow(10.0f, static_cast<float>(drc) / 2000.0f));
}

void CMediaPipelineWebOS::Process()
{
  m_videoGate.SetRunning(true);
  while (!m_bStop)
  {
    m_videoGate.Checkpoint();

    PollPlaybackPosition();

    std::shared_ptr<CDVDMsg> msg = nullptr;
    int priority = 0;
    m_messageQueueVideo.Get(msg, 10ms, priority);

    if (msg)
    {
      if (msg->IsType(CDVDMsg::DEMUXER_PACKET))
      {
        if (!FeedVideoData(msg))
        {
          m_messageQueueVideo.PutBack(msg);
          std::this_thread::sleep_for(10ms);
        }
      }
      else if (msg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
      {
        constexpr SStateMsg stateMsg{.syncState = IDVDStreamPlayer::SYNC_INSYNC,
                                     .player = VideoPlayer_VIDEO};
        m_messageQueueParent.Put(
            std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, stateMsg));
      }
      else if (msg->IsType(CDVDMsg::VIDEO_DRAIN))
      {
        CLog::LogF(LOGDEBUG, "Received video message: {}", msg->GetMessageType());
        if (!m_mediaAPIs->pushEOS())
          CLog::LogF(LOGERROR, "Failed to push EOS message");

        // A seek target past the last video frame lies beyond the settling bound. A drain queued
        // before a seek survives the packet flush, so require video fed for this segment.
        const std::lock_guard lock(m_timingMutex);
        if (m_timing.fedVideoPts != NO_PTS)
          m_timing.settling = false;
      }
      else if (msg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
      {
        if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(msg)->Wait(100ms, SYNCSOURCE_VIDEO))
          CLog::Log(LOGDEBUG, "CDVDMsg::GENERAL_SYNCHRONIZE");
        else
          // push back as prio message, to process other prio messages
          m_messageQueueVideo.Put(msg, 1);
      }
      else
      {
        CLog::LogF(LOGDEBUG, "Received video message: {}", msg->GetMessageType());
      }
    }
  }

  m_videoGate.OnExit();
}

void CMediaPipelineWebOS::ProcessAudio()
{
  m_audioGate.SetRunning(true);
  m_audioStats.Start();
  while (!m_bStop)
  {
    m_audioGate.Checkpoint();

    UpdateAudioBypass();

    // Dequeuing can make a full queue appear to have room before a rejected packet is put back.
    const bool queueFull = m_messageQueueAudio.IsFull();
    std::shared_ptr<CDVDMsg> msg = nullptr;
    int priority = 0;
    m_messageQueueAudio.Get(msg, 10ms, priority);

    if (msg)
    {
      if (msg->IsType(CDVDMsg::DEMUXER_PACKET))
      {
        const DemuxPacket* packet =
            std::static_pointer_cast<CDVDMsgDemuxerPacket>(msg)->GetPacket();
        if (m_audioCodec && packet->iStreamId != RESAMPLED_STREAM_ID)
        {
          if (!m_audioCodec->AddData(*packet))
            m_messageQueueAudio.PutBack(msg);

          DVDAudioFrame frame;
          m_audioCodec->GetData(frame);
          if (frame.nb_frames > 0)
          {
            if (!m_audioResample)
            {
              AEAudioFormat dstFormat =
                  m_audioBypass ? m_audioBypass->GetFormat() : m_audioCodec->GetFormat();
              if (m_audioBypass)
                dstFormat.m_frames = MIN_AUDIO_RESAMPLE_BUFFER_SIZE;
              else
              {
                dstFormat.m_sampleRate = SelectTranscodingSampleRate(dstFormat.m_sampleRate);
                dstFormat.m_dataFormat = AE_FMT_FLOATP;
                dstFormat.m_streamInfo.m_type = WebOSTVPlatformConfig::SupportsEAC3()
                                                    ? CAEStreamInfo::DataType::STREAM_TYPE_EAC3
                                                    : CAEStreamInfo::DataType::STREAM_TYPE_AC3;
                m_audioEncoder->Initialize(dstFormat, true);
              }
              const std::shared_ptr<CSettings> settings =
                  CServiceBroker::GetSettingsComponent()->GetSettings();
              auto quality = static_cast<AEQuality>(
                  settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_PROCESSQUALITY));
              m_audioResample = std::make_unique<ActiveAE::CActiveAEBufferPoolResample>(
                  m_audioCodec->GetFormat(), dstFormat, quality);
              m_audioLimiter.SetSamplerate(dstFormat.m_sampleRate);
              const double sublevel =
                  settings->GetNumber(CSettings::SETTING_AUDIOOUTPUT_MIXSUBLEVEL) / 100.0;
              m_audioResample->Create(
                  0, m_audioBypass && dstFormat.m_channelLayout.Count() == 8,
                  settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX),
                  !settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_MAINTAINORIGINALVOLUME),
                  static_cast<float>(sublevel));
              m_audioResample->FillBuffer();

              AEAudioFormat input = m_audioCodec->GetFormat();
              input.m_frames = std::max(frame.nb_frames, MIN_AUDIO_RESAMPLE_BUFFER_SIZE);
              m_encoderBuffers = std::make_unique<ActiveAE::CActiveAEBufferPool>(input);
              m_encoderBuffers->Create(0);

              // Update process info with audio details
              m_processInfo.SetAudioDecoderName(m_audioBypass ? m_audioBypass->GetName()
                                                : (m_audioEncoder->GetCodecID() == AV_CODEC_ID_EAC3)
                                                    ? "starfish-EAC3 (transcoding)"
                                                    : "starfish-AC3 (transcoding)");
              m_processInfo.SetAudioChannels(frame.format.m_channelLayout);
              m_processInfo.SetAudioSampleRate(frame.format.m_sampleRate);
              m_processInfo.SetAudioBitsPerSample(frame.bits_per_sample);
            }

            using dvdTime = std::ratio<1, DVD_TIME_BASE>;
            if (frame.pts == DVD_NOPTS_VALUE)
            {
              frame.pts = m_audioClock.count();
              // guess next pts
              m_audioClock += std::chrono::duration<double, dvdTime>(frame.duration);
            }
            else
            {
              m_audioClock = std::chrono::duration<double, dvdTime>(frame.pts);
            }

            ActiveAE::CSampleBuffer* buffer = m_encoderBuffers->GetFreeBuffer();

            const double centerMixLevel = frame.hasDownmix ? frame.centerMixLevel : M_SQRT1_2;
            const double curDB = 20.0 * std::log10(centerMixLevel);
            frame.centerMixLevel =
                std::pow(10.0, (curDB + m_processInfo.GetVideoSettings().m_CenterMixLevel) / 20.0);
            frame.hasDownmix = true;
            buffer->centerMixLevel = frame.centerMixLevel;
            buffer->timestamp = static_cast<int64_t>(frame.pts);
            buffer->pkt->nb_samples = static_cast<int>(frame.nb_frames);

            const unsigned int bytes = frame.nb_frames * frame.framesize / frame.planes;
            for (unsigned int i = 0; i < frame.planes; i++)
            {
              std::copy_n(frame.data[i], bytes, buffer->pkt->data[i]);
            }

            m_audioResample->m_inputSamples.emplace_back(buffer);

            std::vector<std::shared_ptr<CDVDMsgDemuxerPacket>> unconsumedPackets;
            bool canConsume = true;
            while (m_audioResample->ResampleBuffers())
            {
              for (const auto& buf : m_audioResample->m_outputSamples)
              {
                const unsigned int maxSize =
                    m_audioBypass ? buf->pkt->nb_samples * buf->pkt->config.channels *
                                        buf->pkt->bytes_per_sample
                    : (m_audioEncoder->GetCodecID() == AV_CODEC_ID_EAC3) ? EAC3_MAX_SYNC_FRAME_SIZE
                                                                         : AC3_MAX_SYNC_FRAME_SIZE;
                auto p = std::make_shared<CDVDMsgDemuxerPacket>(
                    CDVDDemuxUtils::AllocateDemuxPacket(maxSize));

                const bool passthrough =
                    CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                        CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH);
                if (!passthrough && buf->pkt->config.fmt == AV_SAMPLE_FMT_FLTP)
                {
                  float volume = CServiceBroker::GetAppComponents()
                                     .GetComponent<CApplicationVolumeHandling>()
                                     ->GetVolumePercent() /
                                 100.0f;
                  volume *= m_audioLimiter.Run(reinterpret_cast<float**>(buf->pkt->data),
                                               buf->pkt->config.channels, 0, buf->pkt->planes > 1);

                  for (std::size_t j = 0; j < static_cast<std::size_t>(buf->pkt->planes); ++j)
                  {
                    const std::size_t numSamples = static_cast<std::size_t>(buf->pkt->nb_samples) *
                                                   buf->pkt->config.channels /
                                                   static_cast<std::size_t>(buf->pkt->planes);
                    std::span samples{reinterpret_cast<float*>(buf->pkt->data[j]), numSamples};
                    std::ranges::for_each(samples, [volume](float& s) { s *= volume; });
                  }
                }

                p->m_packet->pts = static_cast<double>(buf->timestamp);
                p->m_packet->iSize = maxSize;
                p->m_packet->iStreamId = RESAMPLED_STREAM_ID;
                if (m_audioBypass)
                  std::copy_n(buf->pkt->data[0], maxSize, p->m_packet->pData);
                else
                  p->m_packet->iSize = m_audioEncoder->Encode(
                      buf->pkt->data[0], buf->pkt->planes * buf->pkt->linesize, p->m_packet->pData,
                      p->m_packet->iSize);
                buf->Return();
                if (!canConsume || !FeedAudioData(p, queueFull))
                {
                  canConsume = false;
                  unconsumedPackets.emplace_back(std::move(p));
                }
              }
              m_audioResample->m_outputSamples.clear();
            }

            // not consumed packets need to be pushed back in reverse to keep ordering
            std::ranges::for_each(unconsumedPackets | std::views::reverse,
                                  [this](const auto& p) { m_messageQueueAudio.PutBack(p); });
          }
        }
        else
        {
          if (!FeedAudioData(msg, queueFull))
          {
            m_messageQueueAudio.PutBack(msg);
            std::this_thread::sleep_for(10ms);
          }
        }
      }
      else if (msg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
      {
        constexpr SStateMsg stateMsg{
            .syncState = IDVDStreamPlayer::SYNC_INSYNC,
            .player = VideoPlayer_AUDIO,
        };
        m_messageQueueParent.Put(
            std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, stateMsg));
      }
      else if (msg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
      {
        if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(msg)->Wait(100ms, SYNCSOURCE_AUDIO))
          CLog::Log(LOGDEBUG, "CDVDMsg::GENERAL_SYNCHRONIZE");
        else
          // push back as prio message, to process other prio messages
          m_messageQueueAudio.Put(msg, 1);
      }
      else
      {
        CLog::LogF(LOGDEBUG, "Received audio message: {}", msg->GetMessageType());
      }
    }
  }

  m_audioGate.OnExit();
}

void CMediaPipelineWebOS::GetVideoResolution(unsigned int& width, unsigned int& height) const
{
  if (m_videoHint.codec)
  {
    width = m_videoHint.width;
    height = m_videoHint.height;
  }
}

bool CMediaPipelineWebOS::GetMaxVideoResolution(const std::string& codec,
                                                int& width,
                                                int& height,
                                                int& framerate) const
{
  // webOS 11+ changed the signature from std::string to const std::string&
  // So we just need to disambiguate for the compiler.
  if (m_webOSVersion >= 11)
  {
    const auto fn = static_cast<bool (*)(const std::string&, int32_t*, int32_t*, int32_t*)>(
        &smp::util::getMaxVideoResolution);
    return fn(codec, &width, &height, &framerate);
  }

  const auto fn = static_cast<bool (*)(std::string, int32_t*, int32_t*, int32_t*)>(
      &smp::util::getMaxVideoResolution);
  return fn(codec, &width, &height, &framerate);
}

void CMediaPipelineWebOS::PlayerCallback(int32_t type, const int64_t numValue, const char* strValue)
{
  const std::string logStr = strValue != nullptr ? strValue : "";
  CLog::LogF(LOGDEBUG, "type: {}, numValue: {}, strValue: {}", type, numValue, logStr);

  const auto buffer = static_cast<CStarfishVideoBuffer*>(m_picture.videoBuffer);

  // Adjust event type for older webOS versions
  if (m_webOSVersion < 5 && type > PF_EVENT_TYPE_STR_STATE_UPDATE__ENDOFSTREAM)
    type += 2;

  const std::unique_ptr<AcbHandle>& acb = buffer->GetAcbHandle();
  switch (type)
  {
    case PF_EVENT_TYPE_FRAMEREADY:
      break;
    case PF_EVENT_TYPE_STR_AUDIO_INFO:
      if (acb)
        AcbAPI_setMediaAudioData(acb->Id(), logStr.c_str(), &acb->TaskId());
      break;
    case PF_EVENT_TYPE_STR_VIDEO_INFO:
      if (acb)
        AcbAPI_setMediaVideoData(acb->Id(), logStr.c_str(), &acb->TaskId());
      break;
    case PF_EVENT_TYPE_STR_STATE_UPDATE__LOADCOMPLETED:
    {
      const auto player = static_cast<mediapipeline::CustomPlayer*>(m_mediaAPIs->player.get());
      const auto pipeline =
          static_cast<mediapipeline::CustomPipeline*>(player->getPipeline().get());
      m_pipeline = pipeline->GetGStreamerElements(
          {0, MIN_SRC_BUFFER_LEVEL_VIDEO, MAX_SRC_BUFFER_LEVEL_VIDEO, MAX_BUFFER_LEVEL});
      if (m_audioBypass && m_pipeline)
        m_audioBypass->Attach(static_cast<GstElement*>(m_pipeline->pipeline),
                              static_cast<GstElement*>(m_pipeline->videoSink),
                              m_mediaAPIs->getMediaID());

      if (acb)
      {
        AcbAPI_setSinkType(acb->Id(), SINK_TYPE_MAIN);
        AcbAPI_setMediaId(acb->Id(), m_mediaAPIs->getMediaID());
        AcbAPI_setState(acb->Id(), APPSTATE_FOREGROUND, PLAYSTATE_LOADED, &acb->TaskId());
      }
      m_renderManager.ShowVideo(true);
      if (!m_mediaAPIs->Play())
        CLog::LogF(LOGERROR, "Failed to play");
      m_loaded = true;
      m_pendingStart = true;
      Create();
      m_audioThread = std::thread([this] { ProcessAudio(); });
      break;
    }
    case PF_EVENT_TYPE_STR_STATE_UPDATE__UNLOADCOMPLETED:
      if (acb)
        AcbAPI_setState(acb->Id(), APPSTATE_FOREGROUND, PLAYSTATE_UNLOADED, &acb->TaskId());
      StopThread(true);
      if (m_audioThread.joinable())
        m_audioThread.join();
      m_loaded = false;
      m_pipeline = nullptr;
      RequestAudioDevice(false);
      break;
    case PF_EVENT_TYPE_STR_STATE_UPDATE__SEEKDONE:
    {
      const std::lock_guard lock(m_timingMutex);
      if (m_timing.seek == SeekState::PENDING)
        m_timing.seek = SeekState::DONE;
      break;
    }
    case PF_EVENT_TYPE_STR_STATE_UPDATE__PAUSED:
      FinishSeekOnStateUpdate();
      if (acb)
        AcbAPI_setState(acb->Id(), APPSTATE_FOREGROUND, PLAYSTATE_PAUSED, &acb->TaskId());
      RequestAudioDevice(false);
      break;
    case PF_EVENT_TYPE_STR_STATE_UPDATE__PLAYING:
    {
      FinishSeekOnStateUpdate();
      SendStartedMessages();
      if (acb)
        AcbAPI_setState(acb->Id(), APPSTATE_FOREGROUND, PLAYSTATE_PLAYING, &acb->TaskId());
      break;
    }
    case PF_EVENT_TYPE_STR_BUFFERFULL:
    {
      SStateMsg msg{.syncState = IDVDStreamPlayer::SYNC_INSYNC, .player = VideoPlayer_AUDIO};
      m_messageQueueParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
      msg.player = VideoPlayer_VIDEO;
      m_messageQueueParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
      break;
    }
    case PF_EVENT_TYPE_DROPPED_FRAME:
      m_droppedFrames += static_cast<unsigned long>(numValue);
      break;
    case PF_EVENT_TYPE_INT_ERROR:
      CLog::LogF(LOGERROR, "Pipeline INT_ERROR numValue: {}, strValue: {}", numValue, logStr);
      break;
    case PF_EVENT_TYPE_STR_ERROR:
      CLog::LogF(LOGERROR, "Pipeline STR_ERROR numValue: {}, strValue: {}", numValue, logStr);
      break;
    default:
      break;
  }

  m_eventCondition.notify_all();
}

void CMediaPipelineWebOS::PlayerCallback(const int32_t type,
                                         const int64_t numValue,
                                         const char* strValue,
                                         void* data)
{
  static_cast<CMediaPipelineWebOS*>(data)->PlayerCallback(type, numValue, strValue);
}
