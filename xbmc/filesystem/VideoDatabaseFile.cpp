/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoDatabaseFile.h"

#include "URL.h"
#include "filesystem/VideoDatabaseDirectory.h"
#include "filesystem/VideoDatabaseDirectory/QueryParams.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"

#include <limits>

using namespace XFILE;

CVideoDatabaseFile::CVideoDatabaseFile(void)
  : COverrideFile(true)
{ }

CVideoDatabaseFile::~CVideoDatabaseFile(void) = default;

CVideoInfoTag CVideoDatabaseFile::GetVideoTag(const CURL& url)
{
  CVideoInfoTag tag;

  std::string strFileName = URIUtils::GetFileName(url.Get());
  if (strFileName.empty())
    return tag;

  URIUtils::RemoveExtension(strFileName);
  if (!StringUtils::IsNaturalNumber(strFileName))
    return tag;
  long idDb = atol(strFileName.c_str());

  VideoDbContentType type = GetType(url);
  if (type == VideoDbContentType::UNKNOWN)
    return tag;

  tag = KODI::VIDEO::LIBRARY::GetDetailsByTypeAndId(type, idDb);

  return tag;
}

VideoDbContentType CVideoDatabaseFile::GetType(const CURL& url)
{
  std::string strPath = URIUtils::GetDirectory(url.Get());
  if (strPath.empty())
    return VideoDbContentType::UNKNOWN;

  std::vector<std::string> pathElem = StringUtils::Split(strPath, "/");
  if (pathElem.empty())
    return VideoDbContentType::UNKNOWN;

  const std::string& itemType = pathElem.at(2);
  VideoDbContentType type;
  if (itemType == "movies" || itemType == "recentlyaddedmovies")
    type = VideoDbContentType::MOVIES;
  else if (itemType == "episodes" || itemType == "recentlyaddedepisodes" || itemType == "inprogresstvshows" || itemType == "tvshows")
    type = VideoDbContentType::EPISODES;
  else if (itemType == "musicvideos" || itemType == "recentlyaddedmusicvideos")
    type = VideoDbContentType::MUSICVIDEOS;
  else
    type = VideoDbContentType::UNKNOWN;

  return type;
}

std::string CVideoDatabaseFile::TranslatePath(const CURL& url)
{
  if (!url.IsProtocol("videodb"))
    return "";

  const std::string urlPath = url.Get();

  if (URIUtils::GetFileName(urlPath).empty())
    return "";

  VideoDbContentType type = GetType(url);
  if (type == VideoDbContentType::UNKNOWN)
    return "";

  XFILE::VIDEODATABASEDIRECTORY::CQueryParams params;
  if (!XFILE::CVideoDatabaseDirectory::GetQueryParams(urlPath, params) || !params.IsValid())
    return "";

  // A file id is most accurate when available.
  if (long idFile = params.GetVideoAssetId(); idFile != -1)
  {
    if (idFile >= 0 && idFile <= std::numeric_limits<int>::max())
    {
      CVideoInfoTag tag;
      if (KODI::VIDEO::LIBRARY::GetFileInfo("", tag, static_cast<int>(idFile)))
        return tag.m_strFileNameAndPath;
    }
  }
  else
  {
    long idMedia = -1;
    if (type == VideoDbContentType::MOVIES)
      idMedia = params.GetMovieId();
    else if (type == VideoDbContentType::EPISODES)
      idMedia = params.GetEpisodeId();
    else if (type == VideoDbContentType::MUSICVIDEOS)
      idMedia = params.GetMVideoId();

    if (idMedia >= 0 && idMedia <= std::numeric_limits<int>::max())
    {
      std::string realFilename;
      KODI::VIDEO::LIBRARY::GetFilePathById(static_cast<int>(idMedia), realFilename, type);
      return realFilename;
    }
  }

  return "";
}
