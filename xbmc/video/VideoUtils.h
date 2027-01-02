/*
 *  Copyright (C) 2022-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/RegExp.h"
#include "video/Bookmark.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

class CFileItem;
class CFileItemList;
class CVideoDatabase;
class CVideoInfoTag;
enum class VideoDbContentType;

namespace KODI::VIDEO::UTILS
{

/*! \brief
 *  Find a local trailer file for a given file item
 *  \param[in] item the file item
 *  \param[in] movieFolder whether the movie has a folder of its own, its source's movies being in
 *             separate folders, when a movie-trailer file there is its trailer. A disc folder
 *             rip's folder is always its own.
 *  \param[in] optional Regexp cache to avoid recompilation
 *  \return non-empty string with path of trailer if found
 */
std::string FindTrailer(const CFileItem& item,
                        bool movieFolder,
                        KODI::REGEXP::RegExpCache* cache = nullptr);

/*!
 \brief Check whether an item is an optical media folder or its parent.
  This will return the non-empty path to the playable entry point of the media
  one or two levels down (VIDEO_TS.IFO for DVDs or index.bdmv for BDs).
  The returned path will be empty if folder does not meet this criterion.
 \return non-empty string if item is optical media folder, empty otherwise.
 */
std::string GetOpticalMediaPath(const CFileItem& item);

/*!
 \brief Call back for each video in a folder of video extras, and in the folders below it.
  A disc (BDMV or VIDEO_TS) is one video, its index.bdmv or VIDEO_TS.IFO, however many files it
  holds. The folder may itself be a disc. A folder below it holding a .nomedia file is skipped.
 \param folder [in] the folder of video extras
 \param callback [in] called for each video
 */
void EnumerateVideoExtras(const std::string& folder,
                          const std::function<void(const std::shared_ptr<CFileItem>&)>& callback);

/*! \brief Retrieve a "fast" hash of the given directory (if available)
 Performs a stat() on the directory, and uses modified time to create a "fast"
 hash of the folder. If no modified time is available, the create time is used,
 and if neither are available, an empty hash is returned.
 In case exclude from scan expressions are present, the string array will be appended
 to the md5 hash to ensure we're doing a re-scan whenever the user modifies those.
 \param directory folder to hash
 \param excludes string array of exclude expressions
 \return the md5 hash of the folder"
 */
std::string GetFastHash(const std::string& directory, const std::vector<std::string>& excludes);

/*! \brief As above but from an already known raw modification time */
std::string GetFastHash(const std::vector<std::string>& excludes, int64_t time);

/*! \brief Retrieve a hash of a folder's listing, from the names, sizes and dates of its items
 \param items the listing, sorted so that the hash is the same on every platform
 \param hash [out] the md5 hash of the listing, unchanged if it has no items
 \return the number of videos in the listing
 */
int GetPathHash(const CFileItemList& items, std::string& hash);

/*! \brief Check whether auto play next item is set for the media type of the given item.
  \param item [in] the item to check
  \return True if auto play next item is active, false otherwise.
  */
bool IsAutoPlayNextItem(const CFileItem& item);

/*! \brief Check whether auto play next item is set for the given content type.
  \param item [in] the content to check
  \return True if auto play next item is active, false otherwise.
  */
bool IsAutoPlayNextItem(const std::string& content);

/*! \brief Whether the plot of \p tag is hidden, as the user hides those of unwatched items of its
  type.
  */
bool IsPlotHidden(const CVideoInfoTag& tag);

/*! \brief Whether the user may mark \p item watched or, with \p watched false, unwatched.
  \param item [in] the item to check
  \param watched [in] the watched state to change to
  */
bool CanMarkWatched(const CFileItem& item, bool watched);

/*! \brief Whether the user may reset the resume point of \p item.
  */
bool CanResetResumePoint(const CFileItem& item);

/*!
 \brief Set the episode count properties of a show or season item.
 \param item The show or season
 \param total The episodes it has
 \param watched How many of them are watched
 */
void SetEpisodeCounts(CFileItem& item, int total, int watched);

/*! \brief Parses a playerState string from a bookmark and returns the next stack part number if available.
  \param bookmark The bookmark to parse
  \return std::nullopt if no nextpart tag, or the next part number if available.
  */
std::optional<int> GetNextPartFromBookmark(const CBookmark& bookmark);

/*! \brief Make the playerState of a bookmark that resumes a stack part.
  \param part The stack part to resume (0-based)
  \param playerState The player state within the part, or empty to resume from the start of the part
  \return The playerState for the bookmark
  */
std::string MakeNextPartPlayerState(int part, const std::string& playerState);

/*! \brief Get the player state within the part from a bookmark that resumes a stack part.
  \param bookmark The bookmark to parse
  \return std::nullopt if the bookmark doesn't resume within a part, otherwise the player state. The
  bookmark time is then relative to the part.
  */
std::optional<std::string> GetNextPartPlayerStateFromBookmark(const CBookmark& bookmark);

/*!
 \brief Get the resume offset and part number for the given stack item.
 \param item The stack item to retrieve the offset for.
 \return std::nullopt if nothing found, or the part number and offset.
 */
std::optional<std::tuple<int64_t, unsigned int>> GetStackResumeOffsetAndPartNumber(
    const CFileItem& item);

/*!
 \brief Get the resume offset for a part of a stack item.
 \param item The stack item to retrieve the offset for
 \param partNumber The number of the part (1-based)
 \return The offset or -1 if not found
 */
int64_t GetStackPartResumeOffset(const CFileItem& item, unsigned int partNumber);

/*!
 \brief Get the start offset for a part of a stack item.
 \param item The stack item to retrieve the offset for
 \param partNumber The number of the part (1-based)
 \return The offset or -1 if not found
 */
int64_t GetStackPartStartOffset(const CFileItem& item, unsigned int partNumber);

struct ResumeInformation
{
  bool isResumable{false}; // the playback of the item can be resumed
  int64_t startOffset{0}; // a start offset
  int partNumber{0}; // a part number
};

/*!
 \brief Check whether playback of the given item can be resumed, get detailed information.
 \param item The item to retrieve information for
 \return The resume information.
 */
ResumeInformation GetItemResumeInformation(const CFileItem& item);

/*!
 \brief For a given non-library folder containing video files, load info from the video database.
 \param folder The folder to load
 \return The item containing the folder including loaded info.
 */
std::shared_ptr<CFileItem> LoadVideoFilesFolderInfo(const CFileItem& folder);

/*!
 \brief A refresh adds a library item again with a new id, which its videodb:// path holds
 \param item the refreshed item
 \param oldDbId the item's id before the refresh
 \param oldShowId the id of a season's show before the refresh
 \return a copy of the item under the path of its new id, or the item if its path keeps no id
 */
std::shared_ptr<CFileItem> UpdateMediaId(const std::shared_ptr<CFileItem>& item,
                                         int oldDbId,
                                         int oldShowId = -1);

/*!
 \brief Reduce an edition name to its lower case words, so that two can be compared regardless of
 the punctuation and separators a filesystem allows (ex. "Director's Cut" vs "Directors.Cut").
 Apostrophes are dropped and every other punctuation character becomes a word separator. Non-ascii
 characters are otherwise kept, so that a localised name still matches itself. The result is
 wrapped in spaces, so that a plain substring search only ever matches whole words.
 \param name The name to normalise
 \return The normalised name
 */
std::string NormaliseEditionName(const std::string& name);

/*!
 \brief Look for the name of a known edition (ex. "Director's Cut") within a name, usually that of
 the folder a movie is in. Matching ignores case, punctuation and separators, and only ever matches
 whole words. The longest match wins, so that "Ultimate Collector's Edition" is preferred over the
 "Collector's Edition" it contains. A match at the very start of \p name is ignored, as that is a
 movie whose title is itself an edition name (ex. "The Final Cut (2004)") rather than a version of
 some other movie.
 \param name The name to search, ex. the name of the folder a movie is in
 \param editions The edition names to look for
 \return The matched entry of \p editions, empty if none was recognised
 */
std::string FindEditionInName(const std::string& name, const std::vector<std::string>& editions);

/*!
 \brief Whether an item is a disc that none of its playlists or titles has been chosen of: a disc
 image, or the index file of a disc's folder. An image is probed, as it may hold no such disc.
 \return True if a playlist or title can be chosen, false if one has been or for a DVD in a drive
 */
bool IsUnresolvedDisc(const CFileItem& item);

/*!
 \brief Whether an item is on a disc whose playlists or titles can be chosen: it is one of them, or a
 disc that none has been chosen of.
 \sa IsUnresolvedDisc
 */
bool IsOnDiscWithTitles(const CFileItem& item);

/*!
 \brief Whether the playlist chosen for an item can be saved to the library, ie. there is a library
 record to point at it and the profile is allowed to change it.
 \return True if a chosen playlist can be saved
 */
bool CanSaveDiscPlaylist(const CFileItem& item);

/*!
 \brief Drop the stream details of an item that plays its disc's menu, unless they are from an nfo.
 Another playlist or title than the stored one can be played from the menu, so they are read when
 playback ends.
 */
void DropStreamDetailsForDiscMenu(CFileItem& item);

/*!
 \brief Whether Kodi plays the menu of an item's disc itself. An external or remote player can't
 open it.
 \param player [in] The player the item is played with, or empty for its default one
 */
bool IsDiscMenuPlayable(const CFileItem& item, const std::string& player);

/*!
 \brief Point the library record of a movie or episode at the disc playlist the item now has,
 replacing the file it was scanned with. The caller owns the database transaction, so that this can
 be rolled back along with any related change.
 \param item [in] The library item, already pointed at the chosen playlist
 \param db [in] An open video database, within a transaction
 \return The file id that was updated, -1 on failure
 */
int SaveDiscPlaylistToLibrary(const CFileItem& item, CVideoDatabase& db);

/*!
 \brief As above, for an item whose library record is not the one in its tag, eg. a video version
 whose tag holds the version's file id rather than the movie it belongs to.
 \param item [in] The item, already pointed at the chosen playlist, whose file is replaced
 \param db [in] An open video database, within a transaction
 \return The file id that was updated, -1 on failure
 */
int SaveDiscPlaylistToLibrary(const CFileItem& item,
                              VideoDbContentType type,
                              int mediaId,
                              CVideoDatabase& db);

/*!
 \brief Point the library record at the disc playlist the item now has, in its own transaction.
 \param item [in,out] The library item, already pointed at the chosen playlist. Its file id is
 updated to the one saved.
 \return True if the playlist was saved
 */
bool SaveDiscPlaylist(CFileItem& item);

/*!
 \brief Flag a library item that is still stored as its disc (BDMV folder or image), as a library
 scanned before playlists were picked at scan time holds it, to be stored as the main title picked
 for it when playback ends. That is what a scan stores now. The pick also points the paths in the
 tag at the playlist, so CSaveFileState::DoWork() cannot tell from them that the stored file
 differs.
 \param item [in,out] The item, already pointed at the playlist picked
 \param pathBeforePick [in] The item's dynamic path before the playlist was picked
 \return True if the item was flagged
 */
bool FlagMainTitleToSave(CFileItem& item, const std::string& pathBeforePick);

} // namespace KODI::VIDEO::UTILS
