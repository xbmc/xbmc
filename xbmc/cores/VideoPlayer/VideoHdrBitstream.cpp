/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoHdrBitstream.h"

#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "utils/HevcSei.h"
#include "utils/ItuT35.h"
#include "utils/NalUnits.h"

#include <algorithm>
#include <optional>
#include <ranges>
#include <vector>

extern "C"
{
#include <libavcodec/packet.h>
}

namespace
{
// The NAL unit types of HEVC's keyframes (IRAP pictures), and the first that isn't a slice
constexpr uint8_t NAL_IRAP_FIRST{16};
constexpr uint8_t NAL_IRAP_LAST{23};
constexpr uint8_t NAL_VCL_END{32};
constexpr uint8_t NAL_SEI_PREFIX{39};

struct Nal
{
  std::span<const uint8_t> data;
  uint8_t type;
};

/*!
 * \brief Splits an HEVC packet into the NAL units FFmpeg's decoder reads, as
 * ff_h2645_packet_split() does: framed by start codes when lengthSize is 0, else by sizes of that
 * many bytes.
 * \return false where FFmpeg fails to split it
 */
bool SplitHevc(std::span<const uint8_t> data, int lengthSize, std::vector<Nal>& nals)
{
  using namespace KODI::UTILS::BITSTREAM;

  nals.clear();
  CNalUnitReader reader(NalCodec::HEVC, data, static_cast<unsigned int>(lengthSize));
  NalUnit unit;
  while (reader.Next(unit))
  {
    // FFmpeg reads no unit with fewer than 4 bytes left, and fails at a size of 0
    if (data.size() - unit.offset < 4)
      return true;
    if (lengthSize > 0 && unit.data.empty())
      return false;

    // FFmpeg skips a unit of zeros, of a single byte, or with a header it rejects
    if (unit.data.size() < 2 ||
        std::ranges::all_of(unit.data, [](uint8_t byte) { return byte == 0; }))
      continue;
    if (unit.forbiddenBit || unit.layerId == 63 || unit.temporalIdPlus1 == 0)
      continue;
    nals.push_back({unit.data, unit.type});
  }

  // FFmpeg fails where the data can't be framed, unless fewer than 4 bytes are left there
  return !reader.Error() || data.size() - reader.Position() < 4;
}

/*!
 * \brief Reads an HEVC prefix SEI unit for HDR10+ metadata, as FFmpeg's decoder takes it:
 * SMPTE ST 2094-40 application 4 from Samsung, of any version, that libavutil parses.
 *
 * FFmpeg reads the messages of a unit in turn, and stops at the first it fails to read. Rather
 * than follow how it reads each kind, the metadata is believed only as the unit's first message,
 * which it always reaches; elsewhere in the unit, the decoder is left to tell.
 *
 * \return false where the unit doesn't tell
 */
bool ReadHevcSei(std::span<const uint8_t> nal, bool& hdr10Plus)
{
  nal = KODI::UTILS::BITSTREAM::WithoutTrailingZeros(nal);
  std::vector<uint8_t> buffer;
  const std::vector<CHevcSei> messages{
      CHevcSei::ParseSeiRbspUnclearedEmulation(nal.data(), nal.size(), buffer)};
  using namespace KODI::UTILS::BITSTREAM;

  for (size_t i = 0; i < messages.size(); ++i)
  {
    // User data registered by ITU-T T.35
    const CHevcSei& message{messages[i]};
    if (message.m_payloadType != 4)
      continue;

    const T35Message t35{ReadT35({buffer.data() + message.m_payloadOffset, message.m_payloadSize})};
    if (t35.kind != T35Kind::HDR10_PLUS)
      continue;
    // Metadata libavutil rejects is left to the decoder, as is metadata after another message
    if (!Hdr10PlusParses(t35) || i > 0)
      return false;
    hdr10Plus = true;
  }
  return true;
}

/*!
 * \brief Reads an HEVC stream's extradata as ff_hevc_decode_extradata() does: an hvcC record, or
 * NAL units with start codes. The decoder gives its SEI to its first picture too.
 * \param[out] nalLengthSize the size of the sizes of the packets' NAL units, 0 for start codes
 * \return false where FFmpeg fails to read it
 */
bool ReadHevcExtraData(std::span<const uint8_t> extraData, int& nalLengthSize, bool& hdr10Plus)
{
  std::vector<Nal> nals;
  if (extraData.size() >= 23 &&
      (extraData[0] == 1 || (extraData[0] == 0 && (extraData[1] != 0 || extraData[2] > 1))))
  {
    nalLengthSize = (extraData[21] & 0x03) + 1;
    // Arrays of NAL units, each unit with a two byte size
    size_t pos{23};
    const auto read{[&](size_t bytes)
                    {
                      size_t value{0};
                      for (; bytes > 0; --bytes)
                        value = (value << 8) | (pos < extraData.size() ? extraData[pos++] : 0);
                      return value;
                    }};
    for (size_t arrays = extraData[22]; arrays > 0; --arrays)
    {
      read(1);
      for (size_t count = read(2); count > 0; --count)
      {
        if (extraData.size() - pos < 2)
          return false;
        const size_t size{(size_t{extraData[pos]} << 8 | extraData[pos + 1]) + 2};
        if (extraData.size() - pos < size)
          return false;
        std::vector<Nal> units;
        if (SplitHevc(extraData.subspan(pos, size), 2, units))
          nals.insert(nals.end(), units.begin(), units.end());
        pos += size;
      }
    }
  }
  else
  {
    nalLengthSize = 0;
    if (!SplitHevc(extraData, 0, nals))
      nals.clear();
  }

  return std::ranges::all_of(
      nals, [&hdr10Plus](const Nal& nal)
      { return nal.type != NAL_SEI_PREFIX || ReadHevcSei(nal.data, hdr10Plus); });
}

std::optional<bool> HevcKeyframeHasHdr10Plus(std::span<const uint8_t> extraData,
                                             std::span<const uint8_t> data,
                                             const AVPacketSideData* sideData,
                                             int sideDataCount,
                                             bool hdr10Plus)
{
  int nalLengthSize{0};
  if (!ReadHevcExtraData(extraData, nalLengthSize, hdr10Plus))
    return {};

  // The demuxer may give new extradata with the packet
  const AVPacketSideData* newExtraData{
      av_packet_side_data_get(sideData, sideDataCount, AV_PKT_DATA_NEW_EXTRADATA)};
  if (newExtraData && newExtraData->size > 0 &&
      !ReadHevcExtraData({newExtraData->data, newExtraData->size}, nalLengthSize, hdr10Plus))
    return {};

  std::vector<Nal> nals;
  if (!SplitHevc(data, nalLengthSize, nals))
    return {};

  // The decoder's picture is a keyframe; the packet of another picture can't tell of it
  const auto slice{
      std::ranges::find_if(nals, [](const Nal& nal) { return nal.type < NAL_VCL_END; })};
  if (slice == nals.end() || slice->type < NAL_IRAP_FIRST || slice->type > NAL_IRAP_LAST)
    return {};

  // The decoder gives the picture the metadata it has read when it starts it, at its first slice
  for (const Nal& nal : std::ranges::subrange(nals.begin(), slice))
  {
    if (nal.type == NAL_SEI_PREFIX && !ReadHevcSei(nal.data, hdr10Plus))
      return {};
  }
  return hdr10Plus;
}
} // namespace

namespace KODI::VIDEO
{
bool CanReadKeyframeHdr10Plus(AVCodecID codec)
{
  return codec == AV_CODEC_ID_HEVC || codec == AV_CODEC_ID_VP9;
}

std::optional<bool> KeyframeHasHdr10Plus(AVCodecID codec,
                                         std::span<const uint8_t> extraData,
                                         const DemuxPacket& keyframe)
{
  if (!CanReadKeyframeHdr10Plus(codec) || !keyframe.pData || keyframe.iSize <= 0)
    return {};

  // HDR10+ metadata a demuxer gives with a packet goes to the packet's picture
  const auto* sideData{static_cast<const AVPacketSideData*>(keyframe.pSideData)};
  const int sideDataCount{keyframe.iSideDataElems};
  const bool hdr10Plus{
      av_packet_side_data_get(sideData, sideDataCount, AV_PKT_DATA_DYNAMIC_HDR10_PLUS) != nullptr};

  if (codec == AV_CODEC_ID_HEVC)
    return HevcKeyframeHasHdr10Plus(extraData,
                                    {keyframe.pData, static_cast<size_t>(keyframe.iSize)}, sideData,
                                    sideDataCount, hdr10Plus);

  // VP9's metadata comes from the demuxer only (a WebM BlockAdditional), with a keyframe it tells
  if (!keyframe.m_keyFrame)
    return {};
  return hdr10Plus;
}
} // namespace KODI::VIDEO
