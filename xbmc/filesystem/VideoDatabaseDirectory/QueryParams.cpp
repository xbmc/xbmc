/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "QueryParams.h"

#include "DirectoryNode.h"
#include "video/VideoDatabase.h"

#include <charconv>

using namespace XFILE::VIDEODATABASEDIRECTORY;

CQueryParams::CQueryParams()
{
  m_idMovie = -1;
  m_idGenre = -1;
  m_idCountry = -1;
  m_idYear = -1;
  m_idActor = -1;
  m_idDirector = -1;
  m_idContent = static_cast<long>(VideoDbContentType::UNKNOWN);
  m_idShow = -1;
  m_idSeason = -1;
  m_idEpisode = -1;
  m_idStudio = -1;
  m_idMVideo = -1;
  m_idAlbum = -1;
  m_idSet = -1;
  m_idTag = -1;
}

void CQueryParams::SetQueryParam(NodeType nodeType, const std::string& strNodeName)
{
  //! @todo validation of node names should probably happen during url parsing rather than
  // afterwards, but the potential impact would be much larger.

  // nodes with non-numeric values
  if (nodeType == NodeType::OVERVIEW)
  {
      if (strNodeName == "tvshows")
        m_idContent = static_cast<long>(VideoDbContentType::TVSHOWS);
      else if (strNodeName == "musicvideos")
        m_idContent = static_cast<long>(VideoDbContentType::MUSICVIDEOS);
      else
        m_idContent = static_cast<long>(VideoDbContentType::MOVIES);

      return;
  }

  // nodes with signed numeric values stored in a long field
  long* field{nullptr};

  switch (nodeType)
  {
    case NodeType::GENRE:
      field = &m_idGenre;
      break;
    case NodeType::COUNTRY:
      field = &m_idCountry;
      break;
    case NodeType::YEAR:
      field = &m_idYear;
      break;
    case NodeType::ACTOR:
      field = &m_idActor;
      break;
    case NodeType::DIRECTOR:
      field = &m_idDirector;
      break;
    case NodeType::TITLE_MOVIES:
    case NodeType::RECENTLY_ADDED_MOVIES:
      field = &m_idMovie;
      break;
    case NodeType::TITLE_TVSHOWS:
    case NodeType::INPROGRESS_TVSHOWS:
      field = &m_idShow;
      break;
    case NodeType::SEASONS:
      field = &m_idSeason;
      break;
    case NodeType::EPISODES:
    case NodeType::RECENTLY_ADDED_EPISODES:
      field = &m_idEpisode;
      break;
    case NodeType::STUDIO:
      field = &m_idStudio;
      break;
    case NodeType::TITLE_MUSICVIDEOS:
    case NodeType::RECENTLY_ADDED_MUSICVIDEOS:
      field = &m_idMVideo;
      break;
    case NodeType::MUSICVIDEOS_ALBUM:
      field = &m_idAlbum;
      break;
    case NodeType::SETS:
      field = &m_idSet;
      break;
    case NodeType::TAGS:
      field = &m_idTag;
      break;
    case NodeType::VIDEOVERSIONS:
      field = &m_idVideoVersion;
      break;
    case NodeType::MOVIE_ASSET_TYPES:
      field = &m_videoAssetType;
      break;
    case NodeType::MOVIE_ASSETS:
      field = &m_idVideoAsset;
      break;
    default:
      break;
  }

  if (field)
  {
    //! @todo: remove partial emulation of previous atol-based implementation in case of invalid
    //! number. Check that callers don't rely on it (error detection maybe?)
    *field = 0;
    const char* end = strNodeName.data() + strNodeName.size();

    auto [ptr, ec] = std::from_chars(strNodeName.data(), end, *field);

    if (ec != std::errc() || ptr != end)
      m_isValid = false;
  }
}
