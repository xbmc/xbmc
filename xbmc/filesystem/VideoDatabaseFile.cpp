/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoDatabaseFile.h"

#include "URL.h"
#include "filesystem/VideoDatabaseDirectory/DirectoryNode.h"
#include "filesystem/VideoDatabaseDirectory/QueryParams.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"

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
  std::string strFileName = URIUtils::GetFileName(url.Get());
  if (strFileName.empty())
    return "";

  URIUtils::RemoveExtension(strFileName);
  if (!StringUtils::IsNaturalNumber(strFileName))
    return "";
  long idDb = atol(strFileName.c_str());

  VideoDbContentType type = GetType(url);
  if (type == VideoDbContentType::UNKNOWN)
    return "";

  std::string realFilename;
  // The last path element of a movie version or extra is its version id
  if (url.HasOption("assetType"))
  {
    VIDEODATABASEDIRECTORY::CQueryParams params;
    VIDEODATABASEDIRECTORY::CDirectoryNode::GetDatabaseInfo(url.Get(), params);
    CVideoInfoTag tag;
    if (params.GetMovieId() >= 0 &&
        KODI::VIDEO::LIBRARY::TryGetDetailsByTypeAndId(
            KODI::MEDIA::TYPE::MOVIE, static_cast<int>(params.GetMovieId()), tag, nullptr,
            VideoDbDetailsNone, -1, static_cast<int>(idDb)) == CDatabase::GetResult::Ok)
      realFilename = tag.m_strFileNameAndPath;
  }
  else
    KODI::VIDEO::LIBRARY::GetFilePathById(idDb, realFilename, type);

  return realFilename;
}
