/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "IFOReader.h"

#include "DllDvdRead.h"
#include "URL.h"
#include "filesystem/File.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <set>
#include <string>

namespace XFILE::DVD
{
namespace
{
constexpr unsigned int MAX_TITLE_SETS{99};
constexpr unsigned int MAX_ANGLES{9};
constexpr unsigned int MAX_CHAPTERS{999};

// libdvdread reports probes that are expected to fail, such as opening a folder through
// libdvdcss, as errors. What could not be read is logged here instead.
void Log(void*, dvd_logger_level_t, const char* format, va_list args)
{
  CLog::Log(LOGDEBUG, "libdvdread: {}", StringUtils::FormatV(format, args));
}

int Seek(void* stream, uint64_t position)
{
  return static_cast<CFile*>(stream)->Seek(static_cast<int64_t>(position), SEEK_SET) >= 0 ? 0 : -1;
}

int Read(void* stream, void* buffer, int size)
{
  int total{0};
  while (total < size)
  {
    const ssize_t read{
        static_cast<CFile*>(stream)->Read(static_cast<uint8_t*>(buffer) + total, size - total)};
    if (read < 0)
      return -1;
    if (read == 0)
      break;
    total += static_cast<int>(read);
  }
  return total;
}

std::chrono::milliseconds ToTime(const dvd_time_t& time)
{
  bool valid{true};
  const auto bcd = [&valid](unsigned int value)
  {
    if ((value >> 4) > 9 || (value & 0x0F) > 9)
      valid = false;
    return (value >> 4) * 10 + (value & 0x0F);
  };
  const unsigned int hours{bcd(time.hour)};
  const unsigned int minutes{bcd(time.minute)};
  const unsigned int seconds{bcd(time.second)};
  const unsigned int frames{bcd(time.frame_u & 0x3F)};
  if (!valid || minutes > 59 || seconds > 59)
    return std::chrono::milliseconds{0};

  std::chrono::milliseconds result{std::chrono::hours{hours} + std::chrono::minutes{minutes} +
                                   std::chrono::seconds{seconds}};
  const unsigned int rate{static_cast<unsigned int>(time.frame_u >> 6)};
  if (rate == 1)
    result += std::chrono::milliseconds{frames * 40};
  else if (rate == 3)
    result += std::chrono::milliseconds{frames * 1001 / 30};
  return result;
}

std::string ToLanguage(uint16_t code, bool present)
{
  std::string language{static_cast<char>(code >> 8), static_cast<char>(code & 0xFF)};
  if (!present || !StringUtils::IsAsciiLetters(language))
    return {};
  StringUtils::ToLower(language);
  return language;
}

VideoAttributes ToVideo(const video_attr_t& attributes)
{
  VideoAttributes video;
  video.mpegVersion = attributes.mpeg_version + 1u;
  video.standard = attributes.video_format == 1 ? VideoStandard::PAL : VideoStandard::NTSC;
  if (attributes.display_aspect_ratio == 0)
    video.aspectRatio = AspectRatio::RATIO_4_3;
  else if (attributes.display_aspect_ratio == 3)
    video.aspectRatio = AspectRatio::RATIO_16_9;
  video.letterboxed = attributes.letterboxed == 1;
  static constexpr unsigned int WIDTHS[]{720, 704, 352, 352};
  video.width = WIDTHS[attributes.picture_size];
  video.height = video.standard == VideoStandard::PAL ? 576 : 480;
  if (attributes.picture_size == 3)
    video.height /= 2;
  return video;
}

AudioAttributes ToAudio(const audio_attr_t& attributes)
{
  AudioAttributes audio;
  switch (attributes.audio_format)
  {
    case 0:
      audio.format = AudioFormat::AC3;
      break;
    case 2:
      audio.format = AudioFormat::MPEG1;
      break;
    case 3:
      audio.format = AudioFormat::MPEG2;
      break;
    case 4:
      audio.format = AudioFormat::LPCM;
      break;
    case 6:
      audio.format = AudioFormat::DTS;
      break;
    default:
      break;
  }
  audio.channels = attributes.channels + 1u;
  audio.sampleRate = attributes.sample_frequency == 1 ? 96000 : 48000;
  audio.language = ToLanguage(attributes.lang_code, attributes.lang_type == 1);
  audio.codeExtension = attributes.code_extension;
  return audio;
}

SubpictureAttributes ToSubpicture(const subp_attr_t& attributes)
{
  return {.language = ToLanguage(attributes.lang_code, attributes.type == 1),
          .codeExtension = attributes.code_extension};
}

ProgramChain ToProgramChain(const pgci_srp_t& pointer)
{
  ProgramChain programChain;
  programChain.title = pointer.entry_id & 0x7F;
  programChain.entry = (pointer.entry_id & 0x80) != 0;

  const pgc_t* pgc{pointer.pgc};
  if (!pgc || pgc->nr_of_programs > pgc->nr_of_cells)
    return programChain;

  programChain.duration = ToTime(pgc->playback_time);
  for (unsigned int i = 0; i < MAX_AUDIO_STREAMS; ++i)
  {
    if (pgc->audio_control[i] & 0x8000)
      programChain.audioStreams[i] = (pgc->audio_control[i] >> 8) & 0x07;
  }
  for (unsigned int i = 0; i < MAX_SUBPICTURE_STREAMS; ++i)
  {
    const uint32_t control{pgc->subp_control[i]};
    if (control & 0x80000000)
      programChain.subpictureStreams[i] = SubpictureStreams{.standard = (control >> 24) & 0x1F,
                                                            .wide = (control >> 16) & 0x1F,
                                                            .letterbox = (control >> 8) & 0x1F,
                                                            .panScan = control & 0x1F};
  }

  if (pgc->nr_of_cells > 0)
  {
    if (!pgc->program_map || !pgc->cell_playback || !pgc->cell_position)
      return {};

    unsigned int angle{0};
    for (unsigned int i = 0; i < pgc->nr_of_cells; ++i)
    {
      const cell_playback_t& playback{pgc->cell_playback[i]};
      if (playback.block_type != 1 || playback.block_mode == 0)
        angle = 0;
      else if (playback.block_mode == 1)
        angle = 1;
      else if (angle > 0)
        ++angle;

      programChain.cells.emplace_back(Cell{.duration = ToTime(playback.playback_time),
                                           .vobId = pgc->cell_position[i].vob_id_nr,
                                           .cellId = pgc->cell_position[i].cell_nr,
                                           .firstSector = playback.first_sector,
                                           .lastSector = playback.last_sector,
                                           .angle = angle});
    }

    for (unsigned int i = 0; i < pgc->nr_of_programs; ++i)
    {
      const unsigned int entryCell{pgc->program_map[i]};
      if (entryCell == 0 || entryCell > pgc->nr_of_cells)
      {
        ProgramChain unread;
        unread.title = programChain.title;
        unread.entry = programChain.entry;
        return unread;
      }
      programChain.programs.emplace_back(entryCell);
    }
  }

  programChain.read = true;
  return programChain;
}

TitleSet ToTitleSet(const ifo_handle_t& ifo)
{
  TitleSet titleSet;
  const vtsi_mat_t& mat{*ifo.vtsi_mat};
  titleSet.video = ToVideo(mat.vts_video_attr);
  for (unsigned int i = 0;
       i < std::min<unsigned int>(mat.nr_of_vts_audio_streams, MAX_AUDIO_STREAMS); ++i)
    titleSet.audioStreams.emplace_back(ToAudio(mat.vts_audio_attr[i]));
  for (unsigned int i = 0;
       i < std::min<unsigned int>(mat.nr_of_vts_subp_streams, MAX_SUBPICTURE_STREAMS); ++i)
    titleSet.subpictureStreams.emplace_back(ToSubpicture(mat.vts_subp_attr[i]));

  if (const vts_ptt_srpt_t* chapters{ifo.vts_ptt_srpt})
  {
    for (unsigned int i = 0; i < chapters->nr_of_srpts; ++i)
    {
      std::vector<PartOfTitle>& parts{titleSet.titles.emplace_back()};
      const ttu_t& title{chapters->title[i]};
      for (unsigned int j = 0; j < title.nr_of_ptts; ++j)
        parts.emplace_back(
            PartOfTitle{.programChain = title.ptt[j].pgcn, .program = title.ptt[j].pgn});
    }
  }

  if (const pgcit_t* programChains{ifo.vts_pgcit})
  {
    for (unsigned int i = 0; i < programChains->nr_of_pgci_srp; ++i)
      titleSet.programChains.emplace_back(ToProgramChain(programChains->pgci_srp[i]));
  }

  if (const vts_tmapt_t* timeMaps{ifo.vts_tmapt})
  {
    const size_t count{std::min<size_t>(timeMaps->nr_of_tmaps, titleSet.programChains.size())};
    for (size_t i = 0; i < count; ++i)
    {
      const vts_tmap_t& timeMap{timeMaps->tmap[i]};
      ProgramChain& programChain{titleSet.programChains[i]};
      programChain.timeMapInterval = std::chrono::seconds{timeMap.tmu};
      // The highest bit tells of a discontinuity
      for (unsigned int j = 0; j < timeMap.nr_of_entries; ++j)
        programChain.timeMap.emplace_back(timeMap.map_ent[j] & 0x7FFFFFFF);
    }
  }

  if (const vobu_admap_t* units{ifo.vts_vobu_admap})
  {
    const size_t count{(units->last_byte + 1 - VOBU_ADMAP_SIZE) / sizeof(uint32_t)};
    titleSet.units.assign(units->vobu_start_sectors, units->vobu_start_sectors + count);
    std::ranges::sort(titleSet.units); // Some discs have a few out of place
  }
  return titleSet;
}

struct ReaderDeleter
{
  DllDvdRead* dll;
  void operator()(dvd_reader_t* reader) const { dll->DVDClose(reader); }
};

struct IfoDeleter
{
  DllDvdRead* dll;
  void operator()(ifo_handle_t* ifo) const { dll->ifoClose(ifo); }
};
} // namespace

bool CIFOReader::ReadDisc(const std::string& disc, DiscInformation& information)
{
  information = {};

  DllDvdRead dll;
  if (!dll.Load())
  {
    CLog::LogF(LOGERROR, "The dvdnav library does not export libdvdread");
    return false;
  }

  dvd_logger_cb logger{.pf_log = Log};
  CFile image;
  dvd_reader_stream_cb callbacks{.pf_seek = Seek, .pf_read = Read, .pf_readv = nullptr};
  std::unique_ptr<dvd_reader_t, ReaderDeleter> reader{nullptr, ReaderDeleter{&dll}};
  if (URIUtils::IsDiscImage(disc))
  {
    if (image.Open(disc))
      reader.reset(dll.DVDOpenStream2(&image, &logger, &callbacks));
  }
  else
  {
    std::string path{disc};
    URIUtils::RemoveSlashAtEnd(path);
    reader.reset(dll.DVDOpen2(nullptr, &logger, path.c_str()));
  }
  if (!reader)
  {
    CLog::LogF(LOGDEBUG, "Could not open {}", CURL::GetRedacted(disc));
    return false;
  }

  // Only the tables needed are read. Where one of them cannot be, the whole file is read the way
  // playback reads it, from its backup where the file itself is damaged.
  using Ifo = std::unique_ptr<ifo_handle_t, IfoDeleter>;
  Ifo manager{dll.ifoOpenVMGI(reader.get()), IfoDeleter{&dll}};
  if (!manager || !dll.ifoRead_TT_SRPT(manager.get()))
    manager.reset(dll.ifoOpen(reader.get(), 0));
  if (!manager || !manager->vmgi_mat || !manager->tt_srpt)
    return false;

  const unsigned int titleSets{manager->vmgi_mat->vmg_nr_of_title_sets};
  if (titleSets > MAX_TITLE_SETS)
    return false;

  for (unsigned int i = 0; i < manager->tt_srpt->nr_of_srpts; ++i)
  {
    const title_info_t& entry{manager->tt_srpt->title[i]};
    const Title title{.number = i + 1,
                      .angles = entry.nr_of_angles,
                      .chapters = entry.nr_of_ptts,
                      .titleSet = entry.title_set_nr,
                      .titleSetTitle = entry.vts_ttn};
    if (title.titleSet == 0 || title.titleSet > titleSets || title.titleSetTitle == 0 ||
        title.angles > MAX_ANGLES || title.chapters > MAX_CHAPTERS)
      continue;
    information.titles.emplace_back(title);
  }

  std::set<unsigned int> numbers;
  for (const Title& title : information.titles)
    numbers.insert(title.titleSet);

  for (const unsigned int number : numbers)
  {
    Ifo titleSet{dll.ifoOpenVTSI(reader.get(), static_cast<int>(number)), IfoDeleter{&dll}};
    if (!titleSet || !dll.ifoRead_VTS_PTT_SRPT(titleSet.get()) ||
        !dll.ifoRead_PGCIT(titleSet.get()))
      titleSet.reset(dll.ifoOpen(reader.get(), static_cast<int>(number)));
    if (!titleSet || !titleSet->vtsi_mat)
    {
      CLog::LogF(LOGDEBUG, "Title set {} could not be read", number);
      continue;
    }

    // Only for seeking, so the title set is of use without them
    if (!titleSet->vts_tmapt)
      dll.ifoRead_VTS_TMAPT(titleSet.get());
    if (!titleSet->vts_vobu_admap)
      dll.ifoRead_TITLE_VOBU_ADMAP(titleSet.get());
    information.titleSets.emplace(number, ToTitleSet(*titleSet));
  }
  return true;
}
} // namespace XFILE::DVD
