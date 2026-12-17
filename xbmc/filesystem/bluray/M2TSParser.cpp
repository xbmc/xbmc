/*
 *  Copyright (C) 2025-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "M2TSParser.h"

#include "ByteHelpers.h"
#include "PlaylistStructure.h"
#include "URL.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/File.h"
#include "utils/BitStream/BitReader.h"
#include "utils/BitStream/ItuT35.h"
#include "utils/BitStream/NalUnits.h"
#include "utils/BitStream/SeiMessages.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

namespace XFILE
{
namespace
{
constexpr int BDAV_PACKET_SIZE{192};

// The most of a clip FFmpeg is given each time it is opened (see CClipReader::Open): 60000 BDAV
// packets. A VFS that buffers can read a little past it. Most clips need far less before every
// stream can be analysed, but a stream that never can (eg. one with no packets near the start)
// would otherwise have the whole clip, of several GB, read.
constexpr int64_t MAX_BYTES_TO_READ{60000 * BDAV_PACKET_SIZE};

// What FFmpeg reads through: a few reads for most clips, rather than one per packet over a network
constexpr int READ_BUFFER_SIZE{1024 * BDAV_PACKET_SIZE};

// How far into a clip its program map is looked for, which a Blu-ray clip has in its first
// packets. FFmpeg's MPEG-TS demuxer allocates a buffer of this size up front, to keep what it reads
// for the program map and start the clip over after it.
constexpr int64_t PROGRAM_MAP_PROBE_SIZE{READ_BUFFER_SIZE};

// The size of a Blu-ray's graphics plane, given to its graphics streams (see ReadClip)
constexpr int GRAPHICS_PLANE_WIDTH{1920};
constexpr int GRAPHICS_PLANE_HEIGHT{1080};

// What HEVC streams are given in place of the details of their sequence parameter set (see
// ReadClip)
constexpr int HEVC_PLACEHOLDER_WIDTH{1920};
constexpr int HEVC_PLACEHOLDER_HEIGHT{1080};
constexpr AVPixelFormat HEVC_PLACEHOLDER_FORMAT{AV_PIX_FMT_YUV420P10};

// H264/H265
enum class VideoCodec : uint8_t
{
  H264,
  H265
};

constexpr unsigned int H264_NAL_SEI = 6;
constexpr unsigned int H264_NAL_SPS = 7;
constexpr unsigned int H264_PREFIX_NAL_UNIT = 14;
constexpr unsigned int H264_NAL_SUBSET_SPS = 15;
constexpr unsigned int H264_CODED_SLICE_EXTENSION = 20;
constexpr unsigned int H264_CODED_SLICE_EXTENSION_FOR_DEPTH_VIEW = 21;
constexpr unsigned int H265_NAL_SPS = 33;
constexpr unsigned int H265_NAL_SEI_PREFIX = 39;
constexpr unsigned int H265_NAL_SEI_SUFFIX = 40;
constexpr unsigned int DOLBY_VISION_RPU = 62;
constexpr unsigned int DOLBY_VISION_EL = 63;
constexpr unsigned int DOLBY_VISION_RPU_HEADER = 0x7C01;
constexpr unsigned int DOLBY_VISION_EL_HEADER = 0x7E01;

// The sample aspect ratios of aspect_ratio_idc 0 to 16 (H.265 table E.1), and the value that
// gives one explicitly
// clang-format off
constexpr std::array<AVRational, 17> SAMPLE_ASPECT_RATIOS{{
    {0, 1}, {1, 1}, {12, 11}, {10, 11}, {16, 11}, {40, 33}, {24, 11}, {20, 11}, {32, 11},
    {80, 33}, {18, 11}, {15, 11}, {64, 33}, {160, 99}, {4, 3}, {3, 2}, {2, 1}}};
// clang-format on
constexpr unsigned int H265_EXTENDED_SAR = 255;

constexpr unsigned int SEI_PAYLOAD_REGISTERED_ITU_T_T35 = 4;
constexpr unsigned int SEI_PAYLOAD_UNREGISTERED = 5;
constexpr unsigned int SEI_PAYLOAD_MASTERING_DISPLAY_COLOUR_VOLUME = 137;

inline constexpr std::array DOLBY_VISION_PROFILE_7_UUID = {
    std::byte{0x17}, std::byte{0xFC}, std::byte{0x11}, std::byte{0xB4},
    std::byte{0x2D}, std::byte{0xE2}, std::byte{0x4E}, std::byte{0x96},
    std::byte{0xA9}, std::byte{0xA4}, std::byte{0x23}, std::byte{0xE0},
    std::byte{0xD9}, std::byte{0x01}, std::byte{0x68}, std::byte{0xE9}};

bool IsVideoStream(ENCODING_TYPE streamType)
{
  using enum ENCODING_TYPE;
  return streamType == VIDEO_HEVC || streamType == VIDEO_H264 || streamType == VIDEO_H264_MVC ||
         streamType == VIDEO_MPEG2 || streamType == VIDEO_VC1;
}

bool IsAudioStream(ENCODING_TYPE streamType)
{
  using enum ENCODING_TYPE;
  return streamType == AUDIO_LPCM || streamType == AUDIO_AC3 || streamType == AUDIO_DTS ||
         streamType == AUDIO_TRUHD || streamType == AUDIO_AC3PLUS || streamType == AUDIO_DTSHD ||
         streamType == AUDIO_DTSHD_MASTER || streamType == AUDIO_AC3PLUS_SECONDARY ||
         streamType == AUDIO_DTSHD_SECONDARY;
}

bool IsSubtitleStream(ENCODING_TYPE streamType)
{
  using enum ENCODING_TYPE;
  return streamType == SUB_PG;
}

std::string GetStreamTypeName(ENCODING_TYPE streamType)
{
  switch (streamType)
  {
    using enum ENCODING_TYPE;
    case VIDEO_MPEG2:
      return "MPEG-2 Video";
    case VIDEO_H264:
      return "H.264/AVC Video";
    case VIDEO_H264_MVC:
      return "H.264/MVC Video";
    case VIDEO_VC1:
      return "VC-1 Video";
    case VIDEO_HEVC:
      return "H.265/HEVC Video";
    case AUDIO_LPCM:
      return "HDMV LPCM Audio";
    case AUDIO_AC3:
      return "AC-3 Audio";
    case AUDIO_DTS:
      return "DTS Audio";
    case AUDIO_TRUHD:
      return "TrueHD Audio";
    case AUDIO_AC3PLUS:
      return "EAC-3 Audio";
    case AUDIO_DTSHD:
      return "DTS-HD Audio";
    case AUDIO_DTSHD_MASTER:
      return "DTS-HD Master Audio";
    case AUDIO_AC3PLUS_SECONDARY:
      return "EAC-3 Audio (Secondary)";
    case AUDIO_DTSHD_SECONDARY:
      return "DTS-HD Audio (Secondary)";
    case SUB_PG:
      return "HDMV PGS Subtitles";
    case SUB_IG:
      return "HDMV Interactive Graphics";
    case SUB_TEXT:
      return "Text Subtitles";
    default:
    {
      const std::string unknown{
          fmt::format("Unknown (0x{:02x})", static_cast<unsigned int>(streamType))};
      return unknown;
    }
  }
}

// The stream type the program map gives a stream. FFmpeg keeps it as the codec tag, unless the
// stream has a registration descriptor, whose format identifier replaces it - on a Blu-ray, that
// is each video, AC-3, E-AC-3 and TrueHD stream ("HDMV" or "AC-3"). The type of those is told
// from the codec, which cannot tell the second view of 3D video (0x20) from H.264, nor secondary
// E-AC-3 (0xA1) from primary. Neither is needed of it: the playlist gives each stream's type.
ENCODING_TYPE GetStreamType(const AVCodecParameters& codecParameters)
{
  if (codecParameters.codec_tag > 0 && codecParameters.codec_tag <= 0xFF)
    return static_cast<ENCODING_TYPE>(codecParameters.codec_tag);

  switch (codecParameters.codec_id)
  {
    using enum ENCODING_TYPE;
    case AV_CODEC_ID_MPEG2VIDEO:
      return VIDEO_MPEG2;
    case AV_CODEC_ID_H264:
      return VIDEO_H264;
    case AV_CODEC_ID_VC1:
      return VIDEO_VC1;
    case AV_CODEC_ID_HEVC:
      return VIDEO_HEVC;
    case AV_CODEC_ID_PCM_BLURAY:
      return AUDIO_LPCM;
    case AV_CODEC_ID_AC3:
      return AUDIO_AC3;
    case AV_CODEC_ID_EAC3:
      return AUDIO_AC3PLUS;
    case AV_CODEC_ID_TRUEHD:
      return AUDIO_TRUHD;
    case AV_CODEC_ID_DTS:
      return AUDIO_DTS;
    case AV_CODEC_ID_HDMV_PGS_SUBTITLE:
      return SUB_PG;
    case AV_CODEC_ID_HDMV_TEXT_SUBTITLE:
      return SUB_TEXT;
    default:
      return ENCODING_TYPE{};
  }
}

bool ParseITUT35UserData(const std::span<std::byte>& buffer,
                         bool prefixSei,
                         TSVideoStreamInfo* streamInfo)
{
  using namespace KODI::UTILS::BITSTREAM;

  if (buffer.size() < 3)
    return false;

  const T35Message message{
      ReadT35({reinterpret_cast<const uint8_t*>(buffer.data()), buffer.size()})};

  // HDR10+ detection, as FFmpeg's decoders take it for a file: SMPTE ST 2094-40 from a prefix SEI,
  // whose metadata libavutil reads. Without memory to read it into, the clip is one that could not
  // be read (see GetStreamsFromFile), not one without HDR10+.
  if (prefixSei)
  {
    const Hdr10PlusParse hdr10Plus{Hdr10PlusParses(message)};
    if (hdr10Plus == Hdr10PlusParse::NO_MEMORY)
      throw std::bad_alloc();
    if (hdr10Plus == Hdr10PlusParse::PARSES)
      streamInfo->hdr10Plus = true;
  }

  // Dolby Vision detection via ITU-T T.35
  // Country code 0xB5 (USA) + Dolby provider codes
  if (message.countryCode == 0xB5 && message.providerCode == 0x003B)
    streamInfo->dolbyVision = true;

  return true;
}

void CheckPayloadForDolbyVision(const std::span<std::byte>& payload, TSVideoStreamInfo* streamInfo)
{
  const bool profile7Uuid{payload.size() >= DOLBY_VISION_PROFILE_7_UUID.size() &&
                          std::ranges::equal(payload.first(DOLBY_VISION_PROFILE_7_UUID.size()),
                                             DOLBY_VISION_PROFILE_7_UUID)};
  if (profile7Uuid)
    streamInfo->dolbyVision = true;
}

bool ParseSEI(const std::span<std::byte>& buffer, bool prefixSei, TSVideoStreamInfo* streamInfo)
{
  using namespace KODI::UTILS::BITSTREAM;

  if (buffer.size() < 2)
    return false;

  // The unit's messages, after its NAL unit header, which the caller has left out
  CSeiMessageReader reader({reinterpret_cast<const uint8_t*>(buffer.data()), buffer.size()}, 0);
  SeiMessage message;
  while (reader.Next(message))
  {
    CLog::LogFC(LOGDEBUG, LOGBLURAY, "Parsing SEI - payload type {}", message.payloadType);

    const std::span<std::byte> payload{buffer.subspan(message.payloadOffset, message.payloadSize)};

    // Check for HDR SEI messages
    switch (message.payloadType)
    {
      // As FFmpeg's decoders take it for a file: from a prefix SEI, and not from a content light
      // level alone, which the scan of the same stream in a file takes for no HDR type, nor from a
      // message of fewer than the 24 bytes of metadata FFmpeg's decoder reads
      case SEI_PAYLOAD_MASTERING_DISPLAY_COLOUR_VOLUME:
      {
        if (prefixSei && payload.size() >= 24)
          streamInfo->hdr10 = true;
        break;
      }
      case SEI_PAYLOAD_UNREGISTERED:
      {
        // User data unregistered - check for Dolby Vision
        CheckPayloadForDolbyVision(payload, streamInfo);
        break;
      }
      case SEI_PAYLOAD_REGISTERED_ITU_T_T35:
      {
        ParseITUT35UserData(payload, prefixSei, streamInfo);
        break;
      }
      default:
        break;
    }
  }

  return true;
}

void CheckFor3D(std::span<const uint8_t> payload,
                VideoCodec videoCodec,
                unsigned int nal_unit_type,
                TSVideoStreamInfo* streamInfo)
{
  // 3D bluray (MVC/AVC 3D) is H264 only. The NAL unit types below overlap with HEVC types
  // (eg. IDR_N_LP is 20) so checking them for any other codec gives false positives.
  if (videoCodec != VideoCodec::H264 || payload.empty())
    return;

  switch (nal_unit_type)
  {
    case H264_PREFIX_NAL_UNIT:
    case H264_CODED_SLICE_EXTENSION:
    case H264_CODED_SLICE_EXTENSION_FOR_DEPTH_VIEW:
    {
      const unsigned int extension{payload[0]};
      if (const bool svc_or_avc_3d_extension_flag{GetBits(extension, 8, 1) == 1};
          nal_unit_type == H264_CODED_SLICE_EXTENSION_FOR_DEPTH_VIEW &&
          svc_or_avc_3d_extension_flag)
        streamInfo->is3d = true; // AVC 3D
      else if (nal_unit_type != H264_CODED_SLICE_EXTENSION_FOR_DEPTH_VIEW &&
               !svc_or_avc_3d_extension_flag)
        streamInfo->is3d = true; // MVC

      break;
    }
    default:
      break;
  }
}

void SkipProfileTierLevel(CBitReader& br, unsigned int maxSubLayersMinus1)
{
  br.SkipBits(88); // general_profile_space to general_inbld_flag
  br.SkipBits(8); // general_level_idc

  std::array<bool, 7> profilePresent{};
  std::array<bool, 7> levelPresent{};
  for (unsigned int i = 0; i < maxSubLayersMinus1; ++i)
  {
    profilePresent[i] = br.ReadBits(1) == 1; // sub_layer_profile_present_flag
    levelPresent[i] = br.ReadBits(1) == 1; // sub_layer_level_present_flag
  }
  if (maxSubLayersMinus1 > 0)
    br.SkipBits(2 * (8 - maxSubLayersMinus1)); // reserved_zero_2bits

  for (unsigned int i = 0; i < maxSubLayersMinus1; ++i)
  {
    if (profilePresent[i])
      br.SkipBits(88); // sub_layer_profile_space to sub_layer_inbld_flag
    if (levelPresent[i])
      br.SkipBits(8); // sub_layer_level_idc
  }
}

void SkipScalingListData(CBitReader& br)
{
  for (unsigned int sizeId = 0; sizeId < 4; ++sizeId)
  {
    for (unsigned int matrixId = 0; matrixId < 6; matrixId += sizeId == 3 ? 3 : 1)
    {
      if (br.ReadBits(1) == 0) // scaling_list_pred_mode_flag
      {
        br.SkipUE(); // scaling_list_pred_matrix_id_delta
        continue;
      }
      if (sizeId > 1)
        br.SkipSE(); // scaling_list_dc_coef_minus8
      const unsigned int coefficients{std::min(64u, 1u << (4 + (sizeId << 1)))};
      for (unsigned int i = 0; i < coefficients; ++i)
        br.SkipSE(); // scaling_list_delta_coef
    }
  }
}

// Skips st_ref_pic_set() of a sequence parameter set, adding its number of delta POCs to those of
// the sets before it. A set predicted from the one before it has a flag or two for each delta POC
// of that set and one more, and as many delta POCs as it has entries used or used to predict
// another, as FFmpeg counts them (ff_hevc_decode_short_term_rps), whose limits are kept too.
bool SkipShortTermRefPicSet(CBitReader& br, std::vector<unsigned int>& numDeltaPocs)
{
  unsigned int count{0};
  if (!numDeltaPocs.empty() && br.ReadBits(1) == 1) // inter_ref_pic_set_prediction_flag
  {
    br.SkipBits(1); // delta_rps_sign
    br.ReadUE(32767); // abs_delta_rps_minus1, of which FFmpeg's decoder takes no more
    for (unsigned int j = 0; j <= numDeltaPocs.back(); ++j)
    {
      // used_by_curr_pic_flag, or else use_delta_flag
      if (br.ReadBits(1) == 1 || br.ReadBits(1) == 1)
        ++count;
    }
    if (count >= 32)
      return false;
  }
  else
  {
    const unsigned int numNegative{br.ReadUE(15)}; // num_negative_pics
    const unsigned int numPositive{br.ReadUE(15)}; // num_positive_pics
    count = numNegative + numPositive;
    for (unsigned int i = 0; i < count; ++i)
    {
      br.ReadUE(32767); // delta_poc_s0_minus1 or delta_poc_s1_minus1, of the same limit
      br.SkipBits(1); // used_by_curr_pic_s0_flag or used_by_curr_pic_s1_flag
    }
  }

  numDeltaPocs.push_back(count);
  return !br.Error();
}

/*!
 \brief Read what FFmpeg's HEVC decoder exports of a stream from a sequence parameter set of its
 base layer (see export_stream_params in libavcodec/hevc): the frame size, bit depth, sample aspect
 ratio and transfer characteristics. FFmpeg 7 decodes a picture of the stream to find them, which
 they are not worth (see ReadClip).
 \return false, having taken nothing, for a set that cannot be read.
 */
bool ParseH265SPS(const std::span<std::byte>& unit, TSVideoStreamInfo* streamInfo)
{
  CBitReader br{std::span<const std::byte>(unit)};

  br.SkipBits(4); // sps_video_parameter_set_id
  const unsigned int maxSubLayersMinus1{br.ReadBits(3)}; // sps_max_sub_layers_minus1
  if (maxSubLayersMinus1 > 6)
    return false;
  br.SkipBits(1); // sps_temporal_id_nesting_flag
  SkipProfileTierLevel(br, maxSubLayersMinus1);

  br.ReadUE(15); // sps_seq_parameter_set_id, of which FFmpeg's decoder takes none above 15
  const unsigned int chromaFormatIdc{br.ReadUE(3)};
  if (chromaFormatIdc == 3)
    br.SkipBits(1); // separate_colour_plane_flag
  const unsigned int codedWidth{br.ReadUE()}; // pic_width_in_luma_samples
  const unsigned int codedHeight{br.ReadUE()}; // pic_height_in_luma_samples

  // The conformance window's offsets, in luma samples
  uint64_t left{0};
  uint64_t right{0};
  uint64_t top{0};
  uint64_t bottom{0};
  if (br.ReadBits(1) == 1) // conformance_window_flag
  {
    const uint64_t subWidth{chromaFormatIdc == 1 || chromaFormatIdc == 2 ? 2u : 1u};
    const uint64_t subHeight{chromaFormatIdc == 1 ? 2u : 1u};
    left = br.ReadUE() * subWidth;
    right = br.ReadUE() * subWidth;
    top = br.ReadUE() * subHeight;
    bottom = br.ReadUE() * subHeight;
  }

  const unsigned int bitDepth{br.ReadUE(8) + 8}; // bit_depth_luma_minus8
  const unsigned int chromaBitDepth{br.ReadUE(8) + 8}; // bit_depth_chroma_minus8
  // A set whose chroma has a depth of its own, which FFmpeg's decoder does not take
  if (chromaFormatIdc != 0 && chromaBitDepth != bitDepth)
    return false;
  const unsigned int log2MaxPocLsb{br.ReadUE(12) + 4}; // log2_max_pic_order_cnt_lsb_minus4

  // sps_sub_layer_ordering_info_present_flag
  const bool orderingOfEachSubLayer{br.ReadBits(1) == 1};
  for (unsigned int i = orderingOfEachSubLayer ? 0 : maxSubLayersMinus1; i <= maxSubLayersMinus1;
       ++i)
  {
    br.SkipUE(); // sps_max_dec_pic_buffering_minus1
    br.SkipUE(); // sps_max_num_reorder_pics
    br.SkipUE(); // sps_max_latency_increase_plus1
  }

  br.SkipUE(); // log2_min_luma_coding_block_size_minus3
  br.SkipUE(); // log2_diff_max_min_luma_coding_block_size
  br.SkipUE(); // log2_min_luma_transform_block_size_minus2
  br.SkipUE(); // log2_diff_max_min_luma_transform_block_size
  br.SkipUE(); // max_transform_hierarchy_depth_inter
  br.SkipUE(); // max_transform_hierarchy_depth_intra

  // scaling_list_enabled_flag and sps_scaling_list_data_present_flag
  if (br.ReadBits(1) == 1 && br.ReadBits(1) == 1)
    SkipScalingListData(br);

  br.SkipBits(1); // amp_enabled_flag
  br.SkipBits(1); // sample_adaptive_offset_enabled_flag
  if (br.ReadBits(1) == 1) // pcm_enabled_flag
  {
    br.SkipBits(4); // pcm_sample_bit_depth_luma_minus1
    br.SkipBits(4); // pcm_sample_bit_depth_chroma_minus1
    br.SkipUE(); // log2_min_pcm_luma_coding_block_size_minus3
    br.SkipUE(); // log2_diff_max_min_pcm_luma_coding_block_size
    br.SkipBits(1); // pcm_loop_filter_disabled_flag
  }

  const unsigned int numShortTermSets{br.ReadUE(64)}; // num_short_term_ref_pic_sets
  std::vector<unsigned int> numDeltaPocs;
  for (unsigned int i = 0; i < numShortTermSets; ++i)
  {
    if (!SkipShortTermRefPicSet(br, numDeltaPocs))
      return false;
  }

  if (br.ReadBits(1) == 1) // long_term_ref_pics_present_flag
  {
    const unsigned int numLongTermPictures{br.ReadUE(32)}; // num_long_term_ref_pics_sps
    for (unsigned int i = 0; i < numLongTermPictures; ++i)
    {
      br.SkipBits(log2MaxPocLsb); // lt_ref_pic_poc_lsb_sps
      br.SkipBits(1); // used_by_curr_pic_lt_sps_flag
    }
  }

  br.SkipBits(1); // sps_temporal_mvp_enabled_flag
  br.SkipBits(1); // strong_intra_smoothing_enabled_flag

  AVRational sampleAspectRatio{0, 1};
  unsigned int transfer{TRANSFER_UNSPECIFIED};
  if (br.ReadBits(1) == 1) // vui_parameters_present_flag
  {
    if (br.ReadBits(1) == 1) // aspect_ratio_info_present_flag
    {
      if (const unsigned int aspectRatioIdc{br.ReadBits(8)};
          aspectRatioIdc < SAMPLE_ASPECT_RATIOS.size())
        sampleAspectRatio = SAMPLE_ASPECT_RATIOS[aspectRatioIdc];
      else if (aspectRatioIdc == H265_EXTENDED_SAR)
      {
        sampleAspectRatio.num = static_cast<int>(br.ReadBits(16)); // sar_width
        sampleAspectRatio.den = static_cast<int>(br.ReadBits(16)); // sar_height
      }
    }
    if (br.ReadBits(1) == 1) // overscan_info_present_flag
      br.SkipBits(1); // overscan_appropriate_flag
    if (br.ReadBits(1) == 1) // video_signal_type_present_flag
    {
      br.SkipBits(3); // video_format
      br.SkipBits(1); // video_full_range_flag
      if (br.ReadBits(1) == 1) // colour_description_present_flag
      {
        br.SkipBits(8); // colour_primaries
        transfer = br.ReadBits(8); // transfer_characteristics
        br.SkipBits(8); // matrix_coeffs
        // which FFmpeg takes for unspecified where it has no name for them, as for all those past
        // its enum's values, which are not cast to it
        if (transfer >= static_cast<unsigned int>(AVCOL_TRC_NB) ||
            !av_color_transfer_name(static_cast<AVColorTransferCharacteristic>(transfer)))
          transfer = TRANSFER_UNSPECIFIED;
      }
    }
  }

  if (br.Error() || av_image_check_size(codedWidth, codedHeight, 0, nullptr) < 0)
    return false;

  // The decoder's output window, as FFmpeg's decoder makes it (ff_hevc_parse_sps) and exports it:
  // the whole picture where the window leaves none of it
  if (left + right >= codedWidth || top + bottom >= codedHeight)
    left = right = top = bottom = 0;

  streamInfo->width = static_cast<unsigned int>(codedWidth - left - right);
  streamInfo->height = static_cast<unsigned int>(codedHeight - top - bottom);
  streamInfo->bitDepth = bitDepth;
  // As the decoder sets it (ff_set_sar), and GetStreamInfo() takes it
  streamInfo->sampleAspectRatio = 0.0f;
  if (sampleAspectRatio.num > 0 &&
      av_image_check_sar(streamInfo->width, streamInfo->height, sampleAspectRatio) == 0)
    streamInfo->sampleAspectRatio = static_cast<float>(av_q2d(sampleAspectRatio));
  streamInfo->transferCharacteristics = transfer;
  return true;
}

// Returns whether the unit was a sequence parameter set the stream's details were read from. Only
// a unit that is read past its header is converted to its RBSP, in rbsp, not the slices that make
// up most of an access unit.
bool ProcessNALUnit(std::span<const uint8_t> nal,
                    VideoCodec videoCodec,
                    unsigned int nal_unit_type,
                    std::vector<uint8_t>& rbsp,
                    TSVideoStreamInfo* streamInfo)
{
  using namespace KODI::UTILS::BITSTREAM;

  const NalCodec codec{videoCodec == VideoCodec::H264 ? NalCodec::H264 : NalCodec::HEVC};
  const size_t headerSize{NalHeaderSize(codec)};
  const unsigned int header{
      codec == NalCodec::H264 ? nal[0] : static_cast<unsigned int>(nal[0] << 8 | nal[1])};
  // The unit after its header, without its emulation prevention bytes
  const auto payload = [&]
  {
    RemoveEmulationPrevention(nal, headerSize, rbsp);
    return std::as_writable_bytes(std::span(rbsp)).subspan(headerSize);
  };

  // NAL unit types are codec specific and the values overlap, so dispatch per codec
  switch (videoCodec)
  {
    using enum VideoCodec;
    case H264:
      if (nal_unit_type == H264_NAL_SEI)
        ParseSEI(payload(), true, streamInfo);
      break;
    case H265:
    {
      // A unit FFmpeg's decoder reads: one without the forbidden bit, of a layer below 63 and a
      // temporal id plus 1 above 0
      const bool decoderReads{(header & 0x8000) == 0 && GetBits(header, 9, 6) != 63 &&
                              (header & 0x07) != 0};
      switch (nal_unit_type)
      {
        case H265_NAL_SPS:
          // One the decoder reads, of the base layer, as it takes it for the stream
          if (!decoderReads || GetBits(header, 9, 6) != 0)
            break;
          if (ParseH265SPS(payload(), streamInfo))
            return true;
          CLog::LogFC(LOGDEBUG, LOGBLURAY, "HEVC sequence parameter set not readable");
          break;
        case H265_NAL_SEI_PREFIX:
        case H265_NAL_SEI_SUFFIX:
          // HDR10 and HDR10+ are taken from a prefix SEI unit the decoder reads. It reads no suffix
          // SEI message but the decoded picture hash.
          ParseSEI(payload(), nal_unit_type == H265_NAL_SEI_PREFIX && decoderReads, streamInfo);
          break;
        case DOLBY_VISION_RPU:
          if (header == DOLBY_VISION_RPU_HEADER)
            streamInfo->dolbyVision = true;
          break;
        case DOLBY_VISION_EL:
          if (header == DOLBY_VISION_EL_HEADER)
            streamInfo->dolbyVision = true;
          break;
        default:
          break;
      }
      break;
    }
    default:
      break;
  }
  return false;
}

// Scans an access unit for what FFmpeg does not report of a stream. Returns whether it held a
// sequence parameter set, as the access unit a stream starts at does: of HEVC, one of the base
// layer that could be read, which the stream's details are read from.
bool ParseNAL(const std::span<std::byte>& buffer,
              VideoCodec videoCodec,
              TSVideoStreamInfo* streamInfo)
{
  using namespace KODI::UTILS::BITSTREAM;

  if (buffer.size() < 4 || !streamInfo)
    return false;
  if (videoCodec != VideoCodec::H264 && videoCodec != VideoCodec::H265)
    return false; // Not H264/5

  const NalCodec codec{videoCodec == VideoCodec::H264 ? NalCodec::H264 : NalCodec::HEVC};
  const size_t headerSize{NalHeaderSize(codec)};
  CNalUnitReader reader(codec, {reinterpret_cast<const uint8_t*>(buffer.data()), buffer.size()}, 0);
  NalUnit unit;
  std::vector<uint8_t> rbsp;
  bool sequenceParameterSet{false};
  while (reader.Next(unit))
  {
    // Without the zero byte of a four byte start code after it
    const std::span<const uint8_t> nal{WithoutTrailingZeros(unit.data)};
    if (nal.size() < headerSize)
      continue;

    CLog::LogFC(LOGDEBUG, LOGBLURAY, "Parsing NAL - type {}", unit.type);

    // The second view of 3D video has only a subset SPS
    if (codec == NalCodec::H264 && (unit.type == H264_NAL_SPS || unit.type == H264_NAL_SUBSET_SPS))
      sequenceParameterSet = true;

    // A unit of a layer above the base layer is of an enhancement layer
    if (codec == NalCodec::HEVC && unit.layerId > 0)
      streamInfo->isEnhancementLayer = true;

    // Look for markers of a 3D stream
    CheckFor3D(nal.subspan(headerSize), videoCodec, unit.type, streamInfo);

    if (ProcessNALUnit(nal, videoCodec, unit.type, rbsp, streamInfo))
      sequenceParameterSet = true;
  }

  return sequenceParameterSet;
}

// The streams of the clip's program map, in the order the demuxer made them: those of its
// programs, as the demuxer also makes streams no program map lists, such as one for EIT sections.
std::vector<AVStream*> ProgramMapStreams(const AVFormatContext& context)
{
  std::set<unsigned int> indexes;
  for (const AVProgram* program : std::span{context.programs, context.nb_programs})
    indexes.insert(program->stream_index, program->stream_index + program->nb_stream_indexes);

  std::vector<AVStream*> streams;
  streams.reserve(indexes.size());
  for (const unsigned int index : indexes)
    streams.emplace_back(context.streams[index]);
  return streams;
}

/*!
 \brief A clip, read by FFmpeg's MPEG-TS demuxer through the VFS.

 FFmpeg is given no way to seek, so it reads a clip only from its start, never more than
 MAX_BYTES_TO_READ each time it is opened (see Open). That way avformat_find_stream_info() does
 not estimate the duration from the timestamps at the end of the clip either, which for a seekable
 MPEG-TS would also drop the packets it has read, which the scan of the video access units reads
 again (see ReadClip).
 */
class CClipReader
{
public:
  CClipReader() = default;
  ~CClipReader() { Close(); }
  CClipReader(const CClipReader&) = delete;
  CClipReader& operator=(const CClipReader&) = delete;

  // Opens the clip, with the program map looked for in its first packets, where a Blu-ray clip has
  // it. A clip without one there, such as one whose first tables were lost, is opened again to look
  // for it as far as a clip is read at all, as the demuxer's buffer for that is large. Its first
  // packets are then read twice, so that the second look reaches as far as a single one would.
  bool Open(const std::string& clipFile)
  {
    if (!Open(clipFile, PROGRAM_MAP_PROBE_SIZE))
      return false;
    if (!ProgramMapStreams(*m_context).empty() || m_bytesRead < PROGRAM_MAP_PROBE_SIZE)
      return true;

    Close();
    return Open(clipFile, MAX_BYTES_TO_READ);
  }

  AVFormatContext* Context() const { return m_context; }
  // What FFmpeg has been given of the clip since it was last opened
  int64_t BytesRead() const { return m_bytesRead; }
  // Whether a read since then ran out of memory, which the demuxer can take for the end of the clip
  bool OutOfMemory() const { return m_outOfMemory; }

private:
  bool Open(const std::string& clipFile, int64_t probeSize)
  {
    // The path of a clip on a share can hold a user name and password, which are not logged
    m_clipName = CURL::GetRedacted(clipFile);
    if (!m_file.Open(clipFile))
      return false;

    const int bufferSize{std::max(READ_BUFFER_SIZE, m_file.GetChunkSize())};
    auto* buffer{static_cast<uint8_t*>(av_malloc(bufferSize))};
    if (!buffer)
      return false;
    m_io = avio_alloc_context(buffer, bufferSize, 0, this, Read, nullptr, nullptr);
    if (!m_io)
    {
      av_free(buffer);
      return false;
    }

    m_context = avformat_alloc_context();
    if (!m_context)
      return false;
    m_context->pb = m_io;
    m_context->flags |= AVFMT_FLAG_CUSTOM_IO;
    // Raised for avformat_find_stream_info() (see ReadClip). The demuxer looks for the program map
    // in one packet fewer than its probe size holds, so it is given one more, to look as far as
    // probeSize.
    m_context->probesize = probeSize + BDAV_PACKET_SIZE;
    // The frame rate is not wanted, which avformat_find_stream_info() would otherwise read 20 frames
    // of each video stream for
    m_context->fps_probe_size = 0;

    // avformat_open_input() frees the context if it fails
    if (avformat_open_input(&m_context, clipFile.c_str(), av_find_input_format("mpegts"),
                            nullptr) != 0)
      return false;
    if (m_outOfMemory)
    {
      CLog::LogF(LOGERROR, "Out of memory reading clip file {}", m_clipName);
      return false;
    }

    // The demuxer starts the clip over after its program map from the buffer it allocated for that
    // (see PROGRAM_MAP_PROBE_SIZE). It opens the clip without that buffer too, as when there was no
    // memory for it, and then goes on from where it stopped, so the clip's first packets would be
    // missing from what it reads.
    if (avio_tell(m_context->pb) != 0)
    {
      CLog::LogF(LOGERROR, "Failed to start clip file {} over after its program map", m_clipName);
      return false;
    }
    return true;
  }

  void Close()
  {
    // AVFMT_FLAG_CUSTOM_IO leaves the IO context to be freed here, with whichever buffer it has
    if (m_context)
      avformat_close_input(&m_context);
    if (m_io)
    {
      av_freep(&m_io->buffer);
      avio_context_free(&m_io);
    }
    m_file.Close();
    m_bytesRead = 0;
    m_readFailed = false;
    m_outOfMemory = false;
  }

  // FFmpeg reads through this from C, which no exception may leave through, so one fails the read
  static int Read(void* opaque, uint8_t* buf, int size)
  {
    auto* reader{static_cast<CClipReader*>(opaque)};
    try
    {
      return reader->ReadUpToTheLimit(buf, size);
    }
    catch (const std::bad_alloc&)
    {
      reader->m_outOfMemory = true;
      return AVERROR(ENOMEM);
    }
    catch (...)
    {
      return AVERROR(EIO);
    }
  }

  int ReadUpToTheLimit(uint8_t* buf, int size)
  {
    const int64_t left{MAX_BYTES_TO_READ - m_bytesRead};
    if (left <= 0)
      return AVERROR_EOF;

    const ssize_t bytesRead{m_file.Read(buf, static_cast<size_t>(std::min<int64_t>(size, left)))};
    if (bytesRead < 0)
    {
      // Logged here, as the demuxer can take the error for the end of the clip. Once, as it can ask
      // again.
      if (!m_readFailed)
        CLog::LogF(LOGERROR, "Error reading clip file {} after {} bytes", m_clipName, m_bytesRead);
      m_readFailed = true;
      return AVERROR(EIO);
    }
    if (bytesRead == 0)
      return AVERROR_EOF;
    m_bytesRead += bytesRead;
    return static_cast<int>(bytesRead);
  }

  CFile m_file;
  std::string m_clipName;
  int64_t m_bytesRead{0};
  bool m_readFailed{false};
  bool m_outOfMemory{false};
  AVIOContext* m_io{nullptr};
  AVFormatContext* m_context{nullptr};
};

enum class ClipDetails : bool
{
  STREAM_LIST, // the streams of the program map
  ANALYSED // and the details of each
};

bool ReadClip(const std::string& clipFile, ClipDetails details, StreamMap& streams)
{
  // The path of a clip on a share can hold a user name and password, which are not logged
  const std::string clipName{CURL::GetRedacted(clipFile)};

  CClipReader reader;
  if (!reader.Open(clipFile))
  {
    CLog::LogF(LOGERROR, "Failed to open clip file {}", clipName);
    return false;
  }

  CLog::LogFC(LOGDEBUG, LOGBLURAY, "Analysing file {} for stream details.", clipName);

  // The streams of the program map, where the MPEG-TS demuxer stops when it opens a clip, and not
  // any it finds packets of later
  AVFormatContext* context{reader.Context()};
  const std::vector<AVStream*> listed{ProgramMapStreams(*context)};
  if (listed.empty())
  {
    // The demuxer opens a clip it could read nothing of too, which is not one without streams
    if (reader.BytesRead() == 0)
    {
      CLog::LogF(LOGERROR, "Failed to read clip file {}", clipName);
      return false;
    }
    CLog::LogF(LOGDEBUG, "No program map found in clip file {}", clipName);
    return true;
  }

  // From here on the demuxer makes no stream of the packets of a PID the program map does not
  // list, which, of a codec FFmpeg does not know, would keep the analysis reading to
  // MAX_BYTES_TO_READ. It also ignores the tables that follow, which on a disc repeat the first.
  // Set only now, as it would also skip the tables the demuxer opens the clip with.
  if (av_opt_set_int(context, "skip_changes", 1, AV_OPT_SEARCH_CHILDREN) < 0)
    CLog::LogF(LOGDEBUG, "Failed to keep the streams of clip file {} to its program map", clipName);

  if (details == ClipDetails::ANALYSED)
  {
    // Graphics streams are not decoded, so give them the size that avformat_find_stream_info()
    // would otherwise read the clip to probesize to find. Nor is HEVC, whose details FFmpeg 7
    // decodes a picture for, though they are all in its sequence parameter set: they are taken
    // from that instead (see ParseH265SPS), so it is given placeholders for them. H.264 and VC-1
    // are decoded for their first frames, but what is wanted of them comes from their headers, so
    // their pictures are not deblocked. A stream of a type FFmpeg has no codec for, such as
    // interactive graphics (0x91), would never have its details found, so the clip would be read to
    // MAX_BYTES_TO_READ for it: it is taken as data, which has none to find. So is the second stream
    // of a PID, the AC-3 core FFmpeg makes of a TrueHD stream, which is not wanted (see below) and
    // which a TrueHD stream without a core would keep the analysis waiting for. The analysis waits
    // for every stream the demuxer made, and the core is in the program only where the map gives
    // TrueHD a descriptor, so all are gone through.
    std::vector<AVDictionary*> options(context->nb_streams, nullptr);
    std::set<int> analysedPids;
    for (AVStream* stream : std::span{context->streams, context->nb_streams})
    {
      if (!analysedPids.insert(stream->id).second || stream->codecpar->codec_id == AV_CODEC_ID_NONE)
      {
        stream->codecpar->codec_type = AVMEDIA_TYPE_DATA;
        // Without a codec too, as avformat_find_stream_info() would otherwise open the core's AC-3
        // decoder for its packets, which fails for a stream of data and logs an error
        stream->codecpar->codec_id = AV_CODEC_ID_NONE;
      }
      else if (stream->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE)
      {
        stream->codecpar->width = GRAPHICS_PLANE_WIDTH;
        stream->codecpar->height = GRAPHICS_PLANE_HEIGHT;
      }
      else if (stream->codecpar->codec_id == AV_CODEC_ID_HEVC)
      {
        stream->codecpar->width = HEVC_PLACEHOLDER_WIDTH;
        stream->codecpar->height = HEVC_PLACEHOLDER_HEIGHT;
        stream->codecpar->format = HEVC_PLACEHOLDER_FORMAT;
      }
      else if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
        av_dict_set(&options[static_cast<size_t>(stream->index)], "skip_loop_filter", "all", 0);
    }

    // Nothing is read beyond MAX_BYTES_TO_READ anyway, which alone limits the analysis: FFmpeg
    // would otherwise stop it after 7 seconds of a stream while another is still to be found, such
    // as audio that starts later in a clip of a low bit rate.
    context->probesize = MAX_BYTES_TO_READ;
    context->max_analyze_duration = std::numeric_limits<int64_t>::max();
    const int result{avformat_find_stream_info(context, options.data())};
    for (AVDictionary*& option : options)
      av_dict_free(&option);
    // Not a clip whose details could not be found, which is taken as it is, but one to read again
    if (result == AVERROR(ENOMEM) || reader.OutOfMemory())
    {
      CLog::LogF(LOGERROR, "Out of memory analysing clip file {}", clipName);
      return false;
    }
    if (result < 0)
      CLog::LogF(LOGDEBUG, "Stream details of clip file {} not found - error {}", clipName, result);
  }

  // Video streams whose first access unit with a sequence parameter set (of HEVC, one that could be
  // read) has yet to be scanned for what FFmpeg does not report, by stream index
  std::map<int, std::pair<VideoCodec, TSVideoStreamInfo*>> toScan;
  std::set<unsigned int> pids;
  for (const AVStream* stream : listed)
  {
    // TrueHD has a second stream of the same PID after it, of its AC-3 core, which is not wanted.
    const auto pid{static_cast<unsigned int>(stream->id)};
    if (!pids.insert(pid).second)
      continue;
    const auto& streamInfo{streams[pid] = CM2TSParser::GetStreamInfo(*stream->codecpar, pid)};

    if (details != ClipDetails::ANALYSED)
      continue;
    auto* videoInfo{dynamic_cast<TSVideoStreamInfo*>(streamInfo.get())};
    if (!videoInfo)
      continue;
    if (stream->codecpar->codec_id == AV_CODEC_ID_HEVC)
    {
      // Not what FFmpeg has after the placeholders it was given, but what the stream's sequence
      // parameter set holds, once that is scanned
      videoInfo->width = 0;
      videoInfo->height = 0;
      videoInfo->bitDepth = 0;
      videoInfo->sampleAspectRatio = 0.0f;
      videoInfo->transferCharacteristics = TRANSFER_UNSPECIFIED;
      toScan.try_emplace(stream->index, VideoCodec::H265, videoInfo);
    }
    else if (stream->codecpar->codec_id == AV_CODEC_ID_H264)
      toScan.try_emplace(stream->index, VideoCodec::H264, videoInfo);
  }

  // The access units avformat_find_stream_info() has read come first, so most clips are not read
  // further for this
  const std::unique_ptr<AVPacket, void (*)(AVPacket*)> packet{
      toScan.empty() ? nullptr : av_packet_alloc(),
      [](AVPacket* toFree) { av_packet_free(&toFree); }};
  if (!toScan.empty() && !packet)
  {
    CLog::LogF(LOGERROR, "Failed to allocate a packet to scan clip file {}", clipName);
    return false;
  }
  int readResult{0};
  while (!toScan.empty() && (readResult = av_read_frame(context, packet.get())) == 0)
  {
    if (const auto it{toScan.find(packet->stream_index)}; it != toScan.end())
    {
      const auto& [codec, videoInfo]{it->second};
      if (ParseNAL({reinterpret_cast<std::byte*>(packet->data), static_cast<size_t>(packet->size)},
                   codec, videoInfo))
        toScan.erase(it);
    }
    av_packet_unref(packet.get());
  }
  // Not the end of what is read of the clip, but a read to try again
  if (readResult == AVERROR(ENOMEM) || reader.OutOfMemory())
  {
    CLog::LogF(LOGERROR, "Out of memory scanning the video of clip file {}", clipName);
    return false;
  }

  if (!toScan.empty())
    CLog::LogF(LOGDEBUG,
               "Not all video access units with a sequence parameter set found in {} after {} "
               "bytes",
               clipName, reader.BytesRead());

  CLog::LogFC(LOGDEBUG, LOGBLURAY, "Read {} bytes of {} for stream details.", reader.BytesRead(),
              clipName);
  return true;
}

std::string GetClipFile(const std::string& path,
                        unsigned int clip,
                        const std::string& clipExtension)
{
  const std::string clipFile{URIUtils::AddFileToFolder(
      path, "BDMV", "STREAM",
      fmt::format("{:05}.{}", clip, ::StringUtils::ToLower(clipExtension)))};
  // An AACS 2.1 clip is NNNNN.fmts on the disc, but backups can hold it as NNNNN.m2ts and keep
  // the playlist that names it FMTS
  if (URIUtils::HasExtension(clipFile, ".fmts") && !CFile::Exists(clipFile))
    return URIUtils::ReplaceExtension(clipFile, ".m2ts");
  return clipFile;
}
} // namespace

std::shared_ptr<TSStreamInfo> CM2TSParser::GetStreamInfo(const AVCodecParameters& codecParameters,
                                                         unsigned int pid)
{
  const ENCODING_TYPE streamType{GetStreamType(codecParameters)};

  std::shared_ptr<TSStreamInfo> streamInfo;
  if (IsVideoStream(streamType))
  {
    auto video{std::make_shared<TSVideoStreamInfo>()};
    video->width = static_cast<unsigned int>(std::max(codecParameters.width, 0));
    video->height = static_cast<unsigned int>(std::max(codecParameters.height, 0));
    const AVPixFmtDescriptor* format{
        av_pix_fmt_desc_get(static_cast<AVPixelFormat>(codecParameters.format))};
    if (format)
      video->bitDepth = static_cast<unsigned int>(format->comp[0].depth);
    if (const AVRational sar{codecParameters.sample_aspect_ratio}; sar.num > 0 && sar.den > 0)
      video->sampleAspectRatio = static_cast<float>(av_q2d(sar));
    video->transferCharacteristics = static_cast<unsigned int>(codecParameters.color_trc);
    // The second view of 3D video, where its type is known (see GetStreamType)
    video->is3d = streamType == ENCODING_TYPE::VIDEO_H264_MVC;
    streamInfo = std::move(video);
  }
  else if (IsAudioStream(streamType))
  {
    auto audio{std::make_shared<TSAudioStreamInfo>()};
    audio->channels = static_cast<unsigned int>(std::max(codecParameters.ch_layout.nb_channels, 0));
    audio->sampleRate = static_cast<unsigned int>(std::max(codecParameters.sample_rate, 0));

    // The profile values of different codecs overlap
    switch (codecParameters.codec_id)
    {
      case AV_CODEC_ID_DTS:
        // DTS:X and DTS:X IMAX are carried by DTS-HD Master Audio
        switch (codecParameters.profile)
        {
          case AV_PROFILE_DTS_HD_MA_X_IMAX:
            audio->isXLLXIMAX = true;
            audio->isXLL = true;
            break;
          case AV_PROFILE_DTS_HD_MA_X:
            audio->isXLLX = true;
            audio->isXLL = true;
            break;
          case AV_PROFILE_DTS_HD_MA:
            audio->isXLL = true;
            break;
          default:
            break;
        }
        break;
      case AV_CODEC_ID_EAC3:
        audio->isAtmos = codecParameters.profile == AV_PROFILE_EAC3_DDP_ATMOS;
        break;
      case AV_CODEC_ID_TRUEHD:
        audio->isAtmos = codecParameters.profile == AV_PROFILE_TRUEHD_ATMOS;
        break;
      default:
        break;
    }
    streamInfo = std::move(audio);
  }
  else
    streamInfo = std::make_shared<TSStreamInfo>();

  streamInfo->pid = pid;
  streamInfo->streamType = streamType;
  return streamInfo;
}

bool CM2TSParser::GetStreamsFromFile(const std::string& path,
                                     unsigned int clip,
                                     const std::string& clipExtension,
                                     StreamMap& streams)
{
  // The clip's streams on their own, so that its Dolby Vision streams are taken together and not
  // with those of another clip the map already had. They replace the streams of the same PIDs,
  // the enhancement layer's too.
  StreamMap clipStreams;
  std::optional<unsigned int> layerPid;
  // A clip whose reading throws, as for want of memory, is one that could not be read, which
  // the caller falls back from as for any other
  try
  {
    if (!ReadClip(GetClipFile(path, clip, clipExtension), ClipDetails::ANALYSED, clipStreams))
      return false;

    // Deal with Dolby Vision enhancement streams
    if (const auto videoStreamsVector{GetVideoStreams(clipStreams)};
        videoStreamsVector.size() == 2 && videoStreamsVector[1].get().dolbyVision)
    {
      // If two video streams and second one is DV, set DV flag for first video stream
      videoStreamsVector[0].get().dolbyVision = true;

      // Remove the second video stream
      auto it2{std::ranges::find_if(clipStreams,
                                    [ptr = &videoStreamsVector[1].get()](const auto& pair)
                                    { return pair.second.get() == ptr; })};
      layerPid = it2->first;
      clipStreams.erase(it2);
    }

    for (const TSVideoStreamInfo& videoStream : GetVideoStreams(clipStreams))
    {
      CLog::LogFC(LOGDEBUG, LOGBLURAY,
                  "Clip {} - video stream PID 0x{} type 0x{} ({}) - {}x{}, sample aspect ratio "
                  "{:.4f} (display aspect ratio {:.4f}), {} bit, transfer {}, HDR10 {}, HDR10+ {}, "
                  "Dolby Vision {}, enhancement layer {}, 3D {}",
                  clip, fmt::format("{:04x}", videoStream.pid),
                  fmt::format("{:02x}", static_cast<int>(videoStream.streamType)),
                  GetStreamTypeName(videoStream.streamType), videoStream.width, videoStream.height,
                  videoStream.sampleAspectRatio, GetDisplayAspectRatio(videoStream),
                  videoStream.bitDepth, videoStream.transferCharacteristics, videoStream.hdr10,
                  videoStream.hdr10Plus, videoStream.dolbyVision, videoStream.isEnhancementLayer,
                  videoStream.is3d);

      // No frame size was found for the stream, for want of an access unit FFmpeg could decode, or
      // of HEVC, of a sequence parameter set
      if (videoStream.width == 0)
        CLog::LogF(LOGDEBUG,
                   "Clip {} - no details determined for video stream PID 0x{} type 0x{} ({})", clip,
                   fmt::format("{:04x}", videoStream.pid),
                   fmt::format("{:02x}", static_cast<int>(videoStream.streamType)),
                   GetStreamTypeName(videoStream.streamType));
    }

    // Report the details determined for each audio stream
    for (const TSAudioStreamInfo& audioStream : GetAudioStreams(clipStreams))
    {
      CLog::LogFC(LOGDEBUG, LOGBLURAY,
                  "Clip {} - audio stream PID 0x{} type 0x{} ({}) - {} channels, {}Hz, XLL {}, "
                  "XLL X {}, XLL X IMAX {}, Atmos {}",
                  clip, fmt::format("{:04x}", audioStream.pid),
                  fmt::format("{:02x}", static_cast<int>(audioStream.streamType)),
                  GetStreamTypeName(audioStream.streamType), audioStream.channels,
                  audioStream.sampleRate, audioStream.isXLL, audioStream.isXLLX,
                  audioStream.isXLLXIMAX, audioStream.isAtmos);

      // FFmpeg found no channel count for the stream, for want of a decodable frame
      if (audioStream.channels == 0)
        CLog::LogF(LOGDEBUG,
                   "Clip {} - no channel count determined for audio stream PID 0x{} type 0x{} ({})",
                   clip, fmt::format("{:04x}", audioStream.pid),
                   fmt::format("{:02x}", static_cast<int>(audioStream.streamType)),
                   GetStreamTypeName(audioStream.streamType));
    }

    // Room for the clip's streams, so that putting them in the map does not allocate
    streams.reserve(streams.size() + clipStreams.size());
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "Failed to read the streams of clip {} - {}", clip, e.what());
    return false;
  }

  // Nothing below throws, so the map is left as it was or takes all of the clip's streams. The
  // enhancement layer, no longer among them, replaces the map's stream of its PID too.
  for (const unsigned int pid : std::views::keys(clipStreams))
    streams.erase(pid);
  if (layerPid)
    streams.erase(*layerPid);
  streams.merge(clipStreams);
  return true;
}

bool CM2TSParser::GetStreams(const CURL& url,
                             BlurayPlaylistInformation& playlistInformation,
                             StreamMap& streams)
{
  streams.clear();

  // Find longest M2TS in playlist
  const ClipInformation* playItemClip{GetLongestPlayItemClip(playlistInformation)};
  if (!playItemClip)
    return false;

  if (!GetStreamsFromFile(url.GetHostName(), playItemClip->clip, playItemClip->codec, streams))
    return false;

  if (!playlistInformation.extensionSubPlayItems.empty() &&
      !playlistInformation.extensionSubPlayItems.begin()->clips.empty())
  {
    // May be a 3D bluray, whose stereo M2TS holds the second view. Its program map is enough to
    // tell that, so nothing more of it is read.
    const ClipInformation& stereoClip{
        playlistInformation.extensionSubPlayItems.begin()->clips.front()};
    try
    {
      StreamMap extraStreams;
      if (!ReadClip(GetClipFile(url.GetHostName(), stereoClip.clip, stereoClip.codec),
                    ClipDetails::STREAM_LIST, extraStreams))
      {
        return false;
      }

      // FFmpeg takes the second view for H.264 (see GetStreamType)
      if (const auto extraVideoStreamsVector{GetVideoStreams(extraStreams)};
          extraVideoStreamsVector.size() == 1 &&
          (extraVideoStreamsVector.front().get().streamType == ENCODING_TYPE::VIDEO_H264_MVC ||
           extraVideoStreamsVector.front().get().streamType == ENCODING_TYPE::VIDEO_H264))
      {
        const auto videoStreamsVector{GetVideoStreams(streams)};
        if (!videoStreamsVector.empty())
          videoStreamsVector.front().get().is3d = true;
      }
    }
    catch (const std::exception& e)
    {
      CLog::LogF(LOGERROR, "Failed to read the streams of stereo clip {} - {}", stereoClip.clip,
                 e.what());
      return false;
    }
  }

  return true;
}

std::vector<std::reference_wrapper<TSVideoStreamInfo>> CM2TSParser::GetVideoStreams(
    const StreamMap& streams)
{

  std::vector<std::reference_wrapper<TSVideoStreamInfo>> vec;
  for (const auto& streamInfo : streams | std::views::values)
  {
    if (streamInfo && IsVideoStream(streamInfo->streamType))
      if (auto* videoInfo{dynamic_cast<TSVideoStreamInfo*>(streamInfo.get())})
        vec.emplace_back(*videoInfo);
  }
  std::ranges::sort(vec, {}, &TSVideoStreamInfo::pid);
  return vec;
}

std::vector<std::reference_wrapper<TSAudioStreamInfo>> CM2TSParser::GetAudioStreams(
    const StreamMap& streams)
{

  std::vector<std::reference_wrapper<TSAudioStreamInfo>> vec;
  for (const auto& streamInfo : streams | std::views::values)
  {
    if (streamInfo && IsAudioStream(streamInfo->streamType))
      if (auto* audioInfo{dynamic_cast<TSAudioStreamInfo*>(streamInfo.get())})
        vec.emplace_back(*audioInfo);
  }
  std::ranges::sort(vec, {}, &TSAudioStreamInfo::pid);
  return vec;
}

std::vector<std::reference_wrapper<TSStreamInfo>> CM2TSParser::GetSubtitleStreams(
    const StreamMap& streams)
{

  std::vector<std::reference_wrapper<TSStreamInfo>> vec;
  for (const auto& streamInfo : streams | std::views::values)
  {
    if (streamInfo && IsSubtitleStream(streamInfo->streamType))
      if (auto* subtitleInfo{streamInfo.get()})
        vec.emplace_back(*subtitleInfo);
  }
  std::ranges::sort(vec, {}, &TSStreamInfo::pid);
  return vec;
}
} // namespace XFILE
