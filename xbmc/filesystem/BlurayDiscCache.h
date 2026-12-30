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
#include "bluray/M2TSParser.h"
#include "bluray/PlaylistStructure.h"
#include "bluray/ProjectParser.h"
#include "threads/CriticalSection.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct Disc
{
  std::map<unsigned int, XFILE::BlurayPlaylistInformation, std::less<>> playlists;
  std::map<unsigned int, unsigned int, std::less<>> titleMap;

  bool mapsSet{false};
  XFILE::PlaylistMap playlistMap;
  XFILE::ClipMap clipMap;
  CFileItemList itemMap;

  //! By the clip files the streams are read from \sa XFILE::GetStreamClipFiles
  std::map<std::string, XFILE::StreamMap, std::less<>> streamMap;

  std::optional<bool> menuSupport;
  std::optional<int> mainPlaylist;

  std::optional<std::string> discTitle;
  std::optional<std::string> discId;

  //! What the disc's authoring project named, where it left one behind
  std::optional<XFILE::ProjectInformation> project;

  //! Identifies the content held, so a disc replaced at the same path is noticed (see CheckDisc)
  std::string fingerprint;

  //! When this disc was last used, to decide which to drop when the cache is full. Mutable as
  //! recency is not part of what the cache holds, so reading a disc's information updates it too.
  mutable uint64_t lastUsed{0};

  //! What keeps the disc from being dropped, for as long as one of them lives (see
  //! XFILE::CBlurayDiscKeep). Mutable as a disc read is kept as one written is.
  mutable std::vector<std::weak_ptr<const int>> keptBy;
};

using CacheMap = std::map<std::string, Disc, std::less<>>;

namespace XFILE
{
/*!
 \brief Keeps the discs a thread uses of the cache, while it collects for the keep, from being
 dropped for as long as the keep lives, the cache holding more than its limit if need be. A disc
 read ahead of a scan is kept until the scan is done with it, as the least recently used disc,
 which is dropped first, is otherwise the next one the scan comes to.
 */
class CBlurayDiscKeep
{
public:
  CBlurayDiscKeep() = default;
  CBlurayDiscKeep(const CBlurayDiscKeep&) = delete;
  CBlurayDiscKeep& operator=(const CBlurayDiscKeep&) = delete;

  //! While it lives, the discs this thread uses of the cache are kept by the keep
  class CCollect
  {
  public:
    explicit CCollect(const CBlurayDiscKeep& keep);
    ~CCollect();
    CCollect(const CCollect&) = delete;
    CCollect& operator=(const CCollect&) = delete;

  private:
    const CBlurayDiscKeep* m_previous;
  };

private:
  friend class CBlurayDiscCache;

  //! What the discs kept hold on to, which lets them go when the keep goes
  std::shared_ptr<const int> m_token{std::make_shared<const int>(0)};
};

class CBlurayDiscCache
{
public:
  CBlurayDiscCache() = default;
  ~CBlurayDiscCache() = default;
  CBlurayDiscCache(const CBlurayDiscCache&) = delete;
  CBlurayDiscCache& operator=(const CBlurayDiscCache&) = delete;

  void Clear();

  void SetPlaylistInfo(const std::string& path,
                       unsigned int playlist,
                       const BlurayPlaylistInformation& playlistInfo);
  void SetMaps(const std::string& path,
               const PlaylistMap& playlistmap,
               const ClipMap& clipmap,
               const CFileItemList& itemmap);
  //! The streams read from a playlist's clip files, for each playlist playing the same files
  //! \param clipFiles as GetStreamClipFiles() names them
  void SetClipStreamInfo(const std::string& path,
                         const std::string& clipFiles,
                         const StreamMap& streams);
  void SetMenuSupport(const std::string& path, bool menuSupport);
  void SetProject(const std::string& path, const ProjectInformation& project);
  void SetMainPlaylist(const std::string& path, int mainPlaylist);
  void SetDiscTitle(const std::string& path, const std::string& title);
  void SetDiscId(const std::string& path, const std::string& id);

  bool GetPlaylistInfo(const std::string& path,
                       unsigned int playlist,
                       BlurayPlaylistInformation& playlistInfo) const;
  bool GetMaps(const std::string& path,
               PlaylistMap& playlistmap,
               ClipMap& clipmap,
               CFileItemList& itemmap) const;
  /*!
   \brief Get whether the disc's playlists have been read, without copying them as GetMaps() does.
   A disc they were read from is a bluray, while it is still the disc at the path.
   \param[out] fingerprint of the disc they were read from, as CheckDisc() was last given it; set
   only when true is returned
   \return true if the disc's playlists have been read
   */
  bool HasMaps(const std::string& path, std::string& fingerprint) const;
  bool GetClipStreamInfo(const std::string& path,
                         const std::string& clipFiles,
                         StreamMap& streams) const;

  /*!
   \brief Get whether this disc supports menus, if already determined.
   \param[out] menuSupport set only when true is returned
   \return true if the disc has been probed for menu support before
   */
  bool GetMenuSupport(const std::string& path, bool& menuSupport) const;

  /*!
   \brief Get the main playlist named in the disc's disc.inf, if already looked for.
   \param[out] mainPlaylist set only when true is returned, -1 when the disc names no playlist
   \return true if the disc has been examined for a main playlist before
   */
  bool GetMainPlaylist(const std::string& path, int& mainPlaylist) const;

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

  /*!
   \brief Get what the disc's authoring project named, if already read.
   \param[out] project set only when true is returned
   \return true if the disc has been examined for a project before
   */
  bool GetProject(const std::string& path, ProjectInformation& project) const;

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

  //! Have the keep this thread collects for, if any, keep a disc it used. m_cs must be held.
  static void Collect(const Disc& disc);

  /*!
   \brief Drop the least recently used discs until the cache is within its limit, of those not
   kept, and never the one spared. m_cs must be held.
   */
  void Evict(const std::string& spare);

  CacheMap m_cache;

  //! Ticks on every use, to order the discs by how recently they were used
  mutable uint64_t m_useCounter{0};

  mutable CCriticalSection m_cs;
};
} // namespace XFILE
