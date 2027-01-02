/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscCache.h"

#include "File.h"
#include "URL.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <ranges>

#include <fmt/format.h>

using namespace XFILE;

namespace
{
/*!
 \brief Number of discs to keep information for.
 Holds - a playlist for every title on the disc. Each playlist entry holds information for each clip.
       - a FileItem for most playlists
 The total cache size for each disc could be 2-3MB
 Only the disc in use is normally wanted; the allowance is for going back and forth between the
 discs of a set.
 */
constexpr size_t MAX_CACHED_DISCS{10};
static_assert(MAX_CACHED_DISCS >= 1);

//! Discs are keyed on their path without URL options or a trailing slash, else the compare may be
//! wrong
std::string GetDiscKey(const std::string& path)
{
  std::string key{CURL(path).GetWithoutOptions()};
  URIUtils::RemoveSlashAtEnd(key);
  return key;
}
} // namespace

const Disc* CDiscCache::Find(const std::string& path) const
{
  const auto it{m_cache.find(GetDiscKey(path))};
  if (it == m_cache.end())
    return nullptr;

  it->second.lastUsed = ++m_useCounter;

  return &it->second;
}

Disc& CDiscCache::FindOrCreate(const std::string& path)
{
  const auto [it, inserted]{m_cache.try_emplace(GetDiscKey(path))};
  it->second.lastUsed = ++m_useCounter;

  // The disc just used is the most recent, so is never the one dropped
  if (inserted)
    Evict();

  return it->second;
}

void CDiscCache::Evict()
{
  while (m_cache.size() > MAX_CACHED_DISCS)
  {
    const auto oldest{std::ranges::min_element(m_cache, {}, [](const CacheMap::value_type& entry)
                                               { return entry.second.lastUsed; })};

    CLog::LogF(LOGDEBUG, "Dropping cached information for {}", CURL::GetRedacted(oldest->first));
    m_cache.erase(oldest);
  }
}

void CDiscCache::SetMaps(const std::string& path,
                         UTILS::DISCS::DiscType type,
                         const PlaylistMap& playlistmap,
                         const ClipMap& clipmap,
                         const CFileItemList& itemmap)
{
  std::unique_lock lock(m_cs);

  Disc& disc{FindOrCreate(path)};
  disc.playlistMap = playlistmap;
  disc.clipMap = clipmap;
  disc.itemMap.Copy(itemmap);
  disc.type = type;
  disc.mapsSet = true;
}

void CDiscCache::SetMenuSupport(const std::string& path, bool menuSupport)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).menuSupport = menuSupport;
}

bool CDiscCache::GetMaps(const std::string& path,
                         UTILS::DISCS::DiscType type,
                         PlaylistMap& playlistmap,
                         ClipMap& clipmap,
                         CFileItemList& itemmap) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc && disc->mapsSet && disc->type == type)
  {
    clipmap = disc->clipMap;
    playlistmap = disc->playlistMap;
    itemmap.Copy(disc->itemMap);
    return true;
  }
  return false;
}

bool CDiscCache::HasMaps(const std::string& path,
                         UTILS::DISCS::DiscType& type,
                         std::string& fingerprint) const
{
  std::unique_lock lock(m_cs);

  const Disc* disc{Find(path)};
  if (!disc || !disc->mapsSet)
    return false;

  type = disc->type;
  fingerprint = disc->fingerprint;
  return true;
}

void CDiscCache::SetDiscTitle(const std::string& path, const std::string& title)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).discTitle = title;
}

void CDiscCache::SetDiscId(const std::string& path, const std::string& id)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).discId = id;
}

bool CDiscCache::GetDiscTitle(const std::string& path, std::string& title) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc && disc->discTitle)
  {
    title = *disc->discTitle;
    return true;
  }
  return false;
}

bool CDiscCache::GetDiscId(const std::string& path, std::string& id) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc && disc->discId)
  {
    id = *disc->discId;
    return true;
  }
  return false;
}

bool CDiscCache::GetMenuSupport(const std::string& path, bool& menuSupport) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc && disc->menuSupport)
  {
    menuSupport = *disc->menuSupport;
    return true;
  }
  return false;
}

#ifdef HAVE_LIBBLURAY
void CDiscCache::SetPlaylistInfo(const std::string& path,
                                 unsigned int playlist,
                                 const BlurayPlaylistInformation& playlistInfo)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).playlists[playlist] = playlistInfo;
}

void CDiscCache::SetClipStreamInfo(const std::string& path,
                                   const std::string& clipFiles,
                                   const StreamMap& streams)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).streamMap[clipFiles] = streams;
}

void CDiscCache::SetMainPlaylist(const std::string& path, int mainPlaylist)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).mainPlaylist = mainPlaylist;
}

bool CDiscCache::GetPlaylistInfo(const std::string& path,
                                 unsigned int playlist,
                                 BlurayPlaylistInformation& playlistInfo) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc)
  {
    if (const auto& it{disc->playlists.find(playlist)}; it != disc->playlists.end())
    {
      playlistInfo = it->second;
      return true;
    }
  }
  return false;
}

bool CDiscCache::GetClipStreamInfo(const std::string& path,
                                   const std::string& clipFiles,
                                   StreamMap& streams) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc)
  {
    if (const auto& it{disc->streamMap.find(clipFiles)}; it != disc->streamMap.end())
    {
      streams = it->second;
      return true;
    }
  }
  return false;
}

void CDiscCache::SetProject(const std::string& path, const ProjectInformation& project)
{
  std::unique_lock lock(m_cs);

  FindOrCreate(path).project = project;
}

bool CDiscCache::GetProject(const std::string& path, ProjectInformation& project) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc && disc->project)
  {
    project = *disc->project;
    return true;
  }
  return false;
}

bool CDiscCache::GetMainPlaylist(const std::string& path, int& mainPlaylist) const
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)}; disc && disc->mainPlaylist)
  {
    mainPlaylist = *disc->mainPlaylist;
    return true;
  }
  return false;
}
#endif

void CDiscCache::ClearDisc(const std::string& path)
{
  std::unique_lock lock(m_cs);

  m_cache.erase(GetDiscKey(path));
}

void CDiscCache::CheckDisc(const std::string& path, const std::string& fingerprint)
{
  std::unique_lock lock(m_cs);

  if (const Disc* disc{Find(path)};
      disc && disc->fingerprint != fingerprint && !disc->fingerprint.empty())
  {
    CLog::LogF(LOGDEBUG, "Disc at {} has changed, dropping its cached information",
               CURL::GetRedacted(path));
    m_cache.erase(GetDiscKey(path));
  }

  Disc& disc{FindOrCreate(path)};
  // The playlists and their streams read before the disc could be told apart, as when it couldn't
  // be stat-ed then, may be another disc's, so they are read again. Its name and the like are kept.
  if (disc.fingerprint != fingerprint)
  {
    disc.mapsSet = false;
#ifdef HAVE_LIBBLURAY
    disc.playlists.clear();
    disc.streamMap.clear();
#endif
  }
  disc.fingerprint = fingerprint;
}

std::string CDiscCache::GetFingerprint(const std::string& discFile)
{
  struct __stat64 st = {};
  if (CFile::Stat(discFile, &st) != 0)
    return {};

  return fmt::format("{}:{}", st.st_mtime, st.st_size);
}

void CDiscCache::Clear()
{
  std::unique_lock lock(m_cs);

  m_cache.clear();
}
