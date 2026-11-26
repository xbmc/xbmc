/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <span>

extern "C"
{
#include <libavcodec/codec_id.h>
}

struct DemuxPacket;

namespace KODI::VIDEO
{
//! Whether KeyframeHasHdr10Plus() reads a codec's packets: HEVC's and VP9's.
bool CanReadKeyframeHdr10Plus(AVCodecID codec);

/*!
 * \brief Reads from a video stream's keyframe whether the picture Kodi's FFmpeg decoder outputs
 * from it has HDR10+ metadata, without decoding it.
 *
 * The decoder keeps the first keyframe it outputs (CDVDVideoCodecFFmpeg::GetPicture()), and is fed
 * the packets after a seek from a keyframe on, so its picture is that of the first packet.
 *
 * \param extraData the stream's extradata, from which the decoder learns how HEVC's NAL units are
 * framed, and which may hold SEI too
 * \param keyframe the first packet the decoder is fed after the seek
 * \return whether the picture has HDR10+ metadata, or nothing when the packet can't tell: a codec
 * that isn't read, a packet of a picture that isn't a keyframe, or metadata FFmpeg fails to read
 */
std::optional<bool> KeyframeHasHdr10Plus(AVCodecID codec,
                                         std::span<const uint8_t> extraData,
                                         const DemuxPacket& keyframe);
} // namespace KODI::VIDEO
