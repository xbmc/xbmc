/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "media/MediaSection.h"
#include "playlists/PlayListTypes.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace JSONRPC
{

//! A playlist the interface publishes. Pictures is the slideshow's list, not a CPlayList.
struct PublishedPlayList
{
  std::string_view name; // Playlist.Name, which is also its Playlist.Type
  std::optional<KODI::PLAYLIST::Type> type;
  KODI::MEDIA::MediaSection media; // the "media" an item added to it is read as
};

inline constexpr std::array<PublishedPlayList, 3> PUBLISHED_PLAYLISTS{{
    {KODI::PLAYLIST::NameOf(KODI::PLAYLIST::Audio), KODI::PLAYLIST::Audio,
     KODI::MEDIA::MediaSection::MUSIC},
    {KODI::PLAYLIST::NameOf(KODI::PLAYLIST::Video), KODI::PLAYLIST::Video,
     KODI::MEDIA::MediaSection::VIDEO},
    {KODI::PLAYLIST::PICTURE_NAME, std::nullopt, KODI::MEDIA::MediaSection::PICTURES},
}};

//! The published playlist of exactly this name, or nullptr
inline const PublishedPlayList* FindPublished(std::string_view name)
{
  const auto it = std::ranges::find(PUBLISHED_PLAYLISTS, name, &PublishedPlayList::name);
  return it == PUBLISHED_PLAYLISTS.end() ? nullptr : &*it;
}

//! A published playlist's name: the CPlayList's, or the slideshow's for none
constexpr std::string_view NameOf(std::optional<KODI::PLAYLIST::Type> playList)
{
  return playList ? KODI::PLAYLIST::NameOf(*playList) : KODI::PLAYLIST::PICTURE_NAME;
}

} // namespace JSONRPC
