/*
 *  Copyright (C) 2005-2025 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DiscDirectoryHelper.h"
#include "FileItemList.h"
#include "threads/CriticalSection.h"
#include "utils/DiscsUtils.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>

#ifdef HAVE_LIBBLURAY
#include "bluray/M2TSParser.h"
#include "bluray/PlaylistStructure.h"
#include "bluray/ProjectParser.h"
#endif

struct Disc
{
  bool mapsSet{false};
  //! The format of the disc the maps were read from
  UTILS::DISCS::DiscType type{UTILS::DISCS::DiscType::UNKNOWN};
  XFILE::PlaylistMap playlistMap;
  XFILE::ClipMap clipMap;
  CFileItemList itemMap;

  std::optional<bool> menuSupport;

  std::optional<std::string> discTitle;
  std::optional<std::string> discId;

#ifdef HAVE_LIBBLURAY
  std::map<unsigned int, XFILE::BlurayPlaylistInformation, std::less<>> playlists;
  std::map<unsigned int, unsigned int, std::less<>> titleMap;

  //! By the clip files the streams are read from \sa XFILE::GetStreamClipFiles
  std::map<std::string, XFILE::StreamMap, std::less<>> streamMap;

  std::optional<int> mainPlaylist;

  //! What the disc's authoring project named, where it left one behind
  std::optional<XFILE::ProjectInformation> project;
#endif

  //! Identifies the content held, so a disc replaced at the same path is noticed (see CheckDisc)
  std::string fingerprint;

  //! When this disc was last used, to decide which to drop when the cache is full. Mutable as
  //! recency is not part of what the cache holds, so reading a disc's information updates it too.
  mutable uint64_t lastUsed{0};
};

using CacheMap = std::map<std::string, Disc, std::less<>>;

namespace XFILE
{
class CDiscCache
{
public:
  CDiscCache() = default;
  ~CDiscCache() = default;
  CDiscCache(const CDiscCache&) = delete;
  CDiscCache& operator=(const CDiscCache&) = delete;

  void Clear();

  void SetMaps(const std::string& path,
               UTILS::DISCS::DiscType type,
               const PlaylistMap& playlistmap,
               const ClipMap& clipmap,
               const CFileItemList& itemmap);
  void SetMenuSupport(const std::string& path, bool menuSupport);
  void SetDiscTitle(const std::string& path, const std::string& title);
  void SetDiscId(const std::string& path, const std::string& id);

  /*!
   \brief Get what a disc's playlists were read as.
   \param type the type of disc to have been read. An image's path doesn't tell which type it holds,
   so the maps may be of the other.
   \return true if the maps are held
   */
  bool GetMaps(const std::string& path,
               UTILS::DISCS::DiscType type,
               PlaylistMap& playlistmap,
               ClipMap& clipmap,
               CFileItemList& itemmap) const;
  /*!
   \brief Get whether the disc's playlists have been read, without copying them as GetMaps() does.
   A disc they were read from is of the type they were read as, while it is still the disc at the
   path.
   \param[out] type of the disc they were read from; set only when true is returned
   \param[out] fingerprint of the disc they were read from, as CheckDisc() was last given it; set
   only when true is returned
   \return true if the disc's playlists have been read
   */
  bool HasMaps(const std::string& path,
               UTILS::DISCS::DiscType& type,
               std::string& fingerprint) const;

  /*!
   \brief Get whether this disc supports menus, if already determined.
   \param[out] menuSupport set only when true is returned
   \return true if the disc has been probed for menu support before
   */
  bool GetMenuSupport(const std::string& path, bool& menuSupport) const;

  /*!
   \brief Get the name the disc gives itself, if already read.
   \param[out] title set only when true is returned, empty when the disc names itself nothing
   \return true if the disc has been opened for its name before
   */
  bool GetDiscTitle(const std::string& path, std::string& title) const;

  /*!
   \brief Get the disc's identifier, if already read.
   \return true if the disc has been opened for its identifier before
   */
  bool GetDiscId(const std::string& path, std::string& id) const;

#ifdef HAVE_LIBBLURAY
  void SetPlaylistInfo(const std::string& path,
                       unsigned int playlist,
                       const BlurayPlaylistInformation& playlistInfo);
  //! The streams read from a playlist's clip files, for each playlist playing the same files
  //! \param clipFiles as GetStreamClipFiles() names them
  void SetClipStreamInfo(const std::string& path,
                         const std::string& clipFiles,
                         const StreamMap& streams);
  void SetProject(const std::string& path, const ProjectInformation& project);
  void SetMainPlaylist(const std::string& path, int mainPlaylist);

  bool GetPlaylistInfo(const std::string& path,
                       unsigned int playlist,
                       BlurayPlaylistInformation& playlistInfo) const;
  bool GetClipStreamInfo(const std::string& path,
                         const std::string& clipFiles,
                         StreamMap& streams) const;

  /*!
   \brief Get the main playlist named in the disc's disc.inf, if already looked for.
   \param[out] mainPlaylist set only when true is returned, -1 when the disc names no playlist
   \return true if the disc has been examined for a main playlist before
   */
  bool GetMainPlaylist(const std::string& path, int& mainPlaylist) const;

  /*!
   \brief Get what the disc's authoring project named, if already read.
   \param[out] project set only when true is returned
   \return true if the disc has been examined for a project before
   */
  bool GetProject(const std::string& path, ProjectInformation& project) const;
#endif

  //! Drop everything held for a disc, as its information no longer describes what is in the drive
  void ClearDisc(const std::string& path);

  /*!
   \brief Drop everything held for a disc if it is not the disc it was read from.
   \param fingerprint identifies the disc's content, eg. the modification time and size of its
   index or image
   */
  void CheckDisc(const std::string& path, const std::string& fingerprint);

  /*!
   \brief Identify a disc's content by the modification time and size of its index or image, as
   CheckDisc() is given it.
   \return empty if the file can't be found
   */
  static std::string GetFingerprint(const std::string& discFile);

private:
  /*!
   \brief Find a disc, recording that it has been used. m_cs must be held.
   \return the disc, or nullptr if nothing is held for it
   */
  const Disc* Find(const std::string& path) const;

  /*!
   \brief Find a disc, adding it if nothing is held for it yet, and recording that it has been
   used. Adding may drop the least recently used disc. m_cs must be held.
   */
  Disc& FindOrCreate(const std::string& path);

  //! Drop the least recently used discs until the cache is within its limit. m_cs must be held.
  void Evict();

  CacheMap m_cache;

  //! Ticks on every use, to order the discs by how recently they were used
  mutable uint64_t m_useCounter{0};

  mutable CCriticalSection m_cs;
};
} // namespace XFILE
