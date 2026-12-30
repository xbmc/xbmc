/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDStreamInfo.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>

class CDVDDemux;
struct DemuxPacket;
class CDVDInputStream;
class CDVDVideoCodec;
class CFileItem;
class CProcessInfo;
struct VideoPicture;

//! \brief An open demux-and-decode session on a file's first video stream.
struct VideoDecodeSession
{
  std::shared_ptr<CDVDInputStream> inputStream;
  std::unique_ptr<CDVDDemux> demuxer;
  int videoStream{-1};
  int64_t demuxerId{-1};
  std::unique_ptr<CProcessInfo> processInfo;
  CDVDStreamInfo hint;
  std::unique_ptr<CDVDVideoCodec> codec;
};

//! \brief Open \p fileItem for decoding: input stream, demuxer with every stream but the first
//! real video one disabled, and a codec for it opened with \p codecOptions.
//! \param fileFlags added to the flags (XFILE::READ_*) a plain file is opened with; another
//! stream, as a Blu-ray's, is opened without them
std::optional<VideoDecodeSession> OpenVideoDecodeSession(const CFileItem& fileItem,
                                                         int codecOptions,
                                                         const std::string& redactPath,
                                                         unsigned int fileFlags = 0);

//! \brief Seek to a position in milliseconds and hand \p take the video stream's packets from the
//! first keyframe there, until it returns false or the packets read reach a limit.
//! \return false if the seek failed
bool SeekAndReadVideoPackets(CDVDDemux& demuxer,
                             int videoStream,
                             int64_t seekToMs,
                             const std::string& redactPath,
                             int& packetsTried,
                             const std::function<bool(const DemuxPacket&)>& take);

//! \brief Seek to a position in milliseconds and decode the first usable picture there.
bool SeekAndDecodePictureAt(CDVDDemux& demuxer,
                            CDVDVideoCodec& codec,
                            int videoStream,
                            int64_t seekToMs,
                            const std::string& redactPath,
                            VideoPicture& picture,
                            int& packetsTried);

//! Opens a codec for a video stream with the CODEC_* options given, or gives nullptr.
using VideoCodecOpener = std::function<std::unique_ptr<CDVDVideoCodec>(int codecOptions)>;

//! \brief Seek to a position in milliseconds and decode the first keyframe there, alone.
//!
//! The codec is opened with CODEC_KEYFRAMES_ONLY. It holds the keyframe back for the pictures it
//! would be reordered with, which it now skips, so it is drained once it has the keyframe. A demuxer
//! that doesn't report keyframes is read until a picture comes out. When that gives no picture, as
//! the decoder skipped the packet as not a keyframe of its own (H.264 without an IDR picture or a
//! recovery point) or doesn't show the keyframe (AV1), a codec opened without CODEC_KEYFRAMES_ONLY
//! decodes the first usable picture there, as SeekAndDecodePictureAt() does.
//! \param[out] codec the codec that decoded the picture, which must outlive it
bool SeekAndDecodeKeyframeAt(CDVDDemux& demuxer,
                             const VideoCodecOpener& openCodec,
                             int videoStream,
                             int64_t seekToMs,
                             const std::string& redactPath,
                             std::unique_ptr<CDVDVideoCodec>& codec,
                             VideoPicture& picture,
                             int& packetsTried);
