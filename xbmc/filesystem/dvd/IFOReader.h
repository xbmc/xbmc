/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace XFILE::DVD
{
//! The most audio and sub-picture streams a title set can have
constexpr unsigned int MAX_AUDIO_STREAMS{8};
constexpr unsigned int MAX_SUBPICTURE_STREAMS{32};

enum class VideoStandard
{
  NTSC,
  PAL,
};

enum class AspectRatio
{
  UNKNOWN,
  RATIO_4_3,
  RATIO_16_9,
};

struct VideoAttributes
{
  //! 1 or 2
  unsigned int mpegVersion{0};
  VideoStandard standard{VideoStandard::NTSC};
  AspectRatio aspectRatio{AspectRatio::UNKNOWN};
  unsigned int width{0};
  unsigned int height{0};
  //! A 4:3 picture holding letterboxed wide content
  bool letterboxed{false};
};

enum class AudioFormat
{
  UNKNOWN,
  AC3,
  MPEG1,
  MPEG2,
  LPCM,
  DTS,
};

struct AudioAttributes
{
  AudioFormat format{AudioFormat::UNKNOWN};
  unsigned int channels{0};
  unsigned int sampleRate{0};
  //! ISO 639-1 code, empty where the disc gives none
  std::string language;
  //! What the stream is for - normal, visually impaired, director's comments... (SPRM 17)
  unsigned int codeExtension{0};
};

struct SubpictureAttributes
{
  //! ISO 639-1 code, empty where the disc gives none
  std::string language;
  //! Normal, large, children's, captions, forced, director's comments... (SPRM 19)
  unsigned int codeExtension{0};
};

/*! \brief A cell - the smallest unit a program chain plays. */
struct Cell
{
  std::chrono::milliseconds duration{0};
  unsigned int vobId{0};
  unsigned int cellId{0};
  uint32_t firstSector{0};
  uint32_t lastSector{0};
  //! 0 outside an angle block, else which of the block's angles the cell holds, from 1
  unsigned int angle{0};
};

/*! \brief The sub-picture stream a program chain shows for each way the picture is displayed. */
struct SubpictureStreams
{
  unsigned int standard{0};
  unsigned int wide{0};
  unsigned int letterbox{0};
  unsigned int panScan{0};
};

/*! \brief A program chain of a title set - the cells a title plays, in order. */
struct ProgramChain
{
  //! Whether the chain could be read. One that could not is kept, so that the numbers of the
  //! others still match the disc, but holds nothing.
  bool read{false};
  //! The title of the title set the chain belongs to, and whether it is the title's first chain
  unsigned int title{0};
  bool entry{false};
  std::chrono::milliseconds duration{0};
  //! The first cell of each program, numbered from 1
  std::vector<unsigned int> programs;
  std::vector<Cell> cells;
  //! For each audio stream of the title set, the stream the chain plays for it, or none where the
  //! chain does not offer it
  std::array<std::optional<unsigned int>, MAX_AUDIO_STREAMS> audioStreams{};
  //! For each sub-picture stream of the title set, the streams the chain shows for it, or none
  std::array<std::optional<SubpictureStreams>, MAX_SUBPICTURE_STREAMS> subpictureStreams{};
  //! The sector playing at each interval from the chain's start, the first being that at one
  //! interval. Not all chains have them.
  std::chrono::seconds timeMapInterval{0};
  std::vector<uint32_t> timeMap;
};

/*! \brief A chapter - where in a title's program chains it starts. */
struct PartOfTitle
{
  //! Numbered from 1
  unsigned int programChain{0};
  //! Numbered from 1
  unsigned int program{0};
};

/*! \brief What a title set's information file (VTS_nn_0.IFO) says. */
struct TitleSet
{
  VideoAttributes video;
  std::vector<AudioAttributes> audioStreams;
  std::vector<SubpictureAttributes> subpictureStreams;
  //! Numbered from 1 by the disc, so chain n is at n - 1
  std::vector<ProgramChain> programChains;
  //! The chapters of each title of the set, title n at n - 1. A title whose chapters could not be
  //! read has none.
  std::vector<std::vector<PartOfTitle>> titles;
  //! The first sector of each video object unit (VOBU), which is what playback can start at, sorted
  std::vector<uint32_t> units;
};

/*! \brief A title of the disc's title table. */
struct Title
{
  //! The title's number on the disc, from 1
  unsigned int number{0};
  unsigned int angles{0};
  unsigned int chapters{0};
  //! The title set holding the title, and the title's number in it, both from 1
  unsigned int titleSet{0};
  unsigned int titleSetTitle{0};
};

/*! \brief What a disc's information files say. */
struct DiscInformation
{
  //! In the disc's order. A title with no title set to play it is left out.
  std::vector<Title> titles;
  //! The title sets that could be read, by number
  std::map<unsigned int, TitleSet> titleSets;
};

/*!
 \brief Reads the information files of a DVD-Video disc through libdvdread - the title table in
 VIDEO_TS.IFO and the title sets of VTS_nn_0.IFO - as playback would.

 A file that cannot be read is read from its backup (.BUP). A program chain that cannot be read is
 kept, empty, so that the numbers of the others still match the disc.
 */
class CIFOReader
{
public:
  /*!
   \brief Read the title table of a disc and the title sets it uses.
   \param disc the folder holding VIDEO_TS, or a disc image file
   \return true if the title table could be read
   */
  static bool ReadDisc(const std::string& disc, DiscInformation& information);
};
} // namespace XFILE::DVD
