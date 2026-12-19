/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDDemuxUtils.h"

extern "C"
{
#include <libavcodec/codec_par.h>
#include <libavcodec/packet.h>
#include <libavcodec/version.h>
#include <libavutil/intreadwrite.h>
}

#include "cores/VideoPlayer/Interface/DemuxCrypto.h"
#include "utils/MemUtils.h"
#include "utils/log.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>

void CDVDDemuxUtils::FreeDemuxPacket(DemuxPacket* pPacket)
{
  if (pPacket)
  {
    if (pPacket->pData)
      KODI::MEMORY::AlignedFree(pPacket->pData);
    if (pPacket->iSideDataElems)
    {
      AVPacket* avPkt = av_packet_alloc();
      if (!avPkt)
      {
        CLog::Log(LOGERROR, "CDVDDemuxUtils::{} - av_packet_alloc failed: {}", __FUNCTION__,
                  strerror(errno));
      }
      else
      {
        avPkt->side_data = static_cast<AVPacketSideData*>(pPacket->pSideData);
        avPkt->side_data_elems = pPacket->iSideDataElems;

        //! @todo: properly handle avpkt side_data. this works around our improper use of the side_data
        // as we pass pointers to ffmpeg allocated memory for the side_data. we should really be allocating
        // and storing our own AVPacket. This will require some extensive changes.

        // here we make use of ffmpeg to free the side_data, we shouldn't have to allocate an intermediate AVPacket though
        av_packet_free(&avPkt);
      }
    }
    if (pPacket->cryptoInfo)
      delete pPacket->cryptoInfo;
    delete pPacket;
  }
}

DemuxPacket* CDVDDemuxUtils::AllocateDemuxPacket(int iDataSize)
{
  DemuxPacket* pPacket = new DemuxPacket();

  if (iDataSize > 0)
  {
    // need to allocate a few bytes more.
    // From avcodec.h (ffmpeg)
    /**
     * Required number of additionally allocated bytes at the end of the input bitstream for decoding.
     * this is mainly needed because some optimized bitstream readers read
     * 32 or 64 bit at once and could read over the end<br>
     * Note, if the first 23 bits of the additional bytes are not 0 then damaged
     * MPEG bitstreams could cause overread and segfault
     */
    pPacket->pData = static_cast<uint8_t*>(KODI::MEMORY::AlignedMalloc(iDataSize + AV_INPUT_BUFFER_PADDING_SIZE, 16));
    if (!pPacket->pData)
    {
      FreeDemuxPacket(pPacket);
      return NULL;
    }

    // reset the last 8 bytes to 0;
    memset(pPacket->pData + iDataSize, 0, AV_INPUT_BUFFER_PADDING_SIZE);
  }

  return pPacket;
}

DemuxPacket* CDVDDemuxUtils::AllocateDemuxPacket(unsigned int iDataSize, unsigned int encryptedSubsampleCount)
{
  DemuxPacket *ret(AllocateDemuxPacket(iDataSize));
  if (ret && encryptedSubsampleCount > 0)
    ret->cryptoInfo = new DemuxCryptoInfo(encryptedSubsampleCount);
  return ret;
}

void CDVDDemuxUtils::StoreSideData(DemuxPacket *pkt, AVPacket *src)
{
  AVPacket* avPkt = av_packet_alloc();
  if (!avPkt)
  {
    CLog::Log(LOGERROR, "CDVDDemuxUtils::{} - av_packet_alloc failed: {}", __FUNCTION__,
              strerror(errno));
    return;
  }

  // here we make allocate an intermediate AVPacket to allow ffmpeg to allocate the side_data
  // via the copy below. we then reference this allocated memory in the DemuxPacket. this behaviour
  // is bad and will require a larger rework.
  av_packet_copy_props(avPkt, src);
  pkt->pSideData = avPkt->side_data;
  pkt->iSideDataElems = avPkt->side_data_elems;

  //! @todo: properly handle avpkt side_data. this works around our improper use of the side_data
  // as we pass pointers to ffmpeg allocated memory for the side_data. we should really be allocating
  // and storing our own AVPacket. This will require some extensive changes.
  av_buffer_unref(&avPkt->buf);
  av_free(avPkt);
}

std::vector<ChapterFFmpeg> CDVDDemuxUtils::LoadChapters(std::span<AVChapter*> chapters)
{
  using namespace std::chrono_literals;

  std::vector<ChapterFFmpeg> result;

  if (chapters.empty() || chapters.data() == nullptr)
    return result;

  result.reserve(chapters.size());

  std::ranges::transform(
      chapters, std::back_inserter(result),
      [](const AVChapter* chapter)
      {
        ChapterFFmpeg newChapter{};

        std::chrono::duration<double> dsec(chapter->start * av_q2d(chapter->time_base));
        newChapter.m_startPts = std::chrono::duration_cast<std::chrono::milliseconds>(dsec);
        dsec = std::chrono::duration<double>(chapter->end * av_q2d(chapter->time_base));
        newChapter.m_endPts = std::chrono::duration_cast<std::chrono::milliseconds>(dsec);

        const AVDictionaryEntry* titleTag = av_dict_get(chapter->metadata, "title", nullptr, 0);

        if (titleTag)
          newChapter.m_name = titleTag->value;

        return newChapter;
      });

  std::ranges::sort(result, std::less(), &ChapterFFmpeg::m_startPts);

  // Videoplayer expects the first chapter to start at 00:00:00.
  // The timestamp of the first chapter may be a key frame a few ms in, allow a bit of leeway
  // before the creation of a virtual additional chapter.
  ChapterFFmpeg& first = result.front();
  if (first.m_startPts != 0ms)
  {
    if (first.m_startPts < KEYFRAME_OFFSET_LIMIT)
    {
      // A chapter marker (start == end) stays one once snapped.
      if (first.m_endPts == first.m_startPts)
        first.m_endPts = 0ms;
      first.m_startPts = 0ms;
    }
    else
      result.insert(result.begin(), ChapterFFmpeg{0ms, 0ms, ""});
  }

  return result;
}

bool CDVDDemuxUtils::SnapMsQuantisedFrameRate(int& fpsRate, int& fpsScale, double hintFps)
{
  if (fpsRate <= 0 || fpsScale <= 0 || !std::isfinite(hintFps) || hintFps <= 0.0)
    return false;

  // A rate derived from a whole-millisecond frame duration reduces to
  // exactly 1000/N (e.g. 42ms -> 500/21). Anything else is not the
  // whole-millisecond case and is left alone.
  const int64_t num = 1000LL * fpsScale;
  if (num % fpsRate != 0)
    return false;
  const int64_t durationMs = num / fpsRate;

  static constexpr AVRational standardRates[] = {
      {24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {50, 1}, {60000, 1001}, {60, 1}};

  const AVRational* chosen = nullptr;
  // Keep the acceptance ranges for integer and fractional rates disjoint.
  constexpr double maxHintDiff = 0.0002;

  for (const AVRational& rate : standardRates)
  {
    if (std::lround(1000.0 * rate.den / rate.num) != durationMs)
      continue;
    if (static_cast<int64_t>(rate.num) * fpsScale == static_cast<int64_t>(rate.den) * fpsRate)
      return false; // declared rate already is the standard one (PAL 25 = exactly 40ms)

    const double diff = std::fabs(hintFps - av_q2d(rate)) / av_q2d(rate);
    if (diff <= maxHintDiff)
    {
      if (chosen)
        return false;
      chosen = &rate;
    }
  }

  if (!chosen)
    return false;

  fpsRate = chosen->num;
  fpsScale = chosen->den;
  return true;
}

double CDVDDemuxUtils::FrameRateFromStatistics(const std::string& frames,
                                               const std::string& duration)
{
  std::istringstream frameStream{frames};
  std::istringstream durationStream{duration};
  frameStream.imbue(std::locale::classic());
  durationStream.imbue(std::locale::classic());
  int64_t frameCount = 0;
  int64_t hours = 0;
  int minutes = 0;
  double seconds = 0.0;
  char firstSeparator = 0;
  char secondSeparator = 0;
  if (!(frameStream >> frameCount) || !(frameStream >> std::ws).eof() || frameCount <= 0 ||
      !(durationStream >> hours >> firstSeparator >> minutes >> secondSeparator >> seconds) ||
      !(durationStream >> std::ws).eof() || firstSeparator != ':' || secondSeparator != ':' ||
      hours < 0 || minutes < 0 || minutes >= 60 || !std::isfinite(seconds) || seconds < 0.0 ||
      seconds >= 60.0)
    return 0.0;

  const double totalSeconds = hours * 3600.0 + minutes * 60.0 + seconds;
  return totalSeconds > 0.0 ? frameCount / totalSeconds : 0.0;
}

CRectInt CDVDDemuxUtils::GetMatroskaCrop(const AVCodecParameters& codec)
{
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 10, 100)
  const auto* side = av_packet_side_data_get(codec.coded_side_data, codec.nb_coded_side_data,
                                             AV_PKT_DATA_FRAME_CROPPING);
  if (side && side->data && side->size >= 16 && codec.width > 0 && codec.height > 0)
  {
    const uint32_t top = AV_RL32(side->data);
    const uint32_t bottom = AV_RL32(side->data + 4);
    const uint32_t left = AV_RL32(side->data + 8);
    const uint32_t right = AV_RL32(side->data + 12);
    if ((top | bottom | left | right) != 0 &&
        uint64_t{left} + right < static_cast<unsigned int>(codec.width) &&
        uint64_t{top} + bottom < static_cast<unsigned int>(codec.height))
      return {static_cast<int>(left), static_cast<int>(top), codec.width - static_cast<int>(right),
              codec.height - static_cast<int>(bottom)};
  }
#else
  (void)codec;
#endif
  return {};
}
