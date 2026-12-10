/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoHdrBitstream.h"

#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "utils/BitStream/HevcSei.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <ranges>
#include <vector>

extern "C"
{
#include <libavcodec/packet.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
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
  // The position of the first start code from pos that ends before last
  const auto findStartCode{
      [data](size_t pos, size_t last)
      {
        constexpr std::array<uint8_t, 3> START_CODE{0, 0, 1};
        const uint8_t* const end{data.data() + last};
        return static_cast<size_t>(
            std::search(data.data() + pos, end, START_CODE.begin(), START_CODE.end()) -
            data.data());
      }};

  nals.clear();
  size_t pos{0};
  while (data.size() - pos >= 4)
  {
    std::span<const uint8_t> nal;
    if (lengthSize > 0)
    {
      if (data.size() - pos <= static_cast<size_t>(lengthSize))
        return false;
      size_t size{0};
      for (int i = 0; i < lengthSize; ++i)
        size = (size << 8) | data[pos++];
      if (size == 0 || size > data.size() - pos)
        return false;
      nal = data.subspan(pos, size);
      pos += size;
    }
    else
    {
      // A start code with at least a byte after it, and the unit up to the next one
      const size_t start{findStartCode(pos, data.size() - 1)};
      if (start == data.size() - 1)
        return !nals.empty();
      const size_t end{findStartCode(start + 3, data.size())};
      nal = data.subspan(start + 3, end - start - 3);
      pos = end;
    }

    // FFmpeg skips a unit of zeros, of a single byte, or with a header it rejects
    if (nal.size() < 2 || std::ranges::all_of(nal, [](uint8_t byte) { return byte == 0; }))
      continue;
    const bool forbiddenZero{(nal[0] & 0x80) != 0};
    const auto layer{static_cast<uint8_t>(((nal[0] & 0x01) << 5) | (nal[1] >> 3))};
    const int temporalIdPlus1{nal[1] & 0x07};
    if (forbiddenZero || layer == 63 || temporalIdPlus1 == 0)
      continue;
    nals.push_back({nal, static_cast<uint8_t>((nal[0] >> 1) & 0x3F)});
  }
  return true;
}

std::span<const uint8_t> WithoutTrailingZeros(std::span<const uint8_t> data)
{
  while (!data.empty() && data.back() == 0)
    data = data.first(data.size() - 1);
  return data;
}

/*!
 * \brief Tells whether FFmpeg's decoders take an ITU-T T.35 message for HDR10+ metadata
 * (libavcodec/itut35.c): SMPTE ST 2094-40 application 4 from Samsung, of any version, that
 * libavutil parses.
 * \param message the message after its country code
 * \return nothing when it is HDR10+ metadata that libavutil rejects
 */
std::optional<bool> IsHdr10Plus(uint8_t countryCode, std::span<const uint8_t> message)
{
  constexpr uint8_t UNITED_STATES{0xB5};
  // Samsung's provider code, the provider oriented code 1 and the application identifier 4
  constexpr std::array<uint8_t, 5> HDR10PLUS{0x00, 0x3C, 0x00, 0x01, 0x04};
  if (countryCode != UNITED_STATES || message.size() < HDR10PLUS.size() ||
      !std::ranges::equal(message.first(HDR10PLUS.size()), HDR10PLUS))
    return false;

  const std::span<const uint8_t> payload{message.subspan(HDR10PLUS.size())};
  size_t size{0};
  const std::unique_ptr<AVDynamicHDRPlus, decltype(&av_free)> metadata{
      av_dynamic_hdr_plus_alloc(&size), &av_free};
  if (!metadata || av_dynamic_hdr_plus_from_t35(metadata.get(), payload.data(), payload.size()) < 0)
    return {};
  return true;
}

/*!
 * \brief Reads an HEVC prefix SEI unit for HDR10+ metadata, as FFmpeg's decoder takes it.
 *
 * FFmpeg reads the messages of a unit in turn, and stops at the first it fails to read. Rather
 * than follow how it reads each kind, the metadata is believed only as the unit's first message,
 * which it always reaches; elsewhere in the unit, the decoder is left to tell.
 *
 * \return false where the unit doesn't tell
 */
bool ReadHevcSei(std::span<const uint8_t> nal, bool& hdr10Plus)
{
  nal = WithoutTrailingZeros(nal);
  std::vector<uint8_t> buffer;
  const std::vector<CHevcSei> messages{
      CHevcSei::ParseSeiRbspUnclearedEmulation(nal.data(), nal.size(), buffer)};
  for (size_t i = 0; i < messages.size(); ++i)
  {
    // User data registered by ITU-T T.35. CHevcSei keeps 8 bits of the payload type, so check its
    // one byte too.
    const CHevcSei& message{messages[i]};
    if (message.m_payloadType != 4 || buffer[message.m_msgOffset] != 4 ||
        message.m_payloadSize == 0)
      continue;

    const std::span<const uint8_t> payload{buffer.data() + message.m_payloadOffset,
                                           message.m_payloadSize};
    const std::optional<bool> isHdr10Plus{IsHdr10Plus(payload[0], payload.subspan(1))};
    if (isHdr10Plus == false)
      continue;
    if (!isHdr10Plus || i > 0)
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
