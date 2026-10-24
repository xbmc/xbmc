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
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

class CFileItem;
class CVideoDatabase;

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

/*! \brief Whether a movie has a folder of its own: its source has movies in separate folders, and it
 *         isn't in the source's root. A disc's is that of its file, not of its playlist.
 *  \param[in] database an open video database
 *  \param[in] videoPath the path of the movie's video
 *  \return true if the movie has a folder of its own
 */
bool HasMovieFolder(CVideoDatabase& database, const std::string& videoPath);

/*!
 \brief Check whether an item is an optical media folder or its parent.
  This will return the non-empty path to the playable entry point of the media
  one or two levels down (VIDEO_TS.IFO for DVDs or index.bdmv for BDs).
  The returned path will be empty if folder does not meet this criterion.
 \return non-empty string if item is optical media folder, empty otherwise.
 */
std::string GetOpticalMediaPath(const CFileItem& item);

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
