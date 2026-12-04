/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ItemCapabilities.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "media/MediaType.h"
#include "music/tags/MusicInfoTag.h"
#include "profiles/ProfileManager.h"
#include "settings/SettingsComponent.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"
#include "video/VideoManagerTypes.h"

#include <initializer_list>

namespace KODI::MEDIA
{
namespace
{
bool IsOneOf(TYPE type, std::initializer_list<TYPE> types)
{
  for (const TYPE t : types)
  {
    if (t == type)
      return true;
  }
  return false;
}

//! Whether \p item is a video of the library. A refreshed library item's path is its file or
//! folder, which may be a plugin path.
bool IsLibraryVideo(const CFileItem& item)
{
  if (!item.HasVideoInfoTag())
    return false;
  const CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  return tag.m_iDbId > 0 && (!item.IsPlugin() || item.GetPath() == tag.GetPath());
}

bool CanVideo(const CFileItem& item, Capability capability)
{
  const CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  const TYPE type{tag.GetMediaType()};
  const bool inLibrary{IsLibraryVideo(item)};
  const bool isAsset{VIDEO::IsVideoAssetFile(item)};

  switch (capability)
  {
    case Capability::USER_RATING:
      return inLibrary && IsOneOf(type, {TYPE::MOVIE, TYPE::TV_SHOW, TYPE::SEASON, TYPE::EPISODE,
                                         TYPE::MUSIC_VIDEO});
    case Capability::EDIT_DETAILS:
      return inLibrary && ((type == TYPE::MOVIE && !isAsset) ||
                           IsOneOf(type, {TYPE::VIDEO_COLLECTION, TYPE::TV_SHOW, TYPE::EPISODE,
                                          TYPE::MUSIC_VIDEO}) ||
                           (type == TYPE::SEASON && tag.m_iSeason > 0));
    case Capability::CHOOSE_ART:
      return inLibrary &&
             IsOneOf(type, {TYPE::VIDEO_COLLECTION, TYPE::MOVIE, TYPE::TV_SHOW, TYPE::SEASON,
                            TYPE::EPISODE, TYPE::MUSIC_VIDEO, TYPE::ACTOR});
    case Capability::REFRESH:
    {
      //! @todo add support to refresh movie version information
      // A version is also listed by its file, with the details of its movie
      const bool isVersion{
          isAsset || (type == TYPE::MOVIE && tag.m_iDbId > 0 && !tag.IsDefaultVideoVersion())};
      return !isVersion &&
             (type == TYPE::VIDEO_COLLECTION ||
              ((type == TYPE::NONE || (IsMedia(type) && type != TYPE::VIDEO_VERSION)) &&
               VIDEO::LIBRARY::HasScraperFor(item)));
    }
    case Capability::REMOVE:
      return inLibrary && !isAsset &&
             IsOneOf(type, {TYPE::MOVIE, TYPE::TV_SHOW, TYPE::EPISODE, TYPE::MUSIC_VIDEO,
                            TYPE::VIDEO_COLLECTION, TYPE::TAG});
    case Capability::MANAGE_SETS:
      return inLibrary && ((type == TYPE::MOVIE && !isAsset) ||
                           (type == TYPE::VIDEO_COLLECTION && item.IsFolder()));
    case Capability::MANAGE_TAGS:
      return inLibrary && type == TYPE::TAG && item.IsFolder();
    case Capability::VARIANTS:
    case Capability::MANAGE_VARIANTS:
    case Capability::MANAGE_EXTRAS:
      return inLibrary && type == TYPE::MOVIE;
    case Capability::EXTRAS:
      // An extra's tag carries its movie's extras flag
      return inLibrary && type == TYPE::MOVIE && tag.HasVideoExtras() &&
             tag.GetAssetInfo().GetType() != VideoAssetType::EXTRA;
    case Capability::LINK_TVSHOW:
      return inLibrary && type == TYPE::MOVIE && !isAsset;
    case Capability::SCAN_NEW_CONTENT:
      return inLibrary && type == TYPE::TV_SHOW;
    default:
      return false;
  }
}

bool CanMusic(const CFileItem& item, Capability capability)
{
  const MUSIC_INFO::CMusicInfoTag& tag{*item.GetMusicInfoTag()};
  const TYPE type{tag.GetMediaType()};
  const bool inLibrary{!item.IsPlugin() && tag.GetDatabaseId() > 0};
  // A song outside the library is rated by its path.
  const bool isSong{type == TYPE::SONG || (type == TYPE::NONE && !item.IsFolder())};

  switch (capability)
  {
    case Capability::USER_RATING:
      return !item.IsPlugin() && (isSong || (inLibrary && type == TYPE::ALBUM));
    // The database stores edited details, though no dialog edits them yet
    case Capability::EDIT_DETAILS:
    case Capability::CHOOSE_ART:
      return inLibrary && IsOneOf(type, {TYPE::ARTIST, TYPE::ALBUM, TYPE::SONG});
    case Capability::REFRESH:
      return inLibrary && IsOneOf(type, {TYPE::ARTIST, TYPE::ALBUM});
    default:
      return false;
  }
}
} // namespace

bool Can(const CFileItem& item, Capability capability)
{
  const auto profileManager{CServiceBroker::GetSettingsComponent()->GetProfileManager()};
  return Can(item, capability, profileManager->CanWriteDatabases());
}

bool Can(const CFileItem& item, Capability capability, bool userCanWrite)
{
  if (item.IsParentFolder())
    return false;

  //! @todo Play state is stored in the locked database, so a read-only profile can't keep its
  //! own watched state or resume points.
  if (!userCanWrite && capability != Capability::VARIANTS && capability != Capability::EXTRAS)
    return false;

  switch (capability)
  {
    case Capability::PROGRESS:
      if (item.IsDeleted() || item.IsLiveTV() || item.IsPicture() || item.IsAddonsPath())
        return false;
      return !item.IsFolder() ||
             (!item.HasMusicInfoTag() && (!item.IsPlugin() || IsLibraryVideo(item)));
    case Capability::RESUME:
      return !item.IsDeleted() && !VIDEO::IsBrowsableFolder(item);
    default:
      break;
  }

  if (item.HasVideoInfoTag())
    return CanVideo(item, capability);
  if (item.HasMusicInfoTag())
    return CanMusic(item, capability);
  return false;
}

} // namespace KODI::MEDIA
