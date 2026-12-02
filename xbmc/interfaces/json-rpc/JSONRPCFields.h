/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

//! \brief The names of JSON-RPC fields that more than one part of Kodi reads or writes.
namespace KODI::JSONRPC::FIELD
{

// Files
inline constexpr char FILE_TYPE[] = "fileType";
inline constexpr char MIME_TYPE[] = "mimeType";

// Play state
inline constexpr char PLAY_COUNT[] = "playCount";
inline constexpr char LAST_PLAYED[] = "lastPlayed";
inline constexpr char RESUME[] = "resume";
inline constexpr char USER_RATING[] = "userRating";

// Video details read from their own tables
inline constexpr char CAST[] = "cast";
inline constexpr char RATINGS[] = "ratings";
inline constexpr char UNIQUE_ID[] = "uniqueId";
inline constexpr char SHOW_LINK[] = "showLink";
inline constexpr char STREAM_DETAILS[] = "streamDetails";
inline constexpr char TAG[] = "tag";

// Music details
inline constexpr char DISPLAY_ARTIST[] = "displayArtist";
inline constexpr char SORT_ARTIST[] = "sortArtist";
inline constexpr char RELEASE_DATE[] = "releaseDate";
inline constexpr char ORIGINAL_DATE[] = "originalDate";
inline constexpr char DISC_TITLE[] = "discTitle";
inline constexpr char IS_BOX_SET[] = "isBoxSet";
inline constexpr char ALBUM_STATUS[] = "albumStatus";
inline constexpr char SONG_VIDEO_URL[] = "songVideoUrl";
inline constexpr char MUSICBRAINZ_TRACK_ID[] = "musicBrainzTrackId";
inline constexpr char MUSICBRAINZ_ARTIST_ID[] = "musicBrainzArtistId";
inline constexpr char MUSICBRAINZ_ALBUM_ID[] = "musicBrainzAlbumId";
inline constexpr char MUSICBRAINZ_RELEASE_GROUP_ID[] = "musicBrainzReleaseGroupId";
inline constexpr char MUSICBRAINZ_ALBUM_ARTIST_ID[] = "musicBrainzAlbumArtistId";

} // namespace KODI::JSONRPC::FIELD
