/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "BlurayDirectory.h"

#include "DiscCache.h"
#include "File.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "bluray/BlurayPlaylistHints.h"
#include "bluray/M2TSParser.h"
#include "bluray/MPLSParser.h"
#include "bluray/MovieObjectParser.h"
#include "bluray/PlaylistStructure.h"
#include "bluray/StreamParser.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/Directory.h"
#include "language/Language.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/RegExp.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoInfoTag.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <libbluray/bluray-version.h>
#include <libbluray/bluray.h>

using namespace std::chrono_literals;

namespace XFILE
{
namespace // Bluray parsing
{
bool GetPlaylistInfoFromCache(const CURL& url,
                              const std::string& realPath,
                              unsigned int playlist,
                              StreamDetails streamDetails,
                              BlurayPlaylistInformation& bpi,
                              std::map<unsigned int, ClipInformation>& clipCache)
{
  const std::string path{CDiscDirectory::GetCachePath(url, realPath)};

  // Check cache
  if (CServiceBroker::GetDiscCache()->GetPlaylistInfo(path, playlist, bpi))
  {
    if (streamDetails == StreamDetails::DEFER || bpi.clipStreamsRead)
      return true;

    // The cached playlist was read without its clips' stream information
    // Retrieve that rather than parsing the .mpls a second time
    if (CMPLSParser::ReadClipStreams(url, bpi, clipCache))
    {
      CServiceBroker::GetDiscCache()->SetPlaylistInfo(path, playlist, bpi);
      return true;
    }
  }

  // Retrieve from disc
  bpi = {}; // May hold a cached entry that could not be upgraded
  if (!CMPLSParser::ReadMPLS(url, playlist, bpi, clipCache, streamDetails))
    return false;

  // Cache and return
  CServiceBroker::GetDiscCache()->SetPlaylistInfo(path, playlist, bpi);

  return true;
}

bool GetPlaylistInfoFromDisc(const CURL& url,
                             const std::string& realPath,
                             unsigned int playlist,
                             StreamDetails streamDetails,
                             PlaylistInformation& playlistInformation,
                             std::map<unsigned int, ClipInformation>& clipCache)
{
  BlurayPlaylistInformation bpi;
  if (!GetPlaylistInfoFromCache(url, realPath, playlist, streamDetails, bpi, clipCache))
    return false;

  StreamMap streams;
  if (streamDetails == StreamDetails::INCLUDE)
  {
    const std::string path{CDiscDirectory::GetCachePath(url, realPath)};

    // Read once for each clip, as the playlists of a disc's extras often play parts of one
    const std::string clipFiles{GetStreamClipFiles(bpi)};
    if (!CServiceBroker::GetDiscCache()->GetClipStreamInfo(path, clipFiles, streams))
    {
      // Retrieve from disc
      if (!CM2TSParser::GetStreams(url, bpi, streams))
        return false;

      // Cache and return
      CServiceBroker::GetDiscCache()->SetClipStreamInfo(path, clipFiles, streams);
    }
  }

  CStreamParser::ConvertBlurayPlaylistInformation(bpi, playlistInformation, streams, streamDetails);

  return true;
}

bool GetPlaylistsFromDisc(const CURL& url,
                          const std::string& realPath,
                          int flags,
                          std::vector<PlaylistInformation>& playlists,
                          std::map<unsigned int, ClipInformation>& clipCache)
{
  const CURL url2{URIUtils::AddFileToFolder(url.GetHostName(), "BDMV", "PLAYLIST", "")};
  CDirectory::CHints hints;
  // Only the names are needed, each playlist being read in full below
  hints.flags = flags | DIR_FLAG_NO_FILE_INFO;
  CFileItemList allTitles;
  if (!CDirectory::GetDirectory(url2, allTitles, hints))
    return false;

  // Get information on all playlists
  // Anchored, as the folder can hold other files named after a playlist (eg. 00000.mpls.hash)
  CRegExp pl{true, CRegExp::autoUtf8, R"(^(\d{5})\.mpls$)"};
  for (const auto& title : allTitles)
  {
    const CURL url3{title->GetPath()};
    const std::string filename{URIUtils::GetFileName(url3.GetFileName())};
    if (pl.RegFind(filename) != -1)
    {
      const unsigned int playlist{static_cast<unsigned int>(std::stoi(pl.GetMatch(1)))};

      PlaylistInformation& t = playlists.emplace_back();
      if (!GetPlaylistInfoFromDisc(url, realPath, playlist, StreamDetails::DEFER, t, clipCache))
      {
        CLog::LogF(LOGDEBUG, "Unable to get playlist {}", playlist);
        playlists.pop_back();
      }
    }
  }

  CLog::LogF(LOGDEBUG, "{} - {} files, {} playlists read", CURL::GetRedacted(url2.Get()),
             allTitles.Size(), playlists.size());

  if (playlists.empty())
  {
    CLog::LogF(LOGERROR, "No playlists could be read from {}", CURL::GetRedacted(url2.Get()));
    return false;
  }
  return true;
}

bool SetStreamDetails(const CURL& url,
                      const std::string& realPath,
                      CFileItem& item,
                      PlaylistInformation& title,
                      std::map<unsigned int, ClipInformation>& clipCache)
{
  if (!GetPlaylistInfoFromDisc(url, realPath, title.playlist, StreamDetails::INCLUDE, title,
                               clipCache))
    return false;

  CDiscDirectory::SetStreamDetails(title, item.GetVideoInfoTag()->m_streamDetails);
  return true;
}

int GetMainPlaylistFromDisc(const CURL& url)
{
  const std::string& root{url.GetHostName()};
  const std::string discInfPath{URIUtils::AddFileToFolder(root, "disc.inf")};
  CFile file;
  std::string line;
  line.reserve(1024);
  int playlist{-1};

  if (file.Open(discInfPath))
  {
    CRegExp pl{true, CRegExp::autoUtf8, R"((?:playlists=)(\d+))"};
    uint8_t maxLines{100};
    while ((maxLines > 0) && file.ReadLine(line))
    {
      maxLines--;
      if (pl.RegFind(line) != -1)
      {
        playlist = std::stoi(pl.GetMatch(1));
        break;
      }
    }
    file.Close();

    if (playlist >= 0)
      CLog::LogF(LOGDEBUG, "disc.inf main playlist {}", playlist);
    else
      CLog::LogF(LOGDEBUG, "disc.inf found but no main playlist");
  }
  return playlist;
}

} // namespace

CBlurayDirectory::CBlurayDirectory()
{
  m_clipCache.clear();
}

CBlurayDirectory::~CBlurayDirectory()
{
  Dispose();
}

void CBlurayDirectory::Dispose()
{
  if (m_bd)
  {
    bd_close(m_bd);
    m_bd = nullptr;
  }
  m_blurayInitialized = false;
}

bool CBlurayDirectory::Resolve(CFileItem& item) const
{
  const std::string originalPath{item.GetDynPath()};
  if (CURL::Decode(originalPath).find("removable://") != std::string::npos)
  {
    std::string newPath;
    if (URIUtils::GetExtension(originalPath) == ".mpls")
    {
      // Playlist (.mpls) so return bluray:// path with removable:// resolved to physical disc
      const CURL pathUrl{originalPath};
      newPath = URIUtils::GetBlurayPlaylistPath(item.GetPath());
      newPath = URIUtils::AddFileToFolder(newPath, pathUrl.GetFileNameWithoutPath());
    }
    else
    {
      // Not a playlist resolve removable:// to physical disc
      newPath = item.GetPath();
    }

    item.SetDynPath(newPath);
    CLog::LogF(LOGDEBUG, "Resolved removable bluray path from {} to {}", originalPath, newPath);
  }
  return true;
}

void CBlurayDirectory::SetPlaylistStreamDetails(const PlaylistInformation& playlist,
                                                CFileItem& item)
{
  // Only the playlist number is needed, the rest is read from the disc (or the disc cache)
  PlaylistInformation information;
  information.playlist = playlist.playlist;

  if (!XFILE::SetStreamDetails(m_url, m_realPath, item, information, m_clipCache))
    CLog::LogF(LOGDEBUG, "Unable to get stream details for playlist {} of {}", playlist.playlist,
               CURL::GetRedacted(m_url.Get()));
}

std::optional<std::string> CBlurayDirectory::GetBlurayTitle()
{
  const std::string path{GetCachePath(m_url, m_realPath)};

  if (std::string title; CServiceBroker::GetDiscCache()->GetDiscTitle(path, title))
    return title;

  const std::string title{GetDiscInfoString(DiscInfo::TITLE)};

  // A disc that failed to open said nothing, so it is retried rather than written off
  if (!m_blurayInitialized)
    return std::nullopt;

  CServiceBroker::GetDiscCache()->SetDiscTitle(path, title);
  return title;
}

UTILS::DISCS::DiscInfo CBlurayDirectory::ProbeDisc(const std::string& mediaPath)
{
  UTILS::DISCS::DiscInfo info;
  CBlurayDirectory bdDir;
  bdDir.SetRealPath(mediaPath);
  CheckCachedDisc(GetCachePath(bdDir.m_url, bdDir.m_realPath),
                  URIUtils::AddFileToFolder(bdDir.m_realPath, "BDMV", "index.bdmv"));
  const std::optional<std::string> title{bdDir.GetBlurayTitle()};
  if (!title)
    return info;

  info.type = UTILS::DISCS::DiscType::BLURAY;
  info.name = *title;
  info.serial = bdDir.GetBlurayID().value_or("");
  return info;
}

std::optional<std::string> CBlurayDirectory::GetBlurayID()
{
  const std::string path{GetCachePath(m_url, m_realPath)};

  if (std::string id; CServiceBroker::GetDiscCache()->GetDiscId(path, id))
    return id;

  const std::string id{GetDiscInfoString(DiscInfo::ID)};
  if (!m_blurayInitialized)
    return std::nullopt;

  CServiceBroker::GetDiscCache()->SetDiscId(path, id);
  return id;
}

std::string CBlurayDirectory::GetDiscInfoString(DiscInfo info)
{
  if (!EnsureBlurayOpen())
    return "";

  const BLURAY_DISC_INFO* discInfo{GetDiscInfo()};
  if (!discInfo || !discInfo->bluray_detected)
    return {};

  switch (info)
  {
    case DiscInfo::TITLE:
    {
      std::string title;

#if (BLURAY_VERSION > BLURAY_VERSION_CODE(1, 0, 0))
      title = discInfo->disc_name ? discInfo->disc_name : "";
#endif

      return title;
    }
    case DiscInfo::ID:
    {
      std::string id;

#if (BLURAY_VERSION > BLURAY_VERSION_CODE(1, 0, 0))
      id = discInfo->udf_volume_id ? discInfo->udf_volume_id : "";
      if (id.empty())
        id = CUtil::GetHexString(discInfo->disc_id, 10);
#endif

      return id;
    }
  }

  return "";
}

bool CBlurayDirectory::GetDirectory(const CURL& url, CFileItemList& items)
{
  Dispose();
  return CDiscDirectory::GetDirectory(url, items);
}

bool CBlurayDirectory::ReadPlaylists(std::vector<PlaylistInformation>& playlists)
{
  return GetPlaylistsFromDisc(m_url, m_realPath, m_flags, playlists, m_clipCache);
}

bool CBlurayDirectory::GetPlaylist(unsigned int playlist, CFileItemList& items)
{
  try
  {
    // Read the stream details now, as asking for them later would mean reading the .mpls a second
    // time
    PlaylistInformation information;
    if (!GetPlaylistInfoFromDisc(m_url, m_realPath, playlist, StreamDetails::INCLUDE, information,
                                 m_clipCache))
    {
      CLog::LogF(LOGDEBUG, "Unable to get playlist {}", playlist);
      return false;
    }

    const auto item{CreatePlaylistItem(m_url, information)};
    if (!XFILE::SetStreamDetails(m_url, m_realPath, *item, information, m_clipCache))
      CLog::LogF(LOGDEBUG, "Unable to get stream details for playlist {} of {}", playlist,
                 CURL::GetRedacted(m_url.Get()));
    items.Add(item);
    return true;
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "Exception getting playlist {} - error {}", playlist, e.what());
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Exception getting playlist {}", playlist);
  }
  return false;
}

std::shared_ptr<const IPlaylistHints> CBlurayDirectory::GetPlaylistHints(
    const PlaylistMap& playlists)
{
  // A disc whose playlists could not be read says nothing about its project either, as every
  // record would be rejected as naming a playlist the disc does not have
  ProjectInformation projectInformation;
  if (!playlists.empty() &&
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_parseBlurayProjectFile)
    GetProjectInformation(playlists, projectInformation);

  return std::make_shared<CBlurayPlaylistHints>(projectInformation);
}

std::vector<unsigned int> CBlurayDirectory::GetTitlePlaylists(const PlaylistMap& playlists)
{
  MovieObjectInformation information;
  CMovieObjectParser::GetMovieObject(m_url, information);
  return information.titlePlaylists;
}

bool CBlurayDirectory::ListPath(CFileItemList& items)
{
  // Single playlist (eg. bluray://host/BDMV/PLAYLIST/00001.mpls)
  if (URIUtils::IsBlurayPath(m_url.Get()))
  {
    if (const int playlist{URIUtils::GetBlurayPlaylistFromPath(m_url.Get())}; playlist >= 0)
      return GetPlaylist(static_cast<unsigned int>(playlist), items);
    return false;
  }

  const CURL url2{CURL(URIUtils::GetDiscUnderlyingFile(m_url))};
  CDirectory::CHints hints;
  hints.flags = m_flags;
  if (!CDirectory::GetDirectory(url2, items, hints))
    return false;

  // Found items will have underlying protocol (eg. udf:// or smb://)
  // in path so add back bluray://
  // (so properly recognised in cache as bluray:// files for CFile:Exists() etc..)
  CURL url3{m_url};
  const std::string baseFileName{url3.GetFileName()};
  for (auto& item : items)
  {
    std::string path{item->GetPath()};
    URIUtils::RemoveSlashAtEnd(path);
    std::string fileName{URIUtils::GetFileName(path)};

    if (URIUtils::HasSlashAtEnd(item->GetPath()))
      URIUtils::AddSlashAtEnd(fileName);

    url3.SetFileName(URIUtils::AddFileToFolder(baseFileName, fileName));
    item = std::make_shared<CFileItem>(*item, url3.Get());
  }

  url3.SetFileName("menu");
  const std::shared_ptr<CFileItem> item{std::make_shared<CFileItem>(url3.Get(), "")};
  items.Add(item);

  return true;
}

bool CBlurayDirectory::EnsureBlurayOpen()
{
  if (m_blurayInitialized)
    return true;

  if (m_realPath.empty())
  {
    CLog::LogF(LOGERROR, "No disc path, SetRealPath must be called first");
    return false;
  }

  m_bd = CBlurayCallback::Init();

  if (!m_bd)
  {
    CLog::LogF(LOGERROR, "Failed to initialize libbluray");
    return false;
  }

  const std::string menuLang{KODI::LANGUAGE::CLanguage::GetInstance().UI().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_MENU_LANG, menuLang.c_str());

  std::unique_lock opening(CBlurayCallback::OpenLock());
  if (!bd_open_files(m_bd, &m_realPath, CBlurayCallback::dir_open, CBlurayCallback::file_open))
  {
    opening.unlock();
    CLog::LogF(LOGERROR, "Failed to open {}", CURL::GetRedacted(m_realPath));
    Dispose();
    return false;
  }
  // A disc without an index has its metadata parsed by the first title info otherwise
  bd_get_meta(m_bd);
  m_blurayInitialized = true;

  return true;
}

bool CBlurayDirectory::HasMenuSupport()
{
  const std::string path{GetCachePath(m_url, m_realPath)};

  if (bool menuSupport{false}; CServiceBroker::GetDiscCache()->GetMenuSupport(path, menuSupport))
    return menuSupport;

  // Only libbluray can answer this, so the disc has to be opened
  if (!EnsureBlurayOpen())
    return false; // Not cached, so a disc that failed to open is retried rather than written off

  const BLURAY_DISC_INFO* discInfo{GetDiscInfo()};
  const bool menuSupport{discInfo && !discInfo->no_menu_support};
  CServiceBroker::GetDiscCache()->SetMenuSupport(path, menuSupport);

  CLog::LogF(LOGDEBUG, "Disc {} {} menus", CURL::GetRedacted(m_realPath),
             menuSupport ? "supports" : "does not support");

  return menuSupport;
}

bool CBlurayDirectory::GetProjectInformation(const PlaylistMap& playlists,
                                             ProjectInformation& information) const
{
  const std::string path{GetCachePath(m_url, m_realPath)};

  if (CServiceBroker::GetDiscCache()->GetProject(path, information))
    return true;

  // The disc says which playlists it has and how long they are, so a record naming one it does not
  // have, or giving it another length, is not a record
  DiscPlaylistDurations discPlaylists;
  for (const auto& [playlist, information] : playlists)
    discPlaylists.emplace(playlist, information.duration);

  const ProjectReadResult result{CProjectParser::GetProject(m_url, discPlaylists, information)};

  // A disc that could not be read has not said it has no project, so it is asked again rather
  // than written off for as long as it stays in the drive
  if (result != ProjectReadResult::FAILED)
    CServiceBroker::GetDiscCache()->SetProject(path, information);

  CProjectParser::LogProject(information);
  return result != ProjectReadResult::FAILED;
}

int CBlurayDirectory::GetMainPlaylist()
{
  const std::string path{GetCachePath(m_url, m_realPath)};

  if (int mainPlaylist{-1}; CServiceBroker::GetDiscCache()->GetMainPlaylist(path, mainPlaylist))
    return mainPlaylist;

  // Cache main playlist from disc.inf (or -1 if not found)
  const int mainPlaylist{GetMainPlaylistFromDisc(m_url)};
  CServiceBroker::GetDiscCache()->SetMainPlaylist(path, mainPlaylist);

  return mainPlaylist;
}

const BLURAY_DISC_INFO* CBlurayDirectory::GetDiscInfo() const
{
  return bd_get_disc_info(m_bd);
}
} // namespace XFILE
