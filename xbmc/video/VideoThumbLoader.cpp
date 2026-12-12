/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoThumbLoader.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "URL.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "cores/VideoSettings.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/StereoscopicsManager.h"
#include "imagefiles/ImageFileURL.h"
#include "music/MusicDatabase.h"
#include "music/tags/MusicInfoTag.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListFileItemClassify.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/ArtTypes.h"
#include "utils/ItemProperties.h"
#include "utils/PlaceholderPaths.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <utility>

using namespace KODI;
using namespace XFILE;
using KODI::MEDIA::NameOf;

CVideoThumbLoader::CVideoThumbLoader() : CThumbLoader()
{
  m_videoDatabase = new CVideoDatabase();
}

CVideoThumbLoader::~CVideoThumbLoader()
{
  StopThread();
  delete m_videoDatabase;
}

void CVideoThumbLoader::OnLoaderStart()
{
  m_videoDatabase->Open();
  m_artCache.clear();
  m_prefetchEnd = 0;
  m_batched.clear();
  m_prefetched.clear();
  CThumbLoader::OnLoaderStart();
}

void CVideoThumbLoader::OnLoaderFinish()
{
  m_videoDatabase->Close();
  m_artCache.clear();
  m_prefetchEnd = 0;
  m_batched.clear();
  m_prefetched.clear();
  CThumbLoader::OnLoaderFinish();
}

namespace
{
//! Add the ids of an item's own, set, show and season art to prefetch, by media type.
void AddArtIds(const CFileItem& item, std::map<std::string, std::vector<int>>& artIds)
{
  if (item.GetProperty(ITEM::PROPERTY::LIBRARY_ART_FILLED).asBoolean() ||
      VIDEO::IsVideoAssetFile(item))
    return;

  const CVideoInfoTag& tag{*item.GetVideoInfoTag()};
  if (tag.m_iDbId < 0 || tag.m_type.empty())
    return;

  artIds[tag.m_type].push_back(tag.m_iDbId);
  const MEDIA::TYPE mediaType{tag.GetMediaType()};
  if (mediaType == MEDIA::TYPE::EPISODE || mediaType == MEDIA::TYPE::SEASON)
  {
    if (tag.m_iIdShow >= 0)
      artIds[NameOf(MEDIA::TYPE::TV_SHOW)].push_back(tag.m_iIdShow);
    if (mediaType == MEDIA::TYPE::EPISODE && tag.m_iSeason > -1)
      artIds[NameOf(MEDIA::TYPE::SEASON)].push_back(tag.m_iIdSeason);
  }
  else if (mediaType == MEDIA::TYPE::MOVIE && tag.m_set.GetID() >= 0)
    artIds[NameOf(MEDIA::TYPE::VIDEO_COLLECTION)].push_back(tag.m_set.GetID());
}
} // namespace

void CVideoThumbLoader::PrefetchFrom(const CFileItem& item)
{
  // background loader fills m_vecItems; any other caller leaves it empty
  if (m_prefetchEnd >= m_vecItems.size() || m_batched.contains(&item))
    return;

  // 50 first for the rows on screen, then batches that fit a low-end device's cache
  const size_t end{std::min(m_vecItems.size(), m_prefetchEnd + (m_prefetchEnd ? 100 : 50))};
  std::vector<CFileItem*> batch;
  batch.reserve(end - m_prefetchEnd);
  for (size_t i = m_prefetchEnd; i < end; ++i)
  {
    batch.push_back(m_vecItems[i].get());
    m_batched.insert(batch.back());
  }
  m_prefetchEnd = end;

  Prefetch(batch);
}

void CVideoThumbLoader::Prefetch(const std::vector<CFileItem*>& items)
{
  constexpr int listDetails{VideoDbDetailsRating | VideoDbDetailsTag | VideoDbDetailsUniqueID};
  std::map<std::string, std::vector<int>> artIds;
  std::vector<CVideoInfoTag*> streamTags;
  std::map<MEDIA::TYPE, std::vector<CVideoInfoTag*>> listTags;
  // held items are another thread's; no queries under the lock, a new hold waits on it
  std::unique_lock lock(m_itemLock);
  for (CFileItem* item : items)
  {
    if (std::ranges::find(m_heldItems, item) != m_heldItems.end() || !item->HasVideoInfoTag() ||
        item->IsShareOrDrive() || item->IsParentFolder())
      continue;

    AddArtIds(*item, artIds);
    const CVideoInfoTag& tag{*item->GetVideoInfoTag()};
    if (!tag.HasStreamDetails() && tag.m_iFileId >= 0 && !m_prefetched.contains(item))
    {
      // loaded aside for LoadItemCached(), as another thread may hold the item until then
      auto& loaded{m_prefetched[item]};
      loaded = std::make_unique<CVideoInfoTag>();
      loaded->m_iFileId = tag.m_iFileId;
      // the item's own version, as a file may hold several
      loaded->m_iDbId = tag.m_iDbId;
      loaded->SetMediaType(tag.GetMediaType());
      loaded->GetAssetInfo().SetVersionId(tag.GetAssetInfo().GetVersionId());
      streamTags.push_back(loaded.get());
    }

    const MEDIA::TYPE type{tag.GetMediaType()};
    if (tag.m_iDbId > 0 && !(tag.m_parsedDetails & listDetails) &&
        (type == MEDIA::TYPE::MOVIE || type == MEDIA::TYPE::TV_SHOW ||
         type == MEDIA::TYPE::EPISODE || type == MEDIA::TYPE::MUSIC_VIDEO))
    {
      auto& loaded{m_prefetched[item]};
      if (!loaded)
        loaded = std::make_unique<CVideoInfoTag>();
      loaded->m_iDbId = tag.m_iDbId;
      listTags[type].push_back(loaded.get());
    }
  }
  lock.unlock();

  PrefetchArt(std::move(artIds));
  // after a failed query each item loads its own, as without a prefetch
  if (!m_videoDatabase->AddStreamDetailsForList(streamTags))
  {
    for (CVideoInfoTag* tag : streamTags)
      tag->m_iFileId = -1;
  }

  for (const auto& [type, tags] : listTags)
    m_videoDatabase->GetDetailsForList(tags, type, listDetails);
}

void CVideoThumbLoader::PrefetchArt(std::map<std::string, std::vector<int>> artIds)
{
  for (auto& [type, ids] : artIds)
  {
    std::ranges::sort(ids);
    ids.erase(std::ranges::unique(ids).begin(), ids.end());
    std::erase_if(ids, [this, &type](int id) { return m_artCache.contains({type, id}); });
    std::map<int, KODI::ART::Artwork> art;
    if (!m_videoDatabase->GetArtForItems(type, ids, art))
      continue;
    for (int id : ids)
      m_artCache.try_emplace({type, id}, std::move(art[id]));
  }
}

bool CVideoThumbLoader::GetItemArt(const CVideoInfoTag& tag, KODI::ART::Artwork& artwork)
{
  // an item's own art is read once
  if (auto cached{m_artCache.extract({tag.m_type, tag.m_iDbId})}; !cached.empty())
  {
    artwork.merge(cached.mapped());
    return true;
  }
  return m_videoDatabase->GetArtForItem(tag.m_iDbId, tag.m_type, artwork);
}

namespace
{
std::vector<std::string> GetSettingListAsString(const std::string& settingID)
{
  std::vector<CVariant> values =
    CServiceBroker::GetSettingsComponent()->GetSettings()->GetList(settingID);
  std::vector<std::string> result;
  std::ranges::transform(values, std::back_inserter(result),
                         [](const CVariant& s) { return s.asString(); });
  return result;
}

const std::map<std::string, std::vector<std::string>> artTypeDefaults = {
    {NameOf(MEDIA::TYPE::EPISODE), {ART::TYPE::THUMB}},
    {NameOf(MEDIA::TYPE::TV_SHOW), {ART::TYPE::POSTER, ART::TYPE::FANART, ART::TYPE::BANNER}},
    {NameOf(MEDIA::TYPE::SEASON), {ART::TYPE::POSTER, ART::TYPE::FANART, ART::TYPE::BANNER}},
    {NameOf(MEDIA::TYPE::MOVIE), {ART::TYPE::POSTER, ART::TYPE::FANART}},
    {NameOf(MEDIA::TYPE::VIDEO_COLLECTION), {ART::TYPE::POSTER, ART::TYPE::FANART}},
    {NameOf(MEDIA::TYPE::MUSIC_VIDEO), {ART::TYPE::POSTER, ART::TYPE::FANART}},
    {NameOf(MEDIA::TYPE::VIDEO_VERSION),
     {ART::TYPE::POSTER, ART::TYPE::FANART, ART::TYPE::BANNER, ART::TYPE::THUMB}},
    {NameOf(MEDIA::TYPE::NONE),
     {ART::TYPE::POSTER, ART::TYPE::FANART, ART::TYPE::BANNER, ART::TYPE::THUMB}},
};

const std::vector<std::string> artTypeDefaultsFallback = {};

const std::vector<std::string>& GetArtTypeDefault(const std::string& mediaType)
{
  auto defaults = artTypeDefaults.find(mediaType);
  if (defaults != artTypeDefaults.end())
    return defaults->second;
  return artTypeDefaultsFallback;
}

const std::map<std::string, std::string> artTypeSettings = {
    {NameOf(MEDIA::TYPE::EPISODE), CSettings::SETTING_VIDEOLIBRARY_EPISODEART_WHITELIST},
    {NameOf(MEDIA::TYPE::TV_SHOW), CSettings::SETTING_VIDEOLIBRARY_TVSHOWART_WHITELIST},
    {NameOf(MEDIA::TYPE::SEASON), CSettings::SETTING_VIDEOLIBRARY_TVSHOWART_WHITELIST},
    {NameOf(MEDIA::TYPE::MOVIE), CSettings::SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST},
    {NameOf(MEDIA::TYPE::VIDEO_COLLECTION), CSettings::SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST},
    {NameOf(MEDIA::TYPE::MUSIC_VIDEO), CSettings::SETTING_VIDEOLIBRARY_MUSICVIDEOART_WHITELIST},
    {NameOf(MEDIA::TYPE::VIDEO_VERSION), CSettings::SETTING_VIDEOLIBRARY_MOVIEART_WHITELIST},
};

//! Whether an item of \p tag's type has no art but what the library holds for it
bool HasOnlyLibraryArt(const CVideoInfoTag& tag)
{
  if (tag.m_type.empty())
    return false;

  switch (tag.GetMediaType())
  {
    case MEDIA::TYPE::MOVIE:
    case MEDIA::TYPE::TV_SHOW:
    case MEDIA::TYPE::EPISODE:
    case MEDIA::TYPE::MUSIC_VIDEO:
    case MEDIA::TYPE::VIDEO_VERSION:
      return false;
    default:
      return true;
  }
}

//! Whether \p art is a plain file path (not a wrapped image:// or remote URL), the kind of art
//! local art lookup stores. Other code stores wrapped, embedded or remote images for the same paths
//! in the texture database
bool IsPlainFileArt(const std::string& art)
{
  return !art.empty() && !StringUtils::StartsWith(art, "image://") &&
         !URIUtils::IsInternetStream(art);
}

//! Merge ratings, unique ids and tags loaded for a list into an item's tag, keeping what it has.
void MergeListDetails(CVideoInfoTag& tag, const CVideoInfoTag& loaded)
{
  for (const auto& [name, rating] : loaded.m_ratings)
    tag.m_ratings.try_emplace(name, rating);
  for (const auto& [name, value] : loaded.GetUniqueIDs())
  {
    if (tag.GetUniqueID(name).empty())
      tag.SetUniqueID(value, name);
  }
  if (tag.m_tags.empty())
    tag.m_tags = loaded.m_tags;
  tag.m_parsedDetails |= loaded.m_parsedDetails;
}
} // namespace

std::vector<std::string> CVideoThumbLoader::GetArtTypes(const std::string &type)
{
  int artworkLevel = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
    CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL);
  if (artworkLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE)
  {
    return {};
  }

  std::vector<std::string> result = GetArtTypeDefault(type);
  if (artworkLevel != CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_CUSTOM)
  {
    return result;
  }

  auto settings = artTypeSettings.find(type);
  if (settings == artTypeSettings.end())
    return result;

  for (auto& artType : GetSettingListAsString(settings->second))
  {
    if (find(result.begin(), result.end(), artType) == result.end())
      result.push_back(artType);
  }

  return result;
}

bool CVideoThumbLoader::IsValidArtType(const std::string& potentialArtType)
{
  return !potentialArtType.empty() && potentialArtType.length() <= 25 &&
    std::find_if_not(
      potentialArtType.begin(), potentialArtType.end(),
      StringUtils::isasciialphanum
    ) == potentialArtType.end();
}

bool CVideoThumbLoader::IsArtTypeInWhitelist(const std::string& artType, const std::vector<std::string>& whitelist, bool exact)
{
  // whitelist contains art "families", 'fanart' also matches 'fanart1', 'fanart2', and so on
  std::string compareArtType = artType;
  if (!exact)
    StringUtils::TrimRight(compareArtType, "0123456789");

  return std::ranges::find(whitelist, compareArtType) != whitelist.end();
}

/**
 * Look for a thumbnail for pItem.  If one does not exist, look for an autogenerated
 * thumbnail.  If that does not exist, attempt to autogenerate one.  Finally, check
 * for the existence of fanart and set properties accordingly.
 * @return: true if pItem has been modified
 */
bool CVideoThumbLoader::LoadItem(CFileItem* pItem)
{
  bool result  = LoadItemCached(pItem);
       result |= LoadItemLookup(pItem);

  return result;
}

bool CVideoThumbLoader::LoadItemCached(CFileItem* pItem)
{
  PrefetchFrom(*pItem);
  const auto prefetched{m_prefetched.extract(pItem)};
  const CVideoInfoTag* const loaded{prefetched.empty() ? nullptr : prefetched.mapped().get()};

  if (pItem->IsShareOrDrive() || pItem->IsParentFolder())
    return false;

  m_videoDatabase->Open();

  if (!pItem->HasVideoInfoTag() || !pItem->GetVideoInfoTag()->HasStreamDetails()) // no stream details
  {
    if ((pItem->HasVideoInfoTag() &&
         pItem->GetVideoInfoTag()->m_iFileId >= 0) // file (or maybe folder) is in the database
        || (!pItem->IsFolder() &&
            VIDEO::IsVideo(
                *pItem))) // Some other video file for which we haven't yet got any database details
    {
      if (loaded && loaded->m_iFileId >= 0)
      {
        if (loaded->HasStreamDetails())
        {
          CVideoInfoTag& tag{*pItem->GetVideoInfoTag()};
          tag.m_streamDetails = loaded->m_streamDetails;
          if (const int duration{tag.m_streamDetails.GetVideoDuration()}; duration > 0)
            tag.SetDuration(duration);
          pItem->SetInvalid();
        }
        if (loaded->HasContentGeometry())
        {
          pItem->GetVideoInfoTag()->m_contentGeometry = loaded->m_contentGeometry;
          pItem->SetInvalid();
        }
      }
      else if (m_videoDatabase->GetStreamDetails(*pItem))
        pItem->SetInvalid();
    }
  }

  if (loaded && loaded->m_iDbId > 0)
  {
    MergeListDetails(*pItem->GetVideoInfoTag(), *loaded);
    pItem->SetInvalid();
  }

  // video db items normally have info in the database
  if (pItem->HasVideoInfoTag() &&
      !pItem->GetProperty(ITEM::PROPERTY::LIBRARY_ART_FILLED).asBoolean())
  {
    FillLibraryArt(*pItem);

    if (HasOnlyLibraryArt(*pItem->GetVideoInfoTag()))
    {
      m_videoDatabase->Close();
      return true; // nothing else to be done
    }
  }

  // look up the art cached in the texture database for the types the item doesn't have yet. Items
  // not in the library look up each type they lack, as file listings already carry the default
  // icon as art at this point, and only take plain files unless they have no art at all. Library
  // items only get it if they have no art at all
  const bool isLibraryItem = pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->m_iDbId > -1 &&
                             !pItem->GetVideoInfoTag()->m_type.empty();
  const bool hasNoArt = pItem->GetArt().empty();
  if (!isLibraryItem || hasNoArt)
  {
    std::vector<std::string> artTypes =
        GetArtTypes(pItem->HasVideoInfoTag() ? pItem->GetVideoInfoTag()->m_type : "");
    if (find(artTypes.begin(), artTypes.end(), ART::TYPE::THUMB) == artTypes.end())
      artTypes.emplace_back(ART::TYPE::THUMB); // always look for "thumb" art for files
    KODI::ART::Artwork artwork;
    for (const auto& type : artTypes)
    {
      if (pItem->HasArt(type))
        continue;
      std::string art = GetCachedImage(*pItem, type);
      if (!art.empty() && (hasNoArt || IsPlainFileArt(art)))
        artwork.insert(std::make_pair(type, art));
    }
    pItem->AppendArt(artwork);
  }

  m_videoDatabase->Close();

  return true;
}

bool CVideoThumbLoader::LoadItemLookup(CFileItem* pItem)
{
  if (pItem->IsShareOrDrive() || pItem->IsParentFolder() ||
      pItem->GetPath() == ITEM::PLACEHOLDER::ADD_SOURCE)
    return false;

  if (pItem->HasVideoInfoTag() && HasOnlyLibraryArt(*pItem->GetVideoInfoTag()))
    return false; // Nothing to do here

  m_videoDatabase->Open();

  const bool isLibraryItem = pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->m_iDbId > -1 &&
                             !pItem->GetVideoInfoTag()->m_type.empty();
  const bool libraryArtFilled = pItem->HasVideoInfoTag() &&
                                pItem->GetProperty(ITEM::PROPERTY::LIBRARY_ART_FILLED).asBoolean();
  if (!isLibraryItem || !libraryArtFilled)
  {
    KODI::ART::Artwork artwork = pItem->GetArt();
    bool artRemoved = false;
    std::vector<std::string> artTypes =
        GetArtTypes(pItem->HasVideoInfoTag() ? pItem->GetVideoInfoTag()->m_type : "");
    if (find(artTypes.begin(), artTypes.end(), ART::TYPE::THUMB) == artTypes.end())
      artTypes.emplace_back(ART::TYPE::THUMB); // always look for "thumb" art for files
    for (const auto& type : artTypes)
    {
      // for items not in the library, a plain file equal to the art cached in the texture database
      // for the item's path is looked up again, so that local art which was replaced or removed
      // since it was cached is noticed. Any other art the item already has is kept
      std::string cachedArt;
      if (pItem->HasArt(type))
      {
        if (isLibraryItem)
          continue;
        const std::string itemArt = pItem->GetArt(type);
        if (!IsPlainFileArt(itemArt))
          continue;
        cachedArt = GetCachedImage(*pItem, type);
        if (cachedArt != itemArt)
          continue;
      }

      std::string art = GetLocalArt(*pItem, type, type == ART::TYPE::FANART);
      if (!art.empty()) // cache it, if it changed
      {
        if (art != cachedArt)
          SetCachedImage(*pItem, type, art);
        CServiceBroker::GetTextureCache()->BackgroundCacheImage(art);
        if (!cachedArt.empty())
          artwork.insert_or_assign(type, art);
        else
          artwork.insert(std::make_pair(type, art));
      }
      else
      {
        // the cached file is gone, so forget it
        if (!cachedArt.empty() && !CFile::Exists(cachedArt))
        {
          CLog::LogF(LOGDEBUG, "cached {} art {} for {} is gone, forgetting it", type,
                     CURL::GetRedacted(cachedArt), CURL::GetRedacted(pItem->GetPath()));
          ClearCachedImagePath(*pItem, type);
          artwork.erase(type);
          artRemoved = true;
        }

        // If nothing was found, try embedded art
        if (pItem->HasVideoInfoTag() && !pItem->GetVideoInfoTag()->m_coverArt.empty())
        {
          for (auto& it : pItem->GetVideoInfoTag()->m_coverArt)
          {
            if (it.m_type == type)
            {
              art = IMAGE_FILES::URLFromFile(pItem->GetPath(), "video_" + type);
              artwork.insert(std::make_pair(type, art));
            }
          }
        }
      }
    }
    if (artRemoved)
      pItem->SetArt(artwork);
    else
      pItem->AppendArt(artwork);
  }

  // We can only extract flags/thumbs for file-like items
  if (!pItem->IsFolder() && VIDEO::IsVideo(*pItem))
  {
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    if (!pItem->HasArt(ART::TYPE::THUMB))
    {
      std::string thumbURL = GetEmbeddedThumbURL(*pItem);
      if (CanExtractEmbeddedThumb(*pItem) &&
          settings->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB) &&
          settings->GetInt(CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL) !=
              CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE)
      {
        pItem->SetArt(ART::TYPE::THUMB, thumbURL);

        if (pItem->HasVideoInfoTag())
        {
          CVideoInfoTag* info = pItem->GetVideoInfoTag();
          if (info->m_iDbId > 0 && !info->m_type.empty())
            m_videoDatabase->SetArtForItem(info->m_iDbId, info->m_type, ART::TYPE::THUMB, thumbURL);
        }
      }
    }

    // flag extraction mostly for non-library items - should end up somewhere else,
    // like a VideoInfoLoader if it existed
    bool update = false;
    if (pItem->HasVideoInfoTag() && pItem->GetVideoInfoTag()->HasStreamDetails())
    {
      if (pItem->GetVideoInfoTag()->m_streamDetails.GetVideoHdrType() == std::string("--"))
      {
        update = true;
      }
    }
    if (settings->GetBool(CSettings::SETTING_MYVIDEOS_EXTRACTFLAGS) &&
        CDVDFileInfo::CanExtract(*pItem) &&
        (!pItem->HasVideoInfoTag() || !pItem->GetVideoInfoTag()->HasStreamDetails() || update))
    {
      // No tag or no details set, so extract them
      CLog::LogF(LOGDEBUG, "trying to extract filestream details from video file {}",
                 CURL::GetRedacted(pItem->GetPath()));
      if (CDVDFileInfo::GetFileStreamDetails(pItem))
      {
        CVideoInfoTag* info = pItem->GetVideoInfoTag();
        m_videoDatabase->BeginTransaction();

        if (info->m_iFileId < 0 || info->m_iDbId < 0)
          m_videoDatabase->SetStreamDetailsForFile(
              info->m_streamDetails,
              !info->m_strFileNameAndPath.empty() ? info->m_strFileNameAndPath : pItem->GetPath());
        else
        {
          int idVersion{info->GetAssetInfo().GetVersionId()};
          if (idVersion < 0)
            idVersion = m_videoDatabase->GetVideoVersionId(info->m_iFileId, info->m_iDbId,
                                                           info->GetMediaType());
          m_videoDatabase->SetStreamDetailsForFileId(
              info->m_streamDetails, info->m_iFileId, idVersion);
        }

        // overwrite the runtime value if the one from streamdetails is available
        if (info->m_iDbId > 0 && info->GetStaticDuration() != info->GetDuration())
        {
          info->SetDuration(info->GetDuration());

          // store the updated information in the database
          SetDetailsForItem(*info, pItem->GetArt());
        }

        m_videoDatabase->CommitTransaction();
      }
    }
  }
  DetectAndAddMissingItemData(*pItem);

  m_videoDatabase->Close();
  return true;
}

int CVideoThumbLoader::SetDetailsForItem(CVideoInfoTag& details, const KODI::ART::Artwork& artwork)
{
  int id = details.m_iDbId;

  switch (details.GetMediaType())
  {
    case MEDIA::TYPE::MOVIE:
      return m_videoDatabase->SetDetailsForMovie(details, artwork, id);
    case MEDIA::TYPE::VIDEO_COLLECTION:
      return m_videoDatabase->SetDetailsForMovieSet(details, artwork, id);
    case MEDIA::TYPE::TV_SHOW:
    {
      KODI::ART::SeasonsArtwork seasonArtwork;
      if (!m_videoDatabase->UpdateDetailsForTvShow(id, details, artwork, seasonArtwork))
        return -1;

      return id;
    }
    case MEDIA::TYPE::SEASON:
      return m_videoDatabase->SetDetailsForSeason(details, artwork, details.m_iIdShow, id);
    case MEDIA::TYPE::EPISODE:
      return m_videoDatabase->SetDetailsForEpisode(details, artwork, details.m_iIdShow, id);
    case MEDIA::TYPE::MUSIC_VIDEO:
      return m_videoDatabase->SetDetailsForMusicVideo(details, artwork, id);
    default:
      return -1;
  }
}

bool CVideoThumbLoader::FillLibraryArt(CFileItem &item)
{
  CVideoInfoTag &tag = *item.GetVideoInfoTag();
  KODI::ART::Artwork artwork;
  // Video item can be an album - either a 
  // a) search result with full details including music library album id, or 
  // b) musicvideo album that needs matching to a music album, storing id as well as fetch art.
  if (tag.GetMediaType() == MEDIA::TYPE::ALBUM)
  {
    int idAlbum = -1;
    if (item.HasMusicInfoTag()) // Album is a search result
      idAlbum = item.GetMusicInfoTag()->GetAlbumId();
    CMusicDatabase database;
    database.Open();
    if (idAlbum < 0 && !tag.m_strAlbum.empty() &&
        item.GetProperty(ITEM::PROPERTY::MUSICVIDEO_MEDIA_TYPE) == NameOf(MEDIA::TYPE::ALBUM))
    {
      // Musicvideo album - try to match album in music db on artist(s) and album name.
      // Get review if available and save the matching music library album id.
      std::string strArtist = StringUtils::Join(
          tag.m_artist,
          CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
      std::string strReview;
      if (database.GetMatchingMusicVideoAlbum(
          tag.m_strAlbum, strArtist, idAlbum, strReview))
      {
        item.SetProperty(ITEM::PROPERTY::ALBUM_MUSICID, idAlbum);
        item.SetProperty("album_description", strReview);
      }
    }
    // Get album art only (not related artist art)
    if (database.GetArtForItem(idAlbum, MEDIA::TYPE::ALBUM, artwork))
      item.SetArt(artwork);
    database.Close();
  }
  else if (tag.GetMediaType() == MEDIA::TYPE::ACTOR && !tag.m_artist.empty() &&
           item.GetProperty(ITEM::PROPERTY::MUSICVIDEO_MEDIA_TYPE) == NameOf(MEDIA::TYPE::ARTIST))
  {
    // Try to match artist in music db on name, get bio if available and fetch artist art
    // Save the matching music library artist id.
    CMusicDatabase database;
    database.Open();
    CArtist artist;
    int idArtist = database.GetArtistByName(tag.m_artist[0]);
    if (idArtist > 0)
    {
      database.GetArtist(idArtist, artist);
      tag.m_strPlot = artist.strBiography;
      item.SetProperty(ITEM::PROPERTY::ARTIST_MUSICID, idArtist);
      if (database.GetArtForItem(idArtist, MEDIA::TYPE::ARTIST, artwork))
        item.SetArt(artwork);
    }
    database.Close();
  }

  if (tag.m_iDbId > -1 && !tag.m_type.empty())
  {
    m_videoDatabase->Open();

    // @todo unify asset path for other items path
    if (VIDEO::IsVideoAssetFile(item))
    {
      if (m_videoDatabase->GetArtForAsset(
              tag.GetAssetInfo().GetVersionId(),
              (item.GetProperty("noartfallbacktoowner").asBoolean(false) ||
               item.GetVideoInfoTag()->GetAssetInfo().GetType() != VideoAssetType::VERSION)
                  ? ArtFallbackOptions::NONE
                  : ArtFallbackOptions::PARENT,
              artwork) &&
          !artwork.empty())
        item.AppendArt(artwork);
    }
    else if (GetItemArt(tag, artwork) && !artwork.empty())
    {
      item.AppendArt(artwork);
    }
    else if (tag.GetMediaType() == MEDIA::TYPE::ACTOR && !tag.m_artist.empty() &&
             item.GetProperty(ITEM::PROPERTY::MUSICVIDEO_MEDIA_TYPE) != NameOf(MEDIA::TYPE::ARTIST))
    {
      // Fallback to music library for actors without art
      //! @todo Is m_artist set other than musicvideo? Remove this fallback if not.
      CMusicDatabase database;
      database.Open();
      if (database.GetArtistArtByName(item.GetLabel(), artwork))
        item.SetArt(artwork);
      database.Close();
    }

    const MEDIA::TYPE mediaType = tag.GetMediaType();
    if (mediaType == MEDIA::TYPE::EPISODE || mediaType == MEDIA::TYPE::SEASON)
    {
      // For episodes and seasons, we want to set fanart for that of the show
      if (!item.HasArt("tvshow.fanart") && tag.m_iIdShow >= 0)
      {
        const KODI::ART::Artwork& artmap =
            GetArtFromCache(NameOf(MEDIA::TYPE::TV_SHOW), tag.m_iIdShow);
        if (!artmap.empty())
        {
          item.AppendArt(artmap, NameOf(MEDIA::TYPE::TV_SHOW));
          item.SetArtFallback(ART::TYPE::FANART, "tvshow.fanart");
          item.SetArtFallback("tvshow.thumb", "tvshow.poster");
        }
      }

      if (mediaType == MEDIA::TYPE::EPISODE && !item.HasArt("season.poster") && tag.m_iSeason > -1)
      {
        const KODI::ART::Artwork& artmap =
            GetArtFromCache(NameOf(MEDIA::TYPE::SEASON), tag.m_iIdSeason);
        if (!artmap.empty())
          item.AppendArt(artmap, NameOf(MEDIA::TYPE::SEASON));
      }
    }
    else if (mediaType == MEDIA::TYPE::MOVIE && tag.m_set.GetID() >= 0 &&
             !item.HasArt("set.fanart"))
    {
      const KODI::ART::Artwork& artmap =
          GetArtFromCache(NameOf(MEDIA::TYPE::VIDEO_COLLECTION), tag.m_set.GetID());
      if (!artmap.empty())
        item.AppendArt(artmap, NameOf(MEDIA::TYPE::VIDEO_COLLECTION));
    }
    m_videoDatabase->Close();
  }
  item.SetProperty(ITEM::PROPERTY::LIBRARY_ART_FILLED, true);
  return !item.GetArt().empty();
}

bool CVideoThumbLoader::FillThumb(CFileItem &item)
{
  if (item.HasArt(ART::TYPE::THUMB))
    return true;
  std::string thumb = GetCachedImage(item, ART::TYPE::THUMB);
  if (thumb.empty())
  {
    thumb = GetLocalArt(item, ART::TYPE::THUMB);
    if (!thumb.empty())
      SetCachedImage(item, ART::TYPE::THUMB, thumb);
  }
  if (!thumb.empty())
    item.SetArt(ART::TYPE::THUMB, thumb);
  else
  {
    // If nothing was found, try embedded art
    if (item.HasVideoInfoTag() && !item.GetVideoInfoTag()->m_coverArt.empty())
    {
      for (auto& it : item.GetVideoInfoTag()->m_coverArt)
      {
        if (it.m_type == ART::TYPE::THUMB)
        {
          thumb = IMAGE_FILES::URLFromFile(item.GetPath(), "video_" + it.m_type);
          item.SetArt(it.m_type, thumb);
        }
      }
    }
  }

  return !thumb.empty();
}

std::string CVideoThumbLoader::GetLocalArt(const CFileItem &item, const std::string &type, bool checkFolder)
{
  if (item.SkipLocalArt())
    return "";

  /* Cache directory for (sub) folders with Curl("streamed") filesystems. We need to do this
     else entering (new) directories from the app thread becomes much slower. This
     is caused by the fact that Curl Stat/Exist() is really slow and that the
     thumbloader thread accesses the streamed filesystem at the same time as the
     app thread and the latter has to wait for it.
   */

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  const bool cacheAll = settings ? settings->GetInt(CSettings::SETTING_FILECACHE_BUFFERMODE) ==
                                       static_cast<int>(CacheBufferMode::ALL)
                                 : false;

  if (item.IsFolder() && !VIDEO::IsVideoDb(item) && !PLAYLIST::IsSmartPlayList(item) &&
      (NETWORK::IsStreamedFilesystem(item) || cacheAll))
  {
    CFileItemList items; // Dummy list
    CDirectory::GetDirectory(item.GetPath(), items, "", DIR_FLAG_NO_FILE_DIRS | DIR_FLAG_READ_CACHE | DIR_FLAG_NO_FILE_INFO);
  }

  std::string art;
  if (!type.empty())
  {
    art = item.FindLocalArt(type + ".jpg", checkFolder);
    if (art.empty())
      art = item.FindLocalArt(type + ".png", checkFolder);
  }
  if (art.empty() && (type.empty() || type == ART::TYPE::THUMB))
  { // backward compatibility
    art = item.FindLocalArt("", false);
    if (art.empty() &&
        (checkFolder || (item.IsFolder() && !item.IsFileFolder()) || item.IsOpticalMediaFile()))
    { // try movie.tbn
      art = item.FindLocalArt("movie.tbn", true);
      if (art.empty()) // try folder.jpg
        art = item.FindLocalArt("folder.jpg", true);
    }
  }

  return art;
}

std::string CVideoThumbLoader::GetEmbeddedThumbURL(const CFileItem &item)
{
  std::string path(item.GetDynPath());
  if (VIDEO::IsVideoDb(item) && item.HasVideoInfoTag())
    path = item.GetVideoInfoTag()->m_strFileNameAndPath;
  if (URIUtils::IsStack(path))
    path = CStackDirectory::GetFirstStackedFile(path);

  return IMAGE_FILES::URLFromFile(path, "video");
}

bool CVideoThumbLoader::CanExtractEmbeddedThumb(const CFileItem& item)
{
  // A stack of disc playlists can be read for its details, but its first part, which the thumb is
  // taken from, can't be on its own
  return CDVDFileInfo::CanExtract(item) &&
         CDVDFileInfo::CanExtract(CFileItem{
             IMAGE_FILES::CImageFileURL(GetEmbeddedThumbURL(item)).GetTargetFile(), false});
}

void CVideoThumbLoader::DetectAndAddMissingItemData(CFileItem &item)
{
  if (VIDEO::IsBrowsableFolder(item))
    return;

  if (item.HasVideoInfoTag())
  {
    CStreamDetails& details = item.GetVideoInfoTag()->m_streamDetails;

    // add video stream HDR details
    for (int i = 1; i <= details.GetVideoStreamCount(); i++)
    {
      std::string index = std::to_string(i);
      item.SetProperty("HdrType." + index, details.GetVideoHdrType(i).c_str());
      item.SetProperty("HdrDetail." + index, details.GetVideoHdrDetail(i).c_str());
    }

    // add audio language properties
    for (int i = 1; i <= details.GetAudioStreamCount(); i++)
    {
      std::string index = std::to_string(i);
      item.SetProperty("AudioChannels." + index, details.GetAudioChannels(i));
      item.SetProperty("AudioCodec."    + index, details.GetAudioCodec(i).c_str());
      item.SetProperty("AudioLanguage." + index, details.GetAudioLanguage(i).ToString());
    }

    // add subtitle language properties
    for (int i = 1; i <= details.GetSubtitleStreamCount(); i++)
    {
      std::string index = std::to_string(i);
      item.SetProperty("SubtitleLanguage." + index, details.GetSubtitleLanguage(i).ToString());
    }
  }

  const CStereoscopicsManager &stereoscopicsManager = CServiceBroker::GetGUI()->GetStereoscopicsManager();

  std::string stereoMode;

  // detect stereomode for videos
  if (item.HasVideoInfoTag())
    stereoMode = item.GetVideoInfoTag()->m_streamDetails.GetStereoMode();

  if (stereoMode.empty())
  {
    std::string path = item.GetPath();
    if (VIDEO::IsVideoDb(item) && item.HasVideoInfoTag())
      path = item.GetVideoInfoTag()->GetPath();

    // check for custom stereomode setting in video settings
    CVideoSettings itemVideoSettings;
    m_videoDatabase->Open();
    if (m_videoDatabase->GetVideoSettings(item, itemVideoSettings) &&
        itemVideoSettings.m_StereoMode != static_cast<int>(RenderStereoMode::OFF))
    {
      stereoMode = CStereoscopicsManager::ConvertGuiStereoModeToString(
          static_cast<RenderStereoMode>(itemVideoSettings.m_StereoMode));
    }
    m_videoDatabase->Close();

    // still empty, try grabbing from filename
    //! @todo in case of too many false positives due to using the full path, extract the filename only using string utils
    if (stereoMode.empty())
      stereoMode = stereoscopicsManager.DetectStereoModeByString(path);
  }

  if (!stereoMode.empty())
    item.SetProperty("stereomode", CStereoscopicsManager::NormalizeStereoMode(stereoMode));
}

const KODI::ART::Artwork& CVideoThumbLoader::GetArtFromCache(const std::string& mediaType,
                                                             const int id)
{
  std::pair<std::string, int> key = std::make_pair(mediaType, id);
  auto it = m_artCache.find(key);
  if (it == m_artCache.end())
  {
    KODI::ART::Artwork newart;
    m_videoDatabase->GetArtForItem(id, mediaType, newart);
    it = m_artCache.insert(std::make_pair(key, std::move(newart))).first;
  }
  return it->second;
}
