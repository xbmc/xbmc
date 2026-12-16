/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "EAC3Dec3Box.h"

#include <algorithm>
#include <cstring>

extern "C"
{
#include <libavformat/avformat.h>
}

// The dec3 box an mp4 muxer writes for an E-AC-3 packet. The system decoder
// only renders Atmos (JOC) when the format description carries it.
std::vector<uint8_t> BuildEAC3Dec3Box(const uint8_t* data, unsigned int size, int sampleRate)
{
  std::vector<uint8_t> box;

  AVFormatContext* context = nullptr;
  if (avformat_alloc_output_context2(&context, nullptr, "mp4", nullptr) < 0)
    return box;
  if (avio_open_dyn_buf(&context->pb) < 0)
  {
    avformat_free_context(context);
    return box;
  }

  bool written = false;
  AVStream* stream = avformat_new_stream(context, nullptr);
  AVPacket* packet = av_packet_alloc();
  if (stream && packet && av_new_packet(packet, size) >= 0)
  {
    memcpy(packet->data, data, size);
    packet->pts = 0;
    packet->dts = 0;
    packet->duration = 1536;

    stream->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    stream->codecpar->codec_id = AV_CODEC_ID_EAC3;
    stream->codecpar->sample_rate = sampleRate;
    stream->codecpar->frame_size = 1536;
    av_channel_layout_default(&stream->codecpar->ch_layout, 6);
    stream->time_base = {1, sampleRate};

    written = avformat_write_header(context, nullptr) >= 0 &&
              av_write_frame(context, packet) >= 0 && av_write_trailer(context) >= 0;
  }
  av_packet_free(&packet);

  uint8_t* buffer = nullptr;
  const int length = avio_close_dyn_buf(context->pb, &buffer);
  context->pb = nullptr;
  avformat_free_context(context);

  if (written && buffer && length > 8)
  {
    // the sample entry sits in the moov box, which the muxer writes last
    static const uint8_t tag[] = {'d', 'e', 'c', '3'};
    const uint8_t* end = buffer + length;
    const uint8_t* begin = buffer + 4;
    const uint8_t* found = std::find_end(begin, end, tag, tag + 4);
    if (found != end)
    {
      const uint8_t* start = found - 4;
      const uint32_t boxSize = (start[0] << 24) | (start[1] << 16) | (start[2] << 8) | start[3];
      if (boxSize >= 8 && start + boxSize <= end)
        box.assign(start, start + boxSize);
    }
  }
  av_free(buffer);

  return box;
}

/***************************************************************************************/
/***************************************************************************************/
