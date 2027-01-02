/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DiscDirectoryHelper.h"
#include "IDirectory.h"
#include "IPlaylistHints.h"
#include "URL.h"
#include "utils/DiscsUtils.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif

#include <memory>
#include <optional>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;
class CStreamDetails;

class TestDiscDirectory;

namespace XFILE
{
/*!
 \brief Lists the titles of a disc, whatever its format - those that are its movie, its episodes or
 its extras, as the path below root/ asks for (see GetDirectory).

 A format's directory reads the disc, and describes what it holds as playlists. A title of a disc
 whose format has no playlists is one of its own.
 */
class CDiscDirectory : public IDirectory
{
public:
  CDiscDirectory() = default;
  ~CDiscDirectory() override = default;
  CDiscDirectory(const CDiscDirectory&) = delete;
  CDiscDirectory& operator=(const CDiscDirectory&) = delete;
  CDiscDirectory(CDiscDirectory&&) = delete;
  CDiscDirectory& operator=(CDiscDirectory&&) = delete;

  bool GetDirectory(const CURL& url, CFileItemList& items) override;

  /*!
   \brief Resolve the disc's path through its directory handler, without touching the disc.
   */
  void SetRealPath(const std::string& root);

  //! What the disc cache knows a disc by
  static std::string GetCachePath(const CURL& url, const std::string& realPath);

  /*!
   \brief Set the stream details of a playlist's item: its first video stream, with both HDR types,
   its audio streams and its subtitles.
   */
  static void SetStreamDetails(const PlaylistInformation& p, CStreamDetails& details);

protected:
  //! The format of the discs read
  virtual UTILS::DISCS::DiscType GetDiscType() const = 0;

  /*!
   \brief Read every playlist on the disc, without their streams where reading those is slow.
   \return true if any playlist was read
   */
  virtual bool ReadPlaylists(std::vector<PlaylistInformation>& playlists) = 0;

  /*!
   \brief Populate the stream details of a playlist on this disc.
   Reading them can be slow, so it is only done once a playlist is known to be wanted rather than
   for every playlist on the disc during playlist determination. Handed to CDiscDirectoryHelper as a
   StreamDetailsProvider so that it stays agnostic of the disc type.
   \param playlist the playlist to describe, as ReadPlaylists() read it
   \param item the item to populate
   */
  virtual void SetPlaylistStreamDetails(const PlaylistInformation& playlist, CFileItem& item) = 0;

  //! \brief Get whether this disc supports menus.
  virtual bool HasMenuSupport() = 0;

  /*!
   \brief The playlists the disc's titles play, in the order of the titles.
   \param playlists those on the disc that may be a movie or episode
   */
  virtual std::vector<unsigned int> GetTitlePlaylists(const PlaylistMap& playlists) = 0;

  /*!
   \brief Tell which playlists are versions of the movie, to be stored without asking.
   \param titles those that may be, the first of which is the movie
   \param playlists those on the disc that may be a movie or episode
   \param clips those the playlists play
   \return the movie and its versions, in the order given
   */
  virtual std::vector<unsigned int> GetVersions(const std::vector<unsigned int>& titles,
                                                const PlaylistMap& playlists,
                                                const ClipMap& clips)
  {
    return titles;
  }

  //! \brief List a path of the disc that is not below root/, eg. one of its playlists.
  virtual bool ListPath(CFileItemList& items) = 0;

  //! \brief The main playlist, where the disc names it, or -1.
  virtual int GetMainPlaylist() { return -1; }

  //! \brief What the disc says its playlists hold, where it does.
  virtual std::shared_ptr<const IPlaylistHints> GetPlaylistHints(const PlaylistMap& playlists)
  {
    return nullptr;
  }

  //! \brief Drop what is cached for a disc whose index or image has changed, as a disc folder or
  //! image can be replaced at the same path.
  static void CheckCachedDisc(const std::string& cachePath, const std::string& discFile);

  //! \brief The item of a playlist, without its stream details.
  static std::shared_ptr<CFileItem> CreatePlaylistItem(const CURL& url,
                                                       const PlaylistInformation& playlist);

  /*!
   \brief Describe the playlists on the disc that may be a movie or episode and the clips they
   share, from the disc cache where it holds them.
   */
  void GetPlaylistsInformation(CFileItemList& allTitles, ClipMap& clips, PlaylistMap& playlists);

  CURL m_url;
  std::string m_realPath;

private:
  friend class ::TestDiscDirectory;

  /*!
   \brief Discard the playlists that are not a movie/episode.
   Removes those with no clips, those shorter than a second, those looping over their clips, and
   all but one of each set of identical playlists (the lowest numbered of them is the one kept).
   A playlist loops when it holds a single clip played more than once, or plays its clips
   MIN_LOOPED_CLIP_PLAYS times over on average, as a menu background does. One that merely
   revisits a clip is kept.
   \param playlists the playlists to filter, in place
   \return true if any playlist remains
   */
  static bool FilterPlaylists(std::vector<PlaylistInformation>& playlists);

  //! \brief Leave only the movie and its versions of the items found for it.
  void KeepVersions(CFileItemList& items, const PlaylistMap& playlists, const ClipMap& clips);

  /*!
   \brief Record a playlist and how it and its clips reference one another.
   \param playlists the playlist map to add the playlist to
   \param titleInfo the playlist, whose languages are filled in from its audio streams
   \param clips the clip map to add the playlist's clips to
   */
  static void ProcessPlaylist(PlaylistMap& playlists,
                              PlaylistInformation& titleInfo,
                              ClipMap& clips);

#if defined(HAS_UDFREAD)
  //! Keeps a disc image's UDF volume mounted, once read from, for as long as this disc is in use.
  //! It isn't mounted for a request the disc cache answers.
  std::optional<CUDFKeep> m_udfKeep;
#endif
};
} // namespace XFILE
