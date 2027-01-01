/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/RegExp.h"
#include "video/Episode.h"

#include <map>
#include <string>
#include <vector>

class CFileItem;

class CEpisodeUtils
{
public:
  static bool EnumerateEpisodeItem(const CFileItem* item,
                                   KODI::VIDEO::EPISODELIST& episodeList,
                                   KODI::REGEXP::RegExpCache* cache = nullptr);

  static std::string GetEpisodesLabel(const CFileItem& item);

  //! An episode's season and number, with its index in a list or its id in the library
  struct NumberedEpisode
  {
    int season{-1};
    int episode{-1};
    int id{-1};
  };

  /*!
   \brief Find which episodes of a file in the library are those that the file lists now.
   They are the ones of the same season and number. If there are none, but as many of both, the file
   has been renumbered as a whole and they are in the same order.
   \param listed the episodes the file lists
   \param known the episodes the library has of it, of which those are left that aren't found
   \return the ids in known of those that are, by the ones in listed
   */
  static std::map<int, int> MatchEpisodes(std::vector<NumberedEpisode> listed,
                                          std::vector<NumberedEpisode>& known);
};
