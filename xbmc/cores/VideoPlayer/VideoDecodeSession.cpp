/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoDecodeSession.h"

#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "DVDDemuxers/DVDDemux.h"
#include "DVDDemuxers/DVDDemuxUtils.h"
#include "DVDDemuxers/DVDFactoryDemuxer.h"
#include "DVDInputStreams/DVDFactoryInputStream.h"
#include "DVDInputStreams/DVDInputStream.h"
#include "FileItem.h"
#include "Process/ProcessInfo.h"
#include "utils/log.h"

#include <vector>

std::optional<VideoDecodeSession> OpenVideoDecodeSession(const CFileItem& fileItem,
                                                         int codecOptions,
                                                         const std::string& redactPath,
                                                         unsigned int fileFlags /* = 0 */)
{
  CFileItem item(fileItem);
  item.SetMimeTypeForInternetFile();

  VideoDecodeSession session;
  session.inputStream = CDVDFactoryInputStream::CreateInputStream(nullptr, item, false, fileFlags);
  if (!session.inputStream || !session.inputStream->Open())
  {
    CLog::Log(LOGERROR, "VideoDecodeSession: error opening input stream for {}", redactPath);
    return std::nullopt;
  }

  session.demuxer.reset(CDVDFactoryDemuxer::CreateDemuxer(session.inputStream, true));
  if (!session.demuxer)
  {
    CLog::Log(LOGERROR, "VideoDecodeSession: error creating demuxer for {}", redactPath);
    return std::nullopt;
  }

  for (CDemuxStream* stream : session.demuxer->GetStreams())
  {
    if (!stream)
      continue;

    // The first video stream, which is the base layer in Dolby Vision dual-track files.
    if (stream->type == StreamType::VIDEO && !(stream->flags & AV_DISPOSITION_ATTACHED_PIC) &&
        session.videoStream == -1)
    {
      session.videoStream = stream->uniqueId;
      session.demuxerId = stream->demuxerId;
    }
    else
      session.demuxer->EnableStream(stream->demuxerId, stream->uniqueId, false);
  }

  if (session.videoStream == -1)
    return std::nullopt;

  session.processInfo.reset(CProcessInfo::CreateInstance());
  std::vector<AVPixelFormat> pixFmts{AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV420P10,
                                     AV_PIX_FMT_YUV422P, AV_PIX_FMT_YUV422P10,
                                     AV_PIX_FMT_YUV444P, AV_PIX_FMT_YUV444P10};
  session.processInfo->SetPixFormats(pixFmts);

  session.hint.Assign(*session.demuxer->GetStream(session.demuxerId, session.videoStream), true);
  session.hint.codecOptions = codecOptions;

  session.codec = CDVDFactoryCodec::CreateVideoCodec(session.hint, *session.processInfo);
  if (!session.codec)
  {
    CLog::Log(LOGERROR, "VideoDecodeSession: error creating video codec for {}", redactPath);
    return std::nullopt;
  }

  return session;
}

bool SeekAndReadVideoPackets(CDVDDemux& demuxer,
                             int videoStream,
                             int64_t seekToMs,
                             const std::string& redactPath,
                             int& packetsTried,
                             const std::function<bool(const DemuxPacket&)>& take)
{
  CLog::LogF(LOGDEBUG, "seeking to pos {}ms (total: {}ms) in {}", seekToMs,
             demuxer.GetStreamLength(), redactPath);

  if (!demuxer.SeekTime(static_cast<double>(seekToMs), true))
    return false;

  // The packets of the other streams are dropped, so only the video packets count against the
  // budget: lossless audio alone brings dozens per video frame. The amount read is limited too.
  constexpr int MAX_VIDEO_PACKETS = 640;
  constexpr int64_t MAX_READ_BYTES = 64 * 1024 * 1024;

  int videoPacketsLeft = MAX_VIDEO_PACKETS;
  int64_t bytesLeft = MAX_READ_BYTES;
  bool keyFrameSeen = !demuxer.ReportsKeyFrames();
  while (videoPacketsLeft > 0 && bytesLeft > 0)
  {
    DemuxPacket* pPacket = demuxer.Read();
    packetsTried++;

    if (!pPacket)
      break;

    bytesLeft -= pPacket->iSize;

    if (pPacket->iStreamId != videoStream)
    {
      // A read that returned nothing counts like a video packet, so that a stalled source ends too
      if (pPacket->iSize == 0)
        --videoPacketsLeft;

      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      continue;
    }

    --videoPacketsLeft;

    // A seek can land between keyframes, nothing before the first one can be decoded
    keyFrameSeen = keyFrameSeen || pPacket->m_keyFrame;
    if (!keyFrameSeen)
    {
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      continue;
    }

    const bool more = take(*pPacket);
    CDVDDemuxUtils::FreeDemuxPacket(pPacket);
    if (!more)
      break;
  }

  return true;
}

bool SeekAndDecodePictureAt(CDVDDemux& demuxer,
                            CDVDVideoCodec& codec,
                            int videoStream,
                            int64_t seekToMs,
                            const std::string& redactPath,
                            VideoPicture& picture,
                            int& packetsTried)
{
  CDVDVideoCodec::VCReturn iDecoderState = CDVDVideoCodec::VC_NONE;
  const auto decode = [&](const DemuxPacket& packet)
  {
    codec.AddData(packet);

    // A filter holding a frame back answers VC_NONE, so the codec is not asked for ever.
    iDecoderState = CDVDVideoCodec::VC_NONE;
    for (int asks = 50; asks > 0 && iDecoderState == CDVDVideoCodec::VC_NONE; --asks)
      iDecoderState = codec.GetPicture(&picture);

    return iDecoderState != CDVDVideoCodec::VC_PICTURE || (picture.iFlags & DVP_FLAG_DROPPED);
  };

  return SeekAndReadVideoPackets(demuxer, videoStream, seekToMs, redactPath, packetsTried,
                                 decode) &&
         iDecoderState == CDVDVideoCodec::VC_PICTURE && !(picture.iFlags & DVP_FLAG_DROPPED);
}

//! Decodes the keyframe alone with a codec opened with CODEC_KEYFRAMES_ONLY: nothing after it is
//! read, and the codec is drained for it.
static bool DecodeKeyframe(CDVDDemux& demuxer,
                           CDVDVideoCodec& codec,
                           int videoStream,
                           int64_t seekToMs,
                           const std::string& redactPath,
                           VideoPicture& picture,
                           int& packetsTried)
{
  const bool reportsKeyFrames = demuxer.ReportsKeyFrames();
  CDVDVideoCodec::VCReturn iDecoderState = CDVDVideoCodec::VC_NONE;
  const auto havePicture = [&]
  { return iDecoderState == CDVDVideoCodec::VC_PICTURE && !(picture.iFlags & DVP_FLAG_DROPPED); };
  const auto decode = [&](const DemuxPacket& packet)
  {
    codec.AddData(packet);

    // A filter holding a frame back answers VC_NONE, so the codec is not asked for ever.
    iDecoderState = CDVDVideoCodec::VC_NONE;
    for (int asks = 50; asks > 0 && iDecoderState == CDVDVideoCodec::VC_NONE; --asks)
      iDecoderState = codec.GetPicture(&picture);

    // Nothing after the keyframe is decoded
    return !havePicture() && !(reportsKeyFrames && packet.m_keyFrame);
  };

  if (!SeekAndReadVideoPackets(demuxer, videoStream, seekToMs, redactPath, packetsTried, decode))
    return false;
  if (havePicture())
    return true;

  codec.SetCodecControl(DVD_CODEC_CTRL_DRAIN);
  for (int asks = 50; asks > 0; --asks)
  {
    iDecoderState = codec.GetPicture(&picture);
    if (havePicture())
      return true;
    if (iDecoderState == CDVDVideoCodec::VC_EOF || iDecoderState == CDVDVideoCodec::VC_ERROR ||
        iDecoderState == CDVDVideoCodec::VC_FATAL)
      break;
  }
  return false;
}

bool SeekAndDecodeKeyframeAt(CDVDDemux& demuxer,
                             const VideoCodecOpener& openCodec,
                             int videoStream,
                             int64_t seekToMs,
                             const std::string& redactPath,
                             std::unique_ptr<CDVDVideoCodec>& codec,
                             VideoPicture& picture,
                             int& packetsTried)
{
  codec = openCodec(CODEC_KEYFRAMES_ONLY);
  if (codec &&
      DecodeKeyframe(demuxer, *codec, videoStream, seekToMs, redactPath, picture, packetsTried))
    return true;

  // The decoder skipped the packet as not a keyframe of its own, or doesn't show the keyframe
  CLog::LogF(LOGDEBUG, "no keyframe of {} decoded, decoding in full", redactPath);
  picture.Reset();
  codec = openCodec(0);
  if (!codec)
  {
    CLog::LogF(LOGERROR, "unable to open a video codec for {}", redactPath);
    return false;
  }
  return SeekAndDecodePictureAt(demuxer, *codec, videoStream, seekToMs, redactPath, picture,
                                packetsTried);
}
