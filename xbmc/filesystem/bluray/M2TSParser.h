/*
 *  Copyright (C) 2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "filesystem/DiscDirectoryHelper.h"

#include <memory>
#include <unordered_map>
#include <vector>

struct AVCodecParameters;

namespace XFILE
{
enum class ENCODING_TYPE : uint8_t;
struct BlurayPlaylistInformation;

struct TSStreamInfo
{
  unsigned int pid{};
  ENCODING_TYPE streamType{};

  // Methods
  TSStreamInfo() = default;
  virtual ~TSStreamInfo() = default;
  TSStreamInfo(const TSStreamInfo&) = default;
  TSStreamInfo& operator=(const TSStreamInfo&) = default;
  TSStreamInfo(TSStreamInfo&&) noexcept = default;
  TSStreamInfo& operator=(TSStreamInfo&&) noexcept = default;
};

struct TSAudioStreamInfo : TSStreamInfo
{
  unsigned int channels{0};
  unsigned int sampleRate{0};

  // DTS: DTS-HD Master Audio, and the DTS:X or DTS:X IMAX it carries
  bool isXLL{false};
  bool isXLLX{false};
  bool isXLLXIMAX{false};

  // E-AC-3 / TrueHD
  bool isAtmos{false};
};

// Transfer characteristics (ITU-T H.273), as FFmpeg's AVCOL_TRC_* number them
constexpr unsigned int TRANSFER_UNSPECIFIED{2};
constexpr unsigned int TRANSFER_PQ{16}; // SMPTE ST 2084
constexpr unsigned int TRANSFER_HLG{18}; // ARIB STD-B67

struct TSVideoStreamInfo : TSStreamInfo
{
  unsigned int height{0};
  unsigned int width{0};
  unsigned int bitDepth{0};
  float sampleAspectRatio{0.0}; // width:height of a sample, not the display aspect ratio
  unsigned int transferCharacteristics{TRANSFER_UNSPECIFIED};
  bool is3d{false};

  bool hdr10{false}; // A mastering display colour volume SEI
  bool hdr10Plus{false};
  bool dolbyVision{false};
  bool isEnhancementLayer{false};
};

// The ratio the frame is to be displayed at, which is the coded frame's ratio scaled by the shape
// of a sample (see DVDDemuxFFmpeg, which derives fAspect the same way). Zero when the elementary
// stream did not signal a sample aspect ratio or the frame size is unknown.
inline float GetDisplayAspectRatio(const TSVideoStreamInfo& videoStream)
{
  if (videoStream.sampleAspectRatio <= 0.0f || videoStream.width == 0 || videoStream.height == 0)
    return 0.0f;

  return static_cast<float>(videoStream.width) / static_cast<float>(videoStream.height) *
         videoStream.sampleAspectRatio;
}

using StreamMap = std::unordered_map<unsigned int, std::shared_ptr<TSStreamInfo>>;

class CM2TSParser
{
public:
  static bool GetStreams(const CURL& url,
                         BlurayPlaylistInformation& playlistInformation,
                         StreamMap& streams);

  /*!
   \brief Read the details of the streams of a clip, as FFmpeg's demuxer and decoders find them,
   and as Kodi's own scan of the first video access units finds what FFmpeg does not report
   (HDR10 and HDR10+ metadata, Dolby Vision, 3D) or, of HEVC, would decode a picture for (the
   frame size, bit depth, sample aspect ratio and transfer characteristics). They replace the
   streams of the same PIDs in the map, which keeps those of other PIDs.
   \return false if the clip could not be opened or nothing could be read of it, or if memory ran
   out reading it; true, adding no streams, for a clip without a program map in as much of it as is
   read.
   */
  static bool GetStreamsFromFile(const std::string& path,
                                 unsigned int clip,
                                 const std::string& clipExtension,
                                 StreamMap& streams);

  /*!
   \brief The details FFmpeg gives a stream, as GetStreamsFromFile() takes them.
   \return a TSVideoStreamInfo or TSAudioStreamInfo for a stream of a Blu-ray video or audio type
   (the program map's, or the codec's where a registration descriptor replaced it), else a
   TSStreamInfo, as for video or audio of another codec.
   */
  static std::shared_ptr<TSStreamInfo> GetStreamInfo(const AVCodecParameters& codecParameters,
                                                     unsigned int pid);

  static std::vector<std::reference_wrapper<TSVideoStreamInfo>> GetVideoStreams(
      const StreamMap& streams);
  static std::vector<std::reference_wrapper<TSAudioStreamInfo>> GetAudioStreams(
      const StreamMap& streams);
  static std::vector<std::reference_wrapper<TSStreamInfo>> GetSubtitleStreams(
      const StreamMap& streams);
};
} // namespace XFILE
