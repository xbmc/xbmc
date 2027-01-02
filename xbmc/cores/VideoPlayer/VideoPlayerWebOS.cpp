/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerWebOS.h"

#include "MediaPipelineWebOS.h"
#include "ServiceBroker.h"
#include "VideoPlayerAudioWebOS.h"
#include "VideoPlayerVideoWebOS.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>

CVideoPlayerWebOS::CVideoPlayerWebOS(IPlayerCallback& callback) : CVideoPlayer(callback)
{
}

CVideoPlayerWebOS::~CVideoPlayerWebOS()
{
  CloseFile();
}

void CVideoPlayerWebOS::Prepare()
{
  if (m_mediaPipelineWebOS)
    m_mediaPipelineWebOS->PrepareForNewFile();

  CVideoPlayer::Prepare();
}

void CVideoPlayerWebOS::HandleMessages()
{
  CVideoPlayer::HandleMessages();
  if (m_mediaPipelineWebOS)
    m_mediaPipelineWebOS->SetFeedingPaused(false);
}

void CVideoPlayerWebOS::OnStreamChange()
{
  if (m_mediaPipelineWebOS)
    m_mediaPipelineWebOS->SetFeedingPaused(true);
}

void CVideoPlayerWebOS::CloseStreamPlayers(const bool waitForBuffers)
{
  CVideoPlayer::CloseStreamPlayers(waitForBuffers);
  if (m_mediaPipelineWebOS)
    m_mediaPipelineWebOS->Close(waitForBuffers);
}

void CVideoPlayerWebOS::FlushStreamPlayers(const bool sync, std::optional<double> seekPts)
{
  if (!m_mediaPipelineWebOS)
  {
    CVideoPlayer::FlushStreamPlayers(sync, seekPts);
    return;
  }

  if (!seekPts)
  {
    m_mediaPipelineWebOS->Flush(sync);
    return;
  }

  // Packets fed to Starfish have m_offset_pts removed; seek positions are on the demuxer timeline.
  seekPts = *seekPts - m_offset_pts;
  if (m_pDemuxer)
  {
    if (const auto position = m_pDemuxer->GetSeekPosition())
    {
      const double landedPts = *position - m_offset_pts;
      const double target = std::max(*seekPts, landedPts);
      CLog::LogF(LOGDEBUG, "Requested: {:.3f} ms, landed: {:.3f} ms, native target: {:.3f} ms",
                 *seekPts / (DVD_TIME_BASE / 1000.0), landedPts / (DVD_TIME_BASE / 1000.0),
                 target / (DVD_TIME_BASE / 1000.0));
      seekPts = target;
    }
  }
  m_mediaPipelineWebOS->Seek(std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::duration<double, std::ratio<1, DVD_TIME_BASE>>(*seekPts)));
}

bool CVideoPlayerWebOS::SeekDemuxer(const double time, const bool backwards, double* startpts)
{
  // Starfish needs a preceding keyframe to decode up to the requested position.
  return CVideoPlayer::SeekDemuxer(time, m_mediaPipelineWebOS || backwards, startpts);
}

void CVideoPlayerWebOS::CreatePlayers()
{
  const auto canStarfish =
      std::ranges::any_of(m_SelectionStreams.Get(StreamType::VIDEO),
                          [](const auto& stream)
                          {
                            CDVDStreamInfo hint;
                            hint.codec = stream.codecId;
                            hint.profile = stream.profile;
                            if (hint.codec == AV_CODEC_ID_NONE)
                            {
                              const AVCodec* codec =
                                  avcodec_find_decoder_by_name(stream.codec.data());
                              if (!codec)
                                return false;
                              hint.codec = codec->id;
                            }

                            return CMediaPipelineWebOS::Supports(hint);
                          });

  if (canStarfish && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                         CSettings::SETTING_VIDEOPLAYER_USESTARFISHDECODER))
  {
    const bool hasAudio = m_SelectionStreams.CountType(StreamType::AUDIO);
    const bool subtitlesEnabled = m_VideoPlayerVideo->IsSubtitleEnabled();
    const double subtitleDelay = m_VideoPlayerVideo->GetSubtitleDelay();

    if (!m_mediaPipelineWebOS)
    {
      m_mediaPipelineWebOS = std::make_unique<CMediaPipelineWebOS>(
          *m_processInfo, m_renderManager, m_clock, m_messenger, m_overlayContainer, hasAudio);
      m_VideoPlayerVideo =
          std::make_unique<CVideoPlayerVideoWebOS>(*m_mediaPipelineWebOS, *m_processInfo);
      m_VideoPlayerAudio =
          std::make_unique<CVideoPlayerAudioWebOS>(*m_mediaPipelineWebOS, *m_processInfo);
      m_VideoPlayerVideo->EnableSubtitle(subtitlesEnabled);
      m_VideoPlayerVideo->SetSubtitleDelay(subtitleDelay);
    }
    m_processInfo->SetVideoReadable(false);
  }
  else if (m_mediaPipelineWebOS || (!m_VideoPlayerVideo && !m_VideoPlayerAudio))
  {
    m_mediaPipelineWebOS = nullptr;
    m_VideoPlayerVideo = std::make_unique<CVideoPlayerVideo>(
        &m_clock, &m_overlayContainer, m_messenger, m_renderManager, *m_processInfo,
        m_messageQueueTimeSize);
    m_VideoPlayerAudio = std::make_unique<CVideoPlayerAudio>(&m_clock, m_messenger, *m_processInfo,
                                                             m_messageQueueTimeSize);
  }

  if (m_players_created)
    return;

  m_VideoPlayerSubtitle =
      std::make_unique<CVideoPlayerSubtitle>(&m_overlayContainer, *m_processInfo);
  m_VideoPlayerTeletext = std::make_unique<CDVDTeletextData>(*m_processInfo);
  m_VideoPlayerRadioRDS = std::make_unique<CDVDRadioRDSData>(*m_processInfo);
  m_VideoPlayerAudioID3 = std::make_unique<CVideoPlayerAudioID3>(*m_processInfo);
  m_players_created = true;
}

void CVideoPlayerWebOS::GetVideoResolution(unsigned int& width, unsigned int& height)
{
  if (m_mediaPipelineWebOS)
  {
    m_mediaPipelineWebOS->GetVideoResolution(width, height);
  }
  else
    CVideoPlayer::GetVideoResolution(width, height);
}

void CVideoPlayerWebOS::UpdateContent()
{
  CVideoPlayer::UpdateContent();
  CreatePlayers();
}

bool CVideoPlayerWebOS::CanTempo()
{
  return m_mediaPipelineWebOS || CVideoPlayer::CanTempo();
}
