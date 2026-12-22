/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoTagLoaderFFmpeg.h"

#include "FileItem.h"
#include "NfoFile.h"
#include "addons/Scraper.h"
#include "cores/FFmpeg.h"
#include "filesystem/File.h"
#include "filesystem/StackDirectory.h"
#include "utils/ArtTypes.h"
#include "utils/StringUtils.h"
#include "video/VideoInfoTag.h"

#include <charconv>
#include <string_view>

using namespace XFILE;

namespace
{

int vfs_file_read(void* h, uint8_t* buf, int size)
{
  CFile* pFile = static_cast<CFile*>(h);
  const int len = pFile->Read(buf, size);
  if (len == 0)
    return AVERROR_EOF;
  return len;
}

int64_t vfs_file_seek(void* h, int64_t pos, int whence)
{
  CFile* pFile = static_cast<CFile*>(h);
  if (whence == AVSEEK_SIZE)
    return pFile->GetLength();
  else
    return pFile->Seek(pos, whence & ~AVSEEK_FORCE);
}

std::string filenameToType(std::string_view filename)
{
  if (filename == "fanart.png" || filename == "fanart.jpg")
    return KODI::ART::TYPE::FANART;
  else if (filename == "cover.png" || filename == "cover.jpg")
    return KODI::ART::TYPE::POSTER;
  else if (filename == "small_cover.png" || filename == "small_cover.jpg")
    return KODI::ART::TYPE::THUMB;
  return {};
}

} // Unnamed namespace

CVideoTagLoaderFFmpeg::CVideoTagLoaderFFmpeg(const CFileItem& item,
                                             const ADDON::ScraperPtr& info,
                                             bool lookInFolder)
  : IVideoInfoTagLoader(item, info, lookInFolder),
    m_info(info)
{
  std::string filename =
      item.IsStack() ? CStackDirectory::GetFirstStackedFile(item.GetPath()) : item.GetPath();

  m_file = new CFile;

  if (!m_file->Open(filename))
  {
    delete m_file;
    m_file = nullptr;
    return;
  }

  int blockSize = m_file->GetChunkSize();
  int bufferSize = blockSize > 1 ? blockSize : 4096;
  uint8_t* buffer = (uint8_t*)av_malloc(bufferSize);
  m_ioctx =
      avio_alloc_context(buffer, bufferSize, 0, m_file, vfs_file_read, nullptr, vfs_file_seek);

  m_fctx = avformat_alloc_context();
  m_fctx->pb = m_ioctx;

  if (m_file->IoControl(IOControl::SEEK_POSSIBLE, nullptr) != 1)
    m_ioctx->seekable = 0;

  const AVInputFormat* iformat = nullptr;
  av_probe_input_buffer(m_ioctx, &iformat, m_item.GetPath().c_str(), nullptr, 0, 0);
  if (avformat_open_input(&m_fctx, m_item.GetPath().c_str(), iformat, nullptr) < 0)
  {
    delete m_file;
    m_file = nullptr;
  }
}

CVideoTagLoaderFFmpeg::~CVideoTagLoaderFFmpeg()
{
  if (m_fctx)
    avformat_close_input(&m_fctx);
  if (m_ioctx)
  {
    av_free(m_ioctx->buffer);
    av_free(m_ioctx);
  }
  delete m_file;
}

bool CVideoTagLoaderFFmpeg::HasInfo() const
{
  if (!m_file)
    return false;

  for (size_t i = 0; i < m_fctx->nb_streams; ++i)
  {
    const AVDictionaryEntry* avtag =
        av_dict_get(m_fctx->streams[i]->metadata, "filename", nullptr, AV_DICT_IGNORE_SUFFIX);
    if (avtag && strcmp(avtag->value, "kodi-metadata") == 0)
    {
      m_metadata_stream = i;
      return true;
    }
    else if (avtag && strcmp(avtag->value, "kodi-override-metadata") == 0)
    {
      m_metadata_stream = i;
      m_override_data = true;
      return true;
    }
  }

  if (m_item.IsType(".mkv"))
  {
    return av_dict_get(m_fctx->metadata, "IMDBURL", nullptr, AV_DICT_IGNORE_SUFFIX) ||
           av_dict_get(m_fctx->metadata, "TMDBURL", nullptr, AV_DICT_IGNORE_SUFFIX) ||
           av_dict_get(m_fctx->metadata, "TITLE", nullptr, AV_DICT_IGNORE_SUFFIX);
  }
  else if (m_item.IsType(".mp4|.m4v") || m_item.IsType(".avi"))
    return av_dict_get(m_fctx->metadata, "title", nullptr, AV_DICT_IGNORE_SUFFIX);
  else
    return false;
}

CInfoScanner::InfoType CVideoTagLoaderFFmpeg::Load(CVideoInfoTag& tag,
                                                   bool prioritise,
                                                   std::vector<EmbeddedArt>* art)
{
  // A file that didn't open, as HasInfo() reports, where the loader is made without asking it
  if (!m_file)
    return CInfoScanner::InfoType::NONE;

  if (m_item.IsType(".mkv"))
    return LoadMKV(tag, prioritise, art);
  else if (m_item.IsType(".mp4|.m4v"))
    return LoadMP4(tag, art);
  else if (m_item.IsType(".avi"))
    return LoadAVI(tag, art);
  else
    return CInfoScanner::InfoType::NONE;
}

CInfoScanner::InfoType CVideoTagLoaderFFmpeg::LoadMKV(CVideoInfoTag& tag,
                                                      bool prioritise,
                                                      std::vector<EmbeddedArt>* art)
{
  // embedded art
  for (size_t i = 0; i < m_fctx->nb_streams; ++i)
  {
    const auto& stream = m_fctx->streams[i];
    if ((stream->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0)
      continue;

    const AVDictionaryEntry* filenameTag =
        av_dict_get(stream->metadata, "filename", nullptr, AV_DICT_IGNORE_SUFFIX);
    const AVDictionaryEntry* mimeTag =
        av_dict_get(stream->metadata, "mimetype", nullptr, AV_DICT_IGNORE_SUFFIX);

    if (filenameTag && strcmp(filenameTag->value, "") != 0 && mimeTag)
    {
      const std::string type = filenameToType(filenameTag->value);

      if (type.empty())
        continue;

      const size_t size = stream->attached_pic.size;
      if (art)
        art->emplace_back(stream->attached_pic.data, size, mimeTag->value, type);
      else
        tag.m_coverArt.emplace_back(size, mimeTag->value, type);
    }
  }

  if (m_metadata_stream != -1)
  {
    auto* data = m_fctx->streams[m_metadata_stream]->codecpar->extradata;
    const char* content = reinterpret_cast<const char*>(data);
    if (!m_override_data)
    {
      CNfoFile nfo;
      nfo.GetDetails(tag, content);
      return CInfoScanner::InfoType::FULL;
    }

    // Read once, as the scanner loads it again over the scraper's details
    if (!m_overrideRead)
    {
      m_overrideResult = m_overrideNfo.CreateFromText(content ? content : "", m_info);
      // Its stream holds it to override a scraper's details, whether or not it says so itself
      if (m_overrideResult == CInfoScanner::InfoType::FULL)
        m_overrideResult = CInfoScanner::InfoType::OVERRIDE;
      m_overrideRead = true;
    }

    using enum CInfoScanner::InfoType;
    if (m_overrideResult == OVERRIDE || m_overrideResult == COMBINED)
      m_overrideNfo.GetDetails(tag, nullptr, prioritise);
    if (m_overrideResult == URL || m_overrideResult == COMBINED)
      m_url = m_overrideNfo.ScraperUrl();
    return m_overrideResult;
  }

  AVDictionaryEntry* avtag = nullptr;
  bool hasTitle = false;
  while ((avtag = av_dict_get(m_fctx->metadata, "", avtag, AV_DICT_IGNORE_SUFFIX)))
  {
    if (StringUtils::CompareNoCase(avtag->key, "imdburl") == 0 ||
        StringUtils::CompareNoCase(avtag->key, "tmdburl") == 0)
    {
      CNfoFile nfo;
      nfo.CreateFromText(avtag->value, m_info);
      // Try other tags if the scraper wont use the url:
      if (nfo.ScraperUrl().HasUrls())
      {
        m_url = nfo.ScraperUrl();
        return CInfoScanner::InfoType::URL;
      }
    }
    else if (StringUtils::CompareNoCase(avtag->key, "title") == 0)
    {
      tag.SetTitle(avtag->value);
      hasTitle = true;
    }
    else if (StringUtils::CompareNoCase(avtag->key, "director") == 0)
      tag.SetDirector(StringUtils::Split(avtag->value, " / "));
    else if (StringUtils::CompareNoCase(avtag->key, "date_released") == 0)
      tag.SetYear(atoi(avtag->value));
  }

  return hasTitle ? CInfoScanner::InfoType::TITLE : CInfoScanner::InfoType::NONE;
}

// https://wiki.multimedia.cx/index.php/FFmpeg_Metadata
CInfoScanner::InfoType CVideoTagLoaderFFmpeg::LoadMP4(CVideoInfoTag& tag,
                                                      std::vector<EmbeddedArt>* art)
{
  bool hasfull = false;
  AVDictionaryEntry* avtag = nullptr;
  // If either description or synopsis is found, assume user wants to use the tag info only
  while ((avtag = av_dict_get(m_fctx->metadata, "", avtag, AV_DICT_IGNORE_SUFFIX)))
  {
    if (strcmp(avtag->key, "title") == 0)
      tag.SetTitle(avtag->value);
    else if (strcmp(avtag->key, "composer") == 0)
      tag.SetWritingCredits(StringUtils::Split(avtag->value, " / "));
    else if (strcmp(avtag->key, "genre") == 0)
      tag.SetGenre(StringUtils::Split(avtag->value, " / "));
    else if (strcmp(avtag->key, "date") == 0)
      tag.SetYear(atoi(avtag->value));
    else if (strcmp(avtag->key, "description") == 0)
    {
      tag.SetPlotOutline(avtag->value);
      hasfull = true;
    }
    else if (strcmp(avtag->key, "synopsis") == 0)
    {
      tag.SetPlot(avtag->value);
      hasfull = true;
    }
    else if (strcmp(avtag->key, "track") == 0)
    {
      // A number, possibly followed by the total ("3/12")
      const std::string_view value{avtag->value};
      if (int track{0};
          std::from_chars(value.data(), value.data() + value.size(), track).ec == std::errc{})
        tag.m_iTrack = track;
    }
    else if (strcmp(avtag->key, "album") == 0)
      tag.SetAlbum(avtag->value);
    else if (strcmp(avtag->key, "artist") == 0)
      tag.SetArtist(StringUtils::Split(avtag->value, " / "));
  }

  for (size_t i = 0; i < m_fctx->nb_streams; ++i)
  {
    if ((m_fctx->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0)
      continue;

    const size_t size = m_fctx->streams[i]->attached_pic.size;
    const std::string type = KODI::ART::TYPE::POSTER;
    if (art)
      art->emplace_back(m_fctx->streams[i]->attached_pic.data, size, "image/png", type);
    else
      tag.m_coverArt.emplace_back(size, "image/png", type);
  }

  return hasfull ? CInfoScanner::InfoType::FULL : CInfoScanner::InfoType::TITLE;
}

// https://wiki.multimedia.cx/index.php/FFmpeg_Metadata#AVI
CInfoScanner::InfoType CVideoTagLoaderFFmpeg::LoadAVI(CVideoInfoTag& tag,
                                                      std::vector<EmbeddedArt>* art)
{
  AVDictionaryEntry* avtag = nullptr;
  while ((avtag = av_dict_get(m_fctx->metadata, "", avtag, AV_DICT_IGNORE_SUFFIX)))
  {
    if (strcmp(avtag->key, "title") == 0)
      tag.SetTitle(avtag->value);
    else if (strcmp(avtag->key, "date") == 0)
      tag.SetYear(atoi(avtag->value));
  }

  return CInfoScanner::InfoType::TITLE;
}
