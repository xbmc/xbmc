/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemux.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoDecodeSession.h"
#include "cores/VideoPlayer/VideoHdrBitstream.h"
#include "test/TestUtils.h"
#include "utils/StreamDetails.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavcodec/packet.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
}

using KODI::VIDEO::KeyframeHasHdr10Plus;

namespace
{
// Units of real streams, from FFmpeg's FATE samples (https://fate-suite.ffmpeg.org) and from
// commercial releases. A slice is cut to its first bytes, as only its NAL unit header is read.

// clang-format off
// FATE's hevc/hdr10_plus_h265_sample.hevc: a prefix SEI with HDR10+ metadata (SMPTE ST 2094-40),
// and its picture's slice
const std::vector<uint8_t> HDR10PLUS_SEI = {
    0x4E, 0x01, 0x04, 0x40, 0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40,
    0x00, 0x0C, 0x80, 0x1A, 0x18, 0x0B, 0x36, 0x05, 0x50, 0x00, 0x7F, 0xA4,
    0x08, 0x00, 0x78, 0x28, 0x2D, 0xF0, 0x50, 0x03, 0xFC, 0xC8, 0x01, 0x19,
    0x90, 0x14, 0xF2, 0x58, 0x19, 0x02, 0xD0, 0x1C, 0xEA, 0xF8, 0x1E, 0x7B,
    0x18, 0x2D, 0xF0, 0x01, 0x40, 0x00, 0x00, 0x24, 0x66, 0x33, 0x53, 0x36,
    0x6A, 0x00, 0x99, 0xAC, 0xDC, 0xCF, 0x9A, 0x40, 0x80,
};
const std::vector<uint8_t> HDR10PLUS_IDR{0x26, 0x01, 0xAF, 0x13};

// FATE's hevc/hdr_vivid_h265_sample.hevc: a prefix SEI with HDR Vivid metadata, ITU-T T.35 too
const std::vector<uint8_t> HDR_VIVID_SEI = {
    0x4E, 0x01, 0x04, 0x2F, 0x26, 0x00, 0x04, 0x00, 0x05, 0x01, 0x00, 0x0B,
    0xE6, 0x5F, 0xFF, 0xFF, 0xEB, 0x4A, 0xB3, 0x33, 0x11, 0x98, 0x00, 0x52,
    0x88, 0x01, 0x1C, 0x00, 0x00, 0xFF, 0xBF, 0xEF, 0xF0, 0x41, 0x59, 0x99,
    0x88, 0xCC, 0x00, 0x29, 0x44, 0x00, 0x8E, 0x00, 0x00, 0x7F, 0xDF, 0xF7,
    0xFA, 0x26, 0x19, 0x80,
};

// FATE's mkv/hdr10tags-both.mkv, HDR10: its hvcC record, with parameter sets and a mastering
// display SEI, and the slices of an IDR picture and a trailing one
const std::vector<uint8_t> HDR10_HVCC = {
    0x01, 0x02, 0x20, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x5D, 0xF0, 0x00, 0xFF, 0xFD, 0xFA, 0xFA, 0x00, 0x00, 0x0F, 0x04, 0xA0,
    0x00, 0x01, 0x00, 0x19, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x02, 0x20,
    0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
    0x5D, 0x95, 0x8A, 0x02, 0x40, 0xA1, 0x00, 0x01, 0x00, 0x2C, 0x42, 0x01,
    0x01, 0x02, 0x20, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x03, 0x00, 0x5D, 0xA0, 0x04, 0x62, 0x01, 0x41, 0x36, 0x59, 0x58,
    0xA9, 0x24, 0x49, 0xAE, 0x6A, 0x12, 0x20, 0x12, 0x08, 0x00, 0x00, 0x1F,
    0x48, 0x00, 0x03, 0xA9, 0x80, 0x40, 0xA2, 0x00, 0x01, 0x00, 0x07, 0x44,
    0x01, 0xC1, 0x72, 0xB6, 0x62, 0x40, 0x27, 0x00, 0x01, 0x00, 0x1E, 0x4E,
    0x01, 0x89, 0x18, 0x21, 0x34, 0x9B, 0xAA, 0x19, 0x96, 0x08, 0xFC, 0x8A,
    0x48, 0x39, 0x07, 0x3D, 0x12, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00,
    0x00, 0x03, 0x00, 0x0A, 0x80,
};
const std::vector<uint8_t> HDR10_IDR{0x28, 0x01, 0xAF, 0xCA};
const std::vector<uint8_t> HDR10_TRAIL{0x02, 0x01, 0xD0, 0x31};

// FATE's mov/dovi-p81.mp4, Dolby Vision profile 8.1: its hvcC record, which gives NAL units four
// byte sizes and holds no parameter sets, and the slice of an IDR picture
const std::vector<uint8_t> HVCC = {
    0x01, 0x02, 0x20, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x78, 0xF0, 0x00, 0xFC, 0xFD, 0xFA, 0xFA, 0x00, 0x00, 0x0F, 0x00,
};
const std::vector<uint8_t> DOVI_IDR{0x28, 0x01, 0xAC, 0x19};

// FATE's mkv/hdr10_plus_vp9_sample.webm: the start of its VP9 frame, and its BlockAdditional, the
// HDR10+ metadata as an ITU-T T.35 message
const std::vector<uint8_t> VP9_FRAME{0x92, 0x49, 0x83, 0x42};
const std::vector<uint8_t> VP9_BLOCK_ADDITIONAL = {
    0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40, 0x00, 0x0C, 0x80, 0x1A,
    0x18, 0x0B, 0x36, 0x05, 0x50, 0x00, 0x7F, 0xA4, 0x08, 0x00, 0x78, 0x28,
    0x2D, 0xF0, 0x50, 0x03, 0xFC, 0xC8, 0x01, 0x19, 0x90, 0x14, 0xF2, 0x58,
    0x19, 0x02, 0xD0, 0x1C, 0xEA, 0xF8, 0x1E, 0x7B, 0x18, 0x2D, 0xF0, 0x01,
    0x40, 0x00, 0x00, 0x24, 0x66, 0x33, 0x53, 0x36, 0x6A, 0x00, 0x99, 0xAC,
    0xDC, 0xCF, 0x9A, 0x00,
};

// An HDR10+ WEB-DL: the SEI of its pictures, and the slices of an IDR picture and a trailing one
const std::vector<uint8_t> WEB_HDR10PLUS_SEI = {
    0x4E, 0x01, 0x04, 0x40, 0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40,
    0x00, 0x0C, 0x81, 0x2F, 0x30, 0xA4, 0x48, 0x6D, 0xBF, 0x80, 0x5C, 0xA4,
    0x08, 0x00, 0x00, 0x28, 0xA1, 0xF0, 0x50, 0x01, 0x68, 0xC8, 0x00, 0x01,
    0x90, 0x02, 0x52, 0x58, 0x07, 0x4A, 0xD0, 0x0C, 0xE6, 0xF8, 0x11, 0x3F,
    0x18, 0xA0, 0x50, 0x00, 0x40, 0x68, 0x10, 0xE4, 0xDB, 0x7F, 0x2F, 0x5C,
    0xA7, 0x52, 0xDC, 0xF9, 0x0E, 0xA3, 0xBA, 0x00, 0x80,
};
const std::vector<uint8_t> WEB_IDR{0x28, 0x01, 0xAC, 0x2B};
const std::vector<uint8_t> WEB_TRAIL{0x02, 0x01, 0xD0, 0x29};

// A WEB-DL with Dolby Vision profile 8.1 and HDR10+: the HDR10+ SEI and the slice of its first
// picture
const std::vector<uint8_t> HYBRID_HDR10PLUS_SEI = {
    0x4E, 0x01, 0x04, 0x40, 0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40,
    0x00, 0x0F, 0xA0, 0x89, 0x40, 0x25, 0x4F, 0x12, 0xA7, 0x80, 0x09, 0x64,
    0x08, 0x00, 0x00, 0x28, 0x4B, 0xEC, 0x50, 0x01, 0x8C, 0xC8, 0x00, 0x01,
    0x90, 0x00, 0x02, 0x58, 0x00, 0x02, 0xD0, 0x00, 0x02, 0xF8, 0x05, 0x77,
    0x18, 0x45, 0x58, 0x00, 0x40, 0x00, 0x00, 0x24, 0x66, 0x33, 0x53, 0x36,
    0x6A, 0x00, 0x99, 0xAC, 0xDC, 0xCF, 0x9A, 0x00, 0x80,
};
const std::vector<uint8_t> HYBRID_IDR{0x26, 0x01, 0xAC, 0x3B};

// A UHD Blu-ray, where a probe seeks: the slice of a CRA picture
const std::vector<uint8_t> MEL_CRA{0x2A, 0x01, 0xAC, 0x01};
// clang-format on

std::vector<uint8_t> WithStartCodes(std::initializer_list<std::vector<uint8_t>> nals)
{
  std::vector<uint8_t> data;
  for (const std::vector<uint8_t>& nal : nals)
  {
    data.insert(data.end(), {0x00, 0x00, 0x00, 0x01});
    data.insert(data.end(), nal.begin(), nal.end());
  }
  return data;
}

std::vector<uint8_t> WithSizes(std::initializer_list<std::vector<uint8_t>> nals)
{
  std::vector<uint8_t> data;
  for (const std::vector<uint8_t>& nal : nals)
  {
    const auto size{static_cast<uint32_t>(nal.size())};
    data.insert(data.end(), {static_cast<uint8_t>(size >> 24), static_cast<uint8_t>(size >> 16),
                             static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size)});
    data.insert(data.end(), nal.begin(), nal.end());
  }
  return data;
}

//! A packet as the demuxer gives it, by default flagged as a keyframe
DemuxPacket Packet(std::vector<uint8_t>& data,
                   AVPacketSideData* sideData = nullptr,
                   bool keyFrame = true)
{
  DemuxPacket packet;
  packet.pData = data.data();
  packet.iSize = static_cast<int>(data.size());
  packet.pSideData = sideData;
  packet.iSideDataElems = sideData ? 1 : 0;
  packet.m_keyFrame = keyFrame;
  return packet;
}

std::optional<bool> HasHdr10Plus(AVCodecID codec,
                                 const std::vector<uint8_t>& extraData,
                                 std::vector<uint8_t> data)
{
  return KeyframeHasHdr10Plus(codec, extraData, Packet(data));
}

//! The HDR10+ metadata FFmpeg's Matroska demuxer gives with a packet from its BlockAdditional
class CHdr10PlusSideData
{
public:
  explicit CHdr10PlusSideData(const std::vector<uint8_t>& blockAdditional)
  {
    size_t size{0};
    m_metadata.reset(av_dynamic_hdr_plus_alloc(&size));
    // The message after its country, provider and provider oriented codes and its application
    EXPECT_EQ(0, av_dynamic_hdr_plus_from_t35(m_metadata.get(), blockAdditional.data() + 6,
                                              blockAdditional.size() - 6));
    m_sideData.data = reinterpret_cast<uint8_t*>(m_metadata.get());
    m_sideData.size = size;
    m_sideData.type = AV_PKT_DATA_DYNAMIC_HDR10_PLUS;
  }

  AVPacketSideData* Get() { return &m_sideData; }

private:
  std::unique_ptr<AVDynamicHDRPlus, decltype(&av_free)> m_metadata{nullptr, &av_free};
  AVPacketSideData m_sideData{};
};

//! A video stream as its demuxer gives it
class CStream : public CDemuxStreamVideo
{
public:
  CStream(AVCodecID codecId, StreamHdrType hdrType, const std::vector<uint8_t>& extra = {})
  {
    codec = codecId;
    hdr_type = hdrType;
    if (!extra.empty())
      extraData = FFmpegExtraData(extra.data(), extra.size());
  }

  //! A Dolby Vision stream, of a profile and a base layer's compatibility
  CStream(AVCodecID codecId, int profile, int compatibility, const std::vector<uint8_t>& extra = {})
    : CStream(codecId, StreamHdrType::HDR_TYPE_DOLBYVISION, extra)
  {
    dovi.dv_profile = static_cast<uint8_t>(profile);
    dovi.dv_bl_signal_compatibility_id = static_cast<uint8_t>(compatibility);
  }
};

//! What a probe stores of a video stream's HDR, and how it learnt it
struct Probed
{
  bool read{false}; //!< whether a picture is read for HDR10+ and the enhancement layer
  bool told{false}; //!< whether the keyframe's packet told, or the keyframe is to be decoded
  int packets{0}; //!< the packets read
  std::string type{};
  std::string alt{};
  std::string detail{};

  bool operator==(const Probed& other) const = default;
};

std::ostream& operator<<(std::ostream& out, const Probed& probed)
{
  return out << "read " << probed.read << ", told " << probed.told << ", " << probed.packets
             << " packets, \"" << probed.type << "\", \"" << probed.alt << "\", \"" << probed.detail
             << "\"";
}

//! Probes a stream's HDR as CDVDFileInfo::DemuxerToStreamDetails() does, its packets from a
//! keyframe on given
Probed Probe(const CDemuxStreamVideo& stream,
             std::vector<std::vector<uint8_t>> packets = {},
             AVPacketSideData* sideData = nullptr,
             bool keyFrame = true)
{
  Probed probed;
  CStreamDetailVideo details;
  probed.read = CDVDFileInfo::SetStreamHdrDetails(stream, details);
  if (probed.read)
  {
    const auto readPackets = [&](const std::function<bool(const DemuxPacket&)>& take)
    {
      for (std::vector<uint8_t>& data : packets)
      {
        ++probed.packets;
        if (!take(Packet(data, sideData, keyFrame)))
          break;
      }
    };
    probed.told = CDVDFileInfo::SetPictureHdrDetails(stream, "", readPackets, details);
  }
  probed.type = details.m_strHdrType;
  probed.alt = details.m_strHdrTypeAlt;
  probed.detail = details.m_strHdrDetail;
  return probed;
}
} // namespace

// Each probe stores what decoding the keyframe of the same file stored: its HDR type, second HDR
// type and Dolby Vision detail.

TEST(TestDVDFileInfoHdr, StreamsWithoutHdr10PlusOrAnEnhancementLayerArentRead)
{
  // FATE's mkv/hdr10_plus_vp9_sample.webm isn't tagged as HDR, though its packets carry HDR10+
  CHdr10PlusSideData sideData(VP9_BLOCK_ADDITIONAL);
  EXPECT_EQ(Probed{}, Probe(CStream(AV_CODEC_ID_VP9, StreamHdrType::HDR_TYPE_NONE), {VP9_FRAME},
                            sideData.Get()));

  // HLG: FATE's hevc/hdr_vivid_h265_sample.hevc
  EXPECT_EQ(Probed{.type = "hlg"}, Probe(CStream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HLG)));

  // Dolby Vision profile 5: FATE's mov/dovi-p5.mp4
  EXPECT_EQ((Probed{.type = "dolbyvision", .detail = "5"}), Probe(CStream(AV_CODEC_ID_HEVC, 5, 0)));

  // Profile 8.4, with an HLG base layer: FATE's hevc/dv84.mov
  EXPECT_EQ((Probed{.type = "dolbyvision", .alt = "hlg", .detail = "8.4"}),
            Probe(CStream(AV_CODEC_ID_HEVC, 8, 4)));

  // A profile past 10, of which there is no sample
  EXPECT_EQ((Probed{.type = "dolbyvision", .detail = "20"}),
            Probe(CStream(AV_CODEC_ID_HEVC, 20, 0)));
}

TEST(TestDVDFileInfoHdr, Hdr10IsToldByTheKeyframe)
{
  // FATE's mkv/hdr10tags-both.mkv
  const CStream stream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10, HDR10_HVCC);
  EXPECT_EQ((Probed{.read = true, .told = true, .packets = 1, .type = "hdr10"}),
            Probe(stream, {WithSizes({HDR10_IDR}), WithSizes({HDR10_TRAIL})}));

  // A UHD Blu-ray's CRA picture is a keyframe too
  EXPECT_EQ((Probed{.read = true, .told = true, .packets = 1, .type = "hdr10"}),
            Probe(CStream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10, HVCC),
                  {WithSizes({MEL_CRA})}));
}

TEST(TestDVDFileInfoHdr, Hdr10PlusIsReadFromAnHevcPrefixSei)
{
  const Probed hdr10Plus{.read = true, .told = true, .packets = 1, .type = "hdr10plus"};

  // With start codes: FATE's hevc/hdr10_plus_h265_sample.hevc
  EXPECT_EQ(hdr10Plus, Probe(CStream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10),
                             {WithStartCodes({HDR10PLUS_SEI, HDR10PLUS_IDR})}));

  // With the sizes of an hvcC record: a WEB-DL
  EXPECT_EQ(hdr10Plus, Probe(CStream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10, HVCC),
                             {WithSizes({WEB_HDR10PLUS_SEI, WEB_IDR})}));
}

TEST(TestDVDFileInfoHdr, APacketOfAPictureThatIsntAKeyframeIsLeftToTheDecoder)
{
  // When the demuxer doesn't report keyframes, the packets start wherever the seek lands
  EXPECT_EQ((Probed{.read = true, .packets = 1, .type = "hdr10"}),
            Probe(CStream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10, HDR10_HVCC),
                  {WithSizes({HDR10_TRAIL}), WithSizes({HDR10_IDR})}));
  EXPECT_EQ((Probed{.read = true, .packets = 1, .type = "hdr10"}),
            Probe(CStream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10, HVCC),
                  {WithSizes({WEB_HDR10PLUS_SEI, WEB_TRAIL})}));
}

TEST(TestDVDFileInfoHdr, DolbyVisionProfile8HasHdr10PlusAsItsSecondType)
{
  // FATE's mov/dovi-p81.mp4. Profile 8's RPUs aren't read, and are left out.
  const CStream profile81(AV_CODEC_ID_HEVC, 8, 1, HVCC);
  EXPECT_EQ(
      (Probed{.read = true, .told = true, .packets = 1, .type = "dolbyvision", .detail = "8.1"}),
      Probe(profile81, {WithSizes({DOVI_IDR})}));

  // A WEB-DL with HDR10+ too
  EXPECT_EQ((Probed{.read = true,
                    .told = true,
                    .packets = 1,
                    .type = "dolbyvision",
                    .alt = "hdr10plus",
                    .detail = "8.1"}),
            Probe(profile81, {WithSizes({HYBRID_HDR10PLUS_SEI, HYBRID_IDR})}));
}

TEST(TestDVDFileInfoHdr, DolbyVisionProfile7IsLeftToTheDecoder)
{
  // Its enhancement layer is told by the decoded keyframe's RPU, so no packet is read
  EXPECT_EQ((Probed{.read = true, .type = "dolbyvision", .detail = "7"}),
            Probe(CStream(AV_CODEC_ID_HEVC, 7, 6, HVCC), {WithSizes({MEL_CRA})}));
}

TEST(TestDVDFileInfoHdr, Hdr10PlusIsReadFromAPacketsSideData)
{
  // FATE's mkv/hdr10_plus_vp9_sample.webm, as an HDR10 stream
  const CStream stream(AV_CODEC_ID_VP9, StreamHdrType::HDR_TYPE_HDR10);
  CHdr10PlusSideData sideData(VP9_BLOCK_ADDITIONAL);
  EXPECT_EQ((Probed{.read = true, .told = true, .packets = 1, .type = "hdr10plus"}),
            Probe(stream, {VP9_FRAME}, sideData.Get()));
  EXPECT_EQ((Probed{.read = true, .told = true, .packets = 1, .type = "hdr10"}),
            Probe(stream, {VP9_FRAME}));

  // A packet the demuxer doesn't flag as a keyframe doesn't tell
  EXPECT_EQ((Probed{.read = true, .packets = 1, .type = "hdr10"}),
            Probe(stream, {VP9_FRAME}, sideData.Get(), false));
}

TEST(TestDVDFileInfoHdr, OtherCodecsAreLeftToTheDecoder)
{
  // No packet is read: AV1, and the start of a packet of testdata/h264_8bit_320x240.mkv
  const std::vector<uint8_t> packet{0x00, 0x00, 0x02, 0xAE, 0x06, 0x05};
  EXPECT_EQ((Probed{.read = true, .type = "hdr10"}),
            Probe(CStream(AV_CODEC_ID_AV1, StreamHdrType::HDR_TYPE_HDR10), {packet}));
  EXPECT_EQ((Probed{.read = true, .type = "hdr10"}),
            Probe(CStream(AV_CODEC_ID_H264, StreamHdrType::HDR_TYPE_HDR10), {packet}));
}

TEST(TestDVDFileInfoHdr, TheStreamIsntUsedOnceItsPacketsAreRead)
{
  // The demuxer may replace it while they are read (CDVDDemuxFFmpeg::Read(), when its size changes)
  CStream stream(AV_CODEC_ID_HEVC, StreamHdrType::HDR_TYPE_HDR10, HVCC);
  CStreamDetailVideo details;
  ASSERT_TRUE(CDVDFileInfo::SetStreamHdrDetails(stream, details));
  std::vector<uint8_t> data{WithSizes({WEB_HDR10PLUS_SEI, WEB_IDR})};
  const auto readPackets = [&](const std::function<bool(const DemuxPacket&)>& take)
  {
    stream.hdr_type = StreamHdrType::HDR_TYPE_NONE;
    stream.extraData = {};
    take(Packet(data));
  };
  EXPECT_TRUE(CDVDFileInfo::SetPictureHdrDetails(stream, "", readPackets, details));
  EXPECT_EQ("hdr10plus", details.m_strHdrType);
}

namespace
{
//! Decodes a test file's first keyframe as a probe does, the other pictures skipped
void ExpectItsKeyframeDecoded(const std::string& name)
{
  const CFileItem item{XBMC_REF_FILE_PATH("xbmc/cores/VideoPlayer/test/testdata/" + name), false};
  std::optional<VideoDecodeSession> session{
      OpenVideoDecodeSession(item, CODEC_FORCE_SOFTWARE, name)};
  ASSERT_TRUE(session);
  std::vector<int> opened;
  const VideoCodecOpener openCodec{
      [&](int codecOptions)
      {
        opened.push_back(codecOptions);
        CDVDStreamInfo hint{session->hint};
        hint.codecOptions = CODEC_FORCE_SOFTWARE | codecOptions;
        return CDVDFactoryCodec::CreateVideoCodec(hint, *session->processInfo);
      }};
  std::unique_ptr<CDVDVideoCodec> codec;
  VideoPicture picture{};
  int packetsTried{0};
  EXPECT_TRUE(SeekAndDecodeKeyframeAt(*session->demuxer, openCodec, session->videoStream, 0, name,
                                      codec, picture, packetsTried));
  EXPECT_EQ(320u, picture.iWidth);
  // without the full decode
  EXPECT_EQ(std::vector<int>{CODEC_KEYFRAMES_ONLY}, opened);
}
} // namespace

TEST(TestDVDFileInfoHdr, TheKeyframeIsDecodedWithTheOtherPicturesSkipped)
{
  // By FFmpeg's H.264 decoder
  ExpectItsKeyframeDecoded("h264_8bit_320x240.mkv");
}

TEST(TestDVDFileInfoHdr, AnAv1KeyframeIsDecodedBySoftware)
{
  // FFmpeg may be built without a software AV1 decoder such as dav1d, and its own decoder of that
  // name only drives a hardware one
  const AVCodec* decoder{avcodec_find_decoder(AV_CODEC_ID_AV1)};
  if (!decoder || std::string_view{decoder->name} == "av1")
    GTEST_SKIP() << "no software AV1 decoder";

  ExpectItsKeyframeDecoded("av1_10bit_320x240.mkv");
}

namespace
{
//! A demuxer of one video stream, whose packets are flagged as keyframes or not
class CPacketsDemuxer : public CDVDDemux
{
public:
  explicit CPacketsDemuxer(std::vector<bool> keyFrames) : m_keyFrames(std::move(keyFrames)) {}

  bool Reset() override { return true; }
  void Flush() override {}
  DemuxPacket* Read() override
  {
    if (m_next >= m_keyFrames.size())
      return nullptr;
    DemuxPacket* packet{CDVDDemuxUtils::AllocateDemuxPacket(1)};
    packet->iSize = 1;
    packet->iStreamId = 0;
    packet->m_keyFrame = m_keyFrames[m_next++];
    return packet;
  }
  bool SeekTime(double, bool, double*) override
  {
    ++m_seeks;
    m_next = 0;
    return true;
  }
  std::vector<CDemuxStream*> GetStreams() const override { return {}; }
  int GetNrOfStreams() const override { return 1; }
  CDemuxStream* GetStream(int) const override { return nullptr; }
  bool ReportsKeyFrames() const override { return true; }

  int GetSeeks() const { return m_seeks; }

private:
  std::vector<bool> m_keyFrames;
  size_t m_next{0};
  int m_seeks{0};
};

//! A decoder that decodes one of the packets it is fed, and gives its picture at once, or holds it
//! back until it is drained, as a decoder skipping the pictures it is reordered with does
class CFakeDecoder : public CDVDVideoCodec
{
public:
  CFakeDecoder(CProcessInfo& processInfo, int decoded, bool holdsBack)
    : CDVDVideoCodec(processInfo),
      m_decoded(decoded),
      m_holdsBack(holdsBack)
  {
  }

  bool Open(CDVDStreamInfo&, CDVDCodecOptions&) override { return true; }
  bool AddData(const DemuxPacket&) override
  {
    m_holding = m_holding || m_fed++ == m_decoded;
    return true;
  }
  void Reset() override {}
  VCReturn GetPicture(VideoPicture*) override
  {
    if (!m_holding)
      return m_draining ? VC_EOF : VC_BUFFER;
    if (m_holdsBack && !m_draining)
      return VC_BUFFER;
    m_holding = false;
    return VC_PICTURE;
  }
  void SetCodecControl(int flags) override { m_draining = (flags & DVD_CODEC_CTRL_DRAIN) != 0; }
  const char* GetName() override { return "fake"; }

private:
  const int m_decoded;
  const bool m_holdsBack;
  int m_fed{0};
  bool m_holding{false};
  bool m_draining{false};
};

//! How a keyframe's decode went
struct Decoded
{
  bool picture{false};
  int seeks{0};
  int packets{0};
  std::vector<int> opened{}; //!< the options of the codecs opened, in turn
};

//! Decodes the keyframe of packets flagged as keyframes or not. The keyframe-only decoder decodes
//! one of them, the full one another; -1 for none.
Decoded DecodeKeyframe(const std::vector<bool>& keyFrames, int keyframeDecoded, int fullDecoded)
{
  std::unique_ptr<CProcessInfo> processInfo{CProcessInfo::CreateInstance()};
  CPacketsDemuxer demuxer(keyFrames);
  Decoded decoded;
  const VideoCodecOpener openCodec{
      [&](int codecOptions) -> std::unique_ptr<CDVDVideoCodec>
      {
        decoded.opened.push_back(codecOptions);
        const bool keyframesOnly{(codecOptions & CODEC_KEYFRAMES_ONLY) != 0};
        return std::make_unique<CFakeDecoder>(
            *processInfo, keyframesOnly ? keyframeDecoded : fullDecoded, keyframesOnly);
      }};
  std::unique_ptr<CDVDVideoCodec> codec;
  VideoPicture picture{};
  decoded.picture =
      SeekAndDecodeKeyframeAt(demuxer, openCodec, 0, 0, "", codec, picture, decoded.packets);
  decoded.seeks = demuxer.GetSeeks();
  return decoded;
}
} // namespace

TEST(TestDVDFileInfoHdr, TheDecoderIsDrainedForTheKeyframe)
{
  // The seek lands before the keyframe, and nothing after the keyframe is read
  const Decoded decoded{DecodeKeyframe({false, true, false, false}, 0, -1)};
  EXPECT_TRUE(decoded.picture);
  EXPECT_EQ(1, decoded.seeks);
  EXPECT_EQ(2, decoded.packets);
  EXPECT_EQ(std::vector<int>{CODEC_KEYFRAMES_ONLY}, decoded.opened);
}

TEST(TestDVDFileInfoHdr, AKeyframeThatGivesNoPictureIsDecodedInFull)
{
  // The decoder skips the flagged packet as not a keyframe of its own (H.264 without an IDR picture
  // or a recovery point), or doesn't show it (AV1), so it is decoded again without skipping
  const Decoded decoded{DecodeKeyframe({true, false, false}, -1, 0)};
  EXPECT_TRUE(decoded.picture);
  EXPECT_EQ(2, decoded.seeks);
  EXPECT_EQ((std::vector<int>{CODEC_KEYFRAMES_ONLY, 0}), decoded.opened);

  // and when neither gives one, there's no picture
  EXPECT_FALSE(DecodeKeyframe({true, false, false}, -1, -1).picture);
}

TEST(TestVideoHdrBitstream, Hdr10PlusMetadataLibavutilRejectsDoesntTell)
{
  // No processing windows
  std::vector<uint8_t> sei{HDR10PLUS_SEI};
  sei[11] = 0x00;
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({sei, HDR10PLUS_IDR})));
}

TEST(TestVideoHdrBitstream, OnlyTheHdr10PlusMetadataFFmpegTakesCounts)
{
  // FFmpeg reads it from a prefix SEI only
  std::vector<uint8_t> suffix{HDR10PLUS_SEI};
  suffix[0] = 0x50;
  EXPECT_EQ(false, HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({suffix, HDR10PLUS_IDR})));

  // and of application 4
  std::vector<uint8_t> otherApplication{HDR10PLUS_SEI};
  otherApplication[9] = 0x05;
  EXPECT_EQ(false,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({otherApplication, HDR10PLUS_IDR})));

  // but of any version
  std::vector<uint8_t> otherVersion{HDR10PLUS_SEI};
  otherVersion[10] = 0x02;
  EXPECT_EQ(true,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({otherVersion, HDR10PLUS_IDR})));

  // Other ITU-T T.35 messages are read, but aren't HDR10+
  EXPECT_EQ(false,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({HDR_VIVID_SEI, HDR10PLUS_IDR})));
}

TEST(TestVideoHdrBitstream, Hdr10PlusAfterAnotherMessageOfItsUnitIsLeftToTheDecoder)
{
  // FFmpeg stops at a message of the unit it fails to read, so only a first message surely counts
  const auto oneUnit{[](const std::vector<uint8_t>& first, const std::vector<uint8_t>& second)
                     {
                       // The first unit's messages without its trailing bits, then the second's
                       std::vector<uint8_t> unit{first.begin(), first.end() - 1};
                       unit.insert(unit.end(), second.begin() + 2, second.end());
                       return unit;
                     }};
  EXPECT_EQ(std::nullopt,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {},
                         WithStartCodes({oneUnit(HDR_VIVID_SEI, HDR10PLUS_SEI), HDR10PLUS_IDR})));
  EXPECT_EQ(true,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {},
                         WithStartCodes({oneUnit(HDR10PLUS_SEI, HDR_VIVID_SEI), HDR10PLUS_IDR})));
}

TEST(TestVideoHdrBitstream, Hdr10PlusAfterTheKeyframesFirstSliceIsntItsOwn)
{
  // The decoder starts the picture at its first slice, with the metadata read until then
  EXPECT_EQ(false,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({HDR10PLUS_IDR, HDR10PLUS_SEI})));
  EXPECT_EQ(true,
            HasHdr10Plus(AV_CODEC_ID_HEVC, {}, WithStartCodes({HDR10PLUS_SEI, HDR10PLUS_IDR})));
}

TEST(TestVideoHdrBitstream, APacketFFmpegFailsToSplitDoesntTell)
{
  // With start codes, a packet that has none
  std::vector<uint8_t> noStartCode{HDR10PLUS_SEI};
  noStartCode.insert(noStartCode.end(), HDR10PLUS_IDR.begin(), HDR10PLUS_IDR.end());
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_HEVC, {}, noStartCode));

  // With sizes, a size of 0, or past the end of the packet, after the keyframe's units
  std::vector<uint8_t> sizes{WithSizes({WEB_HDR10PLUS_SEI, WEB_IDR})};
  ASSERT_EQ(true, HasHdr10Plus(AV_CODEC_ID_HEVC, HVCC, sizes));
  std::vector<uint8_t> zeroSize{sizes};
  zeroSize.insert(zeroSize.end(), {0x00, 0x00, 0x00, 0x00, 0x26});
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_HEVC, HVCC, zeroSize));
  std::vector<uint8_t> pastTheEnd{sizes};
  pastTheEnd.insert(pastTheEnd.end(), {0x00, 0x00, 0x00, 0x04, 0x02, 0x01});
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_HEVC, HVCC, pastTheEnd));

  // but FFmpeg reads nothing with fewer than 4 bytes left, so those don't fail it
  std::vector<uint8_t> fewBytes{sizes};
  fewBytes.insert(fewBytes.end(), {0x00, 0x00, 0x00});
  EXPECT_EQ(true, HasHdr10Plus(AV_CODEC_ID_HEVC, HVCC, fewBytes));
}

TEST(TestVideoHdrBitstream, OnlyHevcAndVp9AreRead)
{
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_AV1, {}, {0x12, 0x00}));
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_H264, {}, {0x00, 0x00, 0x00, 0x01, 0x65}));
  EXPECT_EQ(std::nullopt, HasHdr10Plus(AV_CODEC_ID_HEVC, {}, {}));
}
