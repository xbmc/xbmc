/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerWasm.h"

#include "DVDDemuxers/DVDDemux.h"
#include "DVDMessage.h"
#include "MediaBackendWasm.h"
#include "MediaPipelineWasm.h"
#include "VideoPlayerAudioWasm.h"
#include "VideoPlayerVideoWasm.h"

#include <algorithm>

CVideoPlayerWasm::CVideoPlayerWasm(IPlayerCallback& callback) : CVideoPlayer(callback)
{
}

CVideoPlayerWasm::~CVideoPlayerWasm() = default;

bool CVideoPlayerWasm::CanUseMediaPipeline(IMediaBackendWasm& backend)
{
  // Probe with the hint that CVideoPlayer::OpenStream() opens the stream with.
  const auto demuxStream = [this](const SelectionStream& stream)
  { return m_pDemuxer ? m_pDemuxer->GetStream(stream.demuxerId, stream.id) : nullptr; };
  const auto supportsVideo = [&](const SelectionStream& stream)
  {
    const CDemuxStream* demux = demuxStream(stream);
    return demux && CMediaPipelineWasm::SupportsVideo(backend, CDVDStreamInfo(*demux, true));
  };
  const auto supportsAudio = [&](const SelectionStream& stream)
  {
    const CDemuxStream* demux = demuxStream(stream);
    return demux &&
           backend.GetAudioPath(CDVDStreamInfo(*demux, true)) != IMediaBackendWasm::AudioPath::NONE;
  };

  // VideoPlayer opens the first audio stream the pipeline takes.
  const auto audio = m_SelectionStreams.Get(StreamType::AUDIO);
  return std::ranges::any_of(m_SelectionStreams.Get(StreamType::VIDEO), supportsVideo) &&
         (audio.empty() || std::ranges::any_of(audio, supportsAudio));
}

void CVideoPlayerWasm::CreatePlayers()
{
  // The backend depends on the file and on a setting, so it can change between files.
  std::unique_ptr<IMediaBackendWasm> backend;
  const auto isEncrypted = [this](const SelectionStream& stream)
  {
    const CDemuxStream* demux =
        m_pDemuxer ? m_pDemuxer->GetStream(stream.demuxerId, stream.id) : nullptr;
    return demux && demux->cryptoSession;
  };
  const bool encrypted =
      std::ranges::any_of(m_SelectionStreams.Get(StreamType::VIDEO), isEncrypted) ||
      std::ranges::any_of(m_SelectionStreams.Get(StreamType::AUDIO), isEncrypted);
  for (auto& candidate : IMediaBackendWasm::Create(encrypted))
  {
    if (CanUseMediaPipeline(*candidate))
    {
      backend = std::move(candidate);
      break;
    }
  }
  const bool subtitlesEnabled = m_VideoPlayerVideo && m_VideoPlayerVideo->IsSubtitleEnabled();
  const double subtitleDelay = m_VideoPlayerVideo ? m_VideoPlayerVideo->GetSubtitleDelay() : 0.0;
  bool replaced = false;
  if (backend)
  {
    const bool hasAudio = m_SelectionStreams.CountType(StreamType::AUDIO);
    // The pipeline outlives the file when a playlist moves on with the same backend.
    if (m_mediaPipeline && m_mediaPipeline->Backend().Name() == backend->Name())
      m_mediaPipeline->SetHasAudio(hasAudio);
    else
    {
      m_mediaPipeline = std::make_unique<CMediaPipelineWasm>(
          std::move(backend), *m_processInfo, m_renderManager, m_clock, m_messenger,
          m_overlayContainer, hasAudio,
          [this] { return m_pDemuxer ? m_pDemuxer->GetStreamLength() : 0; },
          [this] { return m_CurrentVideo.startpts; },
          [this]
          {
            CDVDMsgPlayerSeek::CMode mode;
            mode.time = static_cast<int>(GetUpdatedTime());
            mode.backward = true;
            mode.accurate = true;
            mode.trickplay = true;
            mode.sync = true;
            // Ahead of a queued PLAYER_OPENFILE, or it would seek in the next file. A seek that
            // the user has queued replaces it.
            const auto seek = std::make_shared<CDVDMsgPlayerSeek>(mode);
            m_resyncSeek = seek;
            m_messenger.Put(seek, 2);
          });
      m_VideoPlayerVideo =
          std::make_unique<CVideoPlayerVideoWasm>(*m_mediaPipeline, *m_processInfo);
      m_VideoPlayerAudio =
          std::make_unique<CVideoPlayerAudioWasm>(*m_mediaPipeline, *m_processInfo);
      replaced = true;
    }
  }
  else if (m_mediaPipeline || (!m_VideoPlayerVideo && !m_VideoPlayerAudio))
  {
    m_mediaPipeline = nullptr;
    m_VideoPlayerVideo = std::make_unique<CVideoPlayerVideo>(
        &m_clock, &m_overlayContainer, m_messenger, m_renderManager, *m_processInfo,
        m_messageQueueTimeSize);
    m_VideoPlayerAudio = std::make_unique<CVideoPlayerAudio>(&m_clock, m_messenger, *m_processInfo,
                                                             m_messageQueueTimeSize);
    replaced = true;
  }
  if (replaced)
  {
    m_VideoPlayerVideo->EnableSubtitle(subtitlesEnabled);
    m_VideoPlayerVideo->SetSubtitleDelay(subtitleDelay);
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

void CVideoPlayerWasm::CloseStreamPlayers(const bool waitForBuffers)
{
  CVideoPlayer::CloseStreamPlayers(waitForBuffers);
  if (m_mediaPipeline)
    m_mediaPipeline->SetPosition(0.0);
}

void CVideoPlayerWasm::FlushStreamPlayers(const bool sync, std::optional<double> seekPts)
{
  CVideoPlayer::FlushStreamPlayers(sync, seekPts);
  // VideoPlayer holds the message of a seek until the seek is done, so this is another one.
  if (m_mediaPipeline && m_resyncSeek.expired())
    m_mediaPipeline->ForgetResync();
  if (m_mediaPipeline && seekPts)
    m_mediaPipeline->SetPosition(*seekPts);
}

void CVideoPlayerWasm::OnStreamOpening(const CDVDStreamInfo& hint)
{
  // An input stream add-on only tells that a stream is encrypted when it opens it, after
  // the players were chosen.
  if (!hint.cryptoSession || m_CurrentVideo.id >= 0 || m_CurrentAudio.id >= 0)
    return;
  CreatePlayers();
}

bool CVideoPlayerWasm::CanTempo()
{
  return m_mediaPipeline || CVideoPlayer::CanTempo();
}
