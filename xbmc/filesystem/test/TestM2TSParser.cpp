/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/bluray/M2TSParser.h"
#include "filesystem/bluray/PlaylistStructure.h"
#include "platform/Filesystem.h"
#include "test/TestUtils.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <typeinfo>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>

extern "C"
{
#include <libavcodec/avcodec.h>
}

using namespace XFILE;
using namespace std::chrono_literals;

namespace
{
constexpr unsigned int PMT_PID = 0x100;
constexpr unsigned int VIDEO_PID = 0x1011;
constexpr unsigned int SECOND_VIEW_PID = 0x1012;
constexpr unsigned int DOLBY_VISION_LAYER_PID = 0x1015;
constexpr unsigned int AUDIO_PID = 0x1100;
constexpr unsigned int GRAPHICS_PID = 0x1200;
constexpr unsigned int INTERACTIVE_GRAPHICS_PID = 0x1400;

constexpr size_t TS_PAYLOAD_SIZE = 184;
constexpr size_t BDAV_PACKET_SIZE = 192;
constexpr size_t PACKETS_PER_ALIGNED_UNIT = 32;

struct ClipStream
{
  ENCODING_TYPE type;
  unsigned int pid;
};

// A PSI section as a packet carries it: after its pointer_field and with its CRC_32, which FFmpeg
// checks (ISO/IEC 13818-1 Annex A: polynomial 0x04C11DB7, from all ones, not reflected)
std::vector<uint8_t> SectionPayload(std::vector<uint8_t> section)
{
  uint32_t crc{0xFFFFFFFF};
  for (const uint8_t byte : section)
  {
    crc ^= static_cast<uint32_t>(byte) << 24;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc & 0x80000000) != 0 ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
  }
  section.insert(section.end(), {static_cast<uint8_t>(crc >> 24), static_cast<uint8_t>(crc >> 16),
                                 static_cast<uint8_t>(crc >> 8), static_cast<uint8_t>(crc)});
  section.insert(section.begin(), 0x00);
  return section;
}

// A BDAV packet: a TS packet after its TP_extra_header, whose payload ends where the packet does,
// using adaptation field stuffing
std::vector<uint8_t> BdavPacket(unsigned int pid,
                                bool start,
                                uint8_t continuity,
                                std::span<const uint8_t> payload)
{
  const size_t stuffing{TS_PAYLOAD_SIZE - payload.size()};

  std::vector<uint8_t> packet(4, 0x00); // TP_extra_header
  packet.push_back(0x47);
  packet.push_back(static_cast<uint8_t>((start ? 0x40 : 0x00) | (pid >> 8)));
  packet.push_back(static_cast<uint8_t>(pid & 0xFF));
  if (stuffing == 0)
    packet.push_back(0x10 | continuity);
  else
  {
    packet.push_back(0x30 | continuity);
    packet.push_back(static_cast<uint8_t>(stuffing - 1)); // adaptation_field_length
    if (stuffing > 1)
    {
      packet.push_back(0x00);
      packet.insert(packet.end(), stuffing - 2, 0xFF);
    }
  }
  packet.insert(packet.end(), payload.begin(), payload.end());
  return packet;
}

// Writes an M2TS clip as on a disc: a PAT, a PMT listing the streams, then PES packets, in whole
// aligned units of 32 packets. Each PES ends exactly where its data ends, using adaptation field
// stuffing in its last TS packet.
class CClipBuilder
{
public:
  explicit CClipBuilder(std::vector<ClipStream> streams) : m_streams(std::move(streams))
  {
    const auto pmtPidHigh{static_cast<uint8_t>(0xE0 | (PMT_PID >> 8))};
    const auto pmtPidLow{static_cast<uint8_t>(PMT_PID & 0xFF)};

    // clang-format off
    std::vector<uint8_t> pat{
        0x00, 0xB0, 0x0D,                   // table_id, section_length 13
        0x00, 0x01, 0xC1, 0x00, 0x00,       // transport_stream_id, version, section numbers
        0x00, 0x01, pmtPidHigh, pmtPidLow}; // program 1
    std::vector<uint8_t> pmt{
        0x02, 0xB0, 0x00,                   // table_id, section_length (below)
        0x00, 0x01, 0xC1, 0x00, 0x00,       // program_number, version, section numbers
        pmtPidHigh, pmtPidLow,              // PCR_PID
        0xF0, 0x06,                         // program_info_length
        0x05, 0x04, 'H', 'D', 'M', 'V'};    // registration_descriptor of a Blu-ray program
    // clang-format on
    WriteSection(0, pat);

    for (const auto& stream : m_streams)
    {
      const bool video{stream.pid < AUDIO_PID};
      const auto type{static_cast<uint8_t>(stream.type)};
      pmt.insert(pmt.end(), {type, static_cast<uint8_t>(0xE0 | (stream.pid >> 8)),
                             static_cast<uint8_t>(stream.pid & 0xFF), 0xF0,
                             static_cast<uint8_t>(video ? 10 : 0)});
      // A video stream has a registration descriptor of its own, which hides its type from FFmpeg
      if (video)
        pmt.insert(pmt.end(), {0x05, 0x08, 'H', 'D', 'M', 'V', 0xFF, type, 0x61, 0x3F});
    }
    pmt[2] = static_cast<uint8_t>(pmt.size() - 3 + 4); // section_length, with the CRC
    WriteSection(PMT_PID, pmt);
  }

  void AddPackets(const std::vector<uint8_t>& packets)
  {
    m_data.insert(m_data.end(), packets.begin(), packets.end());
  }

  void AddPES(unsigned int pid, const std::vector<uint8_t>& data)
  {
    std::vector<uint8_t> pes{PESHeader(pid)};
    pes.insert(pes.end(), data.begin(), data.end());

    const std::span<const uint8_t> remaining{pes};
    for (size_t offset = 0; offset < remaining.size(); offset += TS_PAYLOAD_SIZE)
    {
      WritePacket(pid, offset == 0,
                  remaining.subspan(offset, std::min(TS_PAYLOAD_SIZE, remaining.size() - offset)));
    }
  }

  // A PES is only handed over when the next one starts, so end each stream with a PES start. The
  // null packets that fill the last aligned unit also give FFmpeg the sync bytes of enough packets
  // to tell their size by.
  std::vector<uint8_t> Finish()
  {
    for (const auto& stream : m_streams)
      WritePacket(stream.pid, true, PESHeader(stream.pid));
    while (m_data.size() % (PACKETS_PER_ALIGNED_UNIT * BDAV_PACKET_SIZE) != 0)
      WritePacket(0x1FFF, false, {});
    return m_data;
  }

private:
  static std::vector<uint8_t> PESHeader(unsigned int pid)
  {
    const bool video{pid < AUDIO_PID};
    return {0x00, 0x00, 0x01, static_cast<uint8_t>(video ? 0xE0 : 0xBD), 0x00, 0x00,
            0x80, 0x00, 0x00};
  }

  // A PSI section in a packet of its own
  void WriteSection(unsigned int pid, std::vector<uint8_t> section)
  {
    WritePacket(pid, true, SectionPayload(std::move(section)));
  }

  void WritePacket(unsigned int pid, bool start, std::span<const uint8_t> payload)
  {
    const auto continuity{static_cast<uint8_t>(m_continuity[pid]++ & 0x0F)};
    const std::vector<uint8_t> packet{BdavPacket(pid, start, continuity, payload)};
    m_data.insert(m_data.end(), packet.begin(), packet.end());
  }

  std::vector<ClipStream> m_streams;
  std::map<unsigned int, unsigned int> m_continuity;
  std::vector<uint8_t> m_data;
};

// A disc folder of clips, removed again when the test ends
class CTempDisc
{
public:
  CTempDisc()
  {
    std::error_code error;
    const std::string root{KODI::PLATFORM::FILESYSTEM::create_temp_directory(error)};
    if (error)
      throw std::system_error(error, "Failed to create temporary disc directory");

    m_root = std::u8string{root.begin(), root.end()};
    try
    {
      std::filesystem::create_directories(m_root / "BDMV" / "STREAM");
    }
    catch (...)
    {
      std::filesystem::remove_all(m_root, error);
      throw;
    }
  }

  ~CTempDisc()
  {
    std::error_code error;
    std::filesystem::remove_all(m_root, error);
  }

  void Write(unsigned int clip,
             const std::vector<uint8_t>& data,
             const char* extension = "m2ts") const
  {
    std::ofstream file(m_root / "BDMV" / "STREAM" / fmt::format("{:05}.{}", clip, extension),
                       std::ios::binary);
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
  }

  std::string Root() const
  {
    const std::u8string root{m_root.u8string()};
    return std::string(root.begin(), root.end());
  }

  bool GetStreams(const std::vector<uint8_t>& clip, StreamMap& streams) const
  {
    Write(1, clip);
    return CM2TSParser::GetStreamsFromFile(Root(), 1, "M2TS", streams);
  }

private:
  std::filesystem::path m_root;
};

const TSAudioStreamInfo* GetAudio(const StreamMap& streams, unsigned int pid)
{
  const auto it{streams.find(pid)};
  return it == streams.end() ? nullptr : dynamic_cast<const TSAudioStreamInfo*>(it->second.get());
}

const TSVideoStreamInfo* GetVideo(const StreamMap& streams, unsigned int pid)
{
  const auto it{streams.find(pid)};
  return it == streams.end() ? nullptr : dynamic_cast<const TSVideoStreamInfo*>(it->second.get());
}

// An Annex B NAL unit, with emulation prevention bytes inserted into its RBSP
std::vector<uint8_t> MakeNal(const std::vector<uint8_t>& header, const std::vector<uint8_t>& rbsp)
{
  std::vector<uint8_t> nal{0x00, 0x00, 0x00, 0x01};
  nal.insert(nal.end(), header.begin(), header.end());
  unsigned int zeros{0};
  for (const uint8_t byte : rbsp)
  {
    if (zeros >= 2 && byte <= 0x03)
    {
      nal.push_back(0x03);
      zeros = 0;
    }
    nal.push_back(byte);
    zeros = byte == 0x00 ? zeros + 1 : 0;
  }
  return nal;
}

// What GetStreamInfo() makes of codec parameters of this codec and codec tag, as FFmpeg sets them
// for a stream of the program map
std::shared_ptr<TSStreamInfo> StreamInfoOf(
    AVCodecID codec,
    uint32_t codecTag,
    const std::function<void(AVCodecParameters&)>& set = nullptr)
{
  AVCodecParameters* parameters{avcodec_parameters_alloc()};
  parameters->codec_id = codec;
  parameters->codec_tag = codecTag;
  if (set)
    set(*parameters);
  std::shared_ptr<TSStreamInfo> info{CM2TSParser::GetStreamInfo(*parameters, 0x1234)};
  avcodec_parameters_free(&parameters);

  EXPECT_EQ(info->pid, 0x1234u);
  return info;
}

// The details GetStreamInfo() takes from them, of the kind of stream they are expected to be
template<typename Info>
Info InfoOf(AVCodecID codec,
            uint32_t codecTag,
            const std::function<void(AVCodecParameters&)>& set = nullptr)
{
  const std::shared_ptr<TSStreamInfo> info{StreamInfoOf(codec, codecTag, set)};
  const auto* details{dynamic_cast<const Info*>(info.get())};
  EXPECT_NE(details, nullptr);
  return details ? *details : Info{};
}

// What a registration descriptor of a stream on a disc puts in the codec tag in place of its type
constexpr uint32_t HDMV_TAG{MKTAG('H', 'D', 'M', 'V')};
constexpr uint32_t AC3_TAG{MKTAG('A', 'C', '-', '3')};
} // namespace

TEST(TestM2TSParser, StreamTypeOfTheProgramMap)
{
  using enum ENCODING_TYPE;

  // The type FFmpeg keeps as the codec tag, as on a disc for DTS and graphics streams
  EXPECT_EQ(InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_DTS, 0x86).streamType, AUDIO_DTSHD_MASTER);
  EXPECT_EQ(InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_DTS, 0xA2).streamType, AUDIO_DTSHD_SECONDARY);
  EXPECT_EQ(InfoOf<TSStreamInfo>(AV_CODEC_ID_HDMV_PGS_SUBTITLE, 0x90).streamType, SUB_PG);
  EXPECT_EQ(InfoOf<TSStreamInfo>(AV_CODEC_ID_NONE, 0x91).streamType, SUB_IG);

  // and, where a registration descriptor replaced it, as for video, AC-3, E-AC-3 and TrueHD, the
  // codec's
  EXPECT_EQ(InfoOf<TSVideoStreamInfo>(AV_CODEC_ID_HEVC, HDMV_TAG).streamType, VIDEO_HEVC);
  EXPECT_EQ(InfoOf<TSVideoStreamInfo>(AV_CODEC_ID_VC1, HDMV_TAG).streamType, VIDEO_VC1);
  EXPECT_EQ(InfoOf<TSVideoStreamInfo>(AV_CODEC_ID_MPEG2VIDEO, HDMV_TAG).streamType, VIDEO_MPEG2);
  EXPECT_EQ(InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_TRUEHD, AC3_TAG).streamType, AUDIO_TRUHD);
  EXPECT_EQ(InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_EAC3, AC3_TAG).streamType, AUDIO_AC3PLUS);
  EXPECT_EQ(InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_AC3, AC3_TAG).streamType, AUDIO_AC3);

  // The second view of 3D video, which FFmpeg takes for H.264, is 3D where its type is known
  auto video{InfoOf<TSVideoStreamInfo>(AV_CODEC_ID_H264, 0x20)};
  EXPECT_EQ(video.streamType, VIDEO_H264_MVC);
  EXPECT_TRUE(video.is3d);
  video = InfoOf<TSVideoStreamInfo>(AV_CODEC_ID_H264, HDMV_TAG);
  EXPECT_EQ(video.streamType, VIDEO_H264);
  EXPECT_FALSE(video.is3d);

  // A stream of no known type is neither video nor audio
  const std::shared_ptr<TSStreamInfo> other{StreamInfoOf(AV_CODEC_ID_NONE, HDMV_TAG)};
  EXPECT_EQ(other->streamType, ENCODING_TYPE{});
  const TSStreamInfo& otherInfo{*other};
  EXPECT_TRUE(typeid(otherInfo) == typeid(TSStreamInfo));
  const StreamMap map{{1, other}};
  EXPECT_TRUE(CM2TSParser::GetVideoStreams(map).empty());
  EXPECT_TRUE(CM2TSParser::GetAudioStreams(map).empty());
}

TEST(TestM2TSParser, AudioProfiles)
{
  const auto dtsOf{[](int profile)
                   {
                     return InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_DTS, 0x86,
                                                      [profile](AVCodecParameters& parameters)
                                                      { parameters.profile = profile; });
                   }};

  // DTS:X and DTS:X IMAX, which DTS-HD Master Audio carries
  auto audio{dtsOf(AV_PROFILE_DTS_HD_MA)};
  EXPECT_TRUE(audio.isXLL);
  EXPECT_FALSE(audio.isXLLX);
  EXPECT_FALSE(audio.isXLLXIMAX);
  audio = dtsOf(AV_PROFILE_DTS_HD_MA_X);
  EXPECT_TRUE(audio.isXLL);
  EXPECT_TRUE(audio.isXLLX);
  EXPECT_FALSE(audio.isXLLXIMAX);
  audio = dtsOf(AV_PROFILE_DTS_HD_MA_X_IMAX);
  EXPECT_TRUE(audio.isXLL);
  EXPECT_FALSE(audio.isXLLX);
  EXPECT_TRUE(audio.isXLLXIMAX);
  for (const int profile : {AV_PROFILE_DTS, AV_PROFILE_DTS_HD_HRA, AV_PROFILE_DTS_EXPRESS})
  {
    audio = dtsOf(profile);
    EXPECT_FALSE(audio.isXLL || audio.isXLLX || audio.isXLLXIMAX) << profile;
  }

  // Atmos, of E-AC-3 and of TrueHD
  const auto atmos{[](AVCodecID codec, int profile)
                   {
                     return InfoOf<TSAudioStreamInfo>(codec, AC3_TAG,
                                                      [profile](AVCodecParameters& parameters)
                                                      { parameters.profile = profile; })
                         .isAtmos;
                   }};
  EXPECT_TRUE(atmos(AV_CODEC_ID_EAC3, AV_PROFILE_EAC3_DDP_ATMOS));
  EXPECT_TRUE(atmos(AV_CODEC_ID_TRUEHD, AV_PROFILE_TRUEHD_ATMOS));
  EXPECT_FALSE(atmos(AV_CODEC_ID_EAC3, AV_PROFILE_UNKNOWN));
  EXPECT_FALSE(atmos(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN));
  // not of another codec's profile of the same value, as DTS-ES's is
  EXPECT_FALSE(dtsOf(AV_PROFILE_DTS_ES).isAtmos);
}

TEST(TestM2TSParser, DetailsFFmpegDidNotFind)
{
  // Codec parameters as FFmpeg leaves them for a stream it could not decode
  const auto video{InfoOf<TSVideoStreamInfo>(AV_CODEC_ID_HEVC, HDMV_TAG)};
  EXPECT_EQ(video.width, 0u);
  EXPECT_EQ(video.height, 0u);
  EXPECT_EQ(video.bitDepth, 0u);
  EXPECT_EQ(video.sampleAspectRatio, 0.0f);
  EXPECT_EQ(video.transferCharacteristics, TRANSFER_UNSPECIFIED);
  EXPECT_EQ(GetDisplayAspectRatio(video), 0.0f);

  const auto audio{InfoOf<TSAudioStreamInfo>(AV_CODEC_ID_AC3, AC3_TAG)};
  EXPECT_EQ(audio.channels, 0u);
  EXPECT_EQ(audio.sampleRate, 0u);
}

namespace
{
// Clips made with FFmpeg 9.0.2 (gyan.dev essentials build), each "ffmpeg -f lavfi -i
// color=c=0x406080:s=<size>:r=<rate>:d=<seconds> -f lavfi -i sine=f=440:r=48000:d=0.05 <codecs>
// -mpegts_m2ts_mode 1 -f mpegts", which writes the PMT of a Blu-ray:
// 00001: 1920x1080 24000/1001 d=0.125, libx265 10 bit, x265-params crf=45:keyint=1:
//        repeat-headers=1:aud=1:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:
//        master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1):
//        max-cll=1000,400:hdr10=1; the sine panned to 5.1 for truehd (-strict -2), eac3 384k and
//        dca 768k (-strict -2), and to 2.0 for pcm_bluray s16
// 00002: 1440x1080 24000/1001 d=0.125, libx264 high crf 45, -g 1 -bf 0, setsar=4/3,
//        x264-params colorprim=bt709:transfer=bt709:colormatrix=bt709; ac3 2.0 192k
// 00003: 720x480 30000/1001 d=0.067, mpeg2video -q:v 31 -g 1 -bf 0 -aspect 16:9; ac3 5.1 448k
// 00004: 1440x1080 24000/1001 d=9, libx264 high crf 51, -g 240 -bf 0; the sine 8 seconds later
//        (-itsoffset 8 before it), ac3 2.0 192k
StreamMap StreamsOfClip(unsigned int clip)
{
  StreamMap streams;
  EXPECT_TRUE(CM2TSParser::GetStreamsFromFile(
      XBMC_REF_FILE_PATH("xbmc/filesystem/test/data/bluray/"), clip, "M2TS", streams));
  return streams;
}
} // namespace

TEST(TestM2TSParser, HevcClip)
{
  const StreamMap streams{StreamsOfClip(1)};

  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->streamType, ENCODING_TYPE::VIDEO_HEVC);
  EXPECT_EQ(video->width, 1920u);
  EXPECT_EQ(video->height, 1080u);
  EXPECT_EQ(video->bitDepth, 10u);
  EXPECT_FLOAT_EQ(video->sampleAspectRatio, 1.0f);
  EXPECT_EQ(video->transferCharacteristics, TRANSFER_PQ);
  EXPECT_TRUE(video->hdr10);
  EXPECT_FALSE(video->hdr10Plus);
  EXPECT_FALSE(video->dolbyVision);
  EXPECT_FALSE(video->isEnhancementLayer);
  EXPECT_FALSE(video->is3d);

  // TrueHD, without the second stream FFmpeg makes of it for an AC-3 core
  const auto audioStreams{CM2TSParser::GetAudioStreams(streams)};
  ASSERT_EQ(audioStreams.size(), 4u);
  const std::vector<std::pair<ENCODING_TYPE, unsigned int>> expected{
      {ENCODING_TYPE::AUDIO_TRUHD, 6},
      {ENCODING_TYPE::AUDIO_AC3PLUS, 6},
      {ENCODING_TYPE::AUDIO_DTS, 6},
      {ENCODING_TYPE::AUDIO_LPCM, 2}};
  for (size_t i = 0; i < expected.size(); ++i)
  {
    SCOPED_TRACE(i);
    const TSAudioStreamInfo& audio{audioStreams[i].get()};
    EXPECT_EQ(audio.pid, AUDIO_PID + static_cast<unsigned int>(i));
    EXPECT_EQ(audio.streamType, expected[i].first);
    EXPECT_EQ(audio.channels, expected[i].second);
    EXPECT_EQ(audio.sampleRate, 48000u);
    EXPECT_FALSE(audio.isAtmos);
    EXPECT_FALSE(audio.isXLL);
  }
}

TEST(TestM2TSParser, StreamsOfAClipReplaceThoseOfThePidsInTheMap)
{
  // The map is the caller's: a stream of a clip read before, of the same PID, is replaced
  StreamMap streams{StreamsOfClip(2)};
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->streamType, ENCODING_TYPE::VIDEO_H264);

  ASSERT_TRUE(CM2TSParser::GetStreamsFromFile(
      XBMC_REF_FILE_PATH("xbmc/filesystem/test/data/bluray/"), 1, "M2TS", streams));
  video = GetVideo(streams, VIDEO_PID);
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->streamType, ENCODING_TYPE::VIDEO_HEVC);
  EXPECT_EQ(video->width, 1920u);
  EXPECT_EQ(video->bitDepth, 10u);
  EXPECT_EQ(video->transferCharacteristics, TRANSFER_PQ);
}

TEST(TestM2TSParser, DolbyVisionLayersAreTakenTogetherOnlyWithinAClip)
{
  // The map already has the base layer and Dolby Vision enhancement layer of another clip
  const auto withDolbyVision{[]
                             {
                               StreamMap streams;
                               auto base{std::make_shared<TSVideoStreamInfo>()};
                               base->pid = VIDEO_PID;
                               base->streamType = ENCODING_TYPE::VIDEO_HEVC;
                               auto layer{std::make_shared<TSVideoStreamInfo>()};
                               layer->pid = DOLBY_VISION_LAYER_PID;
                               layer->streamType = ENCODING_TYPE::VIDEO_HEVC;
                               layer->dolbyVision = true;
                               layer->isEnhancementLayer = true;
                               streams[VIDEO_PID] = std::move(base);
                               streams[DOLBY_VISION_LAYER_PID] = std::move(layer);
                               return streams;
                             }};

  // Clip 2's H.264 video replaces the base layer, and is no Dolby Vision for the other clip's layer
  StreamMap streams{withDolbyVision()};
  ASSERT_TRUE(CM2TSParser::GetStreamsFromFile(
      XBMC_REF_FILE_PATH("xbmc/filesystem/test/data/bluray/"), 2, "M2TS", streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->streamType, ENCODING_TYPE::VIDEO_H264);
  EXPECT_FALSE(video->dolbyVision);
  EXPECT_NE(GetVideo(streams, DOLBY_VISION_LAYER_PID), nullptr);

  // and a clip without streams changes nothing
  streams = withDolbyVision();
  ASSERT_TRUE(CTempDisc().GetStreams(CClipBuilder(std::vector<ClipStream>{}).Finish(), streams));
  video = GetVideo(streams, VIDEO_PID);
  ASSERT_NE(video, nullptr);
  EXPECT_FALSE(video->dolbyVision);
  EXPECT_NE(GetVideo(streams, DOLBY_VISION_LAYER_PID), nullptr);

  // A clip's own layers are taken together, and its enhancement layer, which is not kept, replaces
  // the stream of its PID the map had
  CClipBuilder clip({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID},
                     {ENCODING_TYPE::VIDEO_HEVC, DOLBY_VISION_LAYER_PID}});
  clip.AddPES(VIDEO_PID, MakeNal({0x02, 0x01}, {0xAF, 0x80}));
  clip.AddPES(DOLBY_VISION_LAYER_PID, MakeNal({0x7E, 0x01}, {0x0C, 0x08, 0x09}));
  streams = withDolbyVision();
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  video = GetVideo(streams, VIDEO_PID);
  ASSERT_NE(video, nullptr);
  EXPECT_TRUE(video->dolbyVision);
  EXPECT_EQ(GetVideo(streams, DOLBY_VISION_LAYER_PID), nullptr);
  EXPECT_EQ(streams.size(), 1u);
}

TEST(TestM2TSParser, H264Clip)
{
  const StreamMap streams{StreamsOfClip(2)};

  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->streamType, ENCODING_TYPE::VIDEO_H264);
  EXPECT_EQ(video->width, 1440u);
  EXPECT_EQ(video->height, 1080u);
  EXPECT_EQ(video->bitDepth, 8u);
  EXPECT_FLOAT_EQ(video->sampleAspectRatio, 4.0f / 3.0f);
  EXPECT_FLOAT_EQ(GetDisplayAspectRatio(*video), 16.0f / 9.0f);
  EXPECT_EQ(video->transferCharacteristics, 1u); // BT.709
  EXPECT_FALSE(video->hdr10);
  EXPECT_FALSE(video->is3d);

  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->streamType, ENCODING_TYPE::AUDIO_AC3);
  EXPECT_EQ(audio->channels, 2u);
  EXPECT_EQ(audio->sampleRate, 48000u);
}

TEST(TestM2TSParser, Mpeg2Clip)
{
  const StreamMap streams{StreamsOfClip(3)};

  // MPEG-2 signals the display aspect ratio, from which the sample aspect ratio is derived
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->streamType, ENCODING_TYPE::VIDEO_MPEG2);
  EXPECT_EQ(video->width, 720u);
  EXPECT_EQ(video->height, 480u);
  EXPECT_EQ(video->bitDepth, 8u);
  EXPECT_FLOAT_EQ(video->sampleAspectRatio, 32.0f / 27.0f);
  EXPECT_FLOAT_EQ(GetDisplayAspectRatio(*video), 16.0f / 9.0f);

  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 6u);
  EXPECT_EQ(audio->sampleRate, 48000u);
}

TEST(TestM2TSParser, AudioThatStartsLate)
{
  // Clip 4's audio starts 8 seconds into its video, well within the bytes read of a clip of so low
  // a bit rate, but after the 7 seconds FFmpeg would otherwise stop analysing at
  const StreamMap streams{StreamsOfClip(4)};

  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->width, 1440u);
  EXPECT_EQ(video->height, 1080u);

  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->streamType, ENCODING_TYPE::AUDIO_AC3);
  EXPECT_EQ(audio->channels, 2u);
  EXPECT_EQ(audio->sampleRate, 48000u);
}

TEST(TestM2TSParser, StreamsOfTheProgramMap)
{
  // Not a stream FFmpeg finds packets of that the program map does not list
  CClipBuilder clip({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID}});
  clip.AddPES(VIDEO_PID, MakeNal({0x46, 0x01}, {0x50})); // access unit delimiter
  clip.AddPES(AUDIO_PID, {0x0B, 0x77, 0x00, 0x00});

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  EXPECT_EQ(streams.size(), 1u);
  EXPECT_NE(GetVideo(streams, VIDEO_PID), nullptr);
}

TEST(TestM2TSParser, FmtsClipIsReadFromItsFmtsFile)
{
  CClipBuilder fmts({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID}});
  fmts.AddPES(VIDEO_PID, MakeNal({0x46, 0x01}, {0x50})); // access unit delimiter
  CClipBuilder m2ts({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID + 1}});
  m2ts.AddPES(VIDEO_PID + 1, MakeNal({0x46, 0x01}, {0x50}));
  const CTempDisc disc;
  disc.Write(1, fmts.Finish(), "fmts");
  disc.Write(1, m2ts.Finish());

  StreamMap streams;
  ASSERT_TRUE(CM2TSParser::GetStreamsFromFile(disc.Root(), 1, "FMTS", streams));
  EXPECT_NE(GetVideo(streams, VIDEO_PID), nullptr);
  EXPECT_EQ(GetVideo(streams, VIDEO_PID + 1), nullptr);
}

TEST(TestM2TSParser, FmtsClipWithoutAnFmtsFileIsReadFromItsM2tsFile)
{
  CClipBuilder clip({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID}});
  clip.AddPES(VIDEO_PID, MakeNal({0x46, 0x01}, {0x50})); // access unit delimiter
  const CTempDisc disc;
  disc.Write(1, clip.Finish());

  StreamMap streams;
  ASSERT_TRUE(CM2TSParser::GetStreamsFromFile(disc.Root(), 1, "FMTS", streams));
  EXPECT_NE(GetVideo(streams, VIDEO_PID), nullptr);
}

TEST(TestM2TSParser, ClipWithoutAProgramMap)
{
  // A clip of null packets has no streams to tell of
  std::vector<uint8_t> nulls;
  for (size_t i = 0; i < PACKETS_PER_ALIGNED_UNIT; ++i)
  {
    nulls.insert(nulls.end(), {0x00, 0x00, 0x00, 0x00, 0x47, 0x1F, 0xFF, 0x10});
    nulls.insert(nulls.end(), TS_PAYLOAD_SIZE, 0xFF);
  }
  CTempDisc disc;
  StreamMap streams;
  EXPECT_TRUE(disc.GetStreams(nulls, streams));
  EXPECT_TRUE(streams.empty());

  // but is not a clip that cannot be opened, nor one nothing could be read of, which the demuxer
  // opens without streams
  EXPECT_FALSE(CM2TSParser::GetStreamsFromFile(disc.Root(), 2, "M2TS", streams));
  EXPECT_FALSE(disc.GetStreams({}, streams));
}

namespace
{
// The BDAV packets of a test data clip that are of the given PIDs
std::vector<uint8_t> PacketsOfClip(unsigned int clip, const std::set<unsigned int>& pids)
{
  // A UTF-8 path, as CTempDisc's, so that it opens on Windows too
  const std::string path{XBMC_REF_FILE_PATH(
      fmt::format("xbmc/filesystem/test/data/bluray/BDMV/STREAM/{:05}.m2ts", clip))};
  std::ifstream file(std::filesystem::path{std::u8string{path.begin(), path.end()}},
                     std::ios::binary);
  std::vector<uint8_t> packets;
  std::array<char, BDAV_PACKET_SIZE> packet;
  while (file.read(packet.data(), packet.size()))
  {
    const unsigned int pid{(static_cast<uint8_t>(packet[5]) & 0x1Fu) << 8 |
                           static_cast<uint8_t>(packet[6])};
    if (pids.contains(pid))
      packets.insert(packets.end(), packet.begin(), packet.end());
  }
  return packets;
}
} // namespace

TEST(TestM2TSParser, StreamsFarIntoTheClip)
{
  // The program map is looked for in the first packets only, but the streams further on: here,
  // those of clip 2 after 320 KB of graphics
  CClipBuilder clip({{ENCODING_TYPE::VIDEO_H264, VIDEO_PID},
                     {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID},
                     {ENCODING_TYPE::SUB_PG, GRAPHICS_PID}});
  for (int i = 0; i < 5; ++i)
    clip.AddPES(GRAPHICS_PID, std::vector<uint8_t>(64 * 1024));
  const std::vector<uint8_t> packets{PacketsOfClip(2, {VIDEO_PID, AUDIO_PID})};
  ASSERT_FALSE(packets.empty());
  clip.AddPackets(packets);

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->width, 1440u);
  EXPECT_EQ(video->height, 1080u);
  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 2u);
}

TEST(TestM2TSParser, ProgramMapAfterTheFirstPackets)
{
  // A clip whose program map comes later than a Blu-ray clip has it, as for one whose first tables
  // were lost: here after 1,536 null packets, past the 1,024 it is first looked for in
  std::vector<uint8_t> data;
  for (size_t i = 0; i < 1536; ++i)
  {
    data.insert(data.end(), {0x00, 0x00, 0x00, 0x00, 0x47, 0x1F, 0xFF, 0x10});
    data.insert(data.end(), TS_PAYLOAD_SIZE, 0xFF);
  }
  CClipBuilder clip(
      {{ENCODING_TYPE::VIDEO_H264, VIDEO_PID}, {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID}});
  const std::vector<uint8_t> packets{PacketsOfClip(2, {VIDEO_PID, AUDIO_PID})};
  ASSERT_FALSE(packets.empty());
  clip.AddPackets(packets);
  const std::vector<uint8_t> tablesAndStreams{clip.Finish()};
  data.insert(data.end(), tablesAndStreams.begin(), tablesAndStreams.end());

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(data, streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->width, 1440u);
  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 2u);
}

TEST(TestM2TSParser, AStreamOfAnEitSectionIsNoProgramMap)
{
  // FFmpeg makes a stream of an EIT section, which no program map lists: here one before the
  // 1,536 null packets the program map comes after. The clip is opened again to look for the map
  // all the same, and the EIT's stream is not among the clip's.
  constexpr unsigned int EIT_PID{0x12};
  // clang-format off
  const std::vector<uint8_t> eit{
      0x4E, 0xF0, 0x0F,                   // table_id (actual TS, present/following), section_length
      0x00, 0x01, 0xC1, 0x00, 0x00,       // service_id, version, section numbers
      0x00, 0x01, 0x00, 0x01,             // transport_stream_id, original_network_id
      0x00, 0x4E};                        // segment_last_section_number, last_table_id
  // clang-format on
  std::vector<uint8_t> data{BdavPacket(EIT_PID, true, 0, SectionPayload(eit))};
  for (size_t i = 0; i < 1536; ++i)
  {
    data.insert(data.end(), {0x00, 0x00, 0x00, 0x00, 0x47, 0x1F, 0xFF, 0x10});
    data.insert(data.end(), TS_PAYLOAD_SIZE, 0xFF);
  }
  CClipBuilder clip(
      {{ENCODING_TYPE::VIDEO_H264, VIDEO_PID}, {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID}});
  const std::vector<uint8_t> packets{PacketsOfClip(2, {VIDEO_PID, AUDIO_PID})};
  ASSERT_FALSE(packets.empty());
  clip.AddPackets(packets);
  const std::vector<uint8_t> tablesAndStreams{clip.Finish()};
  data.insert(data.end(), tablesAndStreams.begin(), tablesAndStreams.end());

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(data, streams));
  EXPECT_EQ(streams.size(), 2u);
  EXPECT_FALSE(streams.contains(EIT_PID));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->width, 1440u);
  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 2u);
}

TEST(TestM2TSParser, ProgramMapInTheLastPacketReadIsFound)
{
  // Or in the last of the 60,000 packets a clip is read to: here after 59,998 null packets and the
  // program association table. The packets of its streams come after that, so they are listed
  // without their details.
  std::vector<uint8_t> data;
  for (size_t i = 0; i < 59998; ++i)
  {
    data.insert(data.end(), {0x00, 0x00, 0x00, 0x00, 0x47, 0x1F, 0xFF, 0x10});
    data.insert(data.end(), TS_PAYLOAD_SIZE, 0xFF);
  }
  CClipBuilder clip(
      {{ENCODING_TYPE::VIDEO_H264, VIDEO_PID}, {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID}});
  const std::vector<uint8_t> tables{clip.Finish()};
  data.insert(data.end(), tables.begin(), tables.end());

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(data, streams));
  EXPECT_EQ(streams.size(), 2u);
  EXPECT_TRUE(streams.contains(VIDEO_PID));
  EXPECT_TRUE(streams.contains(AUDIO_PID));
}

TEST(TestM2TSParser, NothingPastTheLastPacketReadIsAnalysed)
{
  // Video that ends in the 60,000th packet, which is read, and audio that starts in the packet
  // after it, which is not
  CClipBuilder clip(
      {{ENCODING_TYPE::VIDEO_H264, VIDEO_PID}, {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID}});
  const std::vector<uint8_t> video{PacketsOfClip(2, {VIDEO_PID})};
  const std::vector<uint8_t> audio{PacketsOfClip(2, {AUDIO_PID})};
  ASSERT_FALSE(video.empty());
  ASSERT_FALSE(audio.empty());
  // After the program association table and the program map
  std::vector<uint8_t> nulls;
  for (size_t i = 2 + video.size() / BDAV_PACKET_SIZE; i < 60000; ++i)
  {
    nulls.insert(nulls.end(), {0x00, 0x00, 0x00, 0x00, 0x47, 0x1F, 0xFF, 0x10});
    nulls.insert(nulls.end(), TS_PAYLOAD_SIZE, 0xFF);
  }
  clip.AddPackets(nulls);
  clip.AddPackets(video);
  clip.AddPackets(audio);

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  const auto* videoInfo{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(videoInfo, nullptr);
  EXPECT_EQ(videoInfo->width, 1440u);
  const auto* audioInfo{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audioInfo, nullptr);
  EXPECT_EQ(audioInfo->channels, 0u);
}

TEST(TestM2TSParser, AnalysisDoesNotWaitForAStreamFFmpegHasNoCodecFor)
{
  // Interactive graphics, which FFmpeg has no codec for, so never finds details of, are listed but
  // do not keep the analysis reading once the other streams have theirs: here, before the 5.1
  // audio frames of clip 3 that follow the stereo ones of clip 2, which the audio would otherwise
  // be taken as
  CClipBuilder clip({{ENCODING_TYPE::VIDEO_H264, VIDEO_PID},
                     {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID},
                     {ENCODING_TYPE::SUB_IG, INTERACTIVE_GRAPHICS_PID}});
  clip.AddPES(INTERACTIVE_GRAPHICS_PID, std::vector<uint8_t>(1024));
  const std::vector<uint8_t> stereo{PacketsOfClip(2, {VIDEO_PID, AUDIO_PID})};
  const std::vector<uint8_t> surround{PacketsOfClip(3, {AUDIO_PID})};
  ASSERT_FALSE(stereo.empty());
  ASSERT_FALSE(surround.empty());
  clip.AddPackets(stereo);
  clip.AddPackets(surround);

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->width, 1440u);
  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 2u);
  const auto graphics{streams.find(INTERACTIVE_GRAPHICS_PID)};
  ASSERT_NE(graphics, streams.end());
  EXPECT_EQ(graphics->second->streamType, ENCODING_TYPE::SUB_IG);
}

TEST(TestM2TSParser, AnalysisDoesNotWaitForTheCoreOfTrueHd)
{
  // Nor for the AC-3 core FFmpeg makes a stream of for TrueHD, here a TrueHD stream without one
  // (clip 1's, on a PID of its own): the audio is not taken from clip 3's 5.1 frames either
  constexpr unsigned int TRUEHD_PID{0x1101};
  CClipBuilder clip(
      {{ENCODING_TYPE::AUDIO_TRUHD, TRUEHD_PID}, {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID}});
  std::vector<uint8_t> trueHd{PacketsOfClip(1, {AUDIO_PID})};
  const std::vector<uint8_t> stereo{PacketsOfClip(2, {AUDIO_PID})};
  const std::vector<uint8_t> surround{PacketsOfClip(3, {AUDIO_PID})};
  ASSERT_FALSE(trueHd.empty());
  ASSERT_FALSE(stereo.empty());
  ASSERT_FALSE(surround.empty());
  for (size_t packet = 0; packet < trueHd.size(); packet += BDAV_PACKET_SIZE)
  {
    trueHd[packet + 5] = static_cast<uint8_t>((trueHd[packet + 5] & 0xE0) | (TRUEHD_PID >> 8));
    trueHd[packet + 6] = static_cast<uint8_t>(TRUEHD_PID & 0xFF);
  }
  clip.AddPackets(trueHd);
  clip.AddPackets(stereo);
  clip.AddPackets(surround);

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  EXPECT_EQ(streams.size(), 2u);
  const auto* trueHdInfo{GetAudio(streams, TRUEHD_PID)};
  ASSERT_NE(trueHdInfo, nullptr);
  EXPECT_EQ(trueHdInfo->streamType, ENCODING_TYPE::AUDIO_TRUHD);
  EXPECT_EQ(trueHdInfo->channels, 6u);
  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 2u);
}

TEST(TestM2TSParser, AnalysisDoesNotWaitForAPidTheProgramMapDoesNotList)
{
  // Nor does a PID the program map does not list, whose packets FFmpeg would otherwise make a
  // stream of, of no codec it knows: here too, the audio is not taken from clip 3's 5.1 frames
  constexpr unsigned int UNLISTED_PID{0x1A00};
  CClipBuilder clip(
      {{ENCODING_TYPE::VIDEO_H264, VIDEO_PID}, {ENCODING_TYPE::AUDIO_AC3, AUDIO_PID}});
  clip.AddPES(UNLISTED_PID, std::vector<uint8_t>(1024));
  const std::vector<uint8_t> stereo{PacketsOfClip(2, {VIDEO_PID, AUDIO_PID})};
  const std::vector<uint8_t> surround{PacketsOfClip(3, {AUDIO_PID})};
  ASSERT_FALSE(stereo.empty());
  ASSERT_FALSE(surround.empty());
  clip.AddPackets(stereo);
  clip.AddPackets(surround);

  StreamMap streams;
  ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  EXPECT_EQ(streams.size(), 2u);
  EXPECT_FALSE(streams.contains(UNLISTED_PID));
  const auto* audio{GetAudio(streams, AUDIO_PID)};
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(audio->channels, 2u);
}

namespace
{
// clang-format off
// FATE's hevc/hdr10_plus_h265_sample.hevc (https://fate-suite.ffmpeg.org): the HDR10+ metadata of
// its prefix SEI, from the country code on
const std::vector<uint8_t> HDR10PLUS_T35 = {
    0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04, 0x01, 0x40, 0x00, 0x0C, 0x80, 0x1A,
    0x18, 0x0B, 0x36, 0x05, 0x50, 0x00, 0x7F, 0xA4, 0x08, 0x00, 0x78, 0x28,
    0x2D, 0xF0, 0x50, 0x03, 0xFC, 0xC8, 0x01, 0x19, 0x90, 0x14, 0xF2, 0x58,
    0x19, 0x02, 0xD0, 0x1C, 0xEA, 0xF8, 0x1E, 0x7B, 0x18, 0x2D, 0xF0, 0x01,
    0x40, 0x00, 0x00, 0x24, 0x66, 0x33, 0x53, 0x36, 0x6A, 0x00, 0x99, 0xAC,
    0xDC, 0xCF, 0x9A, 0x40,
};
// clang-format on

// SEI messages: an ITU-T T.35 one, mastering display colour volume (type 137) of 24 bytes, and
// content light level (type 144) of 4 bytes
std::vector<uint8_t> T35Message(const std::vector<uint8_t>& t35)
{
  std::vector<uint8_t> message{0x04, static_cast<uint8_t>(t35.size())};
  message.insert(message.end(), t35.begin(), t35.end());
  return message;
}
std::vector<uint8_t> MasteringDisplayMessage()
{
  std::vector<uint8_t> message{0x89, 0x18};
  message.insert(message.end(), 24, 0x10);
  return message;
}
std::vector<uint8_t> ContentLightLevelMessage()
{
  return {0x90, 0x04, 0x03, 0xE8, 0x01, 0x90};
}

// An HEVC SEI unit of these messages
std::vector<uint8_t> SeiUnit(const std::vector<uint8_t>& header,
                             const std::vector<std::vector<uint8_t>>& messages)
{
  std::vector<uint8_t> rbsp;
  for (const auto& message : messages)
    rbsp.insert(rbsp.end(), message.begin(), message.end());
  rbsp.push_back(0x80);
  return MakeNal(header, rbsp);
}

// Whether the parser takes an HEVC clip of one SEI unit of these messages for HDR10+
bool IsHdr10Plus(const std::vector<uint8_t>& header,
                 const std::vector<std::vector<uint8_t>>& messages)
{
  CClipBuilder clip({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID}});
  clip.AddPES(VIDEO_PID, SeiUnit(header, messages));

  StreamMap streams;
  EXPECT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  EXPECT_NE(video, nullptr);
  return video && video->hdr10Plus;
}

const std::vector<uint8_t> PREFIX_SEI{0x4E, 0x01};
const std::vector<uint8_t> SUFFIX_SEI{0x50, 0x01};
} // namespace

TEST(TestM2TSParser, Hdr10PlusIsTakenAsFromAFile)
{
  // As FFmpeg's decoders take it for the same stream in a file: from a prefix SEI, at any position
  EXPECT_TRUE(IsHdr10Plus(PREFIX_SEI, {T35Message(HDR10PLUS_T35)}));
  EXPECT_TRUE(IsHdr10Plus(PREFIX_SEI, {MasteringDisplayMessage(), T35Message(HDR10PLUS_T35)}));

  // not from a suffix SEI
  EXPECT_FALSE(IsHdr10Plus(SUFFIX_SEI, {T35Message(HDR10PLUS_T35)}));

  // nor from a prefix SEI whose header FFmpeg's decoder rejects: of temporal id plus 1 of 0, with
  // the forbidden bit, or of layer 63
  EXPECT_FALSE(IsHdr10Plus({0x4E, 0x00}, {T35Message(HDR10PLUS_T35)}));
  EXPECT_FALSE(IsHdr10Plus({0xCE, 0x01}, {T35Message(HDR10PLUS_T35)}));
  EXPECT_FALSE(IsHdr10Plus({0x4F, 0xF9}, {T35Message(HDR10PLUS_T35)}));

  // nor another of Samsung's applications
  std::vector<uint8_t> t35{HDR10PLUS_T35};
  t35[5] = 0x05;
  EXPECT_FALSE(IsHdr10Plus(PREFIX_SEI, {T35Message(t35)}));

  // nor metadata libavutil doesn't read: here, without processing windows
  t35 = HDR10PLUS_T35;
  t35[7] = 0x00;
  EXPECT_FALSE(IsHdr10Plus(PREFIX_SEI, {T35Message(t35)}));
}

namespace
{
// The details the parser reads from a clip of one PES of these NAL units
TSVideoStreamInfo VideoOf(ENCODING_TYPE type, const std::vector<std::vector<uint8_t>>& nals)
{
  std::vector<uint8_t> pes;
  for (const auto& nal : nals)
    pes.insert(pes.end(), nal.begin(), nal.end());

  CClipBuilder clip({{type, VIDEO_PID}});
  clip.AddPES(VIDEO_PID, pes);

  StreamMap streams;
  EXPECT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  EXPECT_NE(video, nullptr);
  return video ? *video : TSVideoStreamInfo{};
}
} // namespace

TEST(TestM2TSParser, Hdr10MetadataIsAMasteringDisplayColourVolume)
{
  const auto isHdr10 = [](const std::vector<std::vector<uint8_t>>& messages)
  { return VideoOf(ENCODING_TYPE::VIDEO_HEVC, {SeiUnit(PREFIX_SEI, messages)}).hdr10; };

  // As the scan of the same stream in a file takes it (CDVDDemuxFFmpeg::DetermineHdrType): from a
  // mastering display colour volume, at any position, not from a content light level alone
  EXPECT_TRUE(isHdr10({MasteringDisplayMessage()}));
  EXPECT_TRUE(isHdr10({ContentLightLevelMessage(), MasteringDisplayMessage()}));
  EXPECT_FALSE(isHdr10({ContentLightLevelMessage()}));

  // nor one of fewer than the 24 bytes of metadata FFmpeg's decoder reads, empty or not
  std::vector<uint8_t> shorter{MasteringDisplayMessage()};
  shorter[1] = 23;
  shorter.pop_back();
  EXPECT_FALSE(isHdr10({shorter}));
  EXPECT_FALSE(isHdr10({std::vector<uint8_t>{0x89, 0x00}}));

  // nor one of a suffix SEI, whose messages FFmpeg's decoder skips but for the decoded picture
  // hash, or of a prefix SEI whose header it rejects (see Hdr10PlusIsTakenAsFromAFile)
  const auto isHdr10In = [](const std::vector<uint8_t>& header)
  {
    return VideoOf(ENCODING_TYPE::VIDEO_HEVC, {SeiUnit(header, {MasteringDisplayMessage()})}).hdr10;
  };
  EXPECT_FALSE(isHdr10In(SUFFIX_SEI));
  EXPECT_FALSE(isHdr10In({0x4E, 0x00}));
  EXPECT_FALSE(isHdr10In({0xCE, 0x01}));
  EXPECT_FALSE(isHdr10In({0x4F, 0xF9}));
}

TEST(TestM2TSParser, NalUnitHeadersTellTheStream)
{
  using enum ENCODING_TYPE;

  // An HEVC unit of a layer above the base layer is of an enhancement layer
  EXPECT_TRUE(VideoOf(VIDEO_HEVC, {MakeNal({0x02, 0x09}, {0xAF, 0x80})}).isEnhancementLayer);
  EXPECT_FALSE(VideoOf(VIDEO_HEVC, {MakeNal({0x02, 0x01}, {0xAF, 0x80})}).isEnhancementLayer);

  // Dolby Vision's RPU and enhancement layer units, after another unit
  EXPECT_TRUE(VideoOf(VIDEO_HEVC, {MakeNal({0x02, 0x01}, {0xAF, 0x80}),
                                   MakeNal({0x7C, 0x01}, {0x19, 0x08, 0x09})})
                  .dolbyVision);
  EXPECT_TRUE(VideoOf(VIDEO_HEVC, {MakeNal({0x7E, 0x01}, {0x0C, 0x08, 0x09})}).dolbyVision);
  EXPECT_FALSE(VideoOf(VIDEO_HEVC, {MakeNal({0x02, 0x01}, {0xAF, 0x80})}).dolbyVision);

  // An H.264 MVC slice extension, whose svc_extension_flag is 0, and not an SVC one
  EXPECT_TRUE(VideoOf(VIDEO_H264, {MakeNal({0x74}, {0x00, 0x00, 0x00, 0x88})}).is3d);
  EXPECT_FALSE(VideoOf(VIDEO_H264, {MakeNal({0x74}, {0x80, 0x00, 0x00, 0x88})}).is3d);
}

namespace
{
// Writes an RBSP: fields of so many bits, and Exp-Golomb codes
class CBitWriter
{
public:
  CBitWriter& Bits(uint64_t value, unsigned int count)
  {
    for (unsigned int i = count; i > 0; --i)
    {
      if (m_bits % 8 == 0)
        m_bytes.push_back(0);
      if (i <= 64 && ((value >> (i - 1)) & 1) == 1)
        m_bytes.back() |= static_cast<uint8_t>(0x80 >> (m_bits % 8));
      ++m_bits;
    }
    return *this;
  }
  CBitWriter& Flag(bool flag) { return Bits(flag ? 1 : 0, 1); }
  CBitWriter& UE(uint32_t value)
  {
    const uint64_t code{uint64_t{value} + 1};
    const auto length{static_cast<unsigned int>(std::bit_width(code))};
    return Bits(0, length - 1).Bits(code, length);
  }
  CBitWriter& SE(int32_t value)
  {
    return UE(value > 0 ? 2 * static_cast<uint32_t>(value) - 1 : 2 * static_cast<uint32_t>(-value));
  }

  // With the RBSP's trailing bits
  std::vector<uint8_t> Rbsp()
  {
    Bits(1, 1);
    Bits(0, (8 - m_bits % 8) % 8);
    return m_bytes;
  }

private:
  std::vector<uint8_t> m_bytes;
  size_t m_bits{0};
};

// A short-term reference picture set of a sequence parameter set: coded explicitly, with so many
// negative and positive pictures, or predicted from the set before it, with the
// used_by_curr_pic_flag and use_delta_flag of each delta POC of that set and of that set itself
struct ShortTermSet
{
  unsigned int negative{0};
  unsigned int positive{0};
  std::vector<std::pair<bool, bool>> predicted;
  // abs_delta_rps_minus1 of a predicted set, and delta_poc_s0_minus1 of the first picture of an
  // explicit one, of the values FFmpeg's decoder takes up to 32767
  unsigned int deltaRpsMinus1{2};
  unsigned int firstDeltaPocMinus1{1};
};
ShortTermSet Explicit(unsigned int negative, unsigned int positive)
{
  ShortTermSet set;
  set.negative = negative;
  set.positive = positive;
  return set;
}
ShortTermSet Predicted(const std::vector<std::pair<bool, bool>>& flags)
{
  ShortTermSet set;
  set.predicted = flags;
  return set;
}

// The sequence parameter set of an HEVC stream, as H.265 7.3.2.2.1 codes it. What the parser
// skips has values other than zero, so that skipping too little of it shows.
struct Sps
{
  unsigned int subLayers{1};
  bool subLayerProfilesAndLevels{false};
  unsigned int id{0};
  unsigned int chromaFormatIdc{1};
  unsigned int width{1920};
  unsigned int height{1080};
  // left, right, top and bottom, in chroma samples
  std::optional<std::array<unsigned int, 4>> conformanceWindow;
  unsigned int bitDepth{10};
  // Of the luma's depth where not given
  std::optional<unsigned int> chromaBitDepth;
  unsigned int log2MaxPocLsb{8};
  bool scalingLists{false};
  bool pcm{false};
  std::vector<ShortTermSet> shortTermSets;
  unsigned int longTermPictures{0};
  bool vui{true};
  std::optional<unsigned int> aspectRatioIdc{1};
  std::pair<unsigned int, unsigned int> extendedSar{0, 0};
  std::optional<unsigned int> transfer{TRANSFER_PQ};

  static void ProfileAndLevel(CBitWriter& w)
  {
    // Main 10, progressive, level 5 (not 5.1, whose last two bits and the SPS id after them read
    // as one Exp-Golomb code, which would hide a reader two bits behind)
    w.Bits(0, 2).Flag(false).Bits(2, 5).Bits(0x20000000, 32).Bits(0b1011, 4).Bits(0, 43);
    w.Flag(false).Bits(150, 8);
  }

  std::vector<uint8_t> Rbsp() const
  {
    CBitWriter w;
    w.Bits(0, 4).Bits(subLayers - 1, 3).Flag(true); // VPS id, sub-layers, temporal id nesting
    ProfileAndLevel(w);
    for (unsigned int i = 1; i < subLayers; ++i)
      w.Flag(subLayerProfilesAndLevels).Flag(subLayerProfilesAndLevels);
    if (subLayers > 1)
      w.Bits(0, 2 * (9 - subLayers));
    for (unsigned int i = 1; i < subLayers && subLayerProfilesAndLevels; ++i)
      ProfileAndLevel(w);

    w.UE(id).UE(chromaFormatIdc);
    if (chromaFormatIdc == 3)
      w.Flag(false); // separate_colour_plane_flag
    w.UE(width).UE(height).Flag(conformanceWindow.has_value());
    if (conformanceWindow)
    {
      for (const unsigned int offset : *conformanceWindow)
        w.UE(offset);
    }
    w.UE(bitDepth - 8).UE(chromaBitDepth.value_or(bitDepth) - 8).UE(log2MaxPocLsb - 4);
    w.Flag(true); // sub-layer ordering info of each
    for (unsigned int i = 0; i < subLayers; ++i)
      w.UE(4).UE(2).UE(1);
    w.UE(0).UE(3).UE(0).UE(3).UE(1).UE(1); // block sizes and transform hierarchy depths

    w.Flag(scalingLists);
    if (scalingLists)
    {
      w.Flag(true); // sps_scaling_list_data_present_flag
      for (unsigned int sizeId = 0; sizeId < 4; ++sizeId)
      {
        for (unsigned int matrixId = 0; matrixId < 6; matrixId += sizeId == 3 ? 3 : 1)
        {
          // The first matrix of each size coded, the others predicted from the one before
          w.Flag(matrixId == 0);
          if (matrixId != 0)
          {
            w.UE(1);
            continue;
          }
          if (sizeId > 1)
            w.SE(-3);
          for (unsigned int i = 0; i < std::min(64u, 1u << (4 + 2 * sizeId)); ++i)
            w.SE(static_cast<int32_t>(i % 5) - 2);
        }
      }
    }

    w.Flag(true).Flag(true).Flag(pcm); // AMP, SAO
    if (pcm)
      w.Bits(7, 4).Bits(7, 4).UE(1).UE(1).Flag(true);

    w.UE(static_cast<uint32_t>(shortTermSets.size()));
    for (size_t i = 0; i < shortTermSets.size(); ++i)
    {
      const ShortTermSet& set{shortTermSets[i]};
      if (i > 0)
        w.Flag(!set.predicted.empty()); // inter_ref_pic_set_prediction_flag
      if (!set.predicted.empty())
      {
        w.Flag(true).UE(set.deltaRpsMinus1); // delta_rps_sign, abs_delta_rps_minus1
        for (const auto& [used, useDelta] : set.predicted)
        {
          w.Flag(used);
          if (!used)
            w.Flag(useDelta);
        }
        continue;
      }
      w.UE(set.negative).UE(set.positive);
      for (unsigned int j = 0; j < set.negative + set.positive; ++j)
        w.UE(j == 0 ? set.firstDeltaPocMinus1 : j + 1).Flag(true);
    }

    w.Flag(longTermPictures > 0);
    if (longTermPictures > 0)
    {
      w.UE(longTermPictures);
      for (unsigned int i = 0; i < longTermPictures; ++i)
        w.Bits(5 + 16 * i, log2MaxPocLsb).Flag(true);
    }
    w.Flag(true).Flag(true); // temporal MVP, strong intra smoothing

    w.Flag(vui);
    if (vui)
    {
      w.Flag(aspectRatioIdc.has_value());
      if (aspectRatioIdc)
      {
        w.Bits(*aspectRatioIdc, 8);
        if (*aspectRatioIdc == 255)
          w.Bits(extendedSar.first, 16).Bits(extendedSar.second, 16);
      }
      w.Flag(true).Flag(true); // overscan info, overscan appropriate
      w.Flag(true).Bits(5, 3).Flag(true).Flag(transfer.has_value()); // video signal type
      if (transfer)
        w.Bits(9, 8).Bits(*transfer, 8).Bits(9, 8);
      // No chroma location, field or frame information, default display window, timing nor
      // bitstream restrictions
      w.Bits(0, 7);
    }
    w.Flag(false); // sps_extension_present_flag
    return w.Rbsp();
  }

  std::vector<uint8_t> Nal(unsigned int layerId = 0) const
  {
    return MakeNal({static_cast<uint8_t>((33 << 1) | (layerId >> 5)),
                    static_cast<uint8_t>(((layerId & 0x1F) << 3) | 1)},
                   Rbsp());
  }
};

TSVideoStreamInfo VideoOf(const Sps& sps)
{
  return VideoOf(ENCODING_TYPE::VIDEO_HEVC, {sps.Nal()});
}
} // namespace

TEST(TestM2TSParser, HevcDetailsAreThoseOfItsSequenceParameterSet)
{
  // As FFmpeg's decoder exports them: the frame size, bit depth, sample aspect ratio and transfer
  Sps sps;
  sps.width = 3840;
  sps.height = 2160;
  auto video{VideoOf(sps)};
  EXPECT_EQ(video.width, 3840u);
  EXPECT_EQ(video.height, 2160u);
  EXPECT_EQ(video.bitDepth, 10u);
  EXPECT_FLOAT_EQ(video.sampleAspectRatio, 1.0f);
  EXPECT_EQ(video.transferCharacteristics, TRANSFER_PQ);

  // The frame size is that of the conformance window, whose offsets are in chroma samples
  sps.width = 1920;
  sps.height = 1088;
  sps.conformanceWindow = {0, 0, 0, 4};
  video = VideoOf(sps);
  EXPECT_EQ(video.width, 1920u);
  EXPECT_EQ(video.height, 1080u);
  sps.chromaFormatIdc = 2; // 4:2:2, of half the width only
  sps.conformanceWindow = {0, 8, 0, 4};
  video = VideoOf(sps);
  EXPECT_EQ(video.width, 1904u);
  EXPECT_EQ(video.height, 1084u);
  sps.chromaFormatIdc = 3; // 4:4:4
  video = VideoOf(sps);
  EXPECT_EQ(video.width, 1912u);
  EXPECT_EQ(video.height, 1084u);
  sps.chromaFormatIdc = 0; // 4:0:0, whose chroma depth FFmpeg's decoder does not compare
  sps.chromaBitDepth = 8;
  video = VideoOf(sps);
  EXPECT_EQ(video.width, 1912u);
  EXPECT_EQ(video.height, 1084u);
  EXPECT_EQ(video.bitDepth, 10u);
  sps.chromaBitDepth.reset();
  sps.chromaFormatIdc = 1;

  // with the whole of the left offset, whatever the bit depth, as FFmpeg 9.0 reports a stream
  // cropped so (hevc_metadata=crop_left=24): 1896
  sps.conformanceWindow = {12, 0, 0, 0};
  EXPECT_EQ(VideoOf(sps).width, 1896u);
  sps.bitDepth = 8;
  video = VideoOf(sps);
  EXPECT_EQ(video.width, 1896u);
  EXPECT_EQ(video.bitDepth, 8u);
  sps.bitDepth = 10;

  // and the whole picture where the window would leave none of it
  sps.conformanceWindow = {0, 0, 300, 244};
  EXPECT_EQ(VideoOf(sps).height, 1088u);
  sps.conformanceWindow.reset();

  // A sample aspect ratio given by its value, and none of an index without one, nor of a value
  // FFmpeg's decoder takes for invalid
  sps.aspectRatioIdc = 255;
  sps.extendedSar = {4, 3};
  EXPECT_FLOAT_EQ(VideoOf(sps).sampleAspectRatio, 4.0f / 3.0f);
  sps.extendedSar = {4, 0};
  EXPECT_EQ(VideoOf(sps).sampleAspectRatio, 0.0f);
  sps.aspectRatioIdc = 17;
  EXPECT_EQ(VideoOf(sps).sampleAspectRatio, 0.0f);
  sps.aspectRatioIdc = 14;
  EXPECT_FLOAT_EQ(VideoOf(sps).sampleAspectRatio, 4.0f / 3.0f);
  sps.aspectRatioIdc.reset();
  EXPECT_EQ(VideoOf(sps).sampleAspectRatio, 0.0f);
  sps.aspectRatioIdc = 1;

  // Transfer characteristics FFmpeg has no name for are unspecified, as are none
  sps.transfer = 200;
  EXPECT_EQ(VideoOf(sps).transferCharacteristics, TRANSFER_UNSPECIFIED);
  sps.transfer.reset();
  EXPECT_EQ(VideoOf(sps).transferCharacteristics, TRANSFER_UNSPECIFIED);
  sps.transfer = TRANSFER_HLG;
  EXPECT_EQ(VideoOf(sps).transferCharacteristics, TRANSFER_HLG);

  // Without video usability information, neither
  sps.vui = false;
  video = VideoOf(sps);
  EXPECT_EQ(video.width, 1920u);
  EXPECT_EQ(video.bitDepth, 10u);
  EXPECT_EQ(video.sampleAspectRatio, 0.0f);
  EXPECT_EQ(video.transferCharacteristics, TRANSFER_UNSPECIFIED);
}

TEST(TestM2TSParser, HevcSequenceParameterSetIsReadToItsVideoUsabilityInformation)
{
  // Past every part of it whose length varies
  Sps sps;
  sps.subLayers = 3;
  sps.subLayerProfilesAndLevels = true;
  sps.chromaFormatIdc = 3;
  sps.conformanceWindow = {0, 0, 0, 8};
  sps.scalingLists = true;
  sps.pcm = true;
  // Each predicted set has the delta POCs of the one before it used, or used to predict another
  sps.shortTermSets = {Explicit(2, 1),
                       Predicted({{true, false}, {false, true}, {false, false}, {true, false}}),
                       Predicted({{false, false}, {false, false}, {true, false}, {false, true}}),
                       Predicted({{true, false}, {false, true}, {true, false}}),
                       Explicit(0, 0),
                       Predicted({{false, false}})};
  sps.log2MaxPocLsb = 9;
  sps.longTermPictures = 3;
  sps.aspectRatioIdc = 255;
  sps.extendedSar = {40, 33};
  sps.transfer = TRANSFER_HLG;
  const auto video{VideoOf(sps)};
  EXPECT_EQ(video.width, 1920u);
  EXPECT_EQ(video.height, 1072u);
  EXPECT_EQ(video.bitDepth, 10u);
  EXPECT_FLOAT_EQ(video.sampleAspectRatio, 40.0f / 33.0f);
  EXPECT_EQ(video.transferCharacteristics, TRANSFER_HLG);
}

TEST(TestM2TSParser, HevcSequenceParameterSetsNotTaken)
{
  const Sps sps;

  // One of a layer above the base layer, which FFmpeg's decoder does not take for the stream
  auto video{VideoOf(ENCODING_TYPE::VIDEO_HEVC, {sps.Nal(1)})};
  EXPECT_TRUE(video.isEnhancementLayer);
  EXPECT_EQ(video.width, 0u);

  // One that ends before its video usability information does: nothing of it
  std::vector<uint8_t> rbsp{sps.Rbsp()};
  rbsp.resize(rbsp.size() - 3);
  video = VideoOf(ENCODING_TYPE::VIDEO_HEVC, {MakeNal({0x42, 0x01}, rbsp)});
  EXPECT_EQ(video.width, 0u);
  EXPECT_EQ(video.bitDepth, 0u);
  EXPECT_EQ(video.transferCharacteristics, TRANSFER_UNSPECIFIED);

  // Nor one FFmpeg's decoder doesn't read: with the forbidden bit, or of temporal id plus 1 of 0
  EXPECT_EQ(VideoOf(ENCODING_TYPE::VIDEO_HEVC, {MakeNal({0xC2, 0x01}, sps.Rbsp())}).width, 0u);
  EXPECT_EQ(VideoOf(ENCODING_TYPE::VIDEO_HEVC, {MakeNal({0x42, 0x00}, sps.Rbsp())}).width, 0u);

  // Nor are the details FFmpeg has for a stream without one, which were given placeholders
  video = VideoOf(ENCODING_TYPE::VIDEO_HEVC, {MakeNal({0x02, 0x01}, {0xAF, 0x80})});
  EXPECT_EQ(video.width, 0u);
  EXPECT_EQ(video.height, 0u);
  EXPECT_EQ(video.bitDepth, 0u);
  EXPECT_EQ(video.sampleAspectRatio, 0.0f);
  EXPECT_EQ(video.transferCharacteristics, TRANSFER_UNSPECIFIED);

  // Nor one with a reference picture set whose offset FFmpeg's decoder rejects, predicted from
  // another or explicit, and at the limit 32767 is taken
  Sps offset;
  offset.shortTermSets = {Explicit(1, 0), Predicted({{true, false}, {false, false}})};
  offset.shortTermSets[1].deltaRpsMinus1 = 32768;
  EXPECT_EQ(VideoOf(offset).width, 0u);
  offset.shortTermSets[1].deltaRpsMinus1 = 32767;
  EXPECT_EQ(VideoOf(offset).width, 1920u);
  offset.shortTermSets = {Explicit(1, 0)};
  offset.shortTermSets[0].firstDeltaPocMinus1 = 32768;
  EXPECT_EQ(VideoOf(offset).width, 0u);
  offset.shortTermSets[0].firstDeltaPocMinus1 = 32767;
  EXPECT_EQ(VideoOf(offset).width, 1920u);
}

TEST(TestM2TSParser, HevcStreamIsScannedToASequenceParameterSetThatIsTaken)
{
  // An access unit with a set that is not taken does not end the scan of the stream: one of a layer
  // above the base layer, one that cannot be read, one with the forbidden bit, one of an id above
  // 15, or one whose chroma depth is not its luma's, then the next access unit's. Each access unit
  // has a first slice, so that FFmpeg's parser hands it over as a packet of its own. The sets not
  // taken are of another size, which shows if one is taken.
  const Sps sps;
  Sps other;
  other.width = 1280;
  other.height = 720;
  std::vector<uint8_t> unreadable{other.Rbsp()};
  unreadable.resize(unreadable.size() - 3);
  Sps outOfRange{other};
  outOfRange.id = 16;
  Sps differentDepths{other};
  differentDepths.chromaBitDepth = 8;
  const std::vector<uint8_t> slice{MakeNal({0x02, 0x01}, {0xAF, 0x80})};
  for (const auto& notTaken :
       {other.Nal(1), MakeNal({0x42, 0x01}, unreadable), MakeNal({0xC2, 0x01}, other.Rbsp()),
        outOfRange.Nal(), differentDepths.Nal()})
  {
    CClipBuilder clip({{ENCODING_TYPE::VIDEO_HEVC, VIDEO_PID}});
    for (const auto& parameterSet : {notTaken, sps.Nal()})
    {
      std::vector<uint8_t> accessUnit{parameterSet};
      accessUnit.insert(accessUnit.end(), slice.begin(), slice.end());
      clip.AddPES(VIDEO_PID, accessUnit);
    }

    StreamMap streams;
    ASSERT_TRUE(CTempDisc().GetStreams(clip.Finish(), streams));
    const auto* video{GetVideo(streams, VIDEO_PID)};
    ASSERT_NE(video, nullptr);
    EXPECT_EQ(video->width, 1920u);
    EXPECT_EQ(video->height, 1080u);
    EXPECT_EQ(video->bitDepth, 10u);
    EXPECT_EQ(video->transferCharacteristics, TRANSFER_PQ);
  }
}

namespace
{
// Whether GetStreams() takes the video of a playlist for 3D, whose stereo clip has these streams
bool Is3D(const std::vector<ClipStream>& stereoStreams)
{
  CTempDisc disc;

  CClipBuilder main({{ENCODING_TYPE::VIDEO_H264, VIDEO_PID}});
  main.AddPES(VIDEO_PID, MakeNal({0x09}, {0xF0})); // access unit delimiter
  disc.Write(1, main.Finish());
  disc.Write(2, CClipBuilder(stereoStreams).Finish());

  BlurayPlaylistInformation playlist;
  PlayItemInformation& playItem{playlist.playItems.emplace_back()};
  playItem.angleClips.emplace_back(1, "M2TS");
  playItem.outTime = 60s;
  playlist.extensionSubPlayItems.emplace_back().clips.emplace_back(2, "M2TS");

  CURL url;
  url.SetProtocol("bluray");
  url.SetHostName(disc.Root());
  StreamMap streams;
  EXPECT_TRUE(CM2TSParser::GetStreams(url, playlist, streams));
  const auto* video{GetVideo(streams, VIDEO_PID)};
  EXPECT_NE(video, nullptr);
  return video && video->is3d;
}
} // namespace

TEST(TestM2TSParser, StereoClipOfTheSecondView)
{
  // The second view, whose type its registration descriptor hides from FFmpeg, as on a disc
  EXPECT_TRUE(Is3D({{ENCODING_TYPE::VIDEO_H264_MVC, SECOND_VIEW_PID}}));

  // Not a stereo clip of graphics alone
  EXPECT_FALSE(Is3D({{ENCODING_TYPE::SUB_PG, GRAPHICS_PID}}));
}
