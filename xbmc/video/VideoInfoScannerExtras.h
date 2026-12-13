/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <set>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;
class CVideoDatabase;
class CVideoInfoTag;

namespace KODI::VIDEO
{
class CVideoInfoScannerArt;

/*!
 \brief The extra a movie already has that is the same as one of a disc of it. A movie on more than
 one disc (eg. its 4K and HD editions) may have the same extras on each, named a little differently
 (eg. Gag Reel and Gagreel), and playing all of a kind of extra under a different code.
 \param existing the extras the movie has
 \param extra one of the extras a disc names
 \return the same extra, one of existing, or nullptr where the movie has none
 */
const CFileItem* FindExtraOnAnotherDisc(const CFileItemList& existing, const CFileItem& extra);

/*!
 \brief Move an extra a movie has on one of its discs to its better copy on another disc, with its
 watched state and bookmarks. The movie's other items on the first disc stay where they are.
 \param db the library
 \param dbId the movie
 \param extra the better copy, a playlist of the disc being read, with the streams read from it
 \param other the extra the movie has, as its extras list shows it
 \return whether the extra moved
 */
bool MoveExtraToItsBetterCopy(CVideoDatabase& db,
                              int dbId,
                              const CFileItem& extra,
                              const CVideoInfoTag& other);

/*!
 \brief Adds the video extras a scan finds to the movies they belong to.

 One class belongs to a scan, and lives as long as it does.
 */
class CVideoInfoScannerExtras
{
public:
  CVideoInfoScannerExtras(CVideoDatabase& database, const CVideoInfoScannerArt& art);

  /*!
   \brief Add the videos in an extras folder, and in the folders below it, as extras of a movie.
   \param dbId the movie
   \param path the extras folder
   */
  void AddVideoExtras(int dbId, const std::string& path);

  /*!
   \brief Add the extras each bluray of a movie names, once the movie is in the library.
   \param item the movie, which may be a stack of discs
   */
  void AddMovieDiscExtras(const CFileItem& item);

  /*!
   \brief Add the video extras folders of a movie whose folder holds its disc structure. Such a
   folder is listed as the disc's file, so its extras folders are not in the listing scanned.
   An extras folder is looked at only where its extras, in it or in the folders below it, have
   changed since it was last added, unless rescan.
   \param discFolder the folder holding the movie's disc structure
   \param discChanged whether that folder has changed, so may hold a new extras folder
   \param rescan whether an extras folder is looked at even where it hasn't changed
   \return whether an extras folder was added again, so may have lost an extra
   */
  bool AddVideoExtrasBesideDisc(const std::string& discFolder,
                                bool discChanged,
                                bool rescan = false);

  /*!
   \brief Record the extras of an extras folder as added, so that it is looked at again only once
   they change.
   \param folder the extras folder
   */
  void SetVideoExtrasHash(const std::string& folder);

  /*!
   \brief The folders below a folder the library knows of. The extras of a disc are known only
   by the paths of its playlists (bluray://), which are taken as the folder holding the disc.
   \param db database connection to use
   \param folder the folder to look below
   \return the folders, each with a slash at its end
   */
  static std::vector<std::string> GetKnownFolders(CVideoDatabase& db, const std::string& folder);

  /*!
   \brief Add the extras of a movie being refreshed: those each of its blurays names, and those of
   the extras folders beside its files, whether or not they have changed since they were last
   added. A scan finds these as it lists the movie's folders, which a refresh does not.
   \param dbId the movie, once its versions and extras are its own
   \param useFolderNames whether the movie's folder names it, without which it has no extras folders
   */
  void AddMovieExtras(int dbId, bool useFolderNames);

  /*!
   \brief Record that the scan added a movie from an export's full nfo. Its extras are then only
   those the nfos of an export record: its discs are not read for theirs, and an extra without an
   nfo is not added. A later scan, the movie being in the library, adds what has been added since as usual.
   \param dbId the movie
   */
  void SetRestoredFromNfo(int dbId) { m_restoredFromNfo.insert(dbId); }

private:
  std::set<int> m_restoredFromNfo;

  //! Whether a disc already giving the movie extras is read again, as a refresh does
  bool m_rereadDiscs{false};

  /*!
   \brief Add the extras a bluray names as extras of a movie.
   \param disc path of the disc (index.bdmv, an .iso, or one of its bluray:// playlists)
   \param dbId the movie
   \return true if the disc names extras, whether or not they were already in the library
   */
  bool AddDiscExtras(const std::string& disc, int dbId);

  /*!
   \brief Add the versions and extras an exported nfo of a bluray records, each with its playlist.
   \param disc path of the disc (index.bdmv or an .iso)
   \param folder the extras folder holding it, whose scraper reads the nfo
   \param dbId the movie
   \return true if the nfo records any of the disc's playlists as versions or extras
   */
  bool AddNfoDiscExtras(const std::string& disc, const std::string& folder, int dbId);

  CVideoDatabase& m_database;
  const CVideoInfoScannerArt& m_art;
};
} // namespace KODI::VIDEO
