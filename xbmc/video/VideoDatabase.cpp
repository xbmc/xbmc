/*
 *  Copyright (C) 2016-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoDatabase.h"

#include "DatabaseTypes.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "URL.h"
#include "Util.h"
#include "VideoInfoScanner.h"
#include "VideoInfoScannerArt.h"
#include "XBDateTime.h"
#include "addons/AddonManager.h"
#include "cores/VideoPlayer/DVDFileInfo.h"
#include "dbwrappers/dataset.h"
#include "dialogs/GUIDialogExtendedProgressBar.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/StackDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "imagefiles/ImageFileURL.h"
#include "interfaces/AnnouncementManager.h"
#include "language/LanguageTag.h"
#include "media/LibraryQuery.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "music/Artist.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "storage/MediaManager.h"
#include "utils/ArtTypes.h"
#include "utils/ArtUtils.h"
#include "utils/ContentNames.h"
#include "utils/DefaultArt.h"
#include "utils/FileUtils.h"
#include "utils/GroupUtils.h"
#include "utils/ItemProperties.h"
#include "utils/LabelFormatter.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "video/VideoDatabaseColumns.h"
#include "video/VideoDatabaseDDL.h"
#include "video/VideoDbPaths.h"
#include "video/VideoDbUrl.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibraryQueue.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"
#include "video/VideoUtils.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <ranges>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace dbiplus;
using namespace XFILE;
using namespace ADDON;
using namespace KODI;
using namespace KODI::MESSAGING;
using namespace KODI::GUILIB;
using namespace KODI::VIDEO;
using namespace std::chrono_literals;
using KODI::MEDIA::MediaSection;

using KODI::MEDIA::MediaTypeFromName;
using KODI::MEDIA::NameOf;
using KODI::MEDIA::PluralNameOf;

namespace
{
// Details a list loads for all its items at once instead of per item
constexpr int LIST_DETAILS{VideoDbDetailsCast | VideoDbDetailsTag | VideoDbDetailsRating |
                           VideoDbDetailsUniqueID | VideoDbDetailsShowLink | VideoDbDetailsStream};
// IN lists stay below the sizes where MariaDB and MySQL switch query plans
constexpr size_t LIST_DETAILS_CHUNK{500};

// The table a browse kind's names are in, linked to media by <table>_link. People are all in
// actor, so for them it names only the link: director_link.
const char* NavTableOf(MEDIA::TYPE kind)
{
  switch (kind)
  {
    case MEDIA::TYPE::GENRE:
      return "genre";
    case MEDIA::TYPE::COUNTRY:
      return "country";
    case MEDIA::TYPE::STUDIO:
      return "studio";
    case MEDIA::TYPE::TAG:
      return "tag";
    case MEDIA::TYPE::ACTOR:
      return "actor";
    case MEDIA::TYPE::DIRECTOR:
      return "director";
    case MEDIA::TYPE::WRITER:
      return "writer";
    default:
      return "";
  }
}

// The file a play count is kept for, as SetPlayCount and AddFile find it
std::string PlayCountFileOf(const CFileItem& item)
{
  if (const std::string original{
          item.GetProperty(ITEM::PROPERTY::ORIGINAL_LISTITEM_URL).asString()};
      URIUtils::IsPlugin(original))
    return original;
  if (CUtil::UseDynPathForAddOrUpdate(item))
    return item.GetDynPath();
  if (IsVideoDb(item) && item.HasVideoInfoTag())
    return item.GetVideoInfoTag()->GetPath();
  return item.GetPath();
}

// As JSON-RPC hands out paths elsewhere, files are announced without credentials
void AnnouncePlayCountChanged(const std::string& file, int playCount)
{
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::FilesEvent{ANNOUNCEMENT::EVENT::FILES::PlayCountChanged{
          .file = CURL(file).GetWithoutUserDetails(), .playCount = playCount}});
}

void AnnounceResumePointChanged(const std::string& file, const CBookmark& resumePoint)
{
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::FilesEvent{
      ANNOUNCEMENT::EVENT::FILES::ResumePointChanged{.file = CURL(file).GetWithoutUserDetails(),
                                                     .position = resumePoint.timeInSeconds,
                                                     .total = resumePoint.totalTimeInSeconds}});
}

// zip:// (native) and archive:// (vfs addon) paths refer to the same archive
std::string GetArchiveAliasPath(const std::string& path)
{
  CURL url(path);
  if (url.IsProtocol("zip"))
    url.SetProtocol("archive");
  else if (url.IsProtocol("archive"))
    url.SetProtocol("zip");
  else
    return {};
  return url.Get();
}

// Expand a (possibly nested) multipath into its constituent paths
void FlattenMultiPath(const std::string& path, std::vector<std::string>& paths)
{
  if (!URIUtils::IsMultiPath(path))
  {
    paths.emplace_back(path);
    return;
  }
  std::vector<std::string> constituents;
  CMultiPathDirectory::GetPaths(path, constituents);
  for (const auto& constituent : constituents)
    FlattenMultiPath(constituent, paths);
}

// The path of a (possibly multi-path) source that holds the file
std::string GetSourcePathOfFile(const CMediaSource& source, const std::string& file)
{
  std::vector<std::string> paths;
  FlattenMultiPath(source.strPath, paths);

  std::vector<CMediaSource> sources;
  for (const auto& path : paths)
  {
    CMediaSource constituent;
    constituent.FromNameAndPaths("", {path});
    sources.emplace_back(std::move(constituent));
  }

  bool isSourceName{false};
  const int index = CUtil::GetMatchingSource(file, sources, isSourceName);
  if (index >= 0 && static_cast<size_t>(index) < sources.size())
    return sources[index].strPath;

  return {};
}

// The file a clean checks for an entry of the files table
std::string GetFileToCheck(std::string file)
{
  // get the first stacked file
  if (URIUtils::IsStack(file))
    file = CStackDirectory::GetFirstStackedFile(file);

  // get the actual archive path
  if (URIUtils::IsInArchive(file))
    file = CURL(file).GetHostName();

  // if bluray:// get actual path
  if (URIUtils::IsBlurayPath(file))
    file = URIUtils::GetDiscFile(file);

  return file;
}

// Whether a scan caches art of this type, being on the art list
bool IsCachedByScan(MEDIA::TYPE mediaType, const std::string& artType)
{
  const std::vector<std::string> artTypes{CVideoThumbLoader::GetArtTypes(mediaType)};
  return std::ranges::find(artTypes, artType) != artTypes.end();
}

// What an export does with art not cached yet. Art a scan caches is cached, rather than copied
// from its source
CTextureCache::UncachedImage UncachedArt(bool cachedByScan)
{
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_VIDEOLIBRARY_RETRIEVEALLARTONEXPORT))
    return CTextureCache::UncachedImage::SKIP;
  return cachedByScan ? CTextureCache::UncachedImage::CACHE : CTextureCache::UncachedImage::COPY;
}

// Each folder below a path looks its scraper up again, so a missing one is logged only once
void LogMissingScraper(const std::string& scraperID)
{
  static std::mutex mutex;
  static std::set<std::string, std::less<>> logged;
  std::unique_lock lock{mutex};
  if (logged.insert(scraperID).second)
    CLog::Log(LOGWARNING,
              "Scraper add-on '{}' isn't installed or is disabled, so the paths set to it have no "
              "scraper",
              scraperID);
}
} // unnamed namespace

CVideoDatabase::FileInformation::FileInformation(std::string&& newPath,
                                                 int newFileId,
                                                 int newVvId,
                                                 std::string&& newHash)
  : path(std::move(newPath)),
    fileId(newFileId),
    vvId(newVvId),
    hash(std::move(newHash))
{
}

//********************************************************************************************************************************
CVideoDatabase::CVideoDatabase() : CDatabase(KODI::DATABASE::TYPE_VIDEOS)
{
}

//********************************************************************************************************************************
CVideoDatabase::~CVideoDatabase() = default;

//********************************************************************************************************************************
bool CVideoDatabase::Open()
{
  return CDatabase::Open(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_databaseVideo);
}

void CVideoDatabase::CreateTables()
{
  KODI::DATABASE::CVideoDatabaseDDL::CreateTables(*this);
}

void CVideoDatabase::CreateAnalytics()
{
  KODI::DATABASE::CVideoDatabaseDDL::CreateAnalytics(*this);

  // An actor is looked up by name regardless of case, which sqlite's own index of the names can't
  // serve. MySQL's is case-insensitive already.
  if (m_sqlite)
    m_pDS->exec("CREATE INDEX ix_actor_2 ON actor (name COLLATE NOCASE)");
}

//********************************************************************************************************************************
int CVideoDatabase::GetPathId(const std::string& strPath)
{
  std::string strSQL;
  try
  {
    int idPath=-1;
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string strPath1(strPath);
    if (URIUtils::IsStack(strPath))
      URIUtils::GetParentPath(strPath,strPath1);

    URIUtils::AddSlashAtEnd(strPath1);

    strSQL=PrepareSQL("select idPath from path where strPath='%s'",strPath1.c_str());
    m_pDS->query(strSQL);
    if (!m_pDS->eof())
      idPath = m_pDS->fv("path.idPath").get_asInt();

    m_pDS->close();
    return idPath;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "unable to getpath ({})", strSQL);
  }
  return -1;
}

int CVideoDatabase::GetArchiveOrAliasPathId(const std::string& strPath)
{
  const int idPath{GetPathId(strPath)};
  if (idPath >= 0)
    return idPath;
  const std::string alias{GetArchiveAliasPath(strPath)};
  return alias.empty() ? -1 : GetPathId(alias);
}

bool CVideoDatabase::GetPaths(std::set<std::string, std::less<>>& paths)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    paths.clear();

    // grab all paths with movie content set
    if (!m_pDS->query("select strPath,noUpdate from path"
                      " where (strContent = 'movies' or strContent = 'musicvideos')"
                      " and strPath NOT like 'multipath://%%'"
                      " order by strPath"))
      return false;

    while (!m_pDS->eof())
    {
      if (!m_pDS->fv("noUpdate").get_asBool())
        paths.insert(m_pDS->fv("strPath").get_asString());
      m_pDS->next();
    }
    m_pDS->close();

    // then grab all tvshow paths
    if (!m_pDS->query("select strPath,noUpdate from path"
                      " where ( strContent = 'tvshows'"
                      "       or idPath in (select idPath from tvshowlinkpath))"
                      " and strPath NOT like 'multipath://%%'"
                      " order by strPath"))
      return false;

    while (!m_pDS->eof())
    {
      if (!m_pDS->fv("noUpdate").get_asBool())
        paths.insert(m_pDS->fv("strPath").get_asString());
      m_pDS->next();
    }
    m_pDS->close();

    // finally grab all other paths holding a movie which is not a stack or a rar archive
    // - this isnt perfect but it should do fine in most situations.
    // reason we need it to hold a movie is stacks from different directories (cdx folders for instance)
    // not making mistakes must take priority
    if (!m_pDS->query(
            "SELECT strPath,noUpdate "
            "FROM path "
            "WHERE idPath IN "
            "  (SELECT idPath FROM files JOIN movie ON movie.idFile = files.idFile) "
            "AND idPath NOT IN (SELECT idPath FROM tvshowlinkpath) "
            // dvd folders get stacked to a single item in parent folder
            "AND idPath NOT IN "
            "  (SELECT idPath FROM files WHERE strFileName LIKE 'VIDEO|_TS.IFO' ESCAPE '|') "
            // bluray folders get stacked to a single item in parent folder
            "AND idPath NOT IN "
            "  (SELECT idPath FROM files WHERE strFileName LIKE 'index.bdmv') "
            "AND strPath NOT LIKE 'multipath://%%' "
            "AND strContent NOT IN ('movies', 'tvshows', 'None') " // these have been added above
            "ORDER BY strPath"))

      return false;
    while (!m_pDS->eof())
    {
      if (!m_pDS->fv("noUpdate").get_asBool())
        paths.insert(m_pDS->fv("strPath").get_asString());
      m_pDS->next();
    }
    m_pDS->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetPathsLinkedToTvShow(int idShow, std::vector<std::string> &paths)
{
  std::string sql;
  try
  {
    sql = PrepareSQL("SELECT strPath FROM path JOIN tvshowlinkpath ON tvshowlinkpath.idPath=path.idPath WHERE idShow=%i", idShow);
    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      paths.emplace_back(m_pDS->fv(0).get_asString());
      m_pDS->next();
    }
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "error during query: {}", sql);
  }
  return false;
}

bool CVideoDatabase::GetPathsForTvShow(int idShow, std::set<int>& paths)
{
  std::string strSQL;
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    // add base path
    strSQL = PrepareSQL("SELECT strPath FROM tvshow_view WHERE idShow=%i", idShow);
    if (m_pDS->query(strSQL))
      paths.insert(GetPathId(m_pDS->fv(0).get_asString()));

    // add all other known paths
    strSQL = PrepareSQL("SELECT DISTINCT idPath FROM files JOIN episode ON episode.idFile=files.idFile WHERE episode.idShow=%i",idShow);
    m_pDS->query(strSQL);
    while (!m_pDS->eof())
    {
      paths.insert(m_pDS->fv(0).get_asInt());
      m_pDS->next();
    }
    m_pDS->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "error during query: {}", strSQL);
  }
  return false;
}

int CVideoDatabase::RunQuery(const std::string &sql)
{
  auto start = std::chrono::steady_clock::now();

  int rows = -1;
  if (m_pDS->query(sql))
  {
    rows = m_pDS->num_rows();
    if (rows == 0)
      m_pDS->close();
  }

  auto end = std::chrono::steady_clock::now();
  auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

  CLog::LogFC(LOGDEBUG, LOGDATABASE, "took {} ms for {} items query: {}", duration.count(), rows,
              sql);

  return rows;
}

bool CVideoDatabase::GetSubPaths(const std::string& basepath,
                                 std::vector<std::pair<int, std::string>>& subpaths,
                                 bool excludeDiscPaths /* = true */)
{
  std::string sql;
  try
  {
    if (!m_pDB || !m_pDS)
      return false;

    std::string path(basepath);
    URIUtils::AddSlashAtEnd(path);

    const auto startsWith{[this](const std::string& prefix)
                          {
                            return PrepareSQL("SUBSTR(strPath,1,%i)='%s'",
                                              StringUtils::utf8_strlen(prefix), prefix.c_str());
                          }};

    sql = "SELECT idPath, strPath FROM path WHERE " + startsWith(path);
    if (excludeDiscPaths)
    {
      // mysql/mariadb are made case-insensitive by setting a collation on connection
      // sqlite LIKE is case-insensitive, '=' is not
      sql += " AND idPath NOT IN "
             "   (SELECT idPath FROM files WHERE strFileName LIKE 'VIDEO|_TS.IFO' ESCAPE '|')"
             " AND idPath NOT IN (SELECT idPath FROM files WHERE strFileName LIKE 'index.bdmv')";
    }
    else
    {
      // Generate encoded paths
      // Terminal slashes removed as there is an encoded slash immediately prior
      //  eg. zip://D%3a%5cMovies%5c'
      CURL url("udf://");
      url.SetHostName(path);
      std::string filePath{url.Get()};
      URIUtils::RemoveSlashAtEnd(filePath);
      url = CURL("bluray://");
      url.SetHostName(filePath);
      std::string blurayIsoPath{url.Get()};
      URIUtils::RemoveSlashAtEnd(blurayIsoPath);
      constexpr size_t udfPrefixLength = 6; // length of "udf://"
      filePath = filePath.substr(udfPrefixLength); // Remove udf://

      // Return encoded media paths for content removal
      // clang-format off
      for (const std::string& prefix : {blurayIsoPath, "bluray://" + filePath, "zip://" + filePath,
                                        "rar://" + filePath, "archive://" + filePath})
      {
        sql += " OR " + startsWith(prefix);
      }
      // clang-format on
    }

    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      subpaths.emplace_back(m_pDS->fv(0).get_asInt(), m_pDS->fv(1).get_asString());
      m_pDS->next();
    }
    m_pDS->close();

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "error during query: {}", sql);
  }
  return false;
}

std::string_view CVideoDatabase::IdColumnOf(MEDIA::TYPE type)
{
  switch (type)
  {
    case MEDIA::TYPE::MOVIE:
      return "idMovie";
    case MEDIA::TYPE::TV_SHOW:
      return "idShow";
    case MEDIA::TYPE::EPISODE:
      return "idEpisode";
    case MEDIA::TYPE::MUSIC_VIDEO:
      return "idMVideo";
    default:
      return {};
  }
}

std::string CVideoDatabase::ToStoredPath(const std::string& directory)
{
  std::string path{CUtil::ValidatePath(directory)};
  URIUtils::AddSlashAtEnd(path);

  return path;
}

bool CVideoDatabase::GetPathsForCleaning(const std::string& directory,
                                         const std::string& content,
                                         std::set<int>& paths)
{
  const bool byDirectory = !directory.empty();

  const auto matchesContent = [byDirectory, &content](const std::string& pathContent)
  {
    if (content.empty())
      return true;
    if (byDirectory && content == MEDIA::CONTENT::TVSHOWS)
      return pathContent == MEDIA::CONTENT::TVSHOWS || pathContent == MEDIA::CONTENT::SEASONS ||
             pathContent == MEDIA::CONTENT::EPISODES;
    return pathContent == content;
  };

  std::set<std::string, std::less<>> contentPaths;
  if (byDirectory)
    contentPaths.insert(ToStoredPath(directory));
  else if (!GetPaths(contentPaths))
    return false;

  for (const std::string& path : contentPaths)
  {
    if (!matchesContent(GetContentForPath(path)))
      continue;

    const int pathId = GetPathId(path);
    if (pathId != -1)
      paths.insert(pathId);

    std::vector<std::pair<int, std::string>> sub;
    if (GetSubPaths(path, sub, false))
    {
      for (const auto& [subPathId, subPath] : sub)
        paths.insert(subPathId);
    }
  }

  return true;
}

int CVideoDatabase::AddPath(const std::string& strPath, const std::string &parentPath /*= "" */, const CDateTime& dateAdded /* = CDateTime() */)
{
  std::string strSQL;
  try
  {
    // Special case for zip files
    // If a zip file is added using the native zip support it has a zip:// path
    // If the archive vfs addon is then installed and the containing directory is altered (so the hash is changed)
    //  then when the directory is rescanned the zip file will have an archive:// path and could lead to an orphaned zip:// entry
    // Similarly if the archive vfs addon is used first and then removed and the directory contents change then rescan could lead to zip://
    // So check to see if there is an existing zip:// or archive:// path and use that
    int idPath{GetArchiveOrAliasPathId(strPath)};
    if (idPath >= 0)
      return idPath; // already have the path

    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string strPath1(strPath);
    if (URIUtils::IsStack(strPath))
      URIUtils::GetParentPath(strPath,strPath1);

    URIUtils::AddSlashAtEnd(strPath1);

    int idParentPath = GetPathId(parentPath.empty() ? URIUtils::GetParentPath(strPath1) : parentPath);

    // add the path
    if (idParentPath < 0)
    {
      if (dateAdded.IsValid())
        strSQL=PrepareSQL("insert into path (idPath, strPath, dateAdded) values (NULL, '%s', '%s')", strPath1.c_str(), dateAdded.GetAsDBDateTime().c_str());
      else
        strSQL=PrepareSQL("insert into path (idPath, strPath) values (NULL, '%s')", strPath1.c_str());
    }
    else
    {
      if (dateAdded.IsValid())
        strSQL = PrepareSQL("insert into path (idPath, strPath, dateAdded, idParentPath) values (NULL, '%s', '%s', %i)", strPath1.c_str(), dateAdded.GetAsDBDateTime().c_str(), idParentPath);
      else
        strSQL=PrepareSQL("insert into path (idPath, strPath, idParentPath) values (NULL, '%s', %i)", strPath1.c_str(), idParentPath);
    }
    m_pDS->exec(strSQL);
    idPath = static_cast<int>(m_pDS->lastinsertid());
    return idPath;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "unable to addpath ({})", strSQL);
  }
  return -1;
}

bool CVideoDatabase::GetPathHash(const std::string &path, std::string &hash)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    std::string strSQL=PrepareSQL("select strHash from path where strPath='%s'", path.c_str());
    m_pDS->query(strSQL);
    if (m_pDS->num_rows() == 0)
      return false;
    hash = m_pDS->fv("strHash").get_asString();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", path);
  }

  return false;
}

bool CVideoDatabase::GetSourcePath(const std::string &path, std::string &sourcePath)
{
  SScanSettings dummy;
  return GetSourcePath(path, sourcePath, dummy);
}

bool CVideoDatabase::GetSourcePath(const std::string &path, std::string &sourcePath, SScanSettings& settings)
{
  try
  {
    if (path.empty() || m_pDB == nullptr || m_pDS == nullptr)
      return false;

    std::string strPath2;

    if (URIUtils::IsMultiPath(path))
      strPath2 = CMultiPathDirectory::GetFirstPath(path);
    else
      strPath2 = path;

    std::string strPath1 = URIUtils::GetDirectory(strPath2);
    int idPath = GetPathId(strPath1);

    if (idPath > -1)
    {
      // check if the given path already is a source itself
      std::string strSQL = PrepareSQL("SELECT path.useFolderNames, path.scanRecursive, path.noUpdate, path.exclude FROM path WHERE "
                                        "path.idPath = %i AND "
                                        "path.strContent IS NOT NULL AND path.strContent != '' AND "
                                        "path.strScraper IS NOT NULL AND path.strScraper != ''", idPath);
      if (m_pDS->query(strSQL) && !m_pDS->eof())
      {
        settings.parent_name_root = settings.parent_name = m_pDS->fv(0).get_asBool();
        settings.recurse = m_pDS->fv(1).get_asInt();
        settings.noupdate = m_pDS->fv(2).get_asBool();
        settings.exclude = m_pDS->fv(3).get_asBool();

        m_pDS->close();
        sourcePath = path;
        return true;
      }
    }

    // look for parent paths until there is one which is a source
    std::string strParent;
    bool found = false;
    while (URIUtils::GetParentPath(strPath1, strParent))
    {
      std::string strSQL = PrepareSQL("SELECT path.strContent, path.strScraper, path.scanRecursive, path.useFolderNames, path.noUpdate, path.exclude FROM path WHERE strPath = '%s'", strParent.c_str());
      if (m_pDS->query(strSQL) && !m_pDS->eof())
      {
        std::string strContent = m_pDS->fv(0).get_asString();
        std::string strScraper = m_pDS->fv(1).get_asString();
        if (!strContent.empty() && !strScraper.empty())
        {
          settings.parent_name_root = settings.parent_name = m_pDS->fv(3).get_asBool();
          settings.recurse = m_pDS->fv(2).get_asInt();
          settings.noupdate = m_pDS->fv(4).get_asBool();
          settings.exclude = m_pDS->fv(5).get_asBool();
          found = true;
          break;
        }
      }

      strPath1 = strParent;
    }
    m_pDS->close();

    if (found)
    {
      sourcePath = strParent;
      return true;
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

int CVideoDatabase::AddFile(const std::string& strFileNameAndPath,
                            const std::string& parentPath /* = "" */,
                            const CDateTime& dateAdded /* = CDateTime() */,
                            int playCount /* = 0 */,
                            const CDateTime& lastPlayed /* = CDateTime() */)
{
  return AddOrUpdateFile(strFileNameAndPath, parentPath,
                         FileRecord{
                             .m_playCount = playCount,
                             .m_lastPlayed = lastPlayed,
                             .m_dateAdded = dateAdded,
                         },
                         FileExistsAction::ACTION_NONE);
}

//********************************************************************************************************************************
//! @todo for more future flexibility add the rest of the fields to the struct and provide a mask to specify which fields to update
namespace
{
// Media items within a physical container (disc structure/image or archive) have vfs
// paths; the files table holds the container, the version row holds the vfs path
bool IsVfsMediaPath(const std::string& fileNameAndPath)
{
  // a removable disc's id is not a physical path; it keeps a files row per playlist
  if (URIUtils::IsBlurayPath(fileNameAndPath))
    return !CURL(CURL(fileNameAndPath).GetHostName()).IsProtocol("removable");
  return URIUtils::IsInArchive(fileNameAndPath);
}

std::string GetPhysicalPath(const std::string& fileNameAndPath)
{
  if (!IsVfsMediaPath(fileNameAndPath))
    return fileNameAndPath;
  if (URIUtils::IsBlurayPath(fileNameAndPath))
    return URIUtils::GetDiscFile(fileNameAndPath);
  return CURL(fileNameAndPath).GetHostName();
}

std::string GetVersionFilePath(const std::string& fileNameAndPath)
{
  return IsVfsMediaPath(fileNameAndPath) ? fileNameAndPath : "";
}

//! Removes a file a library removal leaves unused, as DeleteFile() does, unless it has state of its
//! own that the Files view shows: a play count, a resume point or bookmarks, settings. It stays, as
//! a file that never was in the library does.
bool DeleteUnusedFile(CVideoDatabase& db, int idFile)
{
  if (db.GetSingleValueInt(
          db.PrepareSQL("SELECT (SELECT COUNT(1) FROM files WHERE idFile=%i AND "
                        "(playCount IS NOT NULL OR lastPlayed IS NOT NULL)) + "
                        "(SELECT COUNT(1) FROM bookmark WHERE idFile=%i AND idVersion IS NULL) + "
                        "(SELECT COUNT(1) FROM settings WHERE idFile=%i AND idVersion IS NULL)",
                        idFile, idFile, idFile)) > 0)
    return true;
  return db.DeleteFile(idFile);
}
} // namespace

int CVideoDatabase::AddOrUpdateFile(const std::string& fileAndPath,
                                    const std::string& parentPath,
                                    const FileRecord& fileInfo,
                                    FileExistsAction existsAction,
                                    bool libraryItem /* = false */)
{
  if (nullptr == m_pDB || nullptr == m_pDS)
    return -1;

  std::string sql;
  try
  {
    const std::string physicalPath{libraryItem ? GetPhysicalPath(fileAndPath)
                                               : GetStoragePath(fileAndPath)};
    const CDateTime finalDateAdded{DateAddedOf(physicalPath, fileInfo.m_dateAdded)};

    std::string strFileName;
    std::string strPath;
    SplitPath(physicalPath, strPath, strFileName);

    // A container derived from a vfs path sits in a folder of its own - the disc's BDMV
    // directory, the archive's folder - which is not the one the caller's parent path
    // describes. Add that folder's own parent, which the scan may not have reached yet, so
    // the container takes its place in the path tree rather than hanging off nothing.
    const bool derived{physicalPath != fileAndPath};
    const std::string pathParent{derived ? URIUtils::GetParentPath(strPath) : parentPath};
    if (derived && !pathParent.empty())
      AddPath(pathParent);

    const int idPath{AddPath(strPath, pathParent, finalDateAdded)};
    if (idPath < 0)
      return -1;

    const std::string playCount{fileInfo.m_playCount > 0 ? std::to_string(fileInfo.m_playCount)
                                                         : "NULL"};
    const std::string lastPlayed{fileInfo.m_lastPlayed.IsValid()
                                     ? "'" + fileInfo.m_lastPlayed.GetAsDBDateTime() + "'"
                                     : "NULL"};

    sql = PrepareSQL("SELECT idFile FROM files WHERE strFileName = '%s' AND idPath=%i",
                     strFileName.c_str(), idPath);

    m_pDS->query(sql);
    if (m_pDS->num_rows() > 0)
    {
      const int idFile{m_pDS->fv("idFile").get_asInt()};
      m_pDS->close();

      if (existsAction == FileExistsAction::ACTION_UPDATE)
      {
        sql = PrepareSQL("UPDATE files "
                         "SET playCount = " +
                             playCount +
                             ", "
                             "lastPlayed = " +
                             lastPlayed +
                             ", "
                             "dateAdded = '%s' "
                             "WHERE idFile = %i",
                         finalDateAdded.GetAsDBDateTime().c_str(), idFile);

        m_pDS->exec(sql);
      }

      return idFile;
    }

    m_pDS->close();

    sql = PrepareSQL(
        "INSERT INTO files (idFile, idPath, strFileName, playCount, lastPlayed, dateAdded) "
        "VALUES(NULL, %i, '%s', " +
            playCount + ", " + lastPlayed + ", '%s')",
        idPath, strFileName.c_str(), finalDateAdded.GetAsDBDateTime().c_str());

    m_pDS->exec(sql);

    return static_cast<int>(m_pDS->lastinsertid());
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "unable to add or update file ({})", sql);
  }
  return -1;
}

int CVideoDatabase::AddFile(const CFileItem& item)
{
  if (CUtil::UseDynPathForAddOrUpdate(item))
    return GetPlayedFileId(item.GetDynPath(), -1,
                           item.HasVideoInfoTag() ? item.GetVideoInfoTag()->m_iFileId : -1, true);
  if (IsVideoDb(item) && item.HasVideoInfoTag())
  {
    const auto videoInfoTag = item.GetVideoInfoTag();
    if (videoInfoTag->m_iFileId != -1)
      return videoInfoTag->m_iFileId;
    return AddFile(*videoInfoTag);
  }
  return AddFile(item.GetPath());
}

int CVideoDatabase::AddFile(const CVideoInfoTag& details, const std::string& parentPath /* = "" */)
{
  return AddOrUpdateFile(details.GetPath(), parentPath,
                         FileRecord{
                             .m_playCount = details.GetPlayCount(),
                             .m_lastPlayed = details.m_lastPlayed,
                             .m_dateAdded = details.m_dateAdded,
                         },
                         FileExistsAction::ACTION_NONE, true);
}

void CVideoDatabase::UpdateFileDateAdded(CVideoInfoTag& details)
{
  if (details.GetPath().empty() || GetAndFillFileId(details) <= 0)
    return;

  CDateTime finalDateAdded;
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    finalDateAdded = GetDateAdded(GetPhysicalPath(details.GetPath()), details.m_dateAdded);

    m_pDS->exec(PrepareSQL("UPDATE files SET dateAdded='%s' WHERE idFile=%d",
                           finalDateAdded.GetAsDBDateTime().c_str(), details.m_iFileId));
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", CURL::GetRedacted(details.GetPath()),
               finalDateAdded.GetAsDBDateTime());
  }
}

bool CVideoDatabase::SetPathHash(const std::string &path, const std::string &hash)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    int idPath = AddPath(path);
    if (idPath < 0) return false;

    std::string strSQL=PrepareSQL("update path set strHash='%s' where idPath=%ld", hash.c_str(), idPath);
    m_pDS->exec(strSQL);

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", path, hash);
  }

  return false;
}

void CVideoDatabase::ClearPathHash(const std::string& strPath)
{
  try
  {
    if (nullptr == m_pDB || nullptr == m_pDS)
      return;

    std::string path{strPath};
    URIUtils::AddSlashAtEnd(path);

    m_pDS->exec(PrepareSQL("update path set strHash='' where strPath='%s'", path.c_str()));
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strPath);
  }
}

bool CVideoDatabase::LinkMovieToTvshows(int idMovie, std::vector<int> shows, bool remove)
{
  return std::ranges::all_of(shows, [this, idMovie, remove](int idShow)
                             { return this->LinkMovieToTvshow(idMovie, idShow, remove); });
}

bool CVideoDatabase::LinkMovieToTvshow(int idMovie, int idShow, bool bRemove)
{
   try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    if (bRemove) // delete link
    {
      std::string strSQL=PrepareSQL("delete from movielinktvshow where idMovie=%i and idShow=%i", idMovie, idShow);
      m_pDS->exec(strSQL);
      return true;
    }

    std::string strSQL=PrepareSQL("insert into movielinktvshow (idShow,idMovie) values (%i,%i)", idShow,idMovie);
    m_pDS->exec(strSQL);

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", idMovie, idShow);
  }

  return false;
}

bool CVideoDatabase::IsLinkedToTvshow(int idMovie)
{
   try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    std::string strSQL=PrepareSQL("select * from movielinktvshow where idMovie=%i", idMovie);
    m_pDS->query(strSQL);
    if (m_pDS->eof())
    {
      m_pDS->close();
      return false;
    }

    m_pDS->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idMovie);
  }

  return false;
}

bool CVideoDatabase::GetLinksToTvShow(int idMovie, std::vector<int>& ids)
{
   try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    std::string strSQL=PrepareSQL("select * from movielinktvshow where idMovie=%i", idMovie);
    m_pDS2->query(strSQL);
    while (!m_pDS2->eof())
    {
      ids.emplace_back(m_pDS2->fv(1).get_asInt());
      m_pDS2->next();
    }

    m_pDS2->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idMovie);
  }

  return false;
}


//********************************************************************************************************************************
int CVideoDatabase::GetFileId(const std::string& strFilenameAndPath)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;
    std::string strPath;
    std::string strFileName;
    SplitPath(GetStoragePath(strFilenameAndPath), strPath, strFileName);

    int idPath = GetPathId(strPath);
    if (idPath >= 0)
    {
      std::string strSQL;
      strSQL=PrepareSQL("select idFile from files where strFileName='%s' and idPath=%i", strFileName.c_str(),idPath);
      m_pDS->query(strSQL);
      if (m_pDS->num_rows() > 0)
      {
        int idFile = m_pDS->fv("files.idFile").get_asInt();
        m_pDS->close();
        return idFile;
      }
      m_pDS->close();

      // A stack of discs may be stored as bluray:// playlists but the scanner
      // may pass a stack:// with the base paths
      return GetDiscStackFileId(strFilenameAndPath);
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return -1;
}

int CVideoDatabase::GetDiscStackFileId(const std::string& stackPath)
{
  if (!URIUtils::IsStack(stackPath) || !CStackDirectory::HasDiscPart(stackPath))
    return -1;

  try
  {
    if (!m_pDB || !m_pDS)
      return -1;

    std::string strPath;
    std::string strFileName;
    SplitPath(stackPath, strPath, strFileName);
    const int idPath{GetPathId(strPath)};
    if (idPath < 0)
      return -1;

    // All forms of a folder stack reduce to the same base path
    m_pDS->query(PrepareSQL("SELECT idFile, strFileName FROM files "
                            "WHERE idPath=%i AND strFileName LIKE 'stack://%%'",
                            idPath));
    int idFile{-1};
    int matches{0};
    while (!m_pDS->eof())
    {
      if (CStackDirectory::IsSameDiscStack(stackPath, m_pDS->fv(1).get_asString()))
      {
        idFile = m_pDS->fv(0).get_asInt();
        ++matches;
      }
      m_pDS->next();
    }
    m_pDS->close();

    // If there is more than one match then we cannot be sure which one a stack:// with base paths
    // is referring to.
    if (matches > 1)
    {
      CLog::LogF(LOGWARNING, "'{}' matches {} stacks of the same discs - none can be chosen",
                 CURL::GetRedacted(stackPath), matches);
      return -1;
    }
    return idFile;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", CURL::GetRedacted(stackPath));
  }
  return -1;
}

int CVideoDatabase::GetFileId(const CFileItem &item)
{
  int fileId = -1;

  if (URIUtils::IsBlurayPath(item.GetDynPath()) && CUtil::UseDynPathForAddOrUpdate(item))
    return GetPlayedFileId(item.GetDynPath(), -1,
                           item.HasVideoInfoTag() ? item.GetVideoInfoTag()->m_iFileId : -1, false);

  if (item.HasVideoInfoTag())
    fileId = GetFileId(*item.GetVideoInfoTag());

  if (fileId == -1)
    fileId = GetFileId(item.GetPath());

  return fileId;
}

int CVideoDatabase::GetFileId(const CVideoInfoTag& details)
{
  if (details.m_iFileId > 0)
    return details.m_iFileId;

  const auto& filePath = details.GetPath();
  if (filePath.empty())
    return -1;

  return GetFileId(filePath);
}

int CVideoDatabase::GetAndFillFileId(CVideoInfoTag& details)
{
  details.m_iFileId = GetFileId(details);
  return details.m_iFileId;
}

std::string CVideoDatabase::GetRemovableBlurayPath(std::string originalPath)
{
  try
  {
    if (nullptr == m_pDB)
      return {};
    if (nullptr == m_pDS)
      return {};

    std::string path;
    std::string filename;
    SplitPath(originalPath, path, filename);
    path = URIUtils::AddFileToFolder(path, "PLAYLIST", "");

    if (const int idPath{GetPathId(path)}; idPath >= 0)
    {
      m_pDS->query(PrepareSQL("select strFilename from files where idPath=%i", idPath));
      if (m_pDS->num_rows() > 0)
      {
        const std::string newPath{
            URIUtils::AddFileToFolder(path, m_pDS->fv("strFilename").get_asString())};
        m_pDS->close();
        return newPath;
      }
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", originalPath);
  }
  return {};
}

bool CVideoDatabase::GetDiscResumeBookMark(const std::string& discId, CBookmark& bookmark)
{
  const std::string playlist{GetRemovableBlurayPath(discId)};
  return GetResumeBookMark(playlist.empty() ? discId : playlist, bookmark);
}

//********************************************************************************************************************************
int CVideoDatabase::GetMovieId(const std::string& strFilenameAndPath)
{
  try
  {
    if (!m_pDB || !m_pDS)
      return -1;

    // A vfs media path identifies the exact version within a shared physical file, and is the
    // only way to identify it: the file holds every media item in the container, so resolving
    // one by file id below would answer with whichever of them comes first. A path with no
    // version row of its own is therefore not in the library - a playlist being scanned for
    // the first time must not be taken for one already added from the same disc.
    if (IsVfsMediaPath(strFilenameAndPath))
    {
      const int idVersionByPath{GetVideoVersionIdByPath(strFilenameAndPath)};
      if (idVersionByPath < 0)
        return -1;

      return GetDbId(PrepareSQL(
          "SELECT idMedia FROM videoversion WHERE idVersion=%i AND media_type='%s' AND itemType=%i",
          idVersionByPath, NameOf(MEDIA::TYPE::MOVIE).c_str(), VideoAssetType::VERSION));
    }

    // needed for query parameters
    int idMovie{-1};
    int idFile{GetFileId(strFilenameAndPath)};
    int idPath{-1};
    bool isDisc{false};
    std::string strPath;

    // A disc's own file is left without a movie when its movie moves onto the disc's playlists, so
    // the disc is then looked up by its playlists as it is when it has no file
    if (idFile >= 0 &&
        (URIUtils::IsBDFile(strFilenameAndPath) || URIUtils::IsDiscImage(strFilenameAndPath)) &&
        GetSingleValueInt(PrepareSQL("SELECT COUNT(1) FROM videoversion "
                                     "WHERE idFile = %i AND media_type = '%s' AND itemType = %i",
                                     idFile, NameOf(MEDIA::TYPE::MOVIE).c_str(),
                                     VideoAssetType::VERSION)) == 0)
      idFile = -1;

    if (idFile < 0)
    {
      if (URIUtils::IsBDFile(strFilenameAndPath) || URIUtils::IsDiscImage(strFilenameAndPath))
      {
        strPath = URIUtils::GetBlurayPlaylistPath(strFilenameAndPath);
        isDisc = true;
      }
      else
      {
        std::string strFile;
        SplitPath(strFilenameAndPath, strPath, strFile);
      }
      idPath = GetPathId(strPath);
      if (idPath < 0)
        return -1;
    }

    if (idFile == -1 && strPath != strFilenameAndPath && !isDisc)
      return -1;

    std::string strSQL;
    if (idFile == -1)
      strSQL = PrepareSQL("SELECT idMovie FROM movie "
                          "JOIN files ON files.idFile=movie.idFile "
                          "WHERE files.idPath=%i",
                          idPath);
    else
      strSQL = PrepareSQL("SELECT idMedia FROM videoversion "
                          "JOIN movie ON movie.idMovie = videoversion.idMedia "
                          "WHERE videoversion.idFile = %i AND media_type = '%s' AND itemType = %i",
                          idFile, NameOf(MEDIA::TYPE::MOVIE).c_str(), VideoAssetType::VERSION);

    CLog::LogFC(LOGDEBUG, LOGDATABASE, "({}), query = {}", CURL::GetRedacted(strFilenameAndPath),
                strSQL);
    m_pDS->query(strSQL);
    if (m_pDS->num_rows() > 0)
      idMovie = m_pDS->fv(0).get_asInt();
    m_pDS->close();

    return idMovie;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return -1;
}

int CVideoDatabase::GetMovieIdInFolder(const std::string& folder, const std::string& excludedFolder)
{
  if (!m_pDB || !m_pDS)
    return -1;

  std::vector<std::pair<int, std::string>> paths;
  std::vector<std::pair<int, std::string>> excludedPaths;
  if (!GetSubPaths(folder, paths, false) || !GetSubPaths(excludedFolder, excludedPaths, false))
    return -1;

  std::vector<std::string> pathIds;
  for (const auto& [idPath, path] : paths)
  {
    if (std::ranges::none_of(excludedPaths,
                             [id = idPath](const auto& excluded) { return excluded.first == id; }))
      pathIds.emplace_back(std::to_string(idPath));
  }
  if (pathIds.empty())
    return -1;

  std::string sql;
  try
  {
    sql = PrepareSQL("SELECT DISTINCT videoversion.idMedia FROM videoversion "
                     "JOIN files ON files.idFile = videoversion.idFile "
                     "WHERE videoversion.media_type = '%s' AND videoversion.itemType = %i "
                     "AND files.idPath IN (",
                     NameOf(MEDIA::TYPE::MOVIE).c_str(), VideoAssetType::VERSION) +
          StringUtils::Join(pathIds, ",") + ")";
    m_pDS->query(sql);

    int idMovie{-1};
    if (m_pDS->num_rows() == 1)
      idMovie = m_pDS->fv(0).get_asInt();
    else
      CLog::LogF(LOGDEBUG, "{} movies found in {}", m_pDS->num_rows(), CURL::GetRedacted(folder));
    m_pDS->close();
    return idMovie;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "error during query: {}", sql);
  }
  return -1;
}

int CVideoDatabase::GetTvShowId(const std::string& strPath)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;
    int idTvShow = -1;

    // have to join movieinfo table for correct results
    int idPath = GetPathId(strPath);
    if (idPath < 0)
      return -1;

    std::string strSQL;
    std::string strPath1=strPath;
    std::string strParent;
    int iFound=0;

    strSQL=PrepareSQL("select idShow from tvshowlinkpath where tvshowlinkpath.idPath=%i",idPath);
    m_pDS->query(strSQL);
    if (!m_pDS->eof())
      iFound = 1;

    while (iFound == 0 && URIUtils::GetParentPath(strPath1, strParent))
    {
      strSQL=PrepareSQL("SELECT idShow FROM path INNER JOIN tvshowlinkpath ON tvshowlinkpath.idPath=path.idPath WHERE strPath='%s'",strParent.c_str());
      m_pDS->query(strSQL);
      if (!m_pDS->eof())
      {
        int idShow = m_pDS->fv("idShow").get_asInt();
        if (idShow != -1)
          iFound = 2;
      }
      strPath1 = strParent;
    }

    if (m_pDS->num_rows() > 0)
      idTvShow = m_pDS->fv("idShow").get_asInt();
    m_pDS->close();

    return idTvShow;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strPath);
  }
  return -1;
}

int CVideoDatabase::GetEpisodeId(const std::string& strFilenameAndPath, int episode, int season)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;

    // need this due to the nested GetEpisodeInfo query
    std::unique_ptr<Dataset> pDS;
    pDS.reset(m_pDB->CreateDataset());
    if (nullptr == pDS)
      return -1;

    const int idFile{GetFileId(strFilenameAndPath)};
    int idReturnEpisode{-1};
    if (idFile > 0)
    {
      // a vfs path names its own episodes; the container's file holds every one in it
      std::string strSQL{
          IsVfsMediaPath(strFilenameAndPath)
              ? PrepareSQL("SELECT episode.idEpisode FROM episode JOIN videoversion vv ON "
                           "vv.idMedia=episode.idEpisode AND vv.media_type='%s' "
                           "WHERE episode.idFile=%i AND vv.filePath='%s'",
                           NameOf(MEDIA::TYPE::EPISODE).c_str(), idFile, strFilenameAndPath.c_str())
              : PrepareSQL("SELECT idEpisode FROM episode WHERE idFile=%i", idFile)};

      if (episode != -1)
        strSQL += PrepareSQL(" AND c%02d=%i", VIDEODB_ID_EPISODE_EPISODE, episode);
      if (season != -1)
        strSQL += PrepareSQL(" AND c%02d=%i", VIDEODB_ID_EPISODE_SEASON, season);

      strSQL += " LIMIT 1";

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "({}), query = {}", CURL::GetRedacted(strFilenameAndPath),
                  strSQL);

      const int result = GetSingleValueInt(strSQL, *pDS);
      if (result > 0)
        idReturnEpisode = result;
    }

    if (idReturnEpisode == -1 && episode != -1 && season != -1 &&
        (URIUtils::IsDiscImage(strFilenameAndPath) || URIUtils::IsBDFile(strFilenameAndPath)))
    {
      // Consider the possibility the path could be bluray://
      // In which case strFilenameAndPath is the basepath (in case of files) or
      // <basepath>/file.iso (in case of ISO)
      std::string path;
      if (!URIUtils::IsDiscImage(strFilenameAndPath))
        path = URIUtils::GetDiscBase(strFilenameAndPath);
      else
        path = strFilenameAndPath;

      const std::string strSQL{PrepareSQL("select strFileName, strPath from episode_view "
                                          "where c%02d='%s' and c%02d=%i and c%02d=%i",
                                          VIDEODB_ID_EPISODE_BASEPATH, path.c_str(),
                                          VIDEODB_ID_EPISODE_SEASON, season,
                                          VIDEODB_ID_EPISODE_EPISODE, episode)};

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "({}), query = {}", CURL::GetRedacted(path), strSQL);
      pDS->query(strSQL);
      if (pDS->num_rows() == 1)
      {
        std::string newFilenameAndPath;
        ConstructPath(newFilenameAndPath, pDS->fv("strPath").get_asString(),
                      pDS->fv("strFileName").get_asString());
        pDS->close();

        if (newFilenameAndPath != strFilenameAndPath)
          idReturnEpisode = GetEpisodeId(newFilenameAndPath, episode, season);
      }
    }

    return idReturnEpisode;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return -1;
}

int CVideoDatabase::GetMusicVideoId(const std::string& strFilenameAndPath)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    int idFile = GetFileId(strFilenameAndPath);
    if (idFile < 0)
      return -1;

    std::string strSQL=PrepareSQL("select idMVideo from musicvideo where idFile=%i", idFile);
    // a vfs path names its own music video; the container's file holds every one in it
    if (IsVfsMediaPath(strFilenameAndPath))
      strSQL = PrepareSQL("SELECT idMedia AS idMVideo FROM videoversion WHERE idFile=%i AND "
                          "media_type='%s' AND filePath='%s'",
                          idFile, NameOf(MEDIA::TYPE::MUSIC_VIDEO).c_str(),
                          strFilenameAndPath.c_str());

    CLog::LogFC(LOGDEBUG, LOGDATABASE, "({}), query = {}", CURL::GetRedacted(strFilenameAndPath),
                strSQL);
    m_pDS->query(strSQL);
    int idMVideo=-1;
    if (m_pDS->num_rows() > 0)
      idMVideo = m_pDS->fv("idMVideo").get_asInt();
    m_pDS->close();

    return idMVideo;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return -1;
}

//********************************************************************************************************************************
int CVideoDatabase::AddNewMovie(CVideoInfoTag& details)
{
  assert(m_pDB->in_transaction());

  const auto filePath = details.GetPath();

  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    if (details.m_iFileId <= 0)
    {
      details.m_iFileId = AddFile(details);
      if (details.m_iFileId <= 0)
        return -1;
    }

    m_pDS->exec(
        PrepareSQL("INSERT INTO movie (idMovie, idFile) VALUES (NULL, %i)", details.m_iFileId));
    details.m_iDbId = static_cast<int>(m_pDS->lastinsertid());

    // Need to look up asset title in current table as, if importing, it may have a different id (primary key)
    const std::string assetTitle{details.GetAssetInfo().GetTitle()};
    const int assetId{AddOrValidateVideoVersionType(assetTitle, VideoAssetType::VERSION)};

    AddVideoVersion(details.m_iFileId, details.m_iDbId, MEDIA::TYPE::MOVIE,
                    VideoAssetType::VERSION, assetId > 0 ? assetId : VIDEO_VERSION_ID_DEFAULT,
                    true, GetVersionFilePath(details.GetPath()));

    return details.m_iDbId;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
  return -1;
}

bool CVideoDatabase::AddPathToTvShow(int idShow,
                                     const std::string& path,
                                     const CDateTime& dateAdded)
{
  // Check if this path is already added
  int idPath = GetPathId(path);
  if (idPath < 0)
    idPath = AddPath(path, URIUtils::GetParentPath(path), DateAddedOf(path, dateAdded));

  return ExecuteQuery(PrepareSQL("REPLACE INTO tvshowlinkpath(idShow, idPath) VALUES (%i,%i)", idShow, idPath));
}

int CVideoDatabase::AddTvShow()
{
  if (ExecuteQuery("INSERT INTO tvshow(idShow) VALUES(NULL)"))
    return static_cast<int>(m_pDS->lastinsertid());
  return -1;
}

//********************************************************************************************************************************
int CVideoDatabase::AddNewEpisode(int idShow, CVideoInfoTag& details)
{
  const auto filePath = details.GetPath();

  try
  {
    if (nullptr == m_pDB || nullptr == m_pDS)
      return -1;

    if (details.m_iFileId <= 0)
    {
      details.m_iFileId = AddFile(details);
      if (details.m_iFileId <= 0)
        return -1;
    }

    std::string strSQL =
        PrepareSQL("INSERT INTO episode (idEpisode, idFile, idShow) VALUES (NULL, %i, %i)",
                   details.m_iFileId, idShow);
    m_pDS->exec(strSQL);
    details.m_iDbId = static_cast<int>(m_pDS->lastinsertid());

    AddVideoVersion(details.m_iFileId, details.m_iDbId, MEDIA::TYPE::EPISODE,
                    VideoAssetType::VERSION, VIDEO_VERSION_ID_DEFAULT, true,
                    GetVersionFilePath(details.GetPath()));

    return details.m_iDbId;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
  return -1;
}

int CVideoDatabase::AddNewMusicVideo(CVideoInfoTag& details)
{
  const auto filePath = details.GetPath();

  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    if (details.m_iFileId <= 0)
    {
      details.m_iFileId = AddFile(details);
      if (details.m_iFileId <= 0)
        return -1;
    }

    std::string strSQL = PrepareSQL("INSERT INTO musicvideo (idMVideo, idFile) VALUES (NULL, %i)",
                                    details.m_iFileId);
    m_pDS->exec(strSQL);
    details.m_iDbId = static_cast<int>(m_pDS->lastinsertid());

    AddVideoVersion(details.m_iFileId, details.m_iDbId, MEDIA::TYPE::MUSIC_VIDEO,
                    VideoAssetType::VERSION, VIDEO_VERSION_ID_DEFAULT, true,
                    GetVersionFilePath(details.GetPath()));

    return details.m_iDbId;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
  return -1;
}

//********************************************************************************************************************************
int CVideoDatabase::AddToTable(const std::string& table, const std::string& firstField, const std::string& secondField, const std::string& value)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string strSQL =
        PrepareSQL("SELECT %s FROM %s WHERE %s = '%s' COLLATE NOCASE", firstField.c_str(),
                   table.c_str(), secondField.c_str(), value.substr(0, 255).c_str());
    m_pDS->query(strSQL);
    if (m_pDS->num_rows() == 0)
    {
      m_pDS->close();
      // doesn't exists, add it
      strSQL = PrepareSQL("insert into %s (%s, %s) values(NULL, '%s')", table.c_str(), firstField.c_str(), secondField.c_str(), value.substr(0, 255).c_str());
      m_pDS->exec(strSQL);
      return static_cast<int>(m_pDS->lastinsertid());
    }
    else
    {
      int id = m_pDS->fv(firstField.c_str()).get_asInt();
      m_pDS->close();
      return id;
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", value);
  }

  return -1;
}

int CVideoDatabase::UpdateRatings(int mediaId, MEDIA::TYPE mediaType, const RatingMap& values,
                                  const std::string& defaultRating)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string sql = PrepareSQL("DELETE FROM rating WHERE media_id=%i AND media_type='%s'",
                                 mediaId, NameOf(mediaType).c_str());
    m_pDS->exec(sql);

    return AddRatings(mediaId, mediaType, values, defaultRating);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "unable to update ratings of  ({})", mediaType);
  }
  return -1;
}

int CVideoDatabase::AddRatings(int mediaId,
                               MEDIA::TYPE mediaType,
                               const RatingMap& values,
                               std::string_view defaultRating)
{
  int ratingid = -1;
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    for (const auto& [ratingType, ratingAndVotes] : values)
    {
      int id;
      std::string strSQL = PrepareSQL("SELECT rating_id FROM rating WHERE media_id=%i AND "
                                      "media_type='%s' AND rating_type = '%s'",
                                      mediaId, NameOf(mediaType).c_str(), ratingType.c_str());
      m_pDS->query(strSQL);
      if (m_pDS->num_rows() == 0)
      {
        m_pDS->close();
        // doesn't exists, add it
        strSQL = PrepareSQL("INSERT INTO rating (media_id, media_type, rating_type, rating, votes) "
                            "VALUES (%i, '%s', '%s', %f, %i)",
                            mediaId, NameOf(mediaType).c_str(), ratingType.c_str(),
                            static_cast<double>(ratingAndVotes.rating), ratingAndVotes.votes);
        m_pDS->exec(strSQL);
        id = static_cast<int>(m_pDS->lastinsertid());
      }
      else
      {
        id = m_pDS->fv(0).get_asInt();
        m_pDS->close();
        strSQL = PrepareSQL("UPDATE rating SET rating = %f, votes = %i WHERE rating_id = %i",
                            static_cast<double>(ratingAndVotes.rating), ratingAndVotes.votes, id);
        m_pDS->exec(strSQL);
      }
      if (ratingType == defaultRating)
        ratingid = id;
    }
    return ratingid;

  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", mediaId, mediaType);
  }

  return ratingid;
}

int CVideoDatabase::UpdateUniqueIDs(int mediaId, MEDIA::TYPE mediaType,
                                    const CVideoInfoTag& details)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string sql = PrepareSQL("DELETE FROM uniqueid WHERE media_id=%i AND media_type='%s'",
                                 mediaId, NameOf(mediaType).c_str());
    m_pDS->exec(sql);

    return AddUniqueIDs(mediaId, mediaType, details);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "unable to update unique ids of ({})", mediaType);
  }
  return -1;
}

int CVideoDatabase::AddUniqueIDs(int mediaId, MEDIA::TYPE mediaType, const CVideoInfoTag& details)
{
  int uniqueid = -1;
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    for (const auto& [type, value] : details.GetUniqueIDs())
    {
      int id;
      std::string strSQL = PrepareSQL(
          "SELECT uniqueid_id FROM uniqueid WHERE media_id=%i AND media_type='%s' AND type = '%s'",
          mediaId, NameOf(mediaType).c_str(), type.c_str());
      m_pDS->query(strSQL);
      if (m_pDS->num_rows() == 0)
      {
        m_pDS->close();
        // doesn't exists, add it
        strSQL = PrepareSQL("INSERT INTO uniqueid (media_id, media_type, value, type) VALUES (%i, "
                            "'%s', '%s', '%s')",
                            mediaId, NameOf(mediaType).c_str(), value.c_str(), type.c_str());
        m_pDS->exec(strSQL);
        id = static_cast<int>(m_pDS->lastinsertid());
      }
      else
      {
        id = m_pDS->fv(0).get_asInt();
        m_pDS->close();
        strSQL = PrepareSQL("UPDATE uniqueid SET value = '%s', type = '%s' WHERE uniqueid_id = %i",
                            value.c_str(), type.c_str(), id);
        m_pDS->exec(strSQL);
      }
      if (type == details.GetDefaultUniqueID())
        uniqueid = id;
    }
    return uniqueid;

  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", mediaId, mediaType);
  }

  return uniqueid;
}

int CVideoDatabase::AddSetForMovie(const std::string& name, int idMovie)
{
  const int idSet{AddSet(name)};
  if (idSet < 0)
    return -1;

  if (KODI::ART::Artwork setArt;
      GetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, setArt) && setArt.empty())
  {
    KODI::ART::Artwork movieArt;
    GetArtForItem(idMovie, MEDIA::TYPE::MOVIE, movieArt);
    SetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, movieArt);
  }
  return idSet;
}

int CVideoDatabase::AddSet(const std::string& strSet,
                           const std::string& strOverview /* = "" */,
                           const std::string& strOriginalSet /* = "" */,
                           const std::string& strSortSet /* = "" */,
                           const bool updateOverview /* = true */)
{
  if (strSet.empty())
    return -1;

  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return -1;

    std::string strSQL =
        PrepareSQL("SELECT idSet FROM `sets` WHERE strOriginalSet='%s'",
                   strOriginalSet.empty() ? strSet.c_str() : strOriginalSet.c_str());
    m_pDS->query(strSQL);
    if (m_pDS->num_rows() == 0)
    {
      m_pDS->close();
      strSQL = PrepareSQL(
          "INSERT INTO `sets` (idSet, strSet, strOverview, strOriginalSet, strSortSet) "
          "VALUES(NULL, '%s', '%s', '%s', '%s')",
          strSet.c_str(), strOverview.c_str(),
          strOriginalSet.empty() ? strSet.c_str() : strOriginalSet.c_str(), strSortSet.c_str());
      m_pDS->exec(strSQL);
      return static_cast<int>(m_pDS->lastinsertid());
    }
    else
    {
      const int id = m_pDS->fv("idSet").get_asInt();
      m_pDS->close();

      // update set data
      strSQL = PrepareSQL("UPDATE `sets` SET strSet = '%s'", strSet.c_str());
      if (updateOverview)
        strSQL += PrepareSQL(", strOverview = '%s'", strOverview.c_str());
      if (!strSortSet.empty())
        strSQL += PrepareSQL(", strSortSet = '%s'", strSortSet.c_str());
      strSQL += PrepareSQL(" WHERE idSet = %i", id);

      m_pDS->exec(strSQL);

      return id;
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSet);
  }

  return -1;
}

int CVideoDatabase::AddTag(const std::string& name)
{
  if (name.empty())
    return -1;

  return AddToTable("tag", "tag_id", "name", name);
}

bool CVideoDatabase::HasTag(const std::string& name, MEDIA::TYPE type) const
{
  return !GetSingleValue("tag", "tag.tag_id",
                         PrepareSQL("tag.name = '%s' AND tag.tag_id IN (SELECT tag_link.tag_id "
                                    "FROM tag_link WHERE tag_link.media_type = '%s')",
                                    name.c_str(), MEDIA::NameOf(type).c_str()))
              .empty();
}

int CVideoDatabase::AddActor(const std::string& name, const std::string& thumbURLs, const std::string &thumb)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;
    int idActor = -1;

    // ATTENTION: the trimming of actor names should really not be done here but after the scraping / NFO-parsing
    std::string trimmedName = name;
    StringUtils::Trim(trimmedName);

    std::string strSQL = PrepareSQL("SELECT actor_id FROM actor WHERE name = '%s' COLLATE NOCASE",
                                    trimmedName.substr(0, 255).c_str());
    m_pDS->query(strSQL);
    if (m_pDS->num_rows() == 0)
    {
      m_pDS->close();
      // doesn't exists, add it
      strSQL=PrepareSQL("insert into actor (actor_id, name, art_urls) values(NULL, '%s', '%s')", trimmedName.substr(0,255).c_str(), thumbURLs.c_str());
      m_pDS->exec(strSQL);
      idActor = static_cast<int>(m_pDS->lastinsertid());
    }
    else
    {
      idActor = m_pDS->fv(0).get_asInt();
      m_pDS->close();
      // update the thumb url's
      if (!thumbURLs.empty())
      {
        strSQL=PrepareSQL("update actor set art_urls = '%s' where actor_id = %i", thumbURLs.c_str(), idActor);
        m_pDS->exec(strSQL);
      }
    }
    // add artwork
    if (!thumb.empty())
      SetArtForItem(idActor, NameOf(MEDIA::TYPE::ACTOR), ART::TYPE::THUMB, thumb);
    return idActor;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", name);
  }
  return -1;
}



void CVideoDatabase::AddLinkToActor(
    int mediaId, MEDIA::TYPE mediaType, int actorId, const std::string& role, int order)
{
  std::string sql = PrepareSQL("SELECT 1 FROM actor_link WHERE actor_id=%i AND "
                               "media_id=%i AND media_type='%s' AND role='%s'",
                               actorId, mediaId, NameOf(mediaType).c_str(), role.c_str());

  if (GetSingleValue(sql).empty())
  { // doesn't exists, add it
    sql = PrepareSQL("INSERT INTO actor_link (actor_id, media_id, media_type, role, cast_order) "
                     "VALUES(%i,%i,'%s','%s',%i)", actorId, mediaId, NameOf(mediaType).c_str(),
                     role.c_str(), order);
    ExecuteQuery(sql);
  }
}

void CVideoDatabase::AddToLinkTable(int mediaId, MEDIA::TYPE mediaType, const std::string& table,
                                    int valueId, const char *foreignKey)
{
  const char *key = foreignKey ? foreignKey : table.c_str();
  std::string sql = PrepareSQL(
      "SELECT 1 FROM %s_link WHERE %s_id=%i AND media_id=%i AND media_type='%s'", table.c_str(),
      key, valueId, mediaId, NameOf(mediaType).c_str());

  if (GetSingleValue(sql).empty())
  { // doesn't exists, add it
    sql = PrepareSQL("INSERT INTO %s_link (%s_id,media_id,media_type) VALUES(%i,%i,'%s')",
                     table.c_str(), key, valueId, mediaId, NameOf(mediaType).c_str());
    ExecuteQuery(sql);
  }
}

void CVideoDatabase::RemoveFromLinkTable(int mediaId, MEDIA::TYPE mediaType,
                                         const std::string& table, int valueId,
                                         const char *foreignKey)
{
  const char *key = foreignKey ? foreignKey : table.c_str();
  std::string sql = PrepareSQL(
      "DELETE FROM %s_link WHERE %s_id=%i AND media_id=%i AND media_type='%s'", table.c_str(), key,
      valueId, mediaId, NameOf(mediaType).c_str());

  ExecuteQuery(sql);
}

void CVideoDatabase::AddLinksToItem(int mediaId, MEDIA::TYPE mediaType, const std::string& field,
                                    const std::vector<std::string>& values)
{
  for (const auto &i : values)
  {
    if (!i.empty())
    {
      int idValue = AddToTable(field, field + "_id", "name", i);
      if (idValue > -1)
        AddToLinkTable(mediaId, mediaType, field, idValue);
    }
  }
}

void CVideoDatabase::UpdateLinksToItem(int mediaId, MEDIA::TYPE mediaType,
                                       const std::string& field,
                                       const std::vector<std::string>& values)
{
  std::string sql = PrepareSQL("DELETE FROM %s_link WHERE media_id=%i AND media_type='%s'",
                               field.c_str(), mediaId, NameOf(mediaType).c_str());
  m_pDS->exec(sql);

  AddLinksToItem(mediaId, mediaType, field, values);
}

void CVideoDatabase::AddActorLinksToItem(int mediaId, MEDIA::TYPE mediaType,
                                         const std::string& field,
                                         const std::vector<std::string>& values)
{
  for (const auto &i : values)
  {
    if (!i.empty())
    {
      int idValue = AddActor(i, "");
      if (idValue > -1)
        AddToLinkTable(mediaId, mediaType, field, idValue, "actor");
    }
  }
}

void CVideoDatabase::UpdateActorLinksToItem(int mediaId, MEDIA::TYPE mediaType,
                                            const std::string& field,
                                            const std::vector<std::string>& values)
{
  std::string sql = PrepareSQL("DELETE FROM %s_link WHERE media_id=%i AND media_type='%s'",
                               field.c_str(), mediaId, NameOf(mediaType).c_str());
  m_pDS->exec(sql);

  AddActorLinksToItem(mediaId, mediaType, field, values);
}

//****Tags****
void CVideoDatabase::AddTagToItem(int media_id, int tag_id, MEDIA::TYPE type)
{
  if (type == MEDIA::TYPE::NONE)
    return;

  AddToLinkTable(media_id, type, "tag", tag_id);
}

void CVideoDatabase::RemoveTagFromItem(int media_id, int tag_id, MEDIA::TYPE type)
{
  if (type == MEDIA::TYPE::NONE)
    return;

  RemoveFromLinkTable(media_id, type, "tag", tag_id);
}

bool CVideoDatabase::AddTagToItems(int idTag, const std::vector<int>& idItems, MEDIA::TYPE type)
{
  if (!m_pDB || type == MEDIA::TYPE::NONE)
    return false;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();
  for (const int idItem : idItems)
    AddTagToItem(idItem, idTag, type);
  return inTransaction || CommitTransaction();
}

bool CVideoDatabase::RemoveTagFromItems(int idTag,
                                        const std::vector<int>& idItems,
                                        MEDIA::TYPE type)
{
  if (!m_pDB || type == MEDIA::TYPE::NONE)
    return false;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();
  for (const int idItem : idItems)
    RemoveTagFromItem(idItem, idTag, type);
  return inTransaction || CommitTransaction();
}

bool CVideoDatabase::GetVideosForTag(MEDIA::TYPE type, int idTag, bool tagged, CFileItemList& items)
{
  std::string baseDir;
  switch (type)
  {
    case MEDIA::TYPE::MOVIE:
      baseDir = VIDEO::DB_PATH::MOVIE_TITLES;
      break;
    case MEDIA::TYPE::TV_SHOW:
      baseDir = VIDEO::DB_PATH::TVSHOW_TITLES;
      break;
    case MEDIA::TYPE::MUSIC_VIDEO:
      baseDir = VIDEO::DB_PATH::MUSICVIDEO_TITLES;
      break;
    default:
      return false;
  }

  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(baseDir))
    return false;

  Filter filter;
  if (idTag > 0)
  {
    if (tagged)
      videoUrl.AddOption("tagid", idTag);
    else
    {
      const std::string name{NameOf(type)};
      filter.where =
          PrepareSQL("%s_view.%s NOT IN (SELECT tag_link.media_id FROM tag_link WHERE "
                     "tag_link.tag_id = %d AND tag_link.media_type = '%s')",
                     name.c_str(), std::string{IdColumnOf(type)}.c_str(), idTag, name.c_str());
    }
  }
  return GetSortedVideos(type, videoUrl.ToString(), SortDescription(), items, filter);
}

void CVideoDatabase::RemoveTagsFromItem(int media_id, MEDIA::TYPE type)
{
  if (type == MEDIA::TYPE::NONE)
    return;

  m_pDS2->exec(PrepareSQL("DELETE FROM tag_link WHERE media_id=%d AND media_type='%s'", media_id,
                          NameOf(type).c_str()));
}

//****Actors****
void CVideoDatabase::AddCast(int mediaId, MEDIA::TYPE mediaType,
                             const std::vector< SActorInfo > &cast)
{
  if (cast.empty())
    return;

  int order = std::max_element(cast.begin(), cast.end())->order;
  for (const auto &i : cast)
  {
    int idActor = AddActor(i.strName, i.thumbUrl.GetData(), i.thumb);
    if (idActor < 0)
      continue;
    AddLinkToActor(mediaId, mediaType, idActor, i.strRole, i.order >= 0 ? i.order : ++order);
  }
}

//********************************************************************************************************************************
bool CVideoDatabase::LoadVideoInfo(const std::string& strFilenameAndPath, CVideoInfoTag& details)
{
  if (GetMovieInfo(strFilenameAndPath, details))
    return true;
  if (GetEpisodeInfo(strFilenameAndPath, details))
    return true;
  if (GetMusicVideoInfo(strFilenameAndPath, details))
    return true;

  // A version's file is found as its movie, an extra's is not
  if (const VideoAssetInfo asset{GetVideoVersionInfo(strFilenameAndPath)};
      asset.IsAsset(VideoAssetType::EXTRA) && asset.m_mediaType == MEDIA::TYPE::MOVIE)
  {
    CVideoInfoTag owner;
    if (GetMovieInfo("", owner, asset.m_idMedia, -1, -1, VideoDbDetailsNone))
      return GetVideoAssetInfo(asset.m_idFile, asset.m_idVersion,
                               GetVersionFilePath(strFilenameAndPath), asset.m_assetTypeId,
                               asset.m_assetTypeName, VideoAssetType::EXTRA, owner, details);
  }

  if (GetFileInfo(strFilenameAndPath, details))
    return true;

  return false;
}

bool CVideoDatabase::HasVideoInfo(const CFileItem& item)
{
  return HasMovieInfo(item.GetDynPath()) || HasTvShowInfo(URIUtils::GetDirectory(item.GetPath())) ||
         HasEpisodeInfo(item.GetDynPath()) || HasMusicVideoInfo(item.GetDynPath());
}

bool CVideoDatabase::HasMovieInfo(const std::string& strFilenameAndPath)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    int idMovie = GetMovieId(strFilenameAndPath);
    return (idMovie > 0); // index of zero is also invalid
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return false;
}

bool CVideoDatabase::HasTvShowInfo(const std::string& strPath)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;
    int idTvShow = GetTvShowId(strPath);
    return (idTvShow > 0); // index of zero is also invalid
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strPath);
  }
  return false;
}

bool CVideoDatabase::HasEpisodeInfo(const std::string& strFilenameAndPath)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;
    int idEpisode = GetEpisodeId(strFilenameAndPath);
    return (idEpisode > 0); // index of zero is also invalid
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return false;
}

bool CVideoDatabase::HasMusicVideoInfo(const std::string& strFilenameAndPath)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;
    int idMVideo = GetMusicVideoId(strFilenameAndPath);
    return (idMVideo > 0); // index of zero is also invalid
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return false;
}

void CVideoDatabase::DeleteDetailsForTvShow(int idTvShow)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    std::string strSQL;
    strSQL=PrepareSQL("DELETE from genre_link WHERE media_id=%i AND media_type='tvshow'", idTvShow);
    m_pDS->exec(strSQL);

    strSQL=PrepareSQL("DELETE FROM actor_link WHERE media_id=%i AND media_type='tvshow'", idTvShow);
    m_pDS->exec(strSQL);

    strSQL=PrepareSQL("DELETE FROM director_link WHERE media_id=%i AND media_type='tvshow'", idTvShow);
    m_pDS->exec(strSQL);

    strSQL=PrepareSQL("DELETE FROM studio_link WHERE media_id=%i AND media_type='tvshow'", idTvShow);
    m_pDS->exec(strSQL);

    strSQL = PrepareSQL("DELETE FROM rating WHERE media_id=%i AND media_type='tvshow'", idTvShow);
    m_pDS->exec(strSQL);

    strSQL = PrepareSQL("DELETE FROM uniqueid WHERE media_id=%i AND media_type='tvshow'", idTvShow);
    m_pDS->exec(strSQL);

    // remove all info other than the id
    // we do this due to the way we have the link between the file + movie tables.

    std::vector<std::string> ids;
    for (int iType = VIDEODB_ID_TV_MIN + 1; iType < VIDEODB_ID_TV_MAX; iType++)
      ids.emplace_back(StringUtils::Format("c{:02}=NULL", iType));

    strSQL = "update tvshow set ";
    strSQL += StringUtils::Join(ids, ", ");
    strSQL += PrepareSQL(" where idShow=%i", idTvShow);
    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idTvShow);
  }
}

//********************************************************************************************************************************
void CVideoDatabase::GetMoviesByActor(const std::string& name, CFileItemList& items)
{
  Filter filter;
  filter.join  = "LEFT JOIN actor_link ON actor_link.media_id=movie_view.idMovie AND actor_link.media_type='movie' "
                 "LEFT JOIN actor a ON a.actor_id=actor_link.actor_id "
                 "LEFT JOIN director_link ON director_link.media_id=movie_view.idMovie AND director_link.media_type='movie' "
                 "LEFT JOIN actor d ON d.actor_id=director_link.actor_id";
  filter.where = PrepareSQL("a.name='%s' OR d.name='%s'", name.c_str(), name.c_str());
  filter.group = "movie_view.idMovie";
  GetMoviesByWhere(VIDEO::DB_PATH::MOVIE_TITLES, filter, items);
}

void CVideoDatabase::GetTvShowsByActor(const std::string& name, CFileItemList& items)
{
  Filter filter;
  filter.join  = "LEFT JOIN actor_link ON actor_link.media_id=tvshow_view.idShow AND actor_link.media_type='tvshow' "
                 "LEFT JOIN actor a ON a.actor_id=actor_link.actor_id "
                 "LEFT JOIN director_link ON director_link.media_id=tvshow_view.idShow AND director_link.media_type='tvshow' "
                 "LEFT JOIN actor d ON d.actor_id=director_link.actor_id";
  filter.where = PrepareSQL("a.name='%s' OR d.name='%s'", name.c_str(), name.c_str());
  GetTvShowsByWhere(VIDEO::DB_PATH::TVSHOW_TITLES, filter, items);
}

void CVideoDatabase::GetEpisodesByActor(const std::string& name, CFileItemList& items)
{
  Filter filter;
  filter.join  = "LEFT JOIN actor_link ON actor_link.media_id=episode_view.idEpisode AND actor_link.media_type='episode' "
                 "LEFT JOIN actor a ON a.actor_id=actor_link.actor_id "
                 "LEFT JOIN director_link ON director_link.media_id=episode_view.idEpisode AND director_link.media_type='episode' "
                 "LEFT JOIN actor d ON d.actor_id=director_link.actor_id";
  filter.where = PrepareSQL("a.name='%s' OR d.name='%s'", name.c_str(), name.c_str());
  filter.group = "episode_view.idEpisode";
  GetEpisodesByWhere(VIDEO::DB_PATH::TVSHOW_TITLES, filter, items);
}

void CVideoDatabase::GetMusicVideosByArtist(const std::string& strArtist, CFileItemList& items)
{
  try
  {
    items.Clear();
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    std::string strSQL;
    //! @todo an empty artist lists every music video with an actor; confirm that is intended
    if (strArtist.empty())
      strSQL=PrepareSQL("select distinct * from musicvideo_view join actor_link on actor_link.media_id=musicvideo_view.idMVideo AND actor_link.media_type='musicvideo' join actor on actor.actor_id=actor_link.actor_id");
    else // same artist OR same director
      strSQL = PrepareSQL(
          "select * from musicvideo_view join actor_link on "
          "actor_link.media_id=musicvideo_view.idMVideo AND actor_link.media_type='musicvideo' "
          "join actor on actor.actor_id=actor_link.actor_id where actor.name='%s' OR "
          "musicvideo_view.c05='%s' GROUP BY idMVideo",
          strArtist.c_str(), strArtist.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      const CVideoInfoTag tag = GetDetailsForMusicVideo(*m_pDS);
      auto item = std::make_shared<CFileItem>(tag);
      item->SetLabel(StringUtils::Join(
          tag.m_artist,
          CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator));
      items.Add(std::move(item));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strArtist);
  }
}

//********************************************************************************************************************************
bool CVideoDatabase::GetMovieInfo(const std::string& strFilenameAndPath,
                                  CVideoInfoTag& details,
                                  int idMovie /* = -1 */,
                                  int idVersion /* = -1 */,
                                  int idAsset /* = -1 */,
                                  int getDetails /* = VideoDbDetailsAll */)
{
  return TryGetMovieInfo(strFilenameAndPath, details, idMovie, idVersion, idAsset, getDetails) ==
         GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetMovieInfo(const std::string& strFilenameAndPath,
                                                          CVideoInfoTag& details,
                                                          int idMovie /* = -1 */,
                                                          int idVersion /* = -1 */,
                                                          int idAsset /* = -1 */,
                                                          int getDetails /* = VideoDbDetailsAll */)
{
  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return GetResult::Error;

    if (idMovie < 0)
      idMovie = GetMovieId(strFilenameAndPath);

    if (idMovie < 0)
      return GetResult::NotFound;

    std::string sql;
    // a file named by its path rather than by its id
    bool fileOfPath{false};
    if (idAsset >= 0)
    {
      sql = PrepareSQL("SELECT * FROM movie_view WHERE idMovie = %i AND videoVersionId = %i",
                       idMovie, idAsset);
    }
    else if (idVersion >= 0)
    {
      //! @todo get rid of "videos with versions as folder" hack!
      if (idVersion != VIDEO_VERSION_ID_ALL)
        sql = PrepareSQL("SELECT * FROM movie_view WHERE idMovie = %i AND videoVersionTypeId = %i",
                         idMovie, idVersion);
    }
    else if (!strFilenameAndPath.empty())
    {
      // a vfs media path identifies the exact version within a shared physical file, and only
      // that way: the file id would match every version in the container (see GetMovieId)
      if (IsVfsMediaPath(strFilenameAndPath))
      {
        const int idVersionByPath{GetVideoVersionIdByPath(strFilenameAndPath)};
        if (idVersionByPath >= 0)
          sql = PrepareSQL("SELECT * FROM movie_view WHERE idMovie = %i AND videoVersionId = %i",
                           idMovie, idVersionByPath);
      }
      else
      {
        const int idFile{GetFileId(strFilenameAndPath)};
        if (idFile != -1)
        {
          sql = PrepareSQL(
              "SELECT * FROM movie_view WHERE idMovie = %i AND videoVersionIdFile = %i "
              "ORDER BY isDefaultVersion DESC LIMIT 1",
              idMovie, idFile);
          fileOfPath = true;
        }
      }
    }

    const std::string defaultVersion{PrepareSQL(
        "SELECT * FROM movie_view WHERE idMovie = %i AND isDefaultVersion = 1", idMovie)};
    if (sql.empty())
      sql = defaultVersion;

    if (!m_pDS->query(sql))
      return GetResult::Error;

    // The file of a disc image left by a refresh that found its movie on the disc's playlists is
    // none of the movie's, so the movie found by those playlists is read through its default
    if (fileOfPath && m_pDS->eof())
    {
      m_pDS->close();
      if (!m_pDS->query(defaultVersion))
        return GetResult::Error;
    }

    details = GetDetailsForMovie(*m_pDS, getDetails);
    return details.IsEmpty() ? GetResult::NotFound : GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}, {}) failed", strFilenameAndPath, idMovie, idAsset);
  }
  return GetResult::Error;
}

std::string CVideoDatabase::GetMovieTitle(int idMovie)
{
  if (!m_pDB || !m_pDS)
    return "";

  m_pDS->query(PrepareSQL("SELECT c%02d from movie where idMovie = %i", VIDEODB_ID_TITLE, idMovie));

  if (!m_pDS->eof())
    return m_pDS->fv(0).get_asString();
  else
    return "";
}

//********************************************************************************************************************************
bool CVideoDatabase::GetTvShowInfo(const std::string& strPath,
                                   CVideoInfoTag& details,
                                   int idTvShow /* = -1 */,
                                   CFileItem* item /* = nullptr */,
                                   int getDetails /* = VideoDbDetailsAll */)
{
  return TryGetTvShowInfo(strPath, details, idTvShow, item, getDetails) == GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetTvShowInfo(const std::string& strPath,
                                                           CVideoInfoTag& details,
                                                           int idTvShow /* = -1 */,
                                                           CFileItem* item /* = nullptr */,
                                                           int getDetails /* = VideoDbDetailsAll */)
{
  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return GetResult::Error;

    if (idTvShow < 0)
      idTvShow = GetTvShowId(strPath);
    if (idTvShow < 0) return GetResult::NotFound;

    std::string sql = PrepareSQL("SELECT * FROM tvshow_view WHERE idShow=%i GROUP BY idShow", idTvShow);
    if (!m_pDS->query(sql))
      return GetResult::Error;
    details = GetDetailsForTvShow(*m_pDS, getDetails, item);
    return details.IsEmpty() ? GetResult::NotFound : GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strPath);
  }
  return GetResult::Error;
}

bool CVideoDatabase::GetSeasonInfo(const std::string& path,
                                   int season,
                                   CVideoInfoTag& details,
                                   CFileItem* item)
{
  try
  {
    const std::string sql = PrepareSQL("strPath='%s' AND season=%i", path.c_str(), season);
    const std::string id = GetSingleValue("season_view", "idSeason", sql);
    if (id.empty())
    {
      CLog::LogF(LOGERROR, "Failed to obtain seasonId for path={}, season={}", path, season);
    }
    else
    {
      const auto idSeason = static_cast<int>(std::strtol(id.c_str(), nullptr, 10));
      return GetSeasonInfo(idSeason, details, item);
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Exception while trying to to obtain seasonId for path={}, season={}",
               path, season);
  }
  return false;
}

bool CVideoDatabase::GetSeasonInfo(int idSeason,
                                   CVideoInfoTag& details,
                                   CFileItem* item /* = nullptr */,
                                   bool allDetails /* = true */)
{
  return TryGetSeasonInfo(idSeason, details, item, allDetails) == GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetSeasonInfo(int idSeason,
                                                           CVideoInfoTag& details,
                                                           CFileItem* item /* = nullptr */,
                                                           bool allDetails /* = true */)
{
  if (idSeason < 0)
    return GetResult::NotFound;

  try
  {
    if (!m_pDB || !m_pDS)
      return GetResult::Error;

    const std::string sql = PrepareSQL("SELECT idSeason, idShow, season, name, userrating, plot "
                                       "FROM seasons WHERE idSeason = %i",
                                       idSeason);

    if (!m_pDS->query(sql))
      return GetResult::Error;

    if (m_pDS->num_rows() != 1)
      return GetResult::NotFound;

    if (allDetails)
    {
      int idShow = m_pDS->fv(1).get_asInt();

      // close the current result because we are going to query the season view for all details
      m_pDS->close();

      if (idShow < 0)
        return GetResult::Error;

      CFileItemList seasons;
      if (!GetSeasonsNav(StringUtils::Format("{}{}/", VIDEO::DB_PATH::TVSHOW_TITLES, idShow), seasons, -1,
                         -1, -1, -1, idShow, false) ||
          seasons.Size() <= 0)
        return GetResult::Error;

      for (int index = 0; index < seasons.Size(); index++)
      {
        const CFileItemPtr season = seasons.Get(index);
        if (season->HasVideoInfoTag() && season->GetVideoInfoTag()->m_iDbId == idSeason && season->GetVideoInfoTag()->m_iIdShow == idShow)
        {
          details = *season->GetVideoInfoTag();
          if (item)
            *item = *season;
          return GetResult::Ok;
        }
      }

      return GetResult::Error;
    }

    const int season = m_pDS->fv(2).get_asInt();
    std::string name = m_pDS->fv(3).get_asString();

    if (name.empty())
    {
      if (season == 0)
        name = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20381);
      else
        name = StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20358), season);
    }

    details.m_strTitle = name;
    if (!name.empty())
      details.m_strSortTitle = name;
    details.m_iSeason = season;
    details.m_iDbId = m_pDS->fv(0).get_asInt();
    details.m_iIdSeason = details.m_iDbId;
    details.SetMediaType(MEDIA::TYPE::SEASON);
    details.m_iUserRating = m_pDS->fv(4).get_asInt();
    details.m_iIdShow = m_pDS->fv(1).get_asInt();
    details.m_strPlot = m_pDS->fv(5).get_asString();

    return GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idSeason);
  }
  return GetResult::Error;
}

bool CVideoDatabase::GetEpisodeBasicInfo(const std::string& strFilenameAndPath, CVideoInfoTag& details, int idEpisode /* = -1 */)
{
  try
  {
    if (!m_pDB || !m_pDS)
      return false;

    if (idEpisode < 0)
      idEpisode = GetEpisodeId(strFilenameAndPath);

    if (idEpisode < 0)
      return false;

    std::string sql = PrepareSQL("select * from episode where idEpisode=%i",idEpisode);
    if (!m_pDS->query(sql))
      return false;
    details = GetBasicDetailsForEpisode(*m_pDS);
    return !details.IsEmpty();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return false;
}

bool CVideoDatabase::GetEpisodeInfo(const std::string& strFilenameAndPath, CVideoInfoTag& details, int idEpisode /* = -1 */, int getDetails /* = VideoDbDetailsAll */)
{
  return TryGetEpisodeInfo(strFilenameAndPath, details, idEpisode, getDetails) == GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetEpisodeInfo(
    const std::string& strFilenameAndPath,
    CVideoInfoTag& details,
    int idEpisode /* = -1 */,
    int getDetails /* = VideoDbDetailsAll */)
{
  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return GetResult::Error;

    if (idEpisode < 0)
      idEpisode = GetEpisodeId(strFilenameAndPath, details.m_iEpisode, details.m_iSeason);
    if (idEpisode < 0) return GetResult::NotFound;

    std::string sql = PrepareSQL("select * from episode_view where idEpisode=%i",idEpisode);
    if (!m_pDS->query(sql))
      return GetResult::Error;
    details = GetDetailsForEpisode(*m_pDS, getDetails);
    return details.IsEmpty() ? GetResult::NotFound : GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return GetResult::Error;
}

bool CVideoDatabase::GetMusicVideoInfo(const std::string& strFilenameAndPath, CVideoInfoTag& details, int idMVideo /* = -1 */, int getDetails /* = VideoDbDetailsAll */)
{
  return TryGetMusicVideoInfo(strFilenameAndPath, details, idMVideo, getDetails) == GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetMusicVideoInfo(
    const std::string& strFilenameAndPath,
    CVideoInfoTag& details,
    int idMVideo /* = -1 */,
    int getDetails /* = VideoDbDetailsAll */)
{
  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return GetResult::Error;

    if (idMVideo < 0)
      idMVideo = GetMusicVideoId(strFilenameAndPath);
    if (idMVideo < 0) return GetResult::NotFound;

    std::string sql = PrepareSQL("select * from musicvideo_view where idMVideo=%i", idMVideo);
    if (!m_pDS->query(sql))
      return GetResult::Error;
    details = GetDetailsForMusicVideo(*m_pDS, getDetails);
    return details.IsEmpty() ? GetResult::NotFound : GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return GetResult::Error;
}

bool CVideoDatabase::GetSetInfo(int idSet, CVideoInfoTag& details, CFileItem* item /* = nullptr */)
{
  return TryGetSetInfo(idSet, details, item) == GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetSetInfo(int idSet,
                                                        CVideoInfoTag& details,
                                                        CFileItem* item /* = nullptr */)
{
  try
  {
    if (idSet < 0)
      return GetResult::NotFound;

    Filter filter;
    filter.where = PrepareSQL("`sets`.`idSet`=%d", idSet);
    CFileItemList items;
    // GetSetsByWhere returns an empty list for no match, so false is a genuine failure
    if (!GetSetsByWhere(VIDEO::DB_PATH::MOVIE_SETS, filter, items))
      return GetResult::Error;

    if (items.Size() == 0)
      return GetResult::NotFound;

    if (items.Size() != 1 || !items[0]->HasVideoInfoTag())
      return GetResult::Error;

    details = *(items[0]->GetVideoInfoTag());
    if (item)
      *item = *items[0];
    return details.IsEmpty() ? GetResult::NotFound : GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idSet);
  }
  return GetResult::Error;
}

bool CVideoDatabase::GetFileInfo(const std::string& strFilenameAndPath,
                                 CVideoInfoTag& details,
                                 int idFile /* = -1 */,
                                 int idVersion /* = -1 */)
{
  return TryGetFileInfo(strFilenameAndPath, details, idFile, idVersion) == GetResult::Ok;
}

CVideoDatabase::GetResult CVideoDatabase::TryGetFileInfo(const std::string& strFilenameAndPath,
                                                         CVideoInfoTag& details,
                                                         int idFile /* = -1 */,
                                                         int idVersion /* = -1 */)
{
  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return GetResult::Error;

    if (idFile < 0)
      idFile = GetFileId(strFilenameAndPath);
    if (idFile < 0)
      return GetResult::NotFound;

    // when a version is given, its own watched state and resume point are returned
    // rather than the file's, which is shared by every version on the file
    std::string sql;
    if (idVersion >= 0)
      sql = PrepareSQL("SELECT *, vv.playCount AS versionPlayCount, "
                       "vv.lastPlayed AS versionLastPlayed, vv.filePath AS versionFilePath "
                       "FROM files "
                       "JOIN path ON path.idPath = files.idPath "
                       "LEFT JOIN videoversion vv ON vv.idVersion = %i "
                       "LEFT JOIN bookmark ON bookmark.idVersion = %i AND bookmark.type = %i "
                       "WHERE files.idFile = %i",
                       idVersion, idVersion, CBookmark::RESUME, idFile);
    else
      sql = PrepareSQL("SELECT * FROM files "
                       "JOIN path ON path.idPath = files.idPath "
                       "LEFT JOIN bookmark ON bookmark.idFile = files.idFile AND bookmark.type = "
                       "%i AND bookmark.idVersion IS NULL "
                       "WHERE files.idFile = %i",
                       CBookmark::RESUME, idFile);
    if (!m_pDS->query(sql))
      return GetResult::Error;

    if (m_pDS->num_rows() == 0)
    {
      m_pDS->close();
      return GetResult::NotFound;
    }

    const char* playCountField{idVersion >= 0 ? "versionPlayCount" : "files.playCount"};
    const char* lastPlayedField{idVersion >= 0 ? "versionLastPlayed" : "files.lastPlayed"};

    details.m_iFileId = m_pDS->fv("files.idFile").get_asInt();
    details.m_strPath = m_pDS->fv("path.strPath").get_asString();
    std::string strFileName = m_pDS->fv("files.strFilename").get_asString();
    ConstructPath(details.m_strFileNameAndPath, details.m_strPath, strFileName);
    // a version played by a path within the file (a disc playlist, an archive member) plays that
    if (idVersion >= 0 && !m_pDS->fv("versionFilePath").get_asString().empty())
      details.m_strFileNameAndPath = m_pDS->fv("versionFilePath").get_asString();
    details.m_basePath = URIUtils::GetBasePath(details.m_strPath);
    details.SetPlayCount(std::max(details.GetPlayCount(), m_pDS->fv(playCountField).get_asInt()));
    if (!details.m_lastPlayed.IsValid())
      details.m_lastPlayed.SetFromDBDateTime(m_pDS->fv(lastPlayedField).get_asString());
    if (!details.m_dateAdded.IsValid())
      details.m_dateAdded.SetFromDBDateTime(m_pDS->fv("files.dateAdded").get_asString());
    if (!details.GetResumePoint().IsSet() ||
        (!details.GetResumePoint().HasSavedPlayerState() &&
         !m_pDS->fv("bookmark.playerState").get_asString().empty()))
    {
      details.SetResumePoint(m_pDS->fv("bookmark.timeInSeconds").get_asDouble(),
                             m_pDS->fv("bookmark.totalTimeInSeconds").get_asDouble(),
                             m_pDS->fv("bookmark.playerState").get_asString());
    }

    if (idVersion >= 0)
      details.GetAssetInfo().SetVersionId(idVersion);

    // get streamdetails
    GetStreamDetails(details);

    return details.IsEmpty() ? GetResult::NotFound : GetResult::Ok;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
  return GetResult::Error;
}

template<typename T>
std::string CVideoDatabase::GetValueString(const CVideoInfoTag& details,
                                           int min,
                                           int max,
                                           const T& offsets) const
{
  std::vector<std::string> conditions;
  for (int i = min + 1; i < max; ++i)
  {
    switch (offsets[i].type)
    {
    case VIDEODB_TYPE_STRING:
      conditions.emplace_back(PrepareSQL("c%02d='%s'", i, ((const std::string*)(((const char*)&details)+offsets[i].offset))->c_str()));
      break;
    case VIDEODB_TYPE_INT:
      conditions.emplace_back(PrepareSQL("c%02d='%i'", i, *(const int*)(((const char*)&details)+offsets[i].offset)));
      break;
    case VIDEODB_TYPE_COUNT:
      {
        int value = *(const int*)(((const char*)&details)+offsets[i].offset);
        if (value)
          conditions.emplace_back(PrepareSQL("c%02d=%i", i, value));
        else
          conditions.emplace_back(PrepareSQL("c%02d=NULL", i));
      }
      break;
    case VIDEODB_TYPE_BOOL:
      conditions.emplace_back(PrepareSQL("c%02d='%s'", i, *(const bool*)(((const char*)&details)+offsets[i].offset)?"true":"false"));
      break;
    case VIDEODB_TYPE_FLOAT:
      conditions.emplace_back(PrepareSQL(
          "c%02d='%f'", i, *(const double*)(((const char*)&details) + offsets[i].offset)));
      break;
    case VIDEODB_TYPE_STRINGARRAY:
      conditions.emplace_back(PrepareSQL("c%02d='%s'", i, StringUtils::Join(*((const std::vector<std::string>*)(((const char*)&details)+offsets[i].offset)),
                                                                          CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator).c_str()));
      break;
    case VIDEODB_TYPE_DATE:
      conditions.emplace_back(PrepareSQL("c%02d='%s'", i, ((const CDateTime*)(((const char*)&details)+offsets[i].offset))->GetAsDBDate().c_str()));
      break;
    case VIDEODB_TYPE_DATETIME:
      conditions.emplace_back(PrepareSQL("c%02d='%s'", i, ((const CDateTime*)(((const char*)&details)+offsets[i].offset))->GetAsDBDateTime().c_str()));
      break;
    case VIDEODB_TYPE_UNUSED: // Skip the unused field to avoid populating unused data
      continue;
    default:
      CLog::LogF(LOGERROR, "Unhandled VIDEODB_TYPE value ({})", offsets[i].type);
      break;
    }
  }
  return StringUtils::Join(conditions, ",");
}

//********************************************************************************************************************************
int CVideoDatabase::SetDetailsForMovie(CVideoInfoTag& details,
                                       const KODI::ART::Artwork& artwork,
                                       int idMovie /* = -1 */)
{
  const auto filePath = details.GetPath();
  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    if (idMovie < 0)
      idMovie = GetMovieId(filePath);

    if (idMovie == -1)
    {
      // only add a new movie if we don't already have a valid idMovie
      idMovie = AddNewMovie(details);
      if (idMovie < 0)
      {
        if (!inTransaction)
          RollbackTransaction();
        return idMovie;
      }
    }

    // update dateadded if it's set
    if (details.m_dateAdded.IsValid())
      UpdateFileDateAdded(details);

    AddCast(idMovie, MEDIA::TYPE::MOVIE, details.m_cast);
    AddLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "genre", details.m_genre);
    AddLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "studio", details.m_studio);
    AddLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "country", details.m_country);
    AddLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "tag", details.m_tags);
    AddActorLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "director", details.m_director);
    AddActorLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "writer", details.m_writingCredits);

    // add ratings
    details.m_iIdRating =
        AddRatings(idMovie, MEDIA::TYPE::MOVIE, details.m_ratings, details.GetDefaultRating());

    // add unique ids
    details.m_iIdUniqueID = AddUniqueIDs(idMovie, MEDIA::TYPE::MOVIE, details);

    // add set...
    int idSet = -1;
    if (details.m_set.HasTitle())
    {
      idSet = AddSet(details.m_set.GetTitle(), details.m_set.GetOverview(),
                     details.m_set.GetOriginalTitle(), details.m_set.GetSortTitle(),
                     details.m_set.GetUpdateSetOverview());
      details.m_set.SetID(idSet);
      for (const auto& [type, url] : artwork)
      {
        if (!StringUtils::StartsWith(type, "set."))
          continue;
        if (!SetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, type.substr(4), url))
        {
          if (!inTransaction)
            RollbackTransaction();
          return -1;
        }
      }
    }

    const int fileId{GetAndFillFileId(details)};
    int detailsVersionId{GetVideoVersionIdByPath(details.GetPath())};
    if (detailsVersionId < 0)
      detailsVersionId = GetVideoVersionId(fileId, idMovie, MEDIA::TYPE::MOVIE);
    if (details.HasStreamDetails() &&
        !SetStreamDetailsForFileId(details.m_streamDetails, fileId, detailsVersionId))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    if (details.HasContentGeometry())
      SetContentGeometry(GetAndFillFileId(details), details.m_contentGeometry.Get());

    if (!SetArtForItem(idMovie, MEDIA::TYPE::MOVIE, artwork))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    // Update all non-key fields of the movie record
    std::string sql = "UPDATE movie SET " +
                      GetValueString(details, VIDEODB_ID_MIN, VIDEODB_ID_MAX, DbMovieOffsets);
    if (idSet > 0)
      sql += PrepareSQL(", idSet = %i", idSet);
    else
      sql += ", idSet = NULL";
    if (details.m_iUserRating > 0 && details.m_iUserRating < 11)
      sql += PrepareSQL(", userrating = %i", details.m_iUserRating);
    else
      sql += ", userrating = NULL";
    if (details.HasPremiered())
      sql += PrepareSQL(", premiered = '%s'", details.GetPremiered().GetAsDBDate().c_str());
    else
      sql += PrepareSQL(", premiered = '%i'", details.GetYear());
    {
      const std::string& lang{details.GetOriginalLanguage().ToString()};
      if (lang.size() > 0)
        sql += PrepareSQL(", originalLanguage = '%s'", lang.c_str());
      else
        sql += ", originalLanguage = NULL";
    }
    sql += PrepareSQL(" where idMovie=%i", idMovie);
    m_pDS->exec(sql);

    if (!inTransaction)
      CommitTransaction();

    return idMovie;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
  if (!inTransaction)
    RollbackTransaction();
  return -1;
}

int CVideoDatabase::UpdateDetailsForMovie(int idMovie,
                                          CVideoInfoTag& details,
                                          const KODI::ART::Artwork& artwork,
                                          const std::set<std::string, std::less<>>& updatedDetails)
{
  if (idMovie < 0)
    return idMovie;

  const bool inTransaction{m_pDB->in_transaction()};
  try
  {
    if (!inTransaction)
      BeginTransaction();

    // process the link table updates
    if (updatedDetails.contains(UPDATED_DETAIL::GENRE))
      UpdateLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "genre", details.m_genre);
    if (updatedDetails.contains(UPDATED_DETAIL::STUDIO))
      UpdateLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "studio", details.m_studio);
    if (updatedDetails.contains(UPDATED_DETAIL::COUNTRY))
      UpdateLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "country", details.m_country);
    if (updatedDetails.contains(UPDATED_DETAIL::TAG))
      UpdateLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "tag", details.m_tags);
    if (updatedDetails.contains(UPDATED_DETAIL::DIRECTOR))
      UpdateActorLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "director", details.m_director);
    if (updatedDetails.contains(UPDATED_DETAIL::WRITER))
      UpdateActorLinksToItem(idMovie, MEDIA::TYPE::MOVIE, "writer", details.m_writingCredits);
    if (updatedDetails.contains(UPDATED_DETAIL::ART))
      SetArtForItem(idMovie, MEDIA::TYPE::MOVIE, artwork);
    if (updatedDetails.contains(UPDATED_DETAIL::RATINGS))
      details.m_iIdRating =
          UpdateRatings(idMovie, MEDIA::TYPE::MOVIE, details.m_ratings, details.GetDefaultRating());
    if (updatedDetails.contains(UPDATED_DETAIL::UNIQUE_ID))
      details.m_iIdUniqueID = UpdateUniqueIDs(idMovie, MEDIA::TYPE::MOVIE, details);
    if (updatedDetails.contains(UPDATED_DETAIL::DATE_ADDED) && details.m_dateAdded.IsValid())
      UpdateFileDateAdded(details);

    // track if the set was updated
    int idSet = 0;
    if (updatedDetails.contains(UPDATED_DETAIL::SET))
    { // set
      idSet = -1;
      if (details.m_set.HasTitle())
      {
        idSet = AddSet(details.m_set.GetTitle(), details.m_set.GetOverview());
      }
    }

    if (updatedDetails.contains(UPDATED_DETAIL::SHOW_LINK))
    {
      // remove existing links
      std::vector<int> tvShowIds;
      GetLinksToTvShow(idMovie, tvShowIds);
      for (const auto& idTVShow : tvShowIds)
        LinkMovieToTvshow(idMovie, idTVShow, true);

      // setup links to shows if the linked shows are in the db
      for (const auto& showLink : details.m_showLink)
      {
        CFileItemList items;
        GetTvShowsByName(showLink, items);
        if (!items.IsEmpty())
          LinkMovieToTvshow(idMovie, items[0]->GetVideoInfoTag()->m_iDbId, false);
        else
          CLog::LogF(LOGWARNING, "Failed to link movie {} to show {}", details.m_strTitle,
                     showLink);
      }
    }

    // and update the movie table
    std::string sql = "UPDATE movie SET " + GetValueString(details, VIDEODB_ID_MIN, VIDEODB_ID_MAX, DbMovieOffsets);
    if (idSet > 0)
      sql += PrepareSQL(", idSet = %i", idSet);
    else if (idSet < 0)
      sql += ", idSet = NULL";
    if (details.m_iUserRating > 0 && details.m_iUserRating < 11)
      sql += PrepareSQL(", userrating = %i", details.m_iUserRating);
    else
      sql += ", userrating = NULL";
    if (details.HasPremiered())
      sql += PrepareSQL(", premiered = '%s'", details.GetPremiered().GetAsDBDate().c_str());
    else
      sql += PrepareSQL(", premiered = '%i'", details.GetYear());
    sql += PrepareSQL(" where idMovie=%i", idMovie);
    m_pDS->exec(sql);

    if (!inTransaction)
      CommitTransaction();
    return idMovie;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idMovie);
  }
  if (!inTransaction)
    RollbackTransaction();
  return -1;
}

CVideoDatabase::EditResult CVideoDatabase::EditItem(
    MEDIA::TYPE type,
    int id,
    CVideoInfoTag& details,
    const KODI::ART::Artwork& artwork,
    const std::set<std::string, std::less<>>& removedArtwork,
    const std::set<std::string, std::less<>>& updatedDetails,
    const PlayStateEdit& playState)
{
  if (!m_pDB || !m_pDS)
    return EditResult::FAILED;

  if (playState.lastPlayed && !playState.lastPlayed->IsValid() &&
      !CanClearLastPlayed(type, id, playState.playCount))
    return EditResult::REFUSED;

  const int idShow{type == MEDIA::TYPE::EPISODE ? GetTvShowForEpisode(id) : details.m_iIdShow};
  if ((type == MEDIA::TYPE::EPISODE || type == MEDIA::TYPE::SEASON) && idShow <= 0)
    return EditResult::NOT_FOUND;

  const bool announceUpdates{m_announceUpdates};
  m_announceUpdates = false;
  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();

  bool stored{false};
  switch (type)
  {
    case MEDIA::TYPE::MOVIE:
      stored = UpdateDetailsForMovie(id, details, artwork, updatedDetails) > 0 &&
               StorePlayStateEdit(details.m_strFileNameAndPath, playState, type, id);
      break;
    case MEDIA::TYPE::VIDEO_COLLECTION:
      stored = SetDetailsForMovieSet(details, artwork, id) > 0;
      break;
    case MEDIA::TYPE::TV_SHOW:
    {
      KODI::ART::SeasonsArtwork seasonArt;
      GetTvShowSeasonArt(id, seasonArt);
      // Tags are removed by hand, as the update does not replace them
      RemoveTagsFromItem(id, MEDIA::TYPE::TV_SHOW);
      if (!UpdateDetailsForTvShow(id, details, artwork, seasonArt))
        break;
      // Each episode is an item of its own, which the show's announcement does not cover
      m_announceUpdates = announceUpdates;
      stored = StoreEpisodesPlayState(id, playState);
      m_announceUpdates = false;
      break;
    }
    case MEDIA::TYPE::SEASON:
      stored = SetDetailsForSeason(details, artwork, idShow, id) > 0;
      break;
    case MEDIA::TYPE::EPISODE:
      stored = SetDetailsForEpisode(details, artwork, idShow, id) > 0 &&
               StorePlayStateEdit(details.m_strFileNameAndPath, playState, type, id);
      break;
    case MEDIA::TYPE::MUSIC_VIDEO:
      RemoveTagsFromItem(id, MEDIA::TYPE::MUSIC_VIDEO);
      stored = SetDetailsForMusicVideo(details, artwork, id) > 0 &&
               StorePlayStateEdit(details.m_strFileNameAndPath, playState, type, id);
      break;
    default:
      break;
  }
  stored = stored && RemoveArtForItem(id, type, removedArtwork);
  m_announceUpdates = announceUpdates;

  if (!stored)
  {
    if (!inTransaction)
      RollbackTransaction();
    return EditResult::FAILED;
  }
  return inTransaction || CommitTransaction() ? EditResult::DONE : EditResult::FAILED;
}

CVideoDatabase::AddResult CVideoDatabase::AddItem(MEDIA::TYPE type,
                                                  const std::string& path,
                                                  CVideoInfoTag& details,
                                                  const KODI::ART::Artwork& artwork,
                                                  int idShow,
                                                  const PlayStateEdit& playState,
                                                  int& id)
{
  id = -1;
  if (!m_pDB || !m_pDS)
    return AddResult::FAILED;

  const bool isShow{type == MEDIA::TYPE::TV_SHOW};
  std::string itemPath{path};
  if (isShow)
    URIUtils::AddSlashAtEnd(itemPath);

  int existing{-1};
  switch (type)
  {
    case MEDIA::TYPE::MOVIE:
      existing = GetMovieId(itemPath);
      break;
    case MEDIA::TYPE::TV_SHOW:
      existing = GetTvShowId(itemPath);
      break;
    case MEDIA::TYPE::EPISODE:
      existing = GetEpisodeId(itemPath);
      break;
    case MEDIA::TYPE::MUSIC_VIDEO:
      existing = GetMusicVideoId(itemPath);
      break;
    default:
      return AddResult::FAILED;
  }
  if (existing >= 0)
    return AddResult::IN_LIBRARY;

  if (type == MEDIA::TYPE::EPISODE)
  {
    CVideoInfoTag show;
    switch (TryGetTvShowInfo("", show, idShow))
    {
      case GetResult::Ok:
        break;
      case GetResult::NotFound:
        return AddResult::NO_SUCH_SHOW;
      case GetResult::Error:
        return AddResult::FAILED;
    }
  }

  if (details.m_strTitle.empty())
    details.m_strTitle = CUtil::GetTitleFromPath(itemPath, isShow);

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();

  if (isShow)
    details.m_strPath = itemPath;
  else
  {
    details.m_strFileNameAndPath = itemPath;
    details.m_strPath = URIUtils::GetDirectory(itemPath);
    details.m_basePath = CFileItem(itemPath, false).GetBaseMoviePath(false);
    details.m_parentPathID = AddPath(URIUtils::GetParentPath(details.m_basePath));
  }

  const bool announceUpdates{m_announceUpdates};
  m_announceUpdates = false;
  switch (type)
  {
    case MEDIA::TYPE::MOVIE:
      id = SetDetailsForMovie(details, artwork);
      break;
    case MEDIA::TYPE::TV_SHOW:
      id = SetDetailsForTvShow({itemPath}, details, artwork, {});
      break;
    case MEDIA::TYPE::EPISODE:
      id = SetDetailsForEpisode(details, artwork, idShow);
      break;
    default:
      id = SetDetailsForMusicVideo(details, artwork);
      break;
  }
  const bool added{id > 0 && (isShow || StorePlayStateEdit(itemPath, playState, type, id))};
  m_announceUpdates = announceUpdates;

  if (!added || (!inTransaction && !CommitTransaction()))
  {
    if (!inTransaction)
      RollbackTransaction();
    id = -1;
    return AddResult::FAILED;
  }
  return AddResult::ADDED;
}

CVideoDatabase::EditResult CVideoDatabase::EditFilePlayState(const std::string& file,
                                                             const PlayStateEdit& playState,
                                                             CVideoInfoTag& details)
{
  if (!m_pDB || !m_pDS)
    return EditResult::FAILED;

  if (playState.lastPlayed && !playState.lastPlayed->IsValid() &&
      !CanClearLastPlayed(file, playState.playCount))
    return EditResult::REFUSED;

  // Added before the transaction, as adding a file can ask the file system its date
  const int idFile{AddFile(file)};
  if (idFile < 0)
    return EditResult::FAILED;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();
  if (!StorePlayStateEdit(file, playState) || (!inTransaction && !CommitTransaction()))
  {
    if (!inTransaction)
      RollbackTransaction();
    return EditResult::FAILED;
  }

  switch (TryGetFileInfo("", details, idFile))
  {
    case GetResult::Ok:
      return EditResult::DONE;
    case GetResult::NotFound:
      return EditResult::NOT_FOUND;
    case GetResult::Error:
      break;
  }
  return EditResult::FAILED;
}

void CVideoDatabase::SetSourceContent(const std::string& path,
                                      const ADDON::ScraperPtr& scraper,
                                      const KODI::VIDEO::SScanSettings& settings,
                                      bool removeContent)
{
  KODI::VIDEO::SScanSettings stored;
  GetScraperForPath(path, stored);
  KODI::VIDEO::SScanSettings given{settings};
  given.m_allExtAudio = stored.m_allExtAudio;

  if (removeContent)
    RemoveContentForPath(path);
  SetScraperForPath(path, scraper, given);
  CUtil::DeleteVideoDatabaseDirectoryCache();
}

bool CVideoDatabase::DescribePath(const std::string& path, CFileItem& item)
{
  if (path.empty())
    return false;

  // Only a library row describes the item; the files table knows anything ever played. A TV show
  // is keyed on its folder, so it is only asked about for a folder.
  CVideoInfoTag details;
  if (GetMovieInfo(path, details) || GetEpisodeInfo(path, details) ||
      GetMusicVideoInfo(path, details) ||
      (item.IsFolder() && GetTvShowOfFolder(path, details, &item)))
  {
    item.SetFromVideoInfoTag(details);
    item.SetDynPath(path);
    return true;
  }

  CVideoInfoTag file;
  if (!GetFileInfo(path, file))
    return false;
  AddFilePlayState(file, *item.GetVideoInfoTag());
  if (item.GetPath().empty())
    item.SetPath(path);
  return true;
}

std::optional<CVideoDatabase::PlayState> CVideoDatabase::EpisodePlayState(
    const PlayStateEdit& showEdit, const CVideoInfoTag& episode)
{
  const int count{showEdit.playCount.value_or(episode.GetPlayCount())};
  if (!showEdit.lastPlayed && count == episode.GetPlayCount())
    return std::nullopt;

  return PlayState{count, showEdit.lastPlayed.value_or(episode.m_lastPlayed)};
}

void CVideoDatabase::AddFilePlayState(const CVideoInfoTag& file, CVideoInfoTag& details)
{
  details.m_iFileId = file.m_iFileId;
  details.SetPlayCount(std::max(details.GetPlayCount(), file.GetPlayCount()));
  if (file.m_lastPlayed.IsValid() &&
      (!details.m_lastPlayed.IsValid() || details.m_lastPlayed < file.m_lastPlayed))
    details.m_lastPlayed = file.m_lastPlayed;
  if (!details.m_dateAdded.IsValid())
    details.m_dateAdded = file.m_dateAdded;
  if (!details.GetResumePoint().IsSet())
    details.SetResumePoint(file.GetResumePoint());
  if (!details.m_streamDetails.HasItems())
    details.m_streamDetails = file.m_streamDetails;
}

bool CVideoDatabase::StorePlayStateEdit(const std::string& file,
                                        const PlayStateEdit& edit,
                                        MEDIA::TYPE type /* = MEDIA::TYPE::NONE */,
                                        int idMedia /* = -1 */)
{
  CVideoInfoTag stored;
  GetFileInfo(file, stored);
  stored.m_strFileNameAndPath = file;

  // The edited item's own version owns its play state, so other items on the file (eg. the
  // episodes of a multi-episode file) keep theirs. Its id is carried as the asset's version id,
  // not as a db id: the caller announces the item, so the play count write must not as well.
  int idVersion{-1};
  if (type != MEDIA::TYPE::NONE && idMedia > 0)
  {
    idVersion = GetVideoVersionIdByPath(file);
    if (idVersion < 0)
      idVersion = GetVideoVersionId(stored.m_iFileId, idMedia, type);
  }
  if (idVersion >= 0)
  {
    stored.GetAssetInfo().SetVersionId(idVersion);
    stored.SetPlayCount(GetPlayCount(stored.m_iFileId, idVersion));
    stored.m_lastPlayed.SetFromDBDateTime(GetSingleValue(
        PrepareSQL("SELECT lastPlayed FROM videoversion WHERE idVersion=%i", idVersion)));
  }

  const int playCount{edit.playCount.value_or(stored.GetPlayCount())};
  const CDateTime lastPlayed{edit.lastPlayed.value_or(stored.m_lastPlayed)};
  if ((playCount != stored.GetPlayCount() || lastPlayed != stored.m_lastPlayed) &&
      !SetPlayCount(CFileItem(stored), playCount, lastPlayed).IsValid())
    return false;

  return !edit.resume ||
         SetResumePoint(file, edit.resume->position, edit.resume->total, idVersion);
}

bool CVideoDatabase::StoreEpisodesPlayState(int idShow, const PlayStateEdit& showEdit)
{
  if (!showEdit.playCount && !showEdit.lastPlayed)
    return true;

  // A show has no file of its own; its play count is its episodes'
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(StringUtils::Format("{}{}/-1/", VIDEO::DB_PATH::TVSHOW_TITLES, idShow)))
    return false;
  videoUrl.AddOption("tvshowid", idShow);

  CFileItemList episodes;
  if (!GetEpisodesByWhere(videoUrl.ToString(), Filter(), episodes))
    return false;

  for (const auto& episode : episodes)
  {
    if (!episode->HasVideoInfoTag())
      continue;

    if (const std::optional<PlayState> state{
            EpisodePlayState(showEdit, *episode->GetVideoInfoTag())};
        state && !SetPlayCount(*episode, state->playCount, state->lastPlayed).IsValid())
      return false;
  }
  return true;
}

bool CVideoDatabase::GetTvShowOfFolder(const std::string& path,
                                       CVideoInfoTag& details,
                                       CFileItem* item)
{
  const int idShow{GetTvShowId(path)};
  if (idShow < 0)
    return false;

  std::vector<std::string> folders;
  if (!GetPathsLinkedToTvShow(idShow, folders) ||
      std::ranges::none_of(folders, [&path](const std::string& folder)
                           { return URIUtils::PathEquals(folder, path, true); }))
    return false;

  if (!GetTvShowInfo(path, details, idShow, item))
    return false;

  // A show's details carry only the first of its folders
  details.m_strPath = path;
  return true;
}

int CVideoDatabase::SetDetailsForMovieSet(const CVideoInfoTag& details,
                                          const KODI::ART::Artwork& artwork,
                                          int idSet /* = -1 */)
{
  if (details.m_strTitle.empty())
    return -1;

  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    if (idSet < 0)
    {
      idSet = AddSet(details.m_strTitle, details.m_strPlot, "", details.m_strSortTitle);
      if (idSet < 0)
      {
        if (!inTransaction)
          RollbackTransaction();
        return -1;
      }
    }

    if (!SetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, artwork))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    // and insert the new row
    // Unlike AddSet, callers here always pass a tag loaded from the database,
    // so an untouched field keeps its current value.
    const std::string sql{PrepareSQL(
        "UPDATE `sets` SET strSet='%s', strOverview='%s', strSortSet='%s' WHERE idSet=%i",
        details.m_strTitle.c_str(), details.m_strPlot.c_str(), details.m_strSortTitle.c_str(),
        idSet)};
    m_pDS->exec(sql);

    if (!inTransaction)
      CommitTransaction();

    return idSet;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idSet);
  }
  if (!inTransaction)
    RollbackTransaction();
  return -1;
}

int CVideoDatabase::GetMatchingTvShow(const CVideoInfoTag& details) const
{
  // first try matching on uniqueid, then on title + year
  int id = -1;
  if (details.HasUniqueID())
  {
    //! @todo better handling when no default uniqueid is defined ("unknown" - legacy nfo)
    //! @todo loop through the non-default uniqueid when no match is found

    id = GetDbId(PrepareSQL("SELECT uniqueid.media_id FROM uniqueid "
                            "JOIN tvshow ON uniqueid.media_id=tvshow.idShow "
                            "WHERE uniqueid.media_type='%s' "
                            "AND uniqueid.value='%s' "
                            "AND uniqueid.type='%s' ",
                            NameOf(MEDIA::TYPE::TV_SHOW).c_str(), details.GetUniqueID().c_str(),
                            details.GetDefaultUniqueID().c_str()));
  }
  if (id < 0)
    id = GetDbId(PrepareSQL("SELECT idShow FROM tvshow WHERE c%02d='%s' AND c%02d='%s'",
                            VIDEODB_ID_TV_TITLE, details.m_strTitle.c_str(),
                            VIDEODB_ID_TV_PREMIERED, details.GetPremiered().GetAsDBDate().c_str()));
  return id;
}

int CVideoDatabase::SetDetailsForTvShow(const std::vector<std::string>& paths,
                                        CVideoInfoTag& details,
                                        const KODI::ART::Artwork& artwork,
                                        const KODI::ART::SeasonsArtwork& seasonArt,
                                        int idTvShow /*= -1 */)
{

  /*
   The steps are as follows.
   1. Check if the tvshow is found on any of the given paths.  If found, we have the show id.
   2. Search for a matching show.  If found, we have the show id.
   3. If we don't have the id, add a new show.
   4. Add the paths to the show.
   5. Add details for the show.
   */

  if (idTvShow < 0)
  {
    for (const auto& path : paths)
    {
      idTvShow = GetTvShowId(path);
      if (idTvShow > -1)
        break;
    }
  }
  if (idTvShow < 0)
    idTvShow = GetMatchingTvShow(details);
  if (idTvShow < 0)
  {
    idTvShow = AddTvShow();
    if (idTvShow < 0)
      return -1;
  }

  // add any paths to the tvshow
  for (const auto& path : paths)
    AddPathToTvShow(idTvShow, path, details.m_dateAdded);

  // In a caller's transaction, which rolls back a show whose details couldn't be written
  if (!UpdateDetailsForTvShow(idTvShow, details, artwork, seasonArt))
    return -1;

  return idTvShow;
}

bool CVideoDatabase::UpdateDetailsForTvShow(int idTvShow,
                                            CVideoInfoTag& details,
                                            const KODI::ART::Artwork& artwork,
                                            const KODI::ART::SeasonsArtwork& seasonArt)
{
  const bool inTransaction{m_pDB->in_transaction()};

  if (!inTransaction)
    BeginTransaction();

  DeleteDetailsForTvShow(idTvShow);

  AddCast(idTvShow, MEDIA::TYPE::TV_SHOW, details.m_cast);
  AddLinksToItem(idTvShow, MEDIA::TYPE::TV_SHOW, "genre", details.m_genre);
  AddLinksToItem(idTvShow, MEDIA::TYPE::TV_SHOW, "studio", details.m_studio);
  AddLinksToItem(idTvShow, MEDIA::TYPE::TV_SHOW, "tag", details.m_tags);
  AddActorLinksToItem(idTvShow, MEDIA::TYPE::TV_SHOW, "director", details.m_director);

  // add ratings
  details.m_iIdRating =
      AddRatings(idTvShow, MEDIA::TYPE::TV_SHOW, details.m_ratings, details.GetDefaultRating());

  // add unique ids
  details.m_iIdUniqueID = AddUniqueIDs(idTvShow, MEDIA::TYPE::TV_SHOW, details);

  // add "all seasons" - the rest are added in SetDetailsForEpisode
  if (AddSeason(idTvShow, -1) == -1)
  {
    if (!inTransaction)
      RollbackTransaction();
    return false;
  }

  // add any season
  for (const auto& [seasonNumber, seasonDetails] : details.m_seasons)
  {
    // make sure the named season exists
    const int seasonId =
        AddSeason(idTvShow, seasonNumber, seasonDetails.m_name, seasonDetails.m_plot);
    if (seasonId == -1)
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }

    // get any existing details for the named season
    CVideoInfoTag season;
    if (!GetSeasonInfo(seasonId, season, nullptr, false) ||
        (season.m_strSortTitle == seasonDetails.m_name && season.m_strPlot == seasonDetails.m_plot))
      continue;

    season.SetSortTitle(seasonDetails.m_name);
    season.m_strPlot = seasonDetails.m_plot;

    if (SetDetailsForSeason(season, KODI::ART::Artwork(), idTvShow, seasonId) == -1)
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }
  }

  if (!SetArtForItem(idTvShow, MEDIA::TYPE::TV_SHOW, artwork))
  {
    if (!inTransaction)
      RollbackTransaction();
    return false;
  }

  for (const auto& [seasonNumber, art] : seasonArt)
  {
    int idSeason = AddSeason(idTvShow, seasonNumber);
    if (idSeason > -1 && !SetArtForItem(idSeason, MEDIA::TYPE::SEASON, art))
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }
  }

  // and update the row
  std::string sql = "UPDATE tvshow SET " + GetValueString(details, VIDEODB_ID_TV_MIN, VIDEODB_ID_TV_MAX, DbTvShowOffsets);
  if (details.m_iUserRating > 0 && details.m_iUserRating < 11)
    sql += PrepareSQL(", userrating = %i", details.m_iUserRating);
  else
    sql += ", userrating = NULL";
  if (details.GetDuration() > 0)
    sql += PrepareSQL(", duration = %i", details.GetDuration());
  else
    sql += ", duration = NULL";
  {
    const std::string& lang{details.GetOriginalLanguage().ToString()};
    if (lang.size() > 0)
      sql += PrepareSQL(", originalLanguage = '%s'", lang.c_str());
    else
      sql += ", originalLanguage = NULL";
  }

  if (!details.m_strTagLine.empty())
    sql += PrepareSQL(", tagLine = '%s'", details.m_strTagLine.c_str());
  else
    sql += ", tagLine = NULL";

  sql += PrepareSQL(" WHERE idShow=%i", idTvShow);
  if (ExecuteQuery(sql))
  {
    if (!inTransaction)
      CommitTransaction();
    return true;
  }
  if (!inTransaction)
    RollbackTransaction();
  return false;
}

int CVideoDatabase::SetDetailsForSeason(const CVideoInfoTag& details,
                                        const KODI::ART::Artwork& artwork,
                                        int idShow,
                                        int idSeason /* = -1 */)
{
  if (idShow < 0 || details.m_iSeason < -1)
    return -1;

  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    if (idSeason < 0)
    {
      idSeason = AddSeason(idShow, details.m_iSeason);
      if (idSeason < 0)
      {
        if (!inTransaction)
          RollbackTransaction();
        return -1;
      }
    }

    if (!SetArtForItem(idSeason, MEDIA::TYPE::SEASON, artwork))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    // and insert the new row
    std::string sql = PrepareSQL("UPDATE seasons SET season = %i", details.m_iSeason);

    if (!details.m_strSortTitle.empty())
      sql += PrepareSQL(", name = '%s'", details.m_strSortTitle.c_str());

    if (details.m_iUserRating > 0 && details.m_iUserRating < 11)
      sql += PrepareSQL(", userrating = %i", details.m_iUserRating);
    else
      sql += ", userrating = NULL";

    if (!details.m_strPlot.empty())
      sql += PrepareSQL(", plot = '%s'", details.m_strPlot.c_str());

    sql += PrepareSQL(" WHERE idSeason = %i", idSeason);
    m_pDS->exec(sql);

    if (!inTransaction)
      CommitTransaction();

    return idSeason;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idSeason);
  }
  if (!inTransaction)
    RollbackTransaction();
  return -1;
}

int CVideoDatabase::SetFileForMedia(const std::string& fileAndPath,
                                    VideoDbContentType type,
                                    int mediaId,
                                    const FileRecord& oldFile,
                                    int idVersion /* = -1 */)
{
  if ((mediaId < 0 && type != VideoDbContentType::UNKNOWN) || oldFile.m_idFile < 0)
    return -1;

  // a library item's vfs path is stored on its container, which is shared, so its own state is
  // kept
  const int newIdFile{AddOrUpdateFile(fileAndPath, "", oldFile,
                                      GetPhysicalPath(fileAndPath) == fileAndPath
                                          ? FileExistsAction::ACTION_UPDATE
                                          : FileExistsAction::ACTION_NONE,
                                      true)};
  if (newIdFile < 0)
    return -1;

  switch (type)
  {
    using enum VideoDbContentType;

    case MOVIES:
      return SetFileForMovie(fileAndPath, mediaId, oldFile.m_idFile, newIdFile, idVersion);
    case EPISODES:
      return SetFileForEpisode(fileAndPath, mediaId, oldFile.m_idFile, newIdFile);
    case UNKNOWN:
      // Used for removable blurays
      return SetFileForUnknown(fileAndPath, oldFile.m_idFile, newIdFile);
    default:
      CLog::LogF(LOGDEBUG, "unsupported media type {}", type);
      return -1;
  }
}

int CVideoDatabase::SetFileForEpisode(const std::string& fileAndPath,
                                      int idEpisode,
                                      int oldIdFile,
                                      int newIdFile)
{
  assert(m_pDB->in_transaction());

  if (newIdFile < 0)
    return -1;

  try
  {
    const std::string filePath{GetVersionFilePath(fileAndPath)};

    const int idVersion{GetVideoVersionId(oldIdFile, idEpisode, MEDIA::TYPE::EPISODE)};
    if (newIdFile == oldIdFile)
    {
      // same physical container: only the episode's vfs path changes, cleared when
      // reverting to the container base
      m_pDS->exec(PrepareSQL("UPDATE videoversion SET filePath='%s' WHERE idFile=%i AND "
                             "media_type='%s' AND idMedia=%i",
                             filePath.c_str(), oldIdFile, NameOf(MEDIA::TYPE::EPISODE).c_str(),
                             idEpisode));
      if (!filePath.empty() && idVersion >= 0)
        AdoptPathState(filePath, newIdFile, idVersion);
      return newIdFile;
    }

    // when the old file is shared with other media items, only this version's rows move with it
    if (idVersion < 0)
    {
      CLog::LogF(LOGDEBUG, "no version of episode {} found on file {} - not retargeting",
                 idEpisode, oldIdFile);
      return -1;
    }
    const bool exclusive{GetVideoVersionIdByFile(oldIdFile) == idVersion};
    const std::string versionScope{exclusive ? ""
                                             : PrepareSQL(" AND idVersion=%i", idVersion)};

    m_pDS->exec(
        PrepareSQL("UPDATE episode SET idFile=%i WHERE idEpisode=%i", newIdFile, idEpisode));
    m_pDS->exec(PrepareSQL("UPDATE videoversion SET idFile=%i, filePath='%s' WHERE idFile=%i AND "
                           "media_type='%s' AND idMedia=%i",
                           newIdFile, filePath.c_str(), oldIdFile,
                           NameOf(MEDIA::TYPE::EPISODE).c_str(), idEpisode));
    // adopt bookmarks written against the new file before its version row existed; a vfs path's
    // are on its own row, the container's are the container's
    if (filePath.empty())
      m_pDS->exec(PrepareSQL(
          "UPDATE bookmark SET idVersion=%i WHERE idFile=%i AND idVersion IS NULL AND type=%i",
          idVersion, newIdFile, CBookmark::RESUME));
    // playback has already written the new file's resume point
    m_pDS->exec(PrepareSQL("DELETE FROM bookmark WHERE idFile=%i AND type=%i", oldIdFile,
                           CBookmark::RESUME) +
                versionScope);
    m_pDS->exec(PrepareSQL("UPDATE bookmark SET idFile=%i WHERE idFile=%i", newIdFile, oldIdFile) +
                versionScope);
    // the version's own stream details move with it; unowned fallback rows follow only when
    // the old file holds nothing else and the new file has no fallback of its own
    m_pDS->exec(PrepareSQL(
        "UPDATE streamdetails SET idFile=%i WHERE idFile=%i AND idVersion=%i AND NOT EXISTS "
        "(SELECT 1 FROM (SELECT 1 FROM streamdetails WHERE idFile=%i AND idVersion=%i) AS sd)",
        newIdFile, oldIdFile, idVersion, newIdFile, idVersion));
    if (exclusive)
      m_pDS->exec(PrepareSQL(
          "UPDATE streamdetails SET idFile=%i WHERE idFile=%i AND idVersion IS NULL AND NOT "
          "EXISTS (SELECT 1 FROM (SELECT 1 FROM streamdetails WHERE idFile=%i AND idVersion IS "
          "NULL) AS sd)",
          newIdFile, oldIdFile, newIdFile));
    m_pDS->exec(PrepareSQL("UPDATE settings SET idFile=%i WHERE idFile=%i", newIdFile, oldIdFile) +
                versionScope);
    if (!filePath.empty())
      AdoptPathState(filePath, newIdFile, idVersion);
    return DeleteFile(oldIdFile) ? newIdFile : -1;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, " idFile {}, fileAndPath {}, idEpisode {}, oldIdFile {} - failed",
               newIdFile, fileAndPath, idEpisode, oldIdFile);
  }
  return -1;
}

int CVideoDatabase::SetFileForMovie(const std::string& fileAndPath,
                                    int idMovie,
                                    int oldIdFile,
                                    int newIdFile,
                                    int idVersion /* = -1 */)
{
  assert(m_pDB->in_transaction());

  if (newIdFile < 0)
    return -1;

  try
  {
    const std::string filePath{GetVersionFilePath(fileAndPath)};

    // the version being retargeted; the movie's default version when the caller
    // does not know which one it is
    if (idVersion < 0)
      idVersion = GetDbId(PrepareSQL("SELECT idVersion FROM videoversion WHERE idFile=%i AND "
                                     "media_type='movie' AND idMedia=%i AND isDefault=1",
                                     oldIdFile, idMovie));
    if (idVersion < 0)
    {
      CLog::LogF(LOGDEBUG, "no version of movie {} found on file {} - not retargeting", idMovie,
                 oldIdFile);
      return -1;
    }

    // The file played may already be a version of the movie in its own right
    // eg. selecting a known version playlist through the bluray menu
    // Only a version of this same movie is adopted
    const std::string guard{
        !filePath.empty()
            ? PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE filePath='%s' AND "
                         "media_type='movie' AND idMedia=%i AND itemType=%i AND idVersion<>%i",
                         filePath.c_str(), idMovie, static_cast<int>(VideoAssetType::VERSION),
                         idVersion)
            : PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE idFile=%i AND filePath='' AND "
                         "media_type='movie' AND idMedia=%i AND itemType=%i AND idVersion<>%i",
                         newIdFile, idMovie, static_cast<int>(VideoAssetType::VERSION),
                         idVersion)};
    if (GetSingleValueInt(guard) > 0)
    {
      CLog::LogF(LOGDEBUG,
                 "File {} ({}) is already a version of movie {} - keeping both it and "
                 "file {}",
                 newIdFile, CURL::GetRedacted(fileAndPath), idMovie, oldIdFile);
      return newIdFile;
    }

    // a playlist held by another item or an extra is not taken over
    if (!filePath.empty() &&
        GetSingleValueInt(PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE filePath='%s' AND "
                                     "idVersion<>%i",
                                     filePath.c_str(), idVersion)) > 0)
      return -1;

    if (newIdFile == oldIdFile)
    {
      // same physical container: only the version's vfs path changes
      m_pDS->exec(PrepareSQL("UPDATE videoversion SET filePath='%s' WHERE idVersion=%i",
                             filePath.c_str(), idVersion));
      if (!filePath.empty())
        AdoptPathState(filePath, newIdFile, idVersion);
      return newIdFile;
    }

    // when the old file is shared with other media items, only this version's rows move with it
    const bool exclusive{GetVideoVersionIdByFile(oldIdFile) == idVersion};
    const std::string versionScope{exclusive ? ""
                                             : PrepareSQL(" AND idVersion=%i", idVersion)};

    // the movie table's file id points at the default version's physical file
    if (IsDefaultVideoVersion(idVersion))
      m_pDS->exec(PrepareSQL("UPDATE movie SET idFile=%i WHERE idFile=%i AND idMovie=%i", newIdFile,
                             oldIdFile, idMovie));
    m_pDS->exec(PrepareSQL("UPDATE videoversion SET idFile=%i, filePath='%s' WHERE idVersion=%i",
                           newIdFile, filePath.c_str(), idVersion));
    // adopt bookmarks written against the new file before its version row existed; a vfs path's
    // are on its own row, the container's are the container's
    if (filePath.empty())
      m_pDS->exec(
          PrepareSQL("UPDATE bookmark SET idVersion=%i WHERE idFile=%i AND idVersion IS NULL AND "
                     "type=%i",
                     idVersion, newIdFile, CBookmark::RESUME));
    // playback has already written the new file's resume point
    m_pDS->exec(PrepareSQL("DELETE FROM bookmark WHERE idFile=%i AND type=%i", oldIdFile,
                           CBookmark::RESUME) +
                versionScope);
    m_pDS->exec(PrepareSQL("UPDATE bookmark SET idFile=%i WHERE idFile=%i", newIdFile, oldIdFile) +
                versionScope);
    // the version's own stream details move with it; unowned fallback rows follow only when
    // the old file holds nothing else and the new file has no fallback of its own
    m_pDS->exec(PrepareSQL(
        "UPDATE streamdetails SET idFile=%i WHERE idFile=%i AND idVersion=%i AND NOT EXISTS "
        "(SELECT 1 FROM (SELECT 1 FROM streamdetails WHERE idFile=%i AND idVersion=%i) AS sd)",
        newIdFile, oldIdFile, idVersion, newIdFile, idVersion));
    if (exclusive)
      m_pDS->exec(PrepareSQL(
          "UPDATE streamdetails SET idFile=%i WHERE idFile=%i AND idVersion IS NULL AND NOT "
          "EXISTS (SELECT 1 FROM (SELECT 1 FROM streamdetails WHERE idFile=%i AND idVersion IS "
          "NULL) AS sd)",
          newIdFile, oldIdFile, newIdFile));
    m_pDS->exec(PrepareSQL("UPDATE settings SET idFile=%i WHERE idFile=%i", newIdFile, oldIdFile) +
                versionScope);
    if (!filePath.empty())
      AdoptPathState(filePath, newIdFile, idVersion);

    return DeleteFile(oldIdFile) ? newIdFile : -1;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, " idFile {}, fileAndPath {}, idMovie {}, oldIdFile {} - failed", newIdFile,
               fileAndPath, idMovie, oldIdFile);
  }
  return -1;
}

int CVideoDatabase::SetFileForUnknown(const std::string& fileAndPath, int oldIdFile, int newIdFile)
{
  assert(m_pDB->in_transaction());

  if (newIdFile < 0)
    return -1;

  if (newIdFile == oldIdFile)
    return newIdFile; // Nothing to do, and the file must not be deleted below

  try
  {
    // the whole container moved: repoint its version rows and rebase their vfs paths
    if (URIUtils::IsBlurayPath(fileAndPath))
    {
      const std::string newBase{URIUtils::GetBlurayPlaylistPath(fileAndPath)};
      m_pDS->query(
          PrepareSQL("SELECT idVersion, filePath FROM videoversion WHERE idFile=%i", oldIdFile));
      std::vector<std::pair<int, std::string>> versions;
      while (!m_pDS->eof())
      {
        versions.emplace_back(m_pDS->fv(0).get_asInt(), m_pDS->fv(1).get_asString());
        m_pDS->next();
      }
      m_pDS->close();
      for (const auto& [idVersion, versionFilePath] : versions)
      {
        const std::string newFilePath{
            versionFilePath.empty()
                ? ""
                : URIUtils::AddFileToFolder(newBase, URIUtils::GetFileName(versionFilePath))};
        m_pDS->exec(
            PrepareSQL("UPDATE videoversion SET idFile=%i, filePath='%s' WHERE idVersion=%i",
                       newIdFile, newFilePath.c_str(), idVersion));
      }
    }
    else
      m_pDS->exec(
          PrepareSQL("UPDATE videoversion SET idFile=%i WHERE idFile=%i", newIdFile, oldIdFile));

    m_pDS->exec(
        PrepareSQL("UPDATE streamdetails SET idFile=%i WHERE idFile=%i AND NOT EXISTS (SELECT 1 "
                   "FROM streamdetails WHERE idFile=%i)",
                   newIdFile, oldIdFile, newIdFile));
    m_pDS->exec(PrepareSQL("UPDATE settings SET idFile=%i WHERE idFile=%i", newIdFile, oldIdFile));

    return DeleteFile(oldIdFile) ? newIdFile : -1;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, " idFile {}, fileAndPath {}, oldIdFile {} - failed", newIdFile,
               fileAndPath, oldIdFile);
  }
  return -1;
}

bool CVideoDatabase::DeleteFile(int idFile)
{
  if (idFile < 0)
    return false;

  try
  {
    // First check no other references to file (eg. other episodes, other versions of a movie
    // or another media item sharing the physical container)
    std::string sql{PrepareSQL("SELECT idFile FROM movie WHERE idFile = %i "
                               "UNION SELECT idFile FROM episode WHERE idFile = %i "
                               "UNION SELECT idFile FROM musicvideo WHERE idFile = %i "
                               "UNION SELECT idFile FROM videoversion WHERE idFile = %i",
                               idFile, idFile, idFile, idFile)};
    m_pDS->query(sql);
    const bool referenced{!m_pDS->eof()};
    m_pDS->close();
    if (!referenced)
    {
      const int idPath{GetDbId(PrepareSQL("SELECT idPath FROM files WHERE idFile = %i", idFile))};

      // Associated bookmarks and streamdetails deleted by delete trigger
      sql = PrepareSQL("DELETE FROM files WHERE idFile = %i", idFile);
      m_pDS->exec(sql);
      // not LogF: winbase.h rewrites DeleteFile to DeleteFileW, and so the name it would print
      CLog::Log(LOGDEBUG, "CVideoDatabase::DeleteFile: Removed file id {}", idFile);

      // The folder a container was found in - a disc's BDMV directory above all - is of no
      // use once the last file in it is gone, and the cleaner only reaches such a row when
      // its parent has gone too. A path describing a source, holding a scan hash, or named
      // by another row is left alone; the same conditions the cleaner applies.
      if (idPath >= 0)
      {
        sql = StringUtils::Format(
            "DELETE FROM path WHERE idPath = {0} "
            "AND (strContent IS NULL OR strContent = '') "
            "AND (strSettings IS NULL OR strSettings = '') "
            "AND (strHash IS NULL OR strHash = '') "
            "AND (exclude IS NULL OR exclude != 1) "
            "AND NOT EXISTS (SELECT 1 FROM files WHERE idPath = {0}) "
            // the derived table keeps MySQL from rejecting the self reference (#5007)
            "AND NOT EXISTS (SELECT 1 FROM (SELECT idParentPath FROM path) AS child "
            "WHERE child.idParentPath = {0}) "
            "AND NOT EXISTS (SELECT 1 FROM tvshowlinkpath WHERE idPath = {0}) "
            "AND NOT EXISTS (SELECT 1 FROM movie WHERE c{1:02} = {0}) "
            "AND NOT EXISTS (SELECT 1 FROM episode WHERE c{2:02} = {0}) "
            "AND NOT EXISTS (SELECT 1 FROM musicvideo WHERE c{3:02} = {0})",
            idPath, VIDEODB_ID_PARENTPATHID, VIDEODB_ID_EPISODE_PARENTPATHID,
            VIDEODB_ID_MUSICVIDEO_PARENTPATHID);
        m_pDS->exec(sql);
      }
    }
    else
      CLog::Log(LOGDEBUG, "CVideoDatabase::DeleteFile: File id {} is still referenced - kept",
                idFile);
    return true;
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "CVideoDatabase::DeleteFile: ({}) failed", idFile);
  }
  return false;
}

int CVideoDatabase::SetDetailsForEpisode(CVideoInfoTag& details,
                                         const KODI::ART::Artwork& artwork,
                                         int idShow,
                                         int idEpisode /* = -1 */)
{
  const auto filePath = details.GetPath();
  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    if (idEpisode < 0)
      idEpisode = GetEpisodeId(filePath);

    if (idEpisode > 0)
      DeleteEpisode(idEpisode, true); // true to keep the table entry
    else
    {
      // only add a new episode if we don't already have a valid idEpisode
      // (DeleteEpisode is called with bKeepId == true so the episode won't
      // be removed from the episode table)
      idEpisode = AddNewEpisode(idShow, details);
      if (idEpisode < 0)
      {
        if (!inTransaction)
          RollbackTransaction();
        return -1;
      }
    }

    // update dateadded if it's set
    if (details.m_dateAdded.IsValid())
      UpdateFileDateAdded(details);

    AddCast(idEpisode, MEDIA::TYPE::EPISODE, details.m_cast);
    AddActorLinksToItem(idEpisode, MEDIA::TYPE::EPISODE, "director", details.m_director);
    AddActorLinksToItem(idEpisode, MEDIA::TYPE::EPISODE, "writer", details.m_writingCredits);

    // add ratings
    details.m_iIdRating =
        AddRatings(idEpisode, MEDIA::TYPE::EPISODE, details.m_ratings, details.GetDefaultRating());

    // add unique ids
    details.m_iIdUniqueID = AddUniqueIDs(idEpisode, MEDIA::TYPE::EPISODE, details);

    const int fileId{GetAndFillFileId(details)};
    int detailsVersionId{GetVideoVersionIdByPath(details.GetPath())};
    if (detailsVersionId < 0)
      detailsVersionId = GetVideoVersionId(fileId, idEpisode, MEDIA::TYPE::EPISODE);
    if (details.HasStreamDetails() &&
        !SetStreamDetailsForFileId(details.m_streamDetails, fileId, detailsVersionId))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    if (details.HasContentGeometry())
      SetContentGeometry(GetAndFillFileId(details), details.m_contentGeometry.Get());

    // ensure we have this season already added
    int idSeason = AddSeason(idShow, details.m_iSeason);

    if (!SetArtForItem(idEpisode, MEDIA::TYPE::EPISODE, artwork))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    // Update all non-key fields of the episode record
    std::string sql = "UPDATE episode SET " + GetValueString(details, VIDEODB_ID_EPISODE_MIN, VIDEODB_ID_EPISODE_MAX, DbEpisodeOffsets);
    if (details.m_iUserRating > 0 && details.m_iUserRating < 11)
      sql += PrepareSQL(", userrating = %i", details.m_iUserRating);
    else
      sql += ", userrating = NULL";
    sql += PrepareSQL(", idSeason = %i", idSeason);
    sql += PrepareSQL(" where idEpisode=%i", idEpisode);
    m_pDS->exec(sql);

    if (!inTransaction)
      CommitTransaction();

    return idEpisode;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
  if (!inTransaction)
    RollbackTransaction();
  return -1;
}

int CVideoDatabase::GetSeasonId(int showID, int season) const
{
  std::string sql = PrepareSQL("idShow=%i AND season=%i", showID, season);
  std::string id = GetSingleValue("seasons", "idSeason", sql);
  if (id.empty())
    return -1;
  return std::atoi(id.c_str());
}

int CVideoDatabase::AddSeason(int showID,
                              int season,
                              const std::string& name /* = "" */,
                              const std::string& plot /* = "" */)
{
  int seasonId = GetSeasonId(showID, season);
  if (seasonId < 0 && ExecuteQuery(PrepareSQL("INSERT INTO seasons (idShow, season, name, plot) "
                                              "VALUES (%i, %i, '%s', '%s')",
                                              showID, season, name.c_str(), plot.c_str())))
    seasonId = static_cast<int>(m_pDS->lastinsertid());

  return seasonId;
}

int CVideoDatabase::SetDetailsForMusicVideo(CVideoInfoTag& details,
                                            const KODI::ART::Artwork& artwork,
                                            int idMVideo /* = -1 */)
{
  const auto filePath = details.GetPath();
  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    if (idMVideo < 0)
      idMVideo = GetMusicVideoId(filePath);

    if (idMVideo > -1)
      DeleteMusicVideo(idMVideo, true); // Keep id
    else
    {
      // only add a new musicvideo if we don't already have a valid idMVideo
      // (DeleteMusicVideo is called with bKeepId == true so the musicvideo won't
      // be removed from the musicvideo table)
      idMVideo = AddNewMusicVideo(details);
      if (idMVideo < 0)
      {
        if (!inTransaction)
          RollbackTransaction();
        return -1;
      }
    }

    // update dateadded if it's set
    if (details.m_dateAdded.IsValid())
      UpdateFileDateAdded(details);

    AddCast(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, details.m_cast);
    AddActorLinksToItem(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, "actor", details.m_artist);
    AddActorLinksToItem(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, "director", details.m_director);
    AddLinksToItem(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, "genre", details.m_genre);
    AddLinksToItem(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, "studio", details.m_studio);
    AddLinksToItem(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, "tag", details.m_tags);

    // add unique ids
    details.m_iIdUniqueID = UpdateUniqueIDs(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, details);

    const int fileId{GetAndFillFileId(details)};
    int detailsVersionId{GetVideoVersionIdByPath(details.GetPath())};
    if (detailsVersionId < 0)
      detailsVersionId = GetVideoVersionId(fileId, idMVideo, MEDIA::TYPE::MUSIC_VIDEO);
    if (details.HasStreamDetails() &&
        !SetStreamDetailsForFileId(details.m_streamDetails, fileId, detailsVersionId))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    if (details.HasContentGeometry())
      SetContentGeometry(GetAndFillFileId(details), details.m_contentGeometry.Get());

    if (!SetArtForItem(idMVideo, MEDIA::TYPE::MUSIC_VIDEO, artwork))
    {
      if (!inTransaction)
        RollbackTransaction();
      return -1;
    }

    // update our movie table (we know it was added already above)
    // and insert the new row
    std::string sql = "UPDATE musicvideo SET " + GetValueString(details, VIDEODB_ID_MUSICVIDEO_MIN, VIDEODB_ID_MUSICVIDEO_MAX, DbMusicVideoOffsets);
    if (details.m_iUserRating > 0 && details.m_iUserRating < 11)
      sql += PrepareSQL(", userrating = %i", details.m_iUserRating);
    else
      sql += ", userrating = NULL";
    if (details.HasPremiered())
      sql += PrepareSQL(", premiered = '%s'", details.GetPremiered().GetAsDBDate().c_str());
    else
      sql += PrepareSQL(", premiered = '%i'", details.GetYear());
    sql += PrepareSQL(" where idMVideo=%i", idMVideo);
    m_pDS->exec(sql);

    if (!inTransaction)
      CommitTransaction();

    return idMVideo;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
  if (!inTransaction)
    RollbackTransaction();
  return -1;
}

bool CVideoDatabase::SetStreamDetailsForFile(const CStreamDetails& details,
                                             const std::string& strFileNameAndPath,
                                             int idVersion /*= -1*/)
{
  // AddFile checks to make sure the file isn't already in the DB first
  int idFile = GetPlayedFileId(strFileNameAndPath, idVersion, -1, true);
  if (idFile < 0)
    return false;
  if (idVersion < 0)
    idVersion = GetVideoVersionIdByPath(strFileNameAndPath);
  if (idVersion < 0 && !IsVfsMediaPath(strFileNameAndPath))
    idVersion = GetVideoVersionIdByFile(idFile);
  return SetStreamDetailsForFileId(details, idFile, idVersion);
}

bool CVideoDatabase::SetStreamDetailsForFileId(const CStreamDetails& details,
                                               int idFile,
                                               int idVersion /*= -1*/)
{
  if (idFile < 0)
    return false;

  try
  {
    // scoped to this version's own rows: the unowned rows remain the file's
    if (idVersion >= 0)
      m_pDS->exec(PrepareSQL("DELETE FROM streamdetails WHERE idFile = %i AND idVersion = %i",
                             idFile, idVersion));
    else
      m_pDS->exec(
          PrepareSQL("DELETE FROM streamdetails WHERE idFile = %i AND idVersion IS NULL", idFile));

    const std::string idVersionValue{idVersion >= 0 ? std::to_string(idVersion) : "NULL"};

    for (int i = 1; i <= details.GetVideoStreamCount(); i++)
    {
      m_pDS->exec(PrepareSQL(
          "INSERT INTO streamdetails "
          "(idFile, iStreamType, strVideoCodec, fVideoAspect, iVideoWidth, iVideoHeight, "
          "iVideoDuration, strStereoMode, strVideoLanguage, strHdrType, strHdrDetail, iSource, "
          "iVersion, idVersion) "
          "VALUES (%i,%i,'%s',%f,%i,%i,%i,'%s','%s','%s','%s',%i,%i,%s)",
          idFile, static_cast<int>(CStreamDetail::VIDEO), details.GetVideoCodec(i).c_str(),
          static_cast<double>(details.GetVideoAspect(i)), details.GetVideoWidth(i),
          details.GetVideoHeight(i), details.GetVideoDuration(i), details.GetStereoMode(i).c_str(),
          details.GetVideoLanguage(i).ToString().c_str(), details.GetVideoHdrType(i).c_str(),
          details.GetVideoHdrDetail(i).c_str(),
          static_cast<int>(details.GetSource(CStreamDetail::VIDEO, i)),
          details.GetVersion(CStreamDetail::VIDEO, i), idVersionValue.c_str()));
    }
    for (int i = 1; i <= details.GetAudioStreamCount(); i++)
    {
      m_pDS->exec(PrepareSQL(
          "INSERT INTO streamdetails "
          "(idFile, iStreamType, strAudioCodec, iAudioChannels, "
          "strAudioLanguage, iSource, iVersion, iFlags, idVersion) "
          "VALUES (%i,%i,'%s',%i,'%s',%i, %i, %i, %s)",
          idFile, static_cast<int>(CStreamDetail::AUDIO), details.GetAudioCodec(i).c_str(),
          details.GetAudioChannels(i), details.GetAudioLanguage(i).ToString().c_str(),
          static_cast<int>(details.GetSource(CStreamDetail::AUDIO, i)),
          details.GetVersion(CStreamDetail::AUDIO, i), static_cast<int>(details.GetAudioFlags(i)),
          idVersionValue.c_str()));
    }
    for (int i = 1; i <= details.GetSubtitleStreamCount(); i++)
    {
      m_pDS->exec(PrepareSQL("INSERT INTO streamdetails "
                             "(idFile, iStreamType, strSubtitleLanguage, iSource, iVersion, "
                             "iFlags, idVersion) "
                             "VALUES (%i,%i,'%s',%i, %i, %i, %s)",
                             idFile, static_cast<int>(CStreamDetail::SUBTITLE),
                             details.GetSubtitleLanguage(i).ToString().c_str(),
                             static_cast<int>(details.GetSource(CStreamDetail::SUBTITLE, i)),
                             details.GetVersion(CStreamDetail::SUBTITLE, i),
                             static_cast<int>(details.GetSubtitleFlags(i)),
                             idVersionValue.c_str()));
    }

    // update the runtime information, if empty
    if (details.GetVideoDuration())
    {
      static const std::vector<std::tuple<std::string, std::string, int>> tables{
          {"movie", "idMovie", VIDEODB_ID_RUNTIME},
          {"episode", "idEpisode", VIDEODB_ID_EPISODE_RUNTIME},
          {"musicvideo", "idMVideo", VIDEODB_ID_MUSICVIDEO_RUNTIME}};

      for (const auto& [type, idColumn, id] : tables)
      {
        std::string sql = PrepareSQL("update %s set c%02d=%d where idFile=%d and c%02d=''",
                                     type.c_str(), id, details.GetVideoDuration(), idFile, id);
        // an owned write describes one version: only its own item's runtime is filled;
        // an unowned write is the file-level fallback and fills every item on the file
        if (idVersion >= 0)
          sql += PrepareSQL(" and %s in (SELECT idMedia FROM videoversion WHERE idVersion=%i AND "
                            "media_type='%s')",
                            idColumn.c_str(), idVersion, type.c_str());
        m_pDS->exec(sql);
      }
    }
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idFile);
  }
  return false;
}

std::vector<DiscPlaylist> CVideoDatabase::GetPlaylistsByPath(const std::string& path)
{
  std::vector<DiscPlaylist> playlists{};

  try
  {
    if (!m_pDB || !m_pDS)
      return playlists;

    // playlists known to the library are the vfs paths of version rows under the disc's
    // playlist path (SUBSTR rather than LIKE: encoded paths contain % characters)
    const std::string strSQL{PrepareSQL(
        "SELECT vv.filePath, vv.idFile, vv.idMedia, vv.media_type, vv.itemType, files.dateAdded, "
        "episode.c%02d AS episodeSeason, episode.c%02d AS episodeNumber, vv.idVersion "
        "FROM videoversion vv "
        "JOIN files ON files.idFile=vv.idFile "
        "LEFT JOIN episode ON episode.idEpisode=vv.idMedia AND vv.media_type='%s' "
        "WHERE SUBSTR(vv.filePath,1,%i)='%s'",
        VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_EPISODE_EPISODE,
        NameOf(MEDIA::TYPE::EPISODE).c_str(),
        static_cast<int>(StringUtils::utf8_strlen(path.c_str())), path.c_str())};
    m_pDS->query(strSQL);

    while (!m_pDS->eof())
    {
      std::string filename{URIUtils::GetFileName(m_pDS->fv(0).get_asString())};
      if (StringUtils::EndsWithNoCase(filename, ".mpls"))
      {
        const std::string mediaType{m_pDS->fv(3).get_asString()};
        CDateTime dateAdded;
        dateAdded.SetFromDBDateTime(m_pDS->fv(5).get_asString());
        filename.erase(filename.size() - 5); // remove extension
        if (filename.size() == 5)
        {
          if (mediaType == NameOf(MEDIA::TYPE::EPISODE))
          {
            const std::string title{StringUtils::Format(
                "S{:02}E{:02}", m_pDS->fv(6).get_asInt(), m_pDS->fv(7).get_asInt())};
            playlists.emplace_back(DiscPlaylist{.playlist = std::stoi(filename),
                                                .idFile = m_pDS->fv(1).get_asInt(),
                                                .mediaType = VideoDbContentType::EPISODES,
                                                .idMedia = m_pDS->fv(2).get_asInt(),
                                                .idVersion = m_pDS->fv(8).get_asInt(),
                                                .title = title,
                                                .dateAdded = dateAdded});
          }
          else if (mediaType == NameOf(MEDIA::TYPE::MOVIE))
          {
            playlists.emplace_back(
                DiscPlaylist{.playlist = std::stoi(filename),
                             .idFile = m_pDS->fv(1).get_asInt(),
                             .mediaType = VideoDbContentType::MOVIES,
                             .idMedia = m_pDS->fv(2).get_asInt(),
                             .idVersion = m_pDS->fv(8).get_asInt(),
                             .itemType = static_cast<VideoAssetType>(m_pDS->fv(4).get_asInt()),
                             .dateAdded = dateAdded});
          }
        }
      }
      m_pDS->next();
    }
    m_pDS->close();

    return playlists;
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "failed - path {} - error {}", path, e.what());
  }
  return {};
}

//********************************************************************************************************************************
void CVideoDatabase::GetFilePathById(int idMovie, std::string& filePath, VideoDbContentType iType)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (idMovie < 0) return ;

    std::string strSQL;
    if (iType == VideoDbContentType::MOVIES)
      strSQL = PrepareSQL(
          "SELECT path.strPath, files.strFileName, vv.filePath FROM path "
          "INNER JOIN files ON path.idPath=files.idPath "
          "INNER JOIN movie ON files.idFile=movie.idFile "
          "LEFT JOIN videoversion vv ON vv.idFile=movie.idFile AND vv.idMedia=movie.idMovie "
          "AND vv.media_type='%s' AND vv.isDefault=1 "
          "WHERE movie.idMovie=%i ORDER BY strFilename",
          NameOf(MEDIA::TYPE::MOVIE).c_str(), idMovie);
    if (iType == VideoDbContentType::EPISODES)
      strSQL = PrepareSQL(
          "SELECT path.strPath, files.strFileName, vv.filePath FROM path "
          "INNER JOIN files ON path.idPath=files.idPath "
          "INNER JOIN episode ON files.idFile=episode.idFile "
          "LEFT JOIN videoversion vv ON vv.idFile=episode.idFile AND vv.idMedia=episode.idEpisode "
          "AND vv.media_type='%s' "
          "WHERE episode.idEpisode=%i ORDER BY strFilename",
          NameOf(MEDIA::TYPE::EPISODE).c_str(), idMovie);
    if (iType == VideoDbContentType::TVSHOWS)
      strSQL=PrepareSQL("SELECT path.strPath FROM path INNER JOIN tvshowlinkpath ON path.idPath=tvshowlinkpath.idPath WHERE tvshowlinkpath.idShow=%i", idMovie );
    if (iType == VideoDbContentType::MUSICVIDEOS)
      strSQL = PrepareSQL(
          "SELECT path.strPath, files.strFileName, vv.filePath FROM path "
          "INNER JOIN files ON path.idPath=files.idPath "
          "INNER JOIN musicvideo ON files.idFile=musicvideo.idFile "
          "LEFT JOIN videoversion vv ON vv.idFile=musicvideo.idFile "
          "AND vv.idMedia=musicvideo.idMVideo AND vv.media_type='%s' "
          "WHERE musicvideo.idMVideo=%i ORDER BY strFilename",
          NameOf(MEDIA::TYPE::MUSIC_VIDEO).c_str(), idMovie);

    m_pDS->query( strSQL );
    if (!m_pDS->eof())
    {
      if (iType != VideoDbContentType::TVSHOWS)
      {
        const std::string versionFilePath{m_pDS->fv("vv.filePath").get_asString()};
        if (!versionFilePath.empty())
          filePath = versionFilePath;
        else
        {
          std::string fileName = m_pDS->fv("files.strFilename").get_asString();
          ConstructPath(filePath, m_pDS->fv("path.strPath").get_asString(), fileName);
        }
      }
      else
        filePath = m_pDS->fv("path.strPath").get_asString();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
}

//********************************************************************************************************************************
void CVideoDatabase::GetBookMarksForFile(const std::string& strFilenameAndPath,
                                         VECBOOKMARKS& bookmarks,
                                         CBookmark::EType type /*= CBookmark::STANDARD*/,
                                         bool bAppend /*= false*/,
                                         long partNumber /*= 0*/,
                                         int idVersion /*= -1*/)
{
  try
  {
    int idFile = GetPlayedFileId(strFilenameAndPath, idVersion, -1, false);
    if (idFile < 0)
      return;
    if (!bAppend)
      bookmarks.erase(bookmarks.begin(), bookmarks.end());
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    // A version reads its own bookmarks only. Without one, the file's own are read, never those
    // of the items on it. An episode bookmark is the file's, and names the episode it starts.
    if (idVersion < 0)
      idVersion = GetVideoVersionIdByPath(strFilenameAndPath);
    if (idVersion < 0 && !IsVfsMediaPath(strFilenameAndPath))
      idVersion = GetVideoVersionIdByFile(idFile);

    std::string strSQL = PrepareSQL("select * from bookmark where idFile=%i and type=%i", idFile,
                                    static_cast<int>(type));
    if (type != CBookmark::EPISODE)
      strSQL +=
          idVersion >= 0 ? PrepareSQL(" and idVersion=%i", idVersion) : " and idVersion is NULL";
    strSQL += " order by timeInSeconds";
    m_pDS->query(strSQL);
    while (!m_pDS->eof())
    {
      CBookmark& bookmark = bookmarks.emplace_back();
      bookmark.timeInSeconds = m_pDS->fv("timeInSeconds").get_asDouble();
      bookmark.partNumber = partNumber;
      bookmark.totalTimeInSeconds = m_pDS->fv("totalTimeInSeconds").get_asDouble();
      bookmark.thumbNailImage = m_pDS->fv("thumbNailImage").get_asString();
      bookmark.playerState = m_pDS->fv("playerState").get_asString();
      bookmark.player = m_pDS->fv("player").get_asString();
      bookmark.type = type;
      if (type == CBookmark::EPISODE)
      {
        std::string strSQL2 = PrepareSQL(
            "select episode.c%02d, episode.c%02d from episode "
            "join videoversion vv on vv.idMedia=episode.idEpisode and vv.media_type='episode' "
            "where vv.idVersion=%i",
            VIDEODB_ID_EPISODE_EPISODE, VIDEODB_ID_EPISODE_SEASON,
            m_pDS->fv("idVersion").get_asInt());
        m_pDS2->query(strSQL2);
        if (!m_pDS2->eof())
        {
          bookmark.episodeNumber = m_pDS2->fv(0).get_asInt();
          bookmark.seasonNumber = m_pDS2->fv(1).get_asInt();
        }
        m_pDS2->close();
      }
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
}

bool CVideoDatabase::GetResumeBookMark(const std::string& strFilenameAndPath,
                                       CBookmark& bookmark,
                                       int idVersion /* = -1 */)
{
  VECBOOKMARKS bookmarks;
  GetBookMarksForFile(strFilenameAndPath, bookmarks, CBookmark::RESUME, false, 0, idVersion);
  if (!bookmarks.empty())
  {
    bookmark = bookmarks[0];
    return true;
  }
  return false;
}

bool CVideoDatabase::SetResumePoint(const std::string& file,
                                    double position,
                                    double total,
                                    int idVersion /* = -1 */)
{
  if (position <= 0.0)
    return ClearBookMarksOfFile(file, CBookmark::RESUME, false, idVersion);

  CBookmark resumePoint;
  GetResumeBookMark(file, resumePoint);
  if (total > 0.0)
    resumePoint.totalTimeInSeconds = total;
  else if (CStreamDetails details;
           resumePoint.totalTimeInSeconds <= 0.0 && GetStreamDetails(file, details))
    resumePoint.totalTimeInSeconds = details.GetVideoDuration();
  resumePoint.timeInSeconds = position;
  return AddBookMarkToFile(file, resumePoint, CBookmark::RESUME, idVersion);
}

void CVideoDatabase::DeleteResumeBookMark(const CFileItem& item)
{
  // The items of a folder come without a video info tag
  const CVideoInfoTag* tag{item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr};
  const std::string file{tag && !tag->GetPath().empty() ? tag->GetPath() : item.GetPath()};
  // Only the item's own resume point goes: other items sharing the file (eg. multi-episode
  // files) keep theirs
  int idVersion{GetVideoVersionIdByPath(item.GetDynPath())};
  if (idVersion < 0 && tag)
    idVersion = tag->GetAssetInfo().GetVersionId();
  if (idVersion < 0 && tag && tag->m_iDbId >= 0)
    idVersion = GetVideoVersionId(tag->m_iFileId >= 0 ? tag->m_iFileId : GetFileId(file),
                                  tag->m_iDbId, tag->GetMediaType());
  if (!ClearBookMarksOfFile(file, CBookmark::RESUME, tag && tag->GetResumePoint().IsPartWay(),
                            idVersion))
    return;

  const MEDIA::TYPE content =
      DatabaseUtils::MediaTypeFromVideoContentType(item.GetVideoContentType());
  if (tag && content != MEDIA::TYPE::NONE && m_announceUpdates)
    AnnounceUpdate(content, tag->m_iDbId);
}

void CVideoDatabase::GetEpisodesByBlurayPath(const std::string& path,
                                             std::vector<CVideoInfoTag>& episodes)
{
  try
  {
    // url will be in vfs format (ie. bluray://.../episode/1/1); episode files hold the
    // physical container (ie. disc index/image)
    const std::string baseFileAndPath{URIUtils::GetDiscFile(path)};
    std::string baseFile;
    std::string basePath;
    SplitPath(baseFileAndPath, basePath, baseFile);

    // ... but a disc in a drive keeps a file for each playlist played (ie.
    // bluray://.../BDMV/PLAYLIST/00000.mpls)
    CURL url{path};
    url.SetFileName("");
    const std::string blurayPath{URIUtils::AddFileToFolder(url.Get(), "BDMV", "PLAYLIST", "")};
    const std::string sql{
        PrepareSQL("select idFile from episode_view "
                   "where (strPath = '%s' and strFileName = '%s') or strPath = '%s'",
                   basePath.c_str(), baseFile.c_str(), blurayPath.c_str())};
    m_pDS->query(sql);
    if (!m_pDS->eof())
      return GetEpisodesByFileId(m_pDS->fv("idFile").get_asInt(), episodes);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Path {} failed", path);
  }
}

void CVideoDatabase::GetEpisodesByBasePath(const std::string& path,
                                           std::vector<CVideoInfoTag>& episodes,
                                           int idShow /* = -1 */)
{
  try
  {
    if (idShow == -1)
      // Will only find first idShow for a given base path
      // Note the wiki says all TV shows should be in their own folder
      idShow = GetSingleValueInt(PrepareSQL("SELECT idShow FROM episode WHERE c%02d='%s'",
                                            VIDEODB_ID_EPISODE_BASEPATH, path.c_str()),
                                 *m_pDS);

    // Generate map of episodes in each file (finding base file for bluray://) of show
    EpisodeFileMap fileMap;
    if (!GetEpisodeMap(idShow, fileMap, *m_pDS))
    {
      m_pDS->close();
      return;
    }

    // Get episode details
    auto filteredEpisodes{fileMap |
                          std::views::filter(
                              [&path](const EpisodeFileMapEntry& episode)
                              {
                                // Base path is either the file (ISO/MKV) or path containing the BDMV/VIDEO_TS folder
                                const std::string basePath{
                                    URIUtils::IsBDFile(episode.first) ||
                                            URIUtils::IsDVDFile(episode.first)
                                        ? URIUtils::GetDiscBase(episode.first)
                                        : episode.first};
                                return basePath == path;
                              }) |
                          std::views::values};
    for (const auto& episode : filteredEpisodes)
    {
      m_pDS->goto_rec(episode.index);
      CVideoInfoTag tag{GetDetailsForEpisode(*m_pDS)};
      tag.m_duration = episode.duration;
      episodes.push_back(std::move(tag));
    }
    m_pDS->close();
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "Failed for base path {} - error {}", path, e.what());
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed for base path {}", path);
  }
}

void CVideoDatabase::GetEpisodesByFile(const std::string& strFilenameAndPath,
                                       std::vector<CVideoInfoTag>& episodes)
{
  return GetEpisodesByFileId(GetFileId(strFilenameAndPath), episodes, strFilenameAndPath);
}

void CVideoDatabase::GetEpisodesByFileId(int idFile,
                                         std::vector<CVideoInfoTag>& episodes,
                                         const std::string& filePath /* = {} */)
{
  if (idFile < 0)
    return;

  try
  {
    const int idShow{GetSingleValueInt(
        PrepareSQL("SELECT idShow FROM episode WHERE idFile=%i", idFile), *m_pDS)};

    // Generate map of episodes in each file (finding base file for bluray://) of show
    EpisodeFileMap fileMap;
    if (!GetEpisodeMap(idShow, fileMap, *m_pDS, idFile, filePath))
      return;

    // Get episode details
    for (const auto& episode : fileMap | std::views::values)
    {
      m_pDS->goto_rec(episode.index);
      CVideoInfoTag tag{GetDetailsForEpisode(*m_pDS)};
      tag.m_duration = episode.duration;
      episodes.push_back(std::move(tag));
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "File Id {} failed", idFile);
  }
}

bool CVideoDatabase::GetEpisodeMap(int idShow,
                                   EpisodeFileMap& fileMap,
                                   int idFile /* = -1 */,
                                   const std::string& filePath /* = {} */) const
{
  if (!m_pDB)
    return false;

  std::unique_ptr<dbiplus::Dataset> ds{m_pDB->CreateDataset()};
  if (!ds)
    return false;

  return GetEpisodeMap(idShow, fileMap, *ds, idFile, filePath);
}

namespace
{
struct BookmarkFieldNames
{
  const char* timeInSeconds;
  const char* totalTimeInSeconds;
  const char* thumbNailImage;
  const char* player;
  const char* playerState;
  const char* type;
};

constexpr BookmarkFieldNames bookmarkFields{"timeInSeconds", "totalTimeInSeconds", "thumbNailImage",
                                            "player",        "playerState",        "type"};

constexpr BookmarkFieldNames episodeBookmarkFields{"epBookmarkTime",  "epBookmarkTotalTime",
                                                   "epBookmarkThumb", "epBookmarkPlayer",
                                                   "epBookmarkState", "epBookmarkType"};

void ParseBookmarkFields(dbiplus::Dataset& ds,
                         CBookmark& bookmark,
                         const BookmarkFieldNames& fields)
{
  bookmark.timeInSeconds = ds.fv(fields.timeInSeconds).get_asDouble();
  bookmark.totalTimeInSeconds = ds.fv(fields.totalTimeInSeconds).get_asDouble();
  bookmark.thumbNailImage = ds.fv(fields.thumbNailImage).get_asString();
  bookmark.player = ds.fv(fields.player).get_asString();
  bookmark.playerState = ds.fv(fields.playerState).get_asString();
  bookmark.type = static_cast<CBookmark::EType>(ds.fv(fields.type).get_asInt());
}
} // namespace

bool CVideoDatabase::GetEpisodeMap(int idShow,
                                   EpisodeFileMap& fileMap,
                                   dbiplus::Dataset& pDS,
                                   int idFile /* = -1 */,
                                   const std::string& filePath /* = {} */) const
{
  try
  {
    // stream details owned by the episode's version take precedence over the
    // file's unowned fallback rows
    const std::string sql{PrepareSQL(
        "select episode_view.*, COALESCE(sdo.iVideoDuration, sdu.iVideoDuration) as duration, "
        "epBookmark.timeInSeconds as epBookmarkTime, "
        "epBookmark.totalTimeInSeconds as epBookmarkTotalTime, "
        "epBookmark.thumbNailImage as epBookmarkThumb, "
        "epBookmark.player as epBookmarkPlayer, "
        "epBookmark.playerState as epBookmarkState, "
        "epBookmark.type as epBookmarkType "
        "from episode_view "
        "left join videoversion vv on vv.idMedia = episode_view.idEpisode "
        "and vv.media_type='episode' and vv.idFile = episode_view.idFile "
        "left join streamdetails sdo on sdo.idFile = episode_view.idFile "
        "and sdo.iStreamType = %i and sdo.idVersion = vv.idVersion "
        "left join streamdetails sdu on sdu.idFile = episode_view.idFile "
        "and sdu.iStreamType = %i and sdu.idVersion is NULL and sdo.idFile is NULL "
        "left join bookmark as epBookmark on epBookmark.idVersion = vv.idVersion "
        "and epBookmark.type = %i "
        "where episode_view.idShow = %i "
        "order by cast(episode_view.c%02d as integer), cast(episode_view.c%02d as integer)",
        CStreamDetail::VIDEO, CStreamDetail::VIDEO, CBookmark::EPISODE, idShow,
        VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_EPISODE_EPISODE)};
    pDS.query(sql);

    // Generate map of episodes in each file (finding base file for bluray://) of show
    int index{1};
    std::string episodeFile{};
    // a physical file can hold several archive members
    const std::string playedFile{
        URIUtils::IsBlurayPath(filePath) ? URIUtils::GetDiscFile(filePath) : filePath};
    bool playedFileFound{false};
    while (!pDS.eof())
    {
      EpisodeInformation episodeInformation;
      const std::string versionPath{pDS.fv("versionFilePath").get_asString()};
      const std::string file{
          versionPath.empty()
              ? URIUtils::AddFileToFolder(pDS.fv("strPath").get_asString(),
                                         pDS.fv("strFileName").get_asString())
              : versionPath};
      const std::string baseFile{URIUtils::IsBlurayPath(file) ? URIUtils::GetDiscFile(file) : file};
      // Different scrapers put duration in different places
      //! @todo simplify this (and its SQL) once scrapers agree where the duration is stored
      const unsigned int streamDetailsDuration{pDS.fv("duration").get_asUInt()};
      const unsigned int episodeViewDuration{
          pDS.fv(StringUtils::Format("c{:02}", VIDEODB_ID_EPISODE_RUNTIME).c_str()).get_asUInt()};
      episodeInformation.duration =
          episodeViewDuration > 0 ? episodeViewDuration : streamDetailsDuration;
      episodeInformation.index = index;
      episodeInformation.season =
          pDS.fv(StringUtils::Format("c{:02}", VIDEODB_ID_EPISODE_SEASON).c_str()).get_asInt();
      episodeInformation.episode =
          pDS.fv(StringUtils::Format("c{:02}", VIDEODB_ID_EPISODE_EPISODE).c_str()).get_asInt();

      // See if there is an episode bookmark for this episode
      if (!pDS.fv("epBookmarkTime").get_isNull())
      {
        CBookmark bookmark;
        ParseBookmarkFields(pDS, bookmark, episodeBookmarkFields);
        episodeInformation.bookmark = bookmark;
      }

      fileMap.insert({baseFile, episodeInformation});
      if (idFile > 0 && pDS.fv("idFile").get_asInt() == idFile)
      {
        if (episodeFile.empty())
          episodeFile = baseFile;
        if (!playedFile.empty() && baseFile == playedFile)
          playedFileFound = true;
      }

      pDS.next();
      index++;
    }

    if (playedFileFound)
      episodeFile = playedFile;

    // Remove episodes not from the base file/path
    if (!episodeFile.empty())
      std::erase_if(fileMap,
                    [&episodeFile](const EpisodeFileMapEntry& it)
                    {
                      const auto& [file, episodeInfo] = it;
                      return file != episodeFile;
                    });

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed to fetch episodes for idShow: {}, idFile: {}", idShow, idFile);
  }
  return false;
}

//********************************************************************************************************************************
bool CVideoDatabase::AddBookMarkToFile(const std::string& strFilenameAndPath,
                                       const CBookmark& bookmark,
                                       CBookmark::EType type /*= CBookmark::STANDARD*/,
                                       int idVersion /*= -1*/)
{
  try
  {
    int idFile = GetPlayedFileId(strFilenameAndPath, idVersion, -1, true);
    if (idFile < 0)
      return false;
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    if (idVersion < 0)
      idVersion = GetVideoVersionIdByPath(strFilenameAndPath);
    if (idVersion < 0 && !IsVfsMediaPath(strFilenameAndPath))
      idVersion = GetVideoVersionIdByFile(idFile);

    if (idVersion < 0 && IsVfsMediaPath(strFilenameAndPath) &&
        GetSingleValueInt(PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE filePath='%s'",
                                     strFilenameAndPath.c_str())) > 1)
    {
      CLog::LogF(LOGWARNING, "Cannot add bookmark without media identity for shared path {}",
                 CURL::GetRedacted(strFilenameAndPath));
      return false;
    }

    std::string strSQL;
    int idBookmark=-1;
    if (type == CBookmark::RESUME) // get the same resume mark bookmark each time type
    {
      strSQL=PrepareSQL("select idBookmark from bookmark where idFile=%i and type=1", idFile);
      // the version's own, never the file's, which another item on it may read
      if (idVersion >= 0)
        strSQL += PrepareSQL(" and idVersion=%i", idVersion);
      else
        strSQL += " and idVersion is NULL";
    }
    else if (type == CBookmark::STANDARD) // get the same bookmark again, and update. not sure here as a dvd can have same time in multiple places, state will differ thou
    {
      /* get a bookmark within the same time as previous */
      double mintime = bookmark.timeInSeconds - 0.5;
      double maxtime = bookmark.timeInSeconds + 0.5;
      strSQL = PrepareSQL("select idBookmark from bookmark where idFile=%i and type=%i and "
                          "(timeInSeconds between %f and %f) and playerState='%s'",
                          idFile, static_cast<int>(type), mintime, maxtime,
                          bookmark.playerState.c_str());
      if (idVersion >= 0)
        strSQL += PrepareSQL(" and idVersion=%i", idVersion);
      else
        strSQL += " and idVersion is NULL";
    }

    if (type != CBookmark::EPISODE)
    {
      // get current id
      m_pDS->query( strSQL );
      if (m_pDS->num_rows() != 0)
        idBookmark = m_pDS->get_field_value("idBookmark").get_asInt();
      m_pDS->close();
    }
    // update or insert depending if it existed before
    if (idBookmark >= 0 )
    {
      strSQL = PrepareSQL("update bookmark set timeInSeconds = %f, totalTimeInSeconds = %f, "
                          "thumbNailImage = '%s', player = '%s', playerState = '%s'",
                          bookmark.timeInSeconds, bookmark.totalTimeInSeconds,
                          bookmark.thumbNailImage.c_str(), bookmark.player.c_str(),
                          bookmark.playerState.c_str());
      if (idVersion >= 0)
        strSQL += PrepareSQL(", idVersion = %i", idVersion);
      strSQL += PrepareSQL(" where idBookmark = %i", idBookmark);
    }
    else if (idVersion >= 0)
      strSQL = PrepareSQL(
          "insert into bookmark (idBookmark, idFile, timeInSeconds, totalTimeInSeconds, "
          "thumbNailImage, player, playerState, type, idVersion) "
          "values(NULL,%i,%f,%f,'%s','%s','%s', %i, %i)",
          idFile, bookmark.timeInSeconds, bookmark.totalTimeInSeconds,
          bookmark.thumbNailImage.c_str(), bookmark.player.c_str(), bookmark.playerState.c_str(),
          static_cast<int>(type), idVersion);
    else
      strSQL = PrepareSQL(
          "insert into bookmark (idBookmark, idFile, timeInSeconds, totalTimeInSeconds, "
          "thumbNailImage, player, playerState, type) values(NULL,%i,%f,%f,'%s','%s','%s', %i)",
          idFile, bookmark.timeInSeconds, bookmark.totalTimeInSeconds,
          bookmark.thumbNailImage.c_str(), bookmark.player.c_str(), bookmark.playerState.c_str(),
          static_cast<int>(type));

    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
    return false;
  }
  if (type == CBookmark::RESUME && m_announceFileChanges)
    AnnounceResumePointChanged(strFilenameAndPath, bookmark);
  return true;
}

void CVideoDatabase::ClearBookMarkOfFile(const std::string& strFilenameAndPath,
                                         const CBookmark& bookmark,
                                         CBookmark::EType type /*= CBookmark::STANDARD*/,
                                         int idVersion /*= -1*/)
{
  try
  {
    int idFile = GetPlayedFileId(strFilenameAndPath, idVersion, -1, false);
    if (idFile < 0) return ;
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    /* a little bit ugly, we clear first bookmark that is within one second of given */
    /* should be no problem since we never add bookmarks that are closer than that   */
    double mintime = bookmark.timeInSeconds - 0.5;
    double maxtime = bookmark.timeInSeconds + 0.5;
    std::string strSQL = PrepareSQL("select idBookmark from bookmark where idFile=%i and type=%i and playerState like '%s' and player like '%s' and (timeInSeconds between %f and %f)", idFile, type, bookmark.playerState.c_str(), bookmark.player.c_str(), mintime, maxtime);
    // as GetBookMarksForFile() reads them
    if (idVersion < 0)
      idVersion = GetVideoVersionIdByPath(strFilenameAndPath);
    if (idVersion < 0 && !IsVfsMediaPath(strFilenameAndPath))
      idVersion = GetVideoVersionIdByFile(idFile);
    if (type != CBookmark::EPISODE)
      strSQL +=
          idVersion >= 0 ? PrepareSQL(" and idVersion=%i", idVersion) : " and idVersion is NULL";

    m_pDS->query( strSQL );
    if (m_pDS->num_rows() != 0)
    {
      int idBookmark = m_pDS->get_field_value("idBookmark").get_asInt();
      strSQL=PrepareSQL("delete from bookmark where idBookmark=%i",idBookmark);
      m_pDS->exec(strSQL);
      if (type == CBookmark::RESUME && m_announceFileChanges)
        AnnounceResumePointChanged(strFilenameAndPath, {});
    }

    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strFilenameAndPath);
  }
}

//********************************************************************************************************************************
bool CVideoDatabase::ClearBookMarksOfFile(const std::string& strFilenameAndPath,
                                          CBookmark::EType type /*= CBookmark::STANDARD*/,
                                          bool shownResumePoint /* = false */,
                                          int idVersion /*= -1*/)
{
  const int idFile{GetPlayedFileId(strFilenameAndPath, idVersion, -1, false)};
  // as GetBookMarksForFile() reads them: a version's own, else the file's, never those of the
  // other items on it
  if (idVersion < 0)
    idVersion = GetVideoVersionIdByPath(strFilenameAndPath);
  if (idVersion < 0 && idFile >= 0 && !IsVfsMediaPath(strFilenameAndPath))
    idVersion = GetVideoVersionIdByFile(idFile);
  CBookmark resumePoint;
  const bool held{type == CBookmark::RESUME && idFile >= 0 &&
                  GetResumeBookMark(strFilenameAndPath, resumePoint, idVersion)};
  if (idFile >= 0 && !ClearBookMarksOfFile(idFile, type, idVersion))
    return false;

  if (type == CBookmark::RESUME && (held || shownResumePoint) && m_announceFileChanges)
    AnnounceResumePointChanged(strFilenameAndPath, {});
  return idFile >= 0;
}

bool CVideoDatabase::ClearBookMarksOfFile(int idFile,
                                          CBookmark::EType type /*= CBookmark::STANDARD*/,
                                          int idVersion /*= -1*/)
{
  if (idFile < 0)
    return false;

  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    // a version's own, else the file's; episode bookmarks are the file's
    std::string strSQL = PrepareSQL("delete from bookmark where idFile=%i and type=%i", idFile,
                                    static_cast<int>(type));
    if (type != CBookmark::EPISODE)
      strSQL +=
          idVersion >= 0 ? PrepareSQL(" and idVersion=%i", idVersion) : " and idVersion is NULL";
    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idFile);
    return false;
  }
  return true;
}

bool CVideoDatabase::ClearAllBookMarksOfFile(const std::string& strFilenameAndPath,
                                             int idVersion /* = -1 */)
{
  if (!m_pDB)
    return false;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();

  // The resume point goes last, as clearing it is announced
  for (const CBookmark::EType type : {CBookmark::STANDARD, CBookmark::EPISODE, CBookmark::RESUME})
  {
    if (!ClearBookMarksOfFile(strFilenameAndPath, type, false, idVersion))
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }
  }
  return inTransaction || CommitTransaction();
}

bool CVideoDatabase::GetBookMarkForEpisode(const CVideoInfoTag& tag, CBookmark& bookmark) const
{
  return GetBookMarkForEpisode(tag.m_iDbId, bookmark);
}

bool CVideoDatabase::GetBookMarkForEpisode(int dbId, CBookmark& bookmark) const
{
  try
  {
    std::string strSQL =
        PrepareSQL("select bookmark.* from bookmark join videoversion vv on "
                   "bookmark.idVersion=vv.idVersion where vv.idMedia=%i and "
                   "vv.media_type='%s' and bookmark.type=%i",
                   dbId, NameOf(MEDIA::TYPE::EPISODE).c_str(), CBookmark::EPISODE);
    m_pDS2->query( strSQL );
    if (!m_pDS2->eof())
    {
      ParseBookmarkFields(*m_pDS2, bookmark, bookmarkFields);
    }
    else
    {
      m_pDS2->close();
      return false;
    }
    m_pDS2->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    return false;
  }
  return true;
}

void CVideoDatabase::AddBookMarkForEpisode(const CVideoInfoTag& tag, const CBookmark& bookmark)
{
  try
  {
    const int idFile{GetFileId(tag.m_strFileNameAndPath)};

    int idEpisode{tag.m_iDbId};
    if (idEpisode < 0)
      idEpisode = GetDbId(
          PrepareSQL("select idEpisode from episode where c%02d=%i and c%02d=%i and idFile=%i",
                     VIDEODB_ID_EPISODE_SEASON, tag.m_iSeason, VIDEODB_ID_EPISODE_EPISODE,
                     tag.m_iEpisode, idFile));

    const int idVersion{GetVideoVersionId(idFile, idEpisode, MEDIA::TYPE::EPISODE)};
    if (idVersion < 0)
      return;

    // replace any existing episode bookmark
    m_pDS->exec(PrepareSQL("delete from bookmark where idVersion=%i and type=%i", idVersion,
                           CBookmark::EPISODE));

    AddBookMarkToFile(tag.m_strFileNameAndPath, bookmark, CBookmark::EPISODE, idVersion);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", tag.m_iDbId);
  }
}

void CVideoDatabase::DeleteBookMarkForEpisode(const CVideoInfoTag& tag)
{
  DeleteBookMarkForEpisode(tag.m_iDbId);
}

void CVideoDatabase::DeleteBookMarkForEpisode(int idEpisode)
{
  try
  {
    std::string strSQL =
        PrepareSQL("delete from bookmark where type=%i and idVersion in "
                   "(select idVersion from videoversion where idMedia=%i and media_type='%s')",
                   CBookmark::EPISODE, idEpisode, NameOf(MEDIA::TYPE::EPISODE).c_str());
    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idEpisode);
  }
}

//********************************************************************************************************************************
bool CVideoDatabase::DeleteMovie(int idMovie,
                                 DeleteMovieCascadeAction ca /* = ALL_ASSETS */,
                                 DeleteMovieHashAction hashAction /* = HASH_DELETE */,
                                 DeleteFileAction fileAction /* = KEEP */)
{
  if (idMovie < 0)
    return false;

  if (nullptr == m_pDB)
    return false;
  if (nullptr == m_pDS)
    return false;

  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    const int idFile{GetDbId(PrepareSQL("SELECT idFile FROM movie WHERE idMovie=%i", idMovie))};
    const int idVersion{GetDbId(PrepareSQL("SELECT idVersion FROM videoversion WHERE idFile=%i "
                                           "AND idMedia=%i AND media_type='%s' AND isDefault=1",
                                           idFile, idMovie, NameOf(MEDIA::TYPE::MOVIE).c_str()))};

    // The delete trigger takes the default version; the loop further down removes the
    // other assets.
    int otherAssets{0};
    // with no version left on the file (eg. converted to another movie's), its rows are
    // another item's
    if (ca != DeleteMovieCascadeAction::ALL_ASSETS_NOT_STREAMDETAILS &&
        (idVersion >= 0 ||
         GetSingleValueInt(PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE idFile=%i",
                                      idFile)) == 0))
      DeleteStreamDetails(idFile, idVersion);

    // its state goes back to its file, which a refresh adds it on again and a removal leaves as it
    // was before
    ReleaseVersionState(idFile, idVersion);

    if (hashAction == DeleteMovieHashAction::HASH_DELETE)
    {
      const std::string path = GetSingleValue(PrepareSQL(
          "SELECT strPath FROM path JOIN files ON files.idPath=path.idPath WHERE files.idFile=%i",
          idFile));
      if (!path.empty())
        InvalidatePathHash(path);
    }

    const std::string strSQL{PrepareSQL("DELETE FROM movie WHERE idMovie=%i", idMovie)};
    m_pDS->exec(strSQL);

    if (ca == DeleteMovieCascadeAction::ALL_ASSETS ||
        ca == DeleteMovieCascadeAction::ALL_ASSETS_NOT_STREAMDETAILS)
    {
      // The default version was removed by the delete trigger. Clean up the other assets,
      // if any.

      // need local dataset due to nested UnlinkVideoAsset query
      const std::unique_ptr<Dataset> pDS{m_pDB->CreateDataset()};

      pDS->query(PrepareSQL(
          "SELECT idVersion, idFile FROM videoversion WHERE idMedia=%i AND media_type='%s'",
          idMovie, NameOf(MEDIA::TYPE::MOVIE).c_str()));

      while (!pDS->eof())
      {
        if (!UnlinkVideoAsset(pDS->fv(0).get_asInt()) ||
            !DeleteUnusedFile(*this, pDS->fv(1).get_asInt()))
        {
          if (!inTransaction)
            RollbackTransaction();
          pDS->close();
          return false;
        }
        ++otherAssets;
        pDS->next();
      }
      pDS->close();
    }

    CLog::LogF(LOGDEBUG, "Removed movie id {} (file id {}) and {} other asset(s)", idMovie,
               idFile, otherAssets);

    // the default version's rows went with the movie; the other assets pruned their own files
    if (fileAction == DeleteFileAction::DELETE_IF_UNUSED)
      DeleteUnusedFile(*this, idFile);

    //! @todo move this below CommitTransaction() once UPnP doesn't rely on this anymore
    AnnounceRemove(MEDIA::TYPE::MOVIE, idMovie);

    if (!inTransaction)
      CommitTransaction();

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    if (!inTransaction)
      RollbackTransaction();
  }
  return false;
}

void CVideoDatabase::DeleteTvShow(const std::string& strPath)
{
  int idTvShow = GetTvShowId(strPath);
  if (idTvShow >= 0)
    DeleteTvShow(idTvShow);
}

void CVideoDatabase::DeleteTvShow(int idTvShow, bool bKeepId /* = false */)
{
  if (idTvShow < 0)
    return;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    BeginTransaction();

    std::set<int> paths;
    GetPathsForTvShow(idTvShow, paths);

    std::string strSQL=PrepareSQL("SELECT episode.idEpisode FROM episode WHERE episode.idShow=%i",idTvShow);
    m_pDS2->query(strSQL);
    while (!m_pDS2->eof())
    {
      DeleteEpisode(m_pDS2->fv(0).get_asInt(), bKeepId);
      m_pDS2->next();
    }

    DeleteDetailsForTvShow(idTvShow);

    strSQL=PrepareSQL("delete from seasons where idShow=%i", idTvShow);
    m_pDS->exec(strSQL);

    // keep tvshow table and movielink table so we can update data in place
    if (!bKeepId)
    {
      strSQL=PrepareSQL("delete from tvshow where idShow=%i", idTvShow);
      m_pDS->exec(strSQL);

      for (const auto &i : paths)
      {
        std::string path = GetSingleValue(PrepareSQL("SELECT strPath FROM path WHERE idPath=%i", i));
        if (!path.empty())
          InvalidatePathHash(path);
      }
    }

    //! @todo move this below CommitTransaction() once UPnP doesn't rely on this anymore
    if (!bKeepId)
      AnnounceRemove(MEDIA::TYPE::TV_SHOW, idTvShow);

    CommitTransaction();

  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idTvShow);
    RollbackTransaction();
  }
}

void CVideoDatabase::DeleteSeason(int idSeason, bool bKeepId /* = false */)
{
  if (idSeason < 0)
    return;

  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr || m_pDS2 == nullptr)
      return;

    BeginTransaction();

    std::string strSQL = PrepareSQL("SELECT episode.idEpisode FROM episode "
                                    "JOIN seasons ON seasons.idSeason = %d AND episode.idShow = seasons.idShow AND episode.c%02d = seasons.season ",
                                   idSeason, VIDEODB_ID_EPISODE_SEASON);
    m_pDS2->query(strSQL);
    while (!m_pDS2->eof())
    {
      DeleteEpisode(m_pDS2->fv(0).get_asInt(), bKeepId);
      m_pDS2->next();
    }

    ExecuteQuery(PrepareSQL("DELETE FROM seasons WHERE idSeason = %i", idSeason));

    CommitTransaction();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idSeason);
    RollbackTransaction();
  }
}

void CVideoDatabase::DeleteEpisode(int idEpisode,
                                   bool bKeepId /* = false */,
                                   DeleteMovieHashAction hashAction /* = HASH_DELETE */,
                                   DeleteFileAction fileAction /* = KEEP */)
{
  if (idEpisode < 0)
    return;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    //! @todo move this below CommitTransaction() once UPnP doesn't rely on this anymore
    if (!bKeepId)
      AnnounceRemove(MEDIA::TYPE::EPISODE, idEpisode);

    int idFile = GetDbId(PrepareSQL("SELECT idFile FROM episode WHERE idEpisode=%i", idEpisode));
    DeleteStreamDetails(idFile, GetVideoVersionId(idFile, idEpisode, MEDIA::TYPE::EPISODE));

    // keep episode table entry and bookmarks so we can update the data in place
    // the ancillary tables are still purged
    if (!bKeepId)
    {
      if (hashAction == DeleteMovieHashAction::HASH_DELETE)
      {
        std::string path = GetSingleValue(PrepareSQL(
            "SELECT strPath FROM path JOIN files ON files.idPath=path.idPath WHERE files.idFile=%i",
            idFile));
        if (!path.empty())
          InvalidatePathHash(path);
      }

      // Removed first to avoid being orphaned
      DeleteBookMarkForEpisode(idEpisode);

      // its state goes back to its file, which a refresh adds it on again and a removal leaves as
      // it was before
      ReleaseVersionState(idFile, GetVideoVersionId(idFile, idEpisode, MEDIA::TYPE::EPISODE));

      std::string strSQL = PrepareSQL("delete from episode where idEpisode=%i", idEpisode);
      m_pDS->exec(strSQL);

      CLog::LogF(LOGDEBUG, "Removed episode id {} (file id {})", idEpisode, idFile);

      if (fileAction == DeleteFileAction::DELETE_IF_UNUSED)
        DeleteUnusedFile(*this, idFile);
    }

  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idEpisode);
  }
}

void CVideoDatabase::DeleteMusicVideo(int idMVideo,
                                      bool bKeepId /* = false */,
                                      DeleteFileAction fileAction /* = KEEP */)
{
  if (idMVideo < 0)
    return;

  if (nullptr == m_pDB)
    return;
  if (nullptr == m_pDS)
    return;

  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    int idFile = GetDbId(PrepareSQL("SELECT idFile FROM musicvideo WHERE idMVideo=%i", idMVideo));
    DeleteStreamDetails(idFile, GetVideoVersionId(idFile, idMVideo, MEDIA::TYPE::MUSIC_VIDEO));

    // keep the music video table entry and bookmarks so we can update data in place
    // the ancillary tables are still purged
    if (!bKeepId)
    {
      std::string path = GetSingleValue(PrepareSQL("SELECT strPath FROM path JOIN files ON files.idPath=path.idPath WHERE files.idFile=%i", idFile));
      if (!path.empty())
        InvalidatePathHash(path);

      // its state goes back to its file, which a refresh adds it on again and a removal leaves as
      // it was before
      ReleaseVersionState(idFile, GetVideoVersionId(idFile, idMVideo, MEDIA::TYPE::MUSIC_VIDEO));

      std::string strSQL = PrepareSQL("delete from musicvideo where idMVideo=%i", idMVideo);
      m_pDS->exec(strSQL);

      CLog::LogF(LOGDEBUG, "Removed music video id {} (file id {})", idMVideo, idFile);

      if (fileAction == DeleteFileAction::DELETE_IF_UNUSED)
        DeleteUnusedFile(*this, idFile);
    }

    //! @todo move this below CommitTransaction() once UPnP doesn't rely on this anymore
    if (!bKeepId)
      AnnounceRemove(MEDIA::TYPE::MUSIC_VIDEO, idMVideo);

    if (!inTransaction)
      CommitTransaction();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    if (!inTransaction)
      RollbackTransaction();
  }
}

int CVideoDatabase::GetDbId(const std::string& query) const
{
  std::string result = GetSingleValue(query);
  if (!result.empty())
  {
    const int idDb = std::atoi(result.c_str());
    if (idDb > 0)
      return idDb;
  }
  return -1;
}

void CVideoDatabase::DeleteStreamDetails(int idFile, int idVersion /* = -1 */)
{
  // scoped to the version's own rows when known, so other versions sharing the file
  // keep theirs and the unowned fallback rows
  if (idVersion >= 0)
    m_pDS->exec(PrepareSQL("DELETE FROM streamdetails WHERE idFile = %i AND idVersion = %i",
                           idFile, idVersion));
  else
    m_pDS->exec(PrepareSQL("DELETE FROM streamdetails WHERE idFile = %i", idFile));
}

void CVideoDatabase::DeleteSet(int idSet)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    std::string strSQL;
    strSQL = PrepareSQL("delete from `sets` where idSet = %i", idSet);
    m_pDS->exec(strSQL);
    strSQL = PrepareSQL("update movie set idSet = null where idSet = %i", idSet);
    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idSet);
  }
}

bool CVideoDatabase::DeleteItem(VideoDbContentType type, int id)
{
  switch (type)
  {
    using enum VideoDbContentType;
    case MOVIES:
      return DeleteMovie(id, DeleteMovieCascadeAction::ALL_ASSETS,
                         DeleteMovieHashAction::HASH_DELETE, DeleteFileAction::DELETE_IF_UNUSED);
    case MOVIE_SETS:
      DeleteSet(id);
      return true;
    case TVSHOWS:
      DeleteTvShow(id);
      return true;
    case EPISODES:
      DeleteEpisode(id, false, DeleteMovieHashAction::HASH_DELETE,
                    DeleteFileAction::DELETE_IF_UNUSED);
      return true;
    case MUSICVIDEOS:
      DeleteMusicVideo(id, false, DeleteFileAction::DELETE_IF_UNUSED);
      return true;
    default:
      return false;
  }
}

void CVideoDatabase::ClearMovieSet(int idMovie)
{
  SetMovieSet(idMovie, -1);
}

void CVideoDatabase::SetMovieSet(int idMovie, int idSet)
{
  if (idSet >= 0)
    ExecuteQuery(PrepareSQL("update movie set idSet = %i where idMovie = %i", idSet, idMovie));
  else
    ExecuteQuery(PrepareSQL("update movie set idSet = null where idMovie = %i", idMovie));
}

std::string CVideoDatabase::GetFileBasePathById(int idFile)
{
  if (!m_pDB || !m_pDS)
    return "";

  try
  {
    m_pDS->query(PrepareSQL(
        "SELECT strPath FROM path JOIN files ON path.idPath = files.idPath WHERE idFile = %i",
        idFile));

    if (!m_pDS->eof())
    {
      return URIUtils::GetBasePath(m_pDS->fv("strPath").get_asString());
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for file {}", idFile);
  }

  return "";
}

int CVideoDatabase::GetFileIdByMovie(int idMovie)
{
  if (!m_pDB || !m_pDS)
    return -1;

  int idFile = -1;

  try
  {
    m_pDS->query(PrepareSQL("SELECT idFile FROM movie WHERE idMovie = %i", idMovie));

    if (!m_pDS->eof())
    {
      idFile = m_pDS->fv("idFile").get_asInt();
    }

    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for movie {}", idMovie);
  }

  return idFile;
}

void CVideoDatabase::GetSameVideoItems(const CFileItem& item,
                                       CFileItemList& items,
                                       int matchingMask /* = UniqueId & Title */)
{
  if (!m_pDB || !m_pDS)
    return;

  int dbId = item.GetVideoInfoTag()->m_iDbId;
  VideoDbContentType itemType = item.GetVideoContentType();
  MEDIA::TYPE mediaType = DatabaseUtils::MediaTypeFromVideoContentType(itemType);

  try
  {
    // get items with same unique ids (imdb, tmdb, etc.) as the specified item, these are
    // the different versions of the item
    // note: old records may have the type 'unknown'
    // note 2: for type 'tmdb' the same value may be used for a movie and a tv episode, only
    // distinguished by media_type.
    //! @todo make the (value,type) pairs truly unique
    std::unordered_set<int> itemIds;
    std::string sql;
    if (matchingMask & UniqueId)
    {
      if (dbId >= 0)
      {
        sql = PrepareSQL(
            "SELECT DISTINCT media_id "
            "FROM uniqueid "
            "WHERE (media_type, value, type) IN "
            "  (SELECT media_type, value, type "
            "  FROM uniqueid WHERE media_id = %i AND media_type = '%s' AND value != '') ",
            dbId, NameOf(mediaType).c_str());
      }
      else
      {
        // If item not yet in database then use the uniqueids in the tag
        std::vector<std::string> conditions;
        const CVideoInfoTag* tag{item.GetVideoInfoTag()};
        for (const auto& [type, value] : tag->GetUniqueIDs())
        {
          // A nondefault 'unknown' id does not identify the kind of id
          if (!value.empty() &&
              (type != VIDEO::UNIQUE_ID::UNKNOWN || type == tag->GetDefaultUniqueID()))
            conditions.emplace_back(
                PrepareSQL("(value = '%s' AND type = '%s')", value.c_str(), type.c_str()));
        }
        if (!conditions.empty())
          sql = PrepareSQL("SELECT DISTINCT media_id "
                           "FROM uniqueid "
                           "WHERE media_type = '%s' AND ",
                           NameOf(mediaType).c_str()) +
                "(" + StringUtils::Join(conditions, " OR ") + ")";
      }
      if (!sql.empty())
      {
        m_pDS->query(sql);
        while (!m_pDS->eof())
        {
          itemIds.insert(m_pDS->fv("media_id").get_asInt());
          m_pDS->next();
        }
        m_pDS->close();
      }
    }

    if (itemType == VideoDbContentType::MOVIES)
    {
      // If movies are in folders, get all items in the same folder as well
      if (matchingMask & Path)
      {
        std::string path;
        std::string file;
        SplitPath(GetPhysicalPath(item.GetDynPath()), path, file);

        if (const int idPath{GetPathId(path)}; idPath > 0)
        {
          sql = PrepareSQL("SELECT DISTINCT vv.idMedia "
                           "FROM videoversion vv "
                           "  JOIN files ON files.idFile = vv.idFile "
                           "WHERE files.idPath = %i "
                           "AND vv.media_type = '%s' "
                           "AND vv.itemType = %i ",
                           idPath, NameOf(mediaType).c_str(), VideoAssetType::VERSION);

          m_pDS->query(sql);
          while (!m_pDS->eof())
          {
            itemIds.insert(m_pDS->fv("idMedia").get_asInt());
            m_pDS->next();
          }
          m_pDS->close();
        }
      }

      // If there are movies with same title (and year if exists) as the specified item, these are
      //  potentially different versions of the item
      if (matchingMask & Title)
      {
        if (item.GetVideoInfoTag()->HasYear())
          sql = PrepareSQL(
              "SELECT DISTINCT idMovie FROM movie WHERE c%02d = '%s' AND premiered LIKE '%i%%'",
              VIDEODB_ID_TITLE, item.GetVideoInfoTag()->GetTitle().c_str(),
              item.GetVideoInfoTag()->GetYear());
        else
          sql = PrepareSQL(
              "SELECT DISTINCT idMovie FROM movie WHERE c%02d = '%s' AND LENGTH(premiered) < 4",
              VIDEODB_ID_TITLE, item.GetVideoInfoTag()->GetTitle().c_str());

        m_pDS->query(sql);
        while (!m_pDS->eof())
        {
          itemIds.insert(m_pDS->fv("idMovie").get_asInt());
          m_pDS->next();
        }

        m_pDS->close();
      }

      // get video item details
      for (const auto id : itemIds)
      {
        auto current = std::make_shared<CFileItem>();
        if (GetDetailsByTypeAndId(*current.get(), itemType, id))
          items.Add(current);
      }
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for ({}, {})", mediaType, dbId);
  }
}

void CVideoDatabase::DeleteTag(int idTag, VideoDbContentType mediaType)
{
  try
  {
    if (m_pDB == nullptr || m_pDS == nullptr)
      return;

    if (mediaType != VideoDbContentType::MOVIES && mediaType != VideoDbContentType::TVSHOWS &&
        mediaType != VideoDbContentType::MUSICVIDEOS)
      return;

    std::string strSQL =
        PrepareSQL("DELETE FROM tag_link WHERE tag_id = %i AND media_type = '%s'", idTag,
                   NameOf(DatabaseUtils::MediaTypeFromVideoContentType(mediaType)).c_str());
    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idTag);
  }
}

template<typename T>
void CVideoDatabase::GetDetailsFromDB(const dbiplus::sql_record* const record,
                                      int min,
                                      int max,
                                      const T& offsets,
                                      CVideoInfoTag& details,
                                      int idxOffset) const
{
  for (int i = min + 1; i < max; i++)
  {
    switch (offsets[i].type)
    {
    case VIDEODB_TYPE_STRING:
      *(std::string*)(((char*)&details)+offsets[i].offset) = record->at(i+idxOffset).get_asString();
      break;
    case VIDEODB_TYPE_INT:
    case VIDEODB_TYPE_COUNT:
      *(int*)(((char*)&details)+offsets[i].offset) = record->at(i+idxOffset).get_asInt();
      break;
    case VIDEODB_TYPE_BOOL:
      *(bool*)(((char*)&details)+offsets[i].offset) = record->at(i+idxOffset).get_asBool();
      break;
    case VIDEODB_TYPE_FLOAT:
      *(float*)(((char*)&details)+offsets[i].offset) = record->at(i+idxOffset).get_asFloat();
      break;
    case VIDEODB_TYPE_STRINGARRAY:
    {
      std::string value = record->at(i+idxOffset).get_asString();
      if (!value.empty())
        *(std::vector<std::string>*)(((char*)&details)+offsets[i].offset) = StringUtils::Split(value, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
      break;
    }
    case VIDEODB_TYPE_DATE:
      ((CDateTime*)(((char*)&details)+offsets[i].offset))->SetFromDBDate(record->at(i+idxOffset).get_asString());
      break;
    case VIDEODB_TYPE_DATETIME:
      ((CDateTime*)(((char*)&details)+offsets[i].offset))->SetFromDBDateTime(record->at(i+idxOffset).get_asString());
      break;
    case VIDEODB_TYPE_UNUSED: // Skip the unused field to avoid populating unused data
      continue;
    default:
      CLog::LogF(LOGERROR, "Unhandled VIDEODB_TYPE value ({})", offsets[i].type);
      break;
    }
  }
}

template<typename T>
void CVideoDatabase::GetDetailsFromDB(const dbiplus::sql_record* const record,
                                      int min,
                                      int max,
                                      const T& offsets,
                                      CSetInfoTag& details,
                                      int idxOffset) const
{
  for (int i = min + 1; i < max; i++)
  {
    switch (offsets[i].type)
    {
      case VIDEODB_TYPE_STRING:
        details.*(offsets[i].member) = record->at(i + idxOffset).get_asString();
        break;
      case VIDEODB_TYPE_UNUSED: // Skip the unused field to avoid populating unused data
        continue;
      default:
        CLog::LogF(LOGERROR, "Unhandled VIDEODB_TYPE value ({})", offsets[i].type);
        break;
    }
  }
}

CVideoDatabase::GetResult CVideoDatabase::TryGetDetailsByTypeAndId(
    MEDIA::TYPE type,
    int id,
    CVideoInfoTag& details,
    CFileItem* item /* = nullptr */,
    int getDetails /* = VideoDbDetailsAll */,
    int idVersion /* = -1 */,
    int idAsset /* = -1 */)
{
  switch (type)
  {
    case MEDIA::TYPE::MOVIE:
      return TryGetMovieInfo("", details, id, idVersion, idAsset, getDetails);
    case MEDIA::TYPE::VIDEO_COLLECTION:
      return TryGetSetInfo(id, details, item);
    case MEDIA::TYPE::TV_SHOW:
      return TryGetTvShowInfo("", details, id, item, getDetails);
    case MEDIA::TYPE::SEASON:
      return TryGetSeasonInfo(id, details, item);
    case MEDIA::TYPE::EPISODE:
      return TryGetEpisodeInfo("", details, id, getDetails);
    case MEDIA::TYPE::MUSIC_VIDEO:
      return TryGetMusicVideoInfo("", details, id, getDetails);
    default:
      return GetResult::NotFound;
  }
}

bool CVideoDatabase::GetDetailsByTypeAndId(CFileItem& item, VideoDbContentType type, int id)
{
  CVideoInfoTag details;
  if (TryGetDetailsByTypeAndId(DatabaseUtils::MediaTypeFromVideoContentType(type), id, details,
                               &item) != GetResult::Ok)
    return false;

  item.SetFromVideoInfoTag(details);
  return true;
}

CVideoInfoTag CVideoDatabase::GetDetailsByTypeAndId(VideoDbContentType type, int id)
{
  CFileItem item;
  if (GetDetailsByTypeAndId(item, type, id))
    return CVideoInfoTag(*item.GetVideoInfoTag());

  return {};
}

bool CVideoDatabase::GetDetailsOfItem(const CVideoInfoTag& item,
                                      CVideoInfoTag& details,
                                      int getDetails /* = VideoDbDetailsAll */)
{
  // A version is told apart by its own id or its vfs path, as versions on one disc share its file
  int idAsset{item.GetAssetInfo().GetVersionId()};
  if (idAsset < 0)
    idAsset = GetVideoVersionIdByPath(item.m_strFileNameAndPath);
  if (idAsset < 0)
    idAsset = GetVideoVersionId(item.m_iFileId, item.m_iDbId, item.GetMediaType());
  return TryGetDetailsByTypeAndId(item.GetMediaType(), item.m_iDbId, details, nullptr, getDetails,
                                  item.GetAssetInfo().GetId(), idAsset) == GetResult::Ok;
}

bool CVideoDatabase::SetItemTitle(const CVideoInfoTag& item, const std::string& title)
{
  if (item.GetMediaType() != MEDIA::TYPE::SEASON)
  {
    const VideoDbContentType type{
        DatabaseUtils::VideoContentTypeFromMediaType(item.GetMediaType())};
    if (type == VideoDbContentType::UNKNOWN)
      return false;
    UpdateMovieTitle(item.m_iDbId, title, type);
    return true;
  }

  if (title.empty())
    return true;
  if (!ExecuteQuery(PrepareSQL("UPDATE seasons SET name = '%s' WHERE idSeason = %i", title.c_str(),
                               item.m_iDbId)))
    return false;
  if (m_announceUpdates)
    AnnounceUpdate(MEDIA::TYPE::SEASON, item.m_iDbId);
  return true;
}

bool CVideoDatabase::GetStreamDetails(const std::string& filenameAndPath, CStreamDetails& details)
{
  CVideoInfoTag tag;
  tag.m_iFileId = GetFileId(filenameAndPath);
  if (GetStreamDetails(tag))
  {
    details = tag.m_streamDetails;
    return true;
  }
  return false;
}

bool CVideoDatabase::GetStreamDetails(CFileItem& item)
{
  // Note that this function (possibly) creates VideoInfoTags for items that don't have one yet!
  int fileId = -1;

  if (item.HasVideoInfoTag())
    fileId = item.GetVideoInfoTag()->m_iFileId;
  if (fileId < 0)
    fileId = GetFileId(item);

  if (fileId < 0)
    return false;

  // Have a file id, get stream details if available (creates tag either way)
  item.GetVideoInfoTag()->m_iFileId = fileId;
  return GetStreamDetails(*item.GetVideoInfoTag());
}

bool CVideoDatabase::AddStreamDetailFromRow(Dataset& ds, CStreamDetails& details)
{
  switch (static_cast<CStreamDetail::StreamType>(ds.fv(1).get_asInt()))
  {
    case CStreamDetail::VIDEO:
    {
      auto* p = new CStreamDetailVideo();
      p->m_strCodec = ds.fv(2).get_asString();
      p->m_fAspect = ds.fv(3).get_asFloat();
      p->m_iWidth = ds.fv(4).get_asInt();
      p->m_iHeight = ds.fv(5).get_asInt();
      p->m_iDuration = ds.fv(10).get_asInt();
      p->m_strStereoMode = ds.fv(11).get_asString();
      p->m_language = KODI::LANGUAGE::CLanguageTag::Parse(ds.fv(12).get_asString());
      p->m_strHdrType = ds.fv(13).get_asString();
      p->m_strHdrDetail = ds.fv(14).get_asString();
      p->m_source = static_cast<CStreamDetail::Source>(ds.fv(15).get_asInt());
      p->m_version = ds.fv(16).get_asInt();
      details.AddStream(p);
      return true;
    }
    case CStreamDetail::AUDIO:
    {
      auto* p = new CStreamDetailAudio();
      p->m_strCodec = ds.fv(6).get_asString();
      if (ds.fv(7).get_isNull())
        p->m_iChannels = -1;
      else
        p->m_iChannels = ds.fv(7).get_asInt();
      p->m_language = KODI::LANGUAGE::CLanguageTag::Parse(ds.fv(8).get_asString());
      p->m_source = static_cast<CStreamDetail::Source>(ds.fv(15).get_asInt());
      p->m_version = ds.fv(16).get_asInt();
      if (!ds.fv(17).get_isNull())
        p->m_flags = static_cast<StreamFlags>(ds.fv(17).get_asInt());
      details.AddStream(p);
      return true;
    }
    case CStreamDetail::SUBTITLE:
    {
      auto* p = new CStreamDetailSubtitle();
      p->m_language = KODI::LANGUAGE::CLanguageTag::Parse(ds.fv(9).get_asString());
      p->m_source = static_cast<CStreamDetail::Source>(ds.fv(15).get_asInt());
      p->m_version = ds.fv(16).get_asInt();
      if (!ds.fv(17).get_isNull())
        p->m_flags = static_cast<StreamFlags>(ds.fv(17).get_asInt());
      details.AddStream(p);
      return true;
    }
  }
  return false;
}

bool CVideoDatabase::GetStreamDetails(CVideoInfoTag& tag)
{
  const std::string path = tag.m_strFileNameAndPath;
  const int fileId{tag.m_iFileId};

  if (fileId < 0)
    return false;

  bool retVal = false;

  // Filled locally and published once, so the GUI never sees the details empty or half filled
  CStreamDetails details;

  std::unique_ptr<Dataset> pDS(m_pDB->CreateDataset());
  try
  {
    int idVersion{tag.GetAssetInfo().GetVersionId()};
    if (idVersion < 0 && tag.m_iDbId >= 0)
      idVersion = GetVideoVersionId(fileId, tag.m_iDbId, tag.GetMediaType());
    if (idVersion < 0)
      idVersion = GetVideoVersionIdByFile(fileId);

    // a version's own details, else the file's, never another item's on it
    pDS->query(
        idVersion >= 0
            ? PrepareSQL("SELECT * FROM streamdetails WHERE idFile = %i AND idVersion = %i", fileId,
                         idVersion)
            : PrepareSQL("SELECT * FROM streamdetails WHERE idFile = %i AND idVersion IS NULL",
                         fileId));

    while (!pDS->eof())
    {
      retVal |= AddStreamDetailFromRow(*pDS, details);
      pDS->next();
    }

    pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", tag.m_iFileId);
  }
  // Assigning determines the best streams, which GetVideoDuration() reads
  tag.m_streamDetails = details;

  if (const int duration{tag.m_streamDetails.GetVideoDuration()}; duration > 0)
    tag.SetDuration(duration);

  // Unverified: the identity check needs the file stat'ing.
  if (auto stored{GetStoredContentGeometry(fileId)})
    tag.m_contentGeometry.Set(std::move(*stored));

  return retVal;
}

bool CVideoDatabase::GetFileMetadataForPath(const std::string& strPath,
                                            std::map<std::string, CVideoInfoTag>& metadata)
{
  const int idPath{GetPathId(strPath)};
  if (idPath < 0)
    return false; // path (and thus its files) isn't in the database

  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    m_pDS->query(PrepareSQL("SELECT files.strFilename, files.idFile, files.playCount, "
                            "files.lastPlayed, bookmark.timeInSeconds, "
                            "bookmark.totalTimeInSeconds, bookmark.playerState, bookmark.player "
                            "FROM files "
                            "  LEFT JOIN bookmark ON files.idFile = bookmark.idFile "
                            "    AND bookmark.type = %i "
                            "WHERE files.idPath = %i",
                            static_cast<int>(CBookmark::RESUME), idPath));

    while (!m_pDS->eof())
    {
      CVideoInfoTag& tag{metadata[m_pDS->fv(0).get_asString()]};
      tag.m_iFileId = m_pDS->fv(1).get_asInt();
      tag.SetPlayCount(m_pDS->fv(2).get_asInt());
      tag.m_lastPlayed.SetFromDBDateTime(m_pDS->fv(3).get_asString());

      if (!m_pDS->fv(4).get_isNull())
      {
        CBookmark resumePoint;
        resumePoint.timeInSeconds = m_pDS->fv(4).get_asDouble();
        resumePoint.totalTimeInSeconds = m_pDS->fv(5).get_asDouble();
        resumePoint.playerState = m_pDS->fv(6).get_asString();
        resumePoint.player = m_pDS->fv(7).get_asString();
        resumePoint.type = CBookmark::RESUME;
        tag.SetResumePoint(resumePoint);
      }

      m_pDS->next();
    }

    m_pDS->close();

    // streamdetails columns come first, so that AddStreamDetailFromRow finds them where it
    // expects them. The file name is the extra column appended after them.
    m_pDS->query(PrepareSQL("SELECT streamdetails.*, files.strFilename "
                            "FROM streamdetails "
                            "  JOIN files ON streamdetails.idFile = files.idFile "
                            "WHERE files.idPath = %i",
                            idPath));

    while (!m_pDS->eof())
    {
      const auto it = metadata.find(m_pDS->fv(19).get_asString());
      if (it != metadata.end())
        AddStreamDetailFromRow(*m_pDS, (*it).second.m_streamDetails);

      m_pDS->next();
    }

    m_pDS->close();

    for (auto& [_, tag] : metadata)
      tag.m_streamDetails.DetermineBestStreams();

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strPath);
  }
  return false;
}

bool CVideoDatabase::GetResumePoint(CVideoInfoTag& tag)
{
  if (tag.m_iFileId < 0)
    return false;

  bool match = false;

  try
  {
    if (URIUtils::IsDiscImageStack(tag.m_strFileNameAndPath))
    {
      CStackDirectory dir;
      CFileItemList fileList;
      const CURL pathToUrl(tag.m_strFileNameAndPath);
      dir.GetDirectory(pathToUrl, fileList);
      tag.SetResumePoint(CBookmark());
      for (int i = fileList.Size() - 1; i >= 0; i--)
      {
        CBookmark bookmark;
        if (GetResumeBookMark(fileList[i]->GetPath(), bookmark))
        {
          bookmark.partNumber = (i+1); /* store part number in here */
          tag.SetResumePoint(bookmark);
          match = true;
          break;
        }
      }
    }
    else
    {
      // a version's own resume point, else the file's, never another item's on it
      int idVersion{GetVideoVersionIdByPath(tag.m_strFileNameAndPath)};
      if (idVersion < 0)
        idVersion = tag.GetAssetInfo().GetVersionId();
      if (idVersion < 0 && tag.m_iDbId >= 0)
        idVersion = GetVideoVersionId(tag.m_iFileId, tag.m_iDbId, tag.GetMediaType());
      if (idVersion < 0 && !IsVfsMediaPath(tag.m_strFileNameAndPath))
        idVersion = GetVideoVersionIdByFile(tag.m_iFileId);

      std::string strSQL =
          PrepareSQL("select timeInSeconds, totalTimeInSeconds from bookmark where idFile=%i and "
                     "type=%i",
                     tag.m_iFileId, CBookmark::RESUME);
      strSQL +=
          idVersion >= 0 ? PrepareSQL(" and idVersion=%i", idVersion) : " and idVersion is NULL";
      m_pDS2->query( strSQL );
      if (!m_pDS2->eof())
      {
        tag.SetResumePoint(m_pDS2->fv(0).get_asDouble(), m_pDS2->fv(1).get_asDouble(), "");
        match = true;
      }
      m_pDS2->close();
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", tag.m_strFileNameAndPath);
  }

  return match;
}

CVideoInfoTag CVideoDatabase::GetDetailsForMovie(dbiplus::Dataset& pDS,
                                                 int getDetails /* = VideoDbDetailsNone */)
{
  return GetDetailsForMovie(pDS.get_sql_record(), getDetails);
}

CVideoInfoTag CVideoDatabase::GetDetailsForMovie(const dbiplus::sql_record* const record, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoInfoTag details;

  if (!record)
    return details;

  int idMovie = record->at(0).get_asInt();

  GetDetailsFromDB(record, VIDEODB_ID_MIN, VIDEODB_ID_MAX, DbMovieOffsets, details);

  details.m_iDbId = idMovie;
  details.SetMediaType(MEDIA::TYPE::MOVIE);
  details.SetHasVideoVersions(record->at(VIDEODB_DETAILS_MOVIE_HASVERSIONS).get_asBool());
  details.SetHasVideoExtras(record->at(VIDEODB_DETAILS_MOVIE_HASEXTRAS).get_asBool());
  details.SetIsDefaultVideoVersion(record->at(VIDEODB_DETAILS_MOVIE_ISDEFAULTVERSION).get_asBool());
  auto& versionInfo = details.GetAssetInfo();
  versionInfo.SetId(record->at(VIDEODB_DETAILS_MOVIE_VERSION_TYPEID).get_asInt());
  versionInfo.SetTitle(record->at(VIDEODB_DETAILS_MOVIE_VERSION_TYPENAME).get_asString());
  versionInfo.SetType(
      static_cast<VideoAssetType>(record->at(VIDEODB_DETAILS_MOVIE_VERSION_ITEMTYPE).get_asInt()));
  versionInfo.SetVersionId(record->at(VIDEODB_DETAILS_MOVIE_VERSION_ID).get_asInt());
  details.m_set.SetID(record->at(VIDEODB_DETAILS_MOVIE_SET_ID).get_asInt());
  details.m_set.SetTitle(record->at(VIDEODB_DETAILS_MOVIE_SET_NAME).get_asString());
  details.m_set.SetOverview(record->at(VIDEODB_DETAILS_MOVIE_SET_OVERVIEW).get_asString());
  details.m_set.SetOriginalTitle(record->at(VIDEODB_DETAILS_MOVIE_SET_ORIGINALNAME).get_asString());
  details.m_set.SetSortTitle(record->at(VIDEODB_DETAILS_MOVIE_SET_SORTNAME).get_asString());
  details.m_iFileId = record->at(VIDEODB_DETAILS_MOVIE_VERSION_FILEID).get_asInt();
  details.m_strPath = record->at(VIDEODB_DETAILS_MOVIE_PATH).get_asString();
  const std::string movieVersionFilePath{
      record->at(VIDEODB_DETAILS_MOVIE_VERSION_FILEPATH).get_asString()};
  if (!movieVersionFilePath.empty())
    details.m_strFileNameAndPath = movieVersionFilePath;
  else
  {
    std::string strFileName = record->at(VIDEODB_DETAILS_MOVIE_FILE).get_asString();
    ConstructPath(details.m_strFileNameAndPath, details.m_strPath, strFileName);
  }
  details.SetPlayCount(record->at(VIDEODB_DETAILS_MOVIE_PLAYCOUNT).get_asInt());
  details.m_lastPlayed.SetFromDBDateTime(record->at(VIDEODB_DETAILS_MOVIE_LASTPLAYED).get_asString());
  details.m_dateAdded.SetFromDBDateTime(record->at(VIDEODB_DETAILS_MOVIE_DATEADDED).get_asString());
  details.SetResumePoint(record->at(VIDEODB_DETAILS_MOVIE_RESUME_TIME).get_asInt(),
                         record->at(VIDEODB_DETAILS_MOVIE_TOTAL_TIME).get_asInt(),
                         record->at(VIDEODB_DETAILS_MOVIE_PLAYER_STATE).get_asString());
  details.m_iUserRating = record->at(VIDEODB_DETAILS_MOVIE_USER_RATING).get_asInt();
  details.SetRating(record->at(VIDEODB_DETAILS_MOVIE_RATING).get_asFloat(),
                    record->at(VIDEODB_DETAILS_MOVIE_VOTES).get_asInt(),
                    record->at(VIDEODB_DETAILS_MOVIE_RATING_TYPE).get_asString(), true);
  details.SetUniqueID(record->at(VIDEODB_DETAILS_MOVIE_UNIQUEID_VALUE).get_asString(), record->at(VIDEODB_DETAILS_MOVIE_UNIQUEID_TYPE).get_asString() ,true);
  std::string premieredString = record->at(VIDEODB_DETAILS_MOVIE_PREMIERED).get_asString();
  if (premieredString.size() == 4)
    details.SetYear(record->at(VIDEODB_DETAILS_MOVIE_PREMIERED).get_asInt());
  else
    details.SetPremieredFromDBDate(premieredString);
  details.SetOriginalLanguage(record->at(VIDEODB_DETAILS_MOVIE_ORIGINAL_LANGUAGE).get_asString());

  if (getDetails)
  {
    if (getDetails & VideoDbDetailsCast)
      GetCast(details.m_iDbId, MEDIA::TYPE::MOVIE, details.m_cast);

    if (getDetails & VideoDbDetailsTag)
      GetTags(details.m_iDbId, MEDIA::TYPE::MOVIE, details.m_tags);

    if (getDetails & VideoDbDetailsRating)
      GetRatings(details.m_iDbId, MEDIA::TYPE::MOVIE, details.m_ratings);

    if (getDetails & VideoDbDetailsUniqueID)
     GetUniqueIDs(details.m_iDbId, MEDIA::TYPE::MOVIE, details);

    if (getDetails & VideoDbDetailsShowLink)
    {
      // create tvshowlink string
      std::vector<int> links;
      GetLinksToTvShow(idMovie, links);
      for (int link : links)
      {
        std::string strSQL =
            PrepareSQL("select c%02d from tvshow where idShow=%i", VIDEODB_ID_TV_TITLE, link);
        m_pDS2->query(strSQL);
        if (!m_pDS2->eof())
          details.m_showLink.emplace_back(m_pDS2->fv(0).get_asString());
      }
      m_pDS2->close();
    }

    if (getDetails & VideoDbDetailsStream)
      GetStreamDetails(details);

    details.m_parsedDetails = getDetails;
  }
  return details;
}

CSetInfoTag CVideoDatabase::GetDetailsForSet(dbiplus::Dataset& pDS) const
{
  return GetDetailsForSet(pDS.get_sql_record());
}

CSetInfoTag CVideoDatabase::GetDetailsForSet(const dbiplus::sql_record* const record) const
{
  CSetInfoTag details;

  if (!record)
    return details;

  int idSet = record->at(0).get_asInt();

  GetDetailsFromDB(record, VIDEODB_ID_SET_MIN, VIDEODB_ID_SET_MAX, DbSetOffsets, details, 1);
  details.SetSortTitle(record->at(VIDEODB_DETAILS_SET_SORTTITLE).get_asString());

  details.SetID(idSet);

  return details;
}

CVideoInfoTag CVideoDatabase::GetDetailsForTvShow(dbiplus::Dataset& pDS,
                                                  int getDetails /* = VideoDbDetailsNone */,
                                                  CFileItem* item /* = nullptr */)

{
  return GetDetailsForTvShow(pDS.get_sql_record(), getDetails, item);
}

CVideoInfoTag CVideoDatabase::GetDetailsForTvShow(const dbiplus::sql_record* const record,
                                                  int getDetails /* = VideoDbDetailsNone */,
                                                  CFileItem* item /* = nullptr */)
{
  CVideoInfoTag details;

  if (!record)
    return details;

  int idTvShow = record->at(0).get_asInt();

  GetDetailsFromDB(record, VIDEODB_ID_TV_MIN, VIDEODB_ID_TV_MAX, DbTvShowOffsets, details, 1);
  details.m_bHasPremiered = details.m_premiered.IsValid();
  details.m_iDbId = idTvShow;
  details.SetMediaType(MEDIA::TYPE::TV_SHOW);
  details.m_strPath = record->at(VIDEODB_DETAILS_TVSHOW_PATH).get_asString();
  details.m_basePath = details.m_strPath;
  details.m_parentPathID = record->at(VIDEODB_DETAILS_TVSHOW_PARENTPATHID).get_asInt();
  details.m_dateAdded.SetFromDBDateTime(record->at(VIDEODB_DETAILS_TVSHOW_DATEADDED).get_asString());
  details.m_lastPlayed.SetFromDBDateTime(record->at(VIDEODB_DETAILS_TVSHOW_LASTPLAYED).get_asString());
  details.m_iSeason = record->at(VIDEODB_DETAILS_TVSHOW_NUM_SEASONS).get_asInt();
  details.m_iEpisode = record->at(VIDEODB_DETAILS_TVSHOW_NUM_EPISODES).get_asInt();
  details.SetPlayCount(record->at(VIDEODB_DETAILS_TVSHOW_NUM_WATCHED).get_asInt());
  details.m_strShowTitle = details.m_strTitle;
  details.m_iUserRating = record->at(VIDEODB_DETAILS_TVSHOW_USER_RATING).get_asInt();
  details.SetRating(record->at(VIDEODB_DETAILS_TVSHOW_RATING).get_asFloat(),
                    record->at(VIDEODB_DETAILS_TVSHOW_VOTES).get_asInt(),
                    record->at(VIDEODB_DETAILS_TVSHOW_RATING_TYPE).get_asString(), true);
  details.SetUniqueID(record->at(VIDEODB_DETAILS_TVSHOW_UNIQUEID_VALUE).get_asString(), record->at(VIDEODB_DETAILS_TVSHOW_UNIQUEID_TYPE).get_asString(), true);
  details.SetDuration(record->at(VIDEODB_DETAILS_TVSHOW_DURATION).get_asInt());
  details.SetOriginalLanguage(record->at(VIDEODB_DETAILS_TVSHOW_ORIGINAL_LANGUAGE).get_asString());
  details.SetTagLine(record->at(VIDEODB_DETAILS_TVSHOW_TAGLINE).get_asString());

  const int inProgressEpisodes = record->at(VIDEODB_DETAILS_TVSHOW_NUM_INPROGRESS).get_asInt();

  if (getDetails)
  {
    if (getDetails & VideoDbDetailsCast)
    {
      GetCast(details.m_iDbId, MEDIA::TYPE::TV_SHOW, details.m_cast);
    }

    if (getDetails & VideoDbDetailsTag)
      GetTags(details.m_iDbId, MEDIA::TYPE::TV_SHOW, details.m_tags);

    if (getDetails & VideoDbDetailsRating)
      GetRatings(details.m_iDbId, MEDIA::TYPE::TV_SHOW, details.m_ratings);

    if (getDetails & VideoDbDetailsUniqueID)
      GetUniqueIDs(details.m_iDbId, MEDIA::TYPE::TV_SHOW, details);

    details.m_parsedDetails = getDetails;
  }

  if (item)
  {
    item->SetDateTime(details.GetPremiered());
    item->SetProperty(ITEM::PROPERTY::TOTAL_SEASONS, details.m_iSeason);
    VIDEO::UTILS::SetEpisodeCounts(*item, details.m_iEpisode, details.GetPlayCount());
    item->SetProperty(ITEM::PROPERTY::IN_PROGRESS_EPISODES, inProgressEpisodes);
  }
  details.SetPlayCount((details.m_iEpisode <= details.GetPlayCount()) ? 1 : 0);

  return details;
}

CVideoInfoTag CVideoDatabase::GetBasicDetailsForEpisode(dbiplus::Dataset& pDS) const
{
  return GetBasicDetailsForEpisode(pDS.get_sql_record());
}

CVideoInfoTag CVideoDatabase::GetBasicDetailsForEpisode(
    const dbiplus::sql_record* const record) const
{
  CVideoInfoTag details;

  if (!record)
    return details;

  int idEpisode = record->at(0).get_asInt();

  GetDetailsFromDB(record, VIDEODB_ID_EPISODE_MIN, VIDEODB_ID_EPISODE_MAX, DbEpisodeOffsets, details);
  details.m_iDbId = idEpisode;
  details.SetMediaType(MEDIA::TYPE::EPISODE);
  details.m_iFileId = record->at(VIDEODB_DETAILS_FILEID).get_asInt();
  details.m_iIdShow = record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_ID).get_asInt();
  details.m_iIdSeason = record->at(VIDEODB_DETAILS_EPISODE_SEASON_ID).get_asInt();
  details.m_iUserRating = record->at(VIDEODB_DETAILS_EPISODE_USER_RATING).get_asInt();

  return details;
}

CVideoInfoTag CVideoDatabase::GetDetailsForEpisode(dbiplus::Dataset& pDS,
                                                   int getDetails /* = VideoDbDetailsNone */)
{
  return GetDetailsForEpisode(pDS.get_sql_record(), getDetails);
}

CVideoInfoTag CVideoDatabase::GetDetailsForEpisode(const dbiplus::sql_record* const record, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoInfoTag details;

  if (!record)
    return details;

  details = GetBasicDetailsForEpisode(record);

  details.m_strPath = record->at(VIDEODB_DETAILS_EPISODE_PATH).get_asString();
  const std::string episodeVersionFilePath{
      record->at(VIDEODB_DETAILS_EPISODE_VERSION_FILEPATH).get_asString()};
  if (!episodeVersionFilePath.empty())
    details.m_strFileNameAndPath = episodeVersionFilePath;
  else
  {
    std::string strFileName = record->at(VIDEODB_DETAILS_EPISODE_FILE).get_asString();
    ConstructPath(details.m_strFileNameAndPath, details.m_strPath, strFileName);
  }
  details.SetPlayCount(record->at(VIDEODB_DETAILS_EPISODE_PLAYCOUNT).get_asInt());
  details.m_lastPlayed.SetFromDBDateTime(record->at(VIDEODB_DETAILS_EPISODE_LASTPLAYED).get_asString());
  details.m_dateAdded.SetFromDBDateTime(record->at(VIDEODB_DETAILS_EPISODE_DATEADDED).get_asString());
  details.m_strMPAARating = record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_MPAA).get_asString();
  details.m_strShowTitle = record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_NAME).get_asString();
  details.m_genre = StringUtils::Split(record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_GENRE).get_asString(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
  details.m_studio = StringUtils::Split(record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_STUDIO).get_asString(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
  details.SetPremieredFromDBDate(record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_AIRED).get_asString());
  details.SetOriginalLanguage(
      record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_ORIGINAL_LANGUAGE).get_asString());

  details.SetResumePoint(record->at(VIDEODB_DETAILS_EPISODE_RESUME_TIME).get_asInt(),
                         record->at(VIDEODB_DETAILS_EPISODE_TOTAL_TIME).get_asInt(),
                         record->at(VIDEODB_DETAILS_EPISODE_PLAYER_STATE).get_asString());

  details.SetRating(record->at(VIDEODB_DETAILS_EPISODE_RATING).get_asFloat(),
                    record->at(VIDEODB_DETAILS_EPISODE_VOTES).get_asInt(),
                    record->at(VIDEODB_DETAILS_EPISODE_RATING_TYPE).get_asString(), true);
  details.SetUniqueID(record->at(VIDEODB_DETAILS_EPISODE_UNIQUEID_VALUE).get_asString(), record->at(VIDEODB_DETAILS_EPISODE_UNIQUEID_TYPE).get_asString(), true);

  const auto& bookmarkId = record->at(VIDEODB_DETAILS_EPISODE_BOOKMARK_ID);
  details.m_iBookmarkId = bookmarkId.get_isNull() ? -1 : bookmarkId.get_asInt();

  if (getDetails)
  {
    if (getDetails & VideoDbDetailsCast)
    {
      GetCast(details.m_iDbId, MEDIA::TYPE::EPISODE, details.m_cast);
      GetCast(details.m_iIdShow, MEDIA::TYPE::TV_SHOW, details.m_cast);
    }

    if (getDetails & VideoDbDetailsRating)
      GetRatings(details.m_iDbId, MEDIA::TYPE::EPISODE, details.m_ratings);

    if (getDetails & VideoDbDetailsUniqueID)
      GetUniqueIDs(details.m_iDbId, MEDIA::TYPE::EPISODE, details);

    if (getDetails &  VideoDbDetailsBookmark)
      GetBookMarkForEpisode(details, details.m_EpBookmark);

    if (getDetails & VideoDbDetailsStream)
      GetStreamDetails(details);

    details.m_parsedDetails = getDetails;
  }
  return details;
}

CVideoInfoTag CVideoDatabase::GetDetailsForMusicVideo(dbiplus::Dataset& pDS,
                                                      int getDetails /* = VideoDbDetailsNone */)
{
  return GetDetailsForMusicVideo(pDS.get_sql_record(), getDetails);
}

CVideoInfoTag CVideoDatabase::GetDetailsForMusicVideo(const dbiplus::sql_record* const record, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoInfoTag details;
  CArtist artist;

  if (!record)
    return details;

  int idMVideo = record->at(0).get_asInt();

  GetDetailsFromDB(record, VIDEODB_ID_MUSICVIDEO_MIN, VIDEODB_ID_MUSICVIDEO_MAX, DbMusicVideoOffsets, details);
  details.m_iDbId = idMVideo;
  details.SetMediaType(MEDIA::TYPE::MUSIC_VIDEO);

  details.m_iFileId = record->at(VIDEODB_DETAILS_FILEID).get_asInt();
  details.m_strPath = record->at(VIDEODB_DETAILS_MUSICVIDEO_PATH).get_asString();
  const std::string mvideoVersionFilePath{
      record->at(VIDEODB_DETAILS_MUSICVIDEO_VERSION_FILEPATH).get_asString()};
  if (!mvideoVersionFilePath.empty())
    details.m_strFileNameAndPath = mvideoVersionFilePath;
  else
  {
    std::string strFileName = record->at(VIDEODB_DETAILS_MUSICVIDEO_FILE).get_asString();
    ConstructPath(details.m_strFileNameAndPath, details.m_strPath, strFileName);
  }
  details.SetPlayCount(record->at(VIDEODB_DETAILS_MUSICVIDEO_PLAYCOUNT).get_asInt());
  details.m_lastPlayed.SetFromDBDateTime(record->at(VIDEODB_DETAILS_MUSICVIDEO_LASTPLAYED).get_asString());
  details.m_dateAdded.SetFromDBDateTime(record->at(VIDEODB_DETAILS_MUSICVIDEO_DATEADDED).get_asString());
  details.SetResumePoint(record->at(VIDEODB_DETAILS_MUSICVIDEO_RESUME_TIME).get_asInt(),
                         record->at(VIDEODB_DETAILS_MUSICVIDEO_TOTAL_TIME).get_asInt(),
                         record->at(VIDEODB_DETAILS_MUSICVIDEO_PLAYER_STATE).get_asString());
  details.m_iUserRating = record->at(VIDEODB_DETAILS_MUSICVIDEO_USER_RATING).get_asInt();
  details.SetUniqueID(record->at(VIDEODB_DETAILS_MUSICVIDEO_UNIQUEID_VALUE).get_asString(),
                      record->at(VIDEODB_DETAILS_MUSICVIDEO_UNIQUEID_TYPE).get_asString(), true);
  std::string premieredString = record->at(VIDEODB_DETAILS_MUSICVIDEO_PREMIERED).get_asString();
  if (premieredString.size() == 4)
    details.SetYear(record->at(VIDEODB_DETAILS_MUSICVIDEO_PREMIERED).get_asInt());
  else
    details.SetPremieredFromDBDate(premieredString);

  if (getDetails)
  {
    if (getDetails & VideoDbDetailsTag)
      GetTags(details.m_iDbId, MEDIA::TYPE::MUSIC_VIDEO, details.m_tags);

    if (getDetails & VideoDbDetailsUniqueID)
      GetUniqueIDs(details.m_iDbId, MEDIA::TYPE::MUSIC_VIDEO, details);

    if (getDetails & VideoDbDetailsStream)
      GetStreamDetails(details);

    if (getDetails & VideoDbDetailsCast)
    {
      GetCast(details.m_iDbId, MEDIA::TYPE::MUSIC_VIDEO, details.m_cast);
    }

    details.m_parsedDetails = getDetails;
  }
  return details;
}

void CVideoDatabase::GetCast(int media_id, MEDIA::TYPE media_type, std::vector<SActorInfo> &cast)
{
  try
  {
    if (!m_pDB)
      return;
    if (!m_pDS2)
      return;

    std::string sql = PrepareSQL(
        "SELECT actor.name,"
        "  actor_link.role,"
        "  actor_link.cast_order,"
        "  actor.art_urls,"
        "  art.url "
        "FROM actor_link"
        "  JOIN actor ON"
        "    actor_link.actor_id=actor.actor_id"
        "  LEFT JOIN art ON"
        "    art.media_id=actor.actor_id AND art.media_type='actor' AND art.type='thumb' "
        "WHERE actor_link.media_id=%i AND actor_link.media_type='%s'"
        "ORDER BY actor_link.cast_order, actor_link.actor_id",
        media_id, NameOf(media_type).c_str());
    m_pDS2->query(sql);
    while (!m_pDS2->eof())
    {
      SActorInfo info;
      info.strName = m_pDS2->fv(0).get_asString();
      info.strRole = m_pDS2->fv(1).get_asString();

      // ignore identical actors (since cast might already be prefilled)
      if (std::ranges::none_of(
              cast, [&info](const SActorInfo& actor)
              { return actor.strName == info.strName && actor.strRole == info.strRole; }))
      {
        info.order = m_pDS2->fv(2).get_asInt();
        info.thumbUrl.ParseFromData(m_pDS2->fv(3).get_asString());
        info.thumb = m_pDS2->fv(4).get_asString();
        cast.emplace_back(std::move(info));
      }

      m_pDS2->next();
    }
    m_pDS2->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", media_id, media_type);
  }
}

void CVideoDatabase::GetTags(int media_id, MEDIA::TYPE media_type, std::vector<std::string> &tags)
{
  try
  {
    if (!m_pDB)
      return;
    if (!m_pDS2)
      return;

    std::string sql = PrepareSQL(
        "SELECT tag.name FROM tag INNER JOIN tag_link ON tag_link.tag_id = tag.tag_id WHERE "
        "tag_link.media_id = %i AND tag_link.media_type = '%s' ORDER BY tag.tag_id", media_id,
        NameOf(media_type).c_str());
    m_pDS2->query(sql);
    while (!m_pDS2->eof())
    {
      tags.emplace_back(m_pDS2->fv(0).get_asString());
      m_pDS2->next();
    }
    m_pDS2->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", media_id, media_type);
  }
}

void CVideoDatabase::GetRatings(int media_id, MEDIA::TYPE media_type, RatingMap &ratings)
{
  try
  {
    if (!m_pDB)
      return;
    if (!m_pDS2)
      return;

    std::string sql = PrepareSQL("SELECT rating.rating_type, rating.rating, rating.votes FROM "
                                 "rating WHERE rating.media_id = %i AND rating.media_type = '%s'",
                                 media_id, NameOf(media_type).c_str());
    m_pDS2->query(sql);
    while (!m_pDS2->eof())
    {
      ratings[m_pDS2->fv(0).get_asString()] = CRating(m_pDS2->fv(1).get_asFloat(), m_pDS2->fv(2).get_asInt());
      m_pDS2->next();
    }
    m_pDS2->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", media_id, media_type);
  }
}

void CVideoDatabase::GetUniqueIDs(int media_id, MEDIA::TYPE media_type, CVideoInfoTag& details)
{
  try
  {
    if (!m_pDB)
      return;
    if (!m_pDS2)
      return;

    std::string sql = PrepareSQL(
        "SELECT type, value FROM uniqueid WHERE media_id = %i AND media_type = '%s'", media_id,
        NameOf(media_type).c_str());
    m_pDS2->query(sql);
    while (!m_pDS2->eof())
    {
      details.SetUniqueID(m_pDS2->fv(1).get_asString(), m_pDS2->fv(0).get_asString());
      m_pDS2->next();
    }
    m_pDS2->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}) failed", media_id, media_type);
  }
}

void CVideoDatabase::GetDetailsForList(const std::vector<CVideoInfoTag*>& tags,
                                       MEDIA::TYPE media_type,
                                       int getDetails)
{
  // what the per-item loaders of each type read
  int available{LIST_DETAILS};
  if (media_type == MEDIA::TYPE::EPISODE)
    available &= ~(VideoDbDetailsTag | VideoDbDetailsShowLink);
  else if (media_type == MEDIA::TYPE::TV_SHOW)
    available &= ~(VideoDbDetailsShowLink | VideoDbDetailsStream);
  else if (media_type == MEDIA::TYPE::MUSIC_VIDEO)
    available &= ~(VideoDbDetailsRating | VideoDbDetailsShowLink);
  const int wanted{getDetails & available};

  if (!(getDetails & LIST_DETAILS) || tags.empty() || !m_pDB || !m_pDS2)
    return;

  std::map<int, std::vector<CVideoInfoTag*>> byId;
  std::map<int, std::vector<CVideoInfoTag*>> byShow;
  for (CVideoInfoTag* tag : tags)
  {
    byId[tag->m_iDbId].push_back(tag);
    if (media_type == MEDIA::TYPE::EPISODE)
      byShow[tag->m_iIdShow].push_back(tag);
  }

  // %s in sql takes each chunk of keys, comma separated
  const auto forEachRow = [this](const std::map<int, std::vector<CVideoInfoTag*>>& keys,
                                 const std::string& sql, const auto& onRow)
  {
    auto it = keys.begin();
    while (it != keys.end())
    {
      std::string list;
      for (size_t n = 0; n < LIST_DETAILS_CHUNK && it != keys.end(); ++n, ++it)
      {
        if (!list.empty())
          list += ',';
        list += std::to_string(it->first);
      }
      m_pDS2->query(PrepareSQL(sql, list.c_str()));
      while (!m_pDS2->eof())
      {
        onRow();
        m_pDS2->next();
      }
      m_pDS2->close();
    }
  };
  const std::string type{NameOf(media_type)};

  const auto loadCast = [this, &forEachRow](std::map<int, std::vector<CVideoInfoTag*>>& keys,
                                            const std::string& castType)
  {
    forEachRow(
        keys,
        PrepareSQL("SELECT actor_link.media_id, actor.name, actor_link.role, "
                   "actor_link.cast_order, actor.art_urls, art.url "
                   "FROM actor_link JOIN actor ON actor_link.actor_id=actor.actor_id "
                   "LEFT JOIN art ON art.media_id=actor.actor_id AND "
                   "art.media_type='actor' AND art.type='thumb' "
                   "WHERE actor_link.media_type='%s' AND actor_link.media_id IN (%%s) "
                   "ORDER BY actor_link.media_id, actor_link.cast_order, actor_link.actor_id",
                   castType.c_str()),
        [this, &keys]
        {
          SActorInfo info;
          info.strName = m_pDS2->fv(1).get_asString();
          info.strRole = m_pDS2->fv(2).get_asString();
          info.order = m_pDS2->fv(3).get_asInt();
          info.thumbUrl.ParseFromData(m_pDS2->fv(4).get_asString());
          info.thumb = m_pDS2->fv(5).get_asString();
          for (CVideoInfoTag* tag : keys[m_pDS2->fv(0).get_asInt()])
          {
            if (std::ranges::none_of(
                    tag->m_cast, [&info](const SActorInfo& actor)
                    { return actor.strName == info.strName && actor.strRole == info.strRole; }))
              tag->m_cast.emplace_back(info);
          }
        });
  };

  try
  {
    if (wanted & VideoDbDetailsCast)
    {
      loadCast(byId, type);
      // an episode lists its show's cast after its own
      if (media_type == MEDIA::TYPE::EPISODE)
        loadCast(byShow, NameOf(MEDIA::TYPE::TV_SHOW));
    }

    if (wanted & VideoDbDetailsTag)
    {
      forEachRow(byId,
                 PrepareSQL("SELECT tag_link.media_id, tag.name FROM tag INNER JOIN tag_link ON "
                            "tag_link.tag_id = tag.tag_id WHERE tag_link.media_type = '%s' AND "
                            "tag_link.media_id IN (%%s) ORDER BY tag_link.media_id, tag.tag_id",
                            type.c_str()),
                 [this, &byId]
                 {
                   for (CVideoInfoTag* tag : byId[m_pDS2->fv(0).get_asInt()])
                     tag->m_tags.emplace_back(m_pDS2->fv(1).get_asString());
                 });
    }

    if (wanted & VideoDbDetailsRating)
    {
      forEachRow(byId,
                 PrepareSQL("SELECT media_id, rating_type, rating, votes FROM rating WHERE "
                            "media_type = '%s' AND media_id IN (%%s)",
                            type.c_str()),
                 [this, &byId]
                 {
                   for (CVideoInfoTag* tag : byId[m_pDS2->fv(0).get_asInt()])
                     tag->m_ratings[m_pDS2->fv(1).get_asString()] =
                         CRating(m_pDS2->fv(2).get_asFloat(), m_pDS2->fv(3).get_asInt());
                 });
    }

    if (wanted & VideoDbDetailsUniqueID)
    {
      forEachRow(byId,
                 PrepareSQL("SELECT media_id, type, value FROM uniqueid WHERE media_type = '%s' "
                            "AND media_id IN (%%s)",
                            type.c_str()),
                 [this, &byId]
                 {
                   for (CVideoInfoTag* tag : byId[m_pDS2->fv(0).get_asInt()])
                     tag->SetUniqueID(m_pDS2->fv(2).get_asString(), m_pDS2->fv(1).get_asString());
                 });
    }

    if (wanted & VideoDbDetailsShowLink)
    {
      forEachRow(byId,
                 PrepareSQL("SELECT movielinktvshow.idMovie, tvshow.c%02d FROM movielinktvshow "
                            "JOIN tvshow ON tvshow.idShow = movielinktvshow.idShow WHERE "
                            "movielinktvshow.idMovie IN (%%s) "
                            "ORDER BY movielinktvshow.idMovie, movielinktvshow.idShow",
                            VIDEODB_ID_TV_TITLE),
                 [this, &byId]
                 {
                   for (CVideoInfoTag* tag : byId[m_pDS2->fv(0).get_asInt()])
                     tag->m_showLink.emplace_back(m_pDS2->fv(1).get_asString());
                 });
    }

    if (wanted & VideoDbDetailsStream)
      GetStreamDetailsForList(tags);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", type);
  }

  for (CVideoInfoTag* tag : tags)
    tag->m_parsedDetails = getDetails;
}

bool CVideoDatabase::AddStreamDetailsForList(const std::vector<CVideoInfoTag*>& tags)
{
  std::map<int, std::vector<CVideoInfoTag*>> byFile;
  for (CVideoInfoTag* tag : tags)
  {
    if (tag->m_iFileId >= 0)
      byFile[tag->m_iFileId].push_back(tag);
  }
  if (byFile.empty())
    return true;
  if (!m_pDB || !m_pDS2)
    return false;

  try
  {
    for (auto it = byFile.begin(); it != byFile.end();)
    {
      const auto chunk{it};
      std::string list;
      for (size_t n = 0; n < LIST_DETAILS_CHUNK && it != byFile.end(); ++n, ++it)
      {
        if (!list.empty())
          list += ',';
        list += std::to_string(it->first);
      }

      // As GetStreamDetails() reads them, a tag takes the rows of its version on the file: the
      // one it carries, else its media item's, else the file's only one. Without one it takes
      // the file's rows no version owns, never another item's.
      struct FileVersion
      {
        int idVersion;
        int idMedia;
        std::string mediaType;
      };
      std::map<int, std::vector<FileVersion>> versions;
      m_pDS2->query(PrepareSQL(
          "SELECT idVersion, idFile, idMedia, media_type FROM videoversion WHERE idFile IN (%s)",
          list.c_str()));
      while (!m_pDS2->eof())
      {
        versions[m_pDS2->fv(1).get_asInt()].emplace_back(
            FileVersion{.idVersion = m_pDS2->fv(0).get_asInt(),
                        .idMedia = m_pDS2->fv(2).get_asInt(),
                        .mediaType = m_pDS2->fv(3).get_asString()});
        m_pDS2->next();
      }
      m_pDS2->close();

      std::map<const CVideoInfoTag*, int> rowsOf; // the version whose rows a tag takes, or -1
      for (auto file = chunk; file != it; ++file)
      {
        const std::vector<FileVersion>& fileVersions{versions[file->first]};
        for (const CVideoInfoTag* tag : file->second)
        {
          const int idVersion{tag->GetAssetInfo().GetVersionId()};
          auto version{
              std::ranges::find_if(fileVersions, [idVersion](const FileVersion& v)
                                   { return idVersion >= 0 && v.idVersion == idVersion; })};
          if (version == fileVersions.end())
            version = std::ranges::find_if(fileVersions,
                                           [tag](const FileVersion& v)
                                           {
                                             return tag->m_iDbId >= 0 &&
                                                    v.idMedia == tag->m_iDbId &&
                                                    v.mediaType == NameOf(tag->GetMediaType());
                                           });
          const FileVersion* own{version != fileVersions.end() ? &*version
                                 : fileVersions.size() == 1    ? &fileVersions.front()
                                                               : nullptr};
          rowsOf[tag] = own ? own->idVersion : -1;
        }
      }

      m_pDS2->query(PrepareSQL("SELECT * FROM streamdetails WHERE idFile IN (%s)", list.c_str()));
      while (!m_pDS2->eof())
      {
        const int rowVersion{m_pDS2->fv("idVersion").get_isNull()
                                 ? -1
                                 : m_pDS2->fv("idVersion").get_asInt()};
        for (CVideoInfoTag* tag : byFile[m_pDS2->fv(0).get_asInt()])
        {
          if (rowsOf[tag] == rowVersion)
            AddStreamDetailFromRow(*m_pDS2, tag->m_streamDetails);
        }
        m_pDS2->next();
      }
      m_pDS2->close();
      AddStoredContentGeometryForList(byFile, list);
    }
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

void CVideoDatabase::GetStreamDetailsForList(const std::vector<CVideoInfoTag*>& tags)
{
  for (CVideoInfoTag* tag : tags)
  {
    if (tag->m_iFileId >= 0)
      tag->m_streamDetails.Reset();
  }
  AddStreamDetailsForList(tags);
  for (CVideoInfoTag* tag : tags)
  {
    if (tag->m_iFileId < 0)
      continue;

    tag->m_streamDetails.DetermineBestStreams();
    if (const int duration{tag->m_streamDetails.GetVideoDuration()}; duration > 0)
      tag->SetDuration(duration);
  }
}

bool CVideoDatabase::GetArtForItems(const std::string& mediaType,
                                    const std::vector<int>& ids,
                                    std::map<int, KODI::ART::Artwork>& art)
{
  if (ids.empty())
    return true;
  if (!m_pDB || !m_pDS2)
    return false;

  try
  {
    for (size_t start = 0; start < ids.size(); start += LIST_DETAILS_CHUNK)
    {
      std::string list;
      for (size_t i = start; i < std::min(ids.size(), start + LIST_DETAILS_CHUNK); ++i)
      {
        if (!list.empty())
          list += ',';
        list += std::to_string(ids[i]);
      }
      m_pDS2->query(PrepareSQL("SELECT media_id, type, url FROM art WHERE media_type='%s' AND "
                               "media_id IN (%s)",
                               mediaType.c_str(), list.c_str()));
      while (!m_pDS2->eof())
      {
        art[m_pDS2->fv(0).get_asInt()].try_emplace(m_pDS2->fv(1).get_asString(),
                                                   m_pDS2->fv(2).get_asString());
        m_pDS2->next();
      }
      m_pDS2->close();
    }
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", mediaType);
  }
  return false;
}

bool CVideoDatabase::GetVideoSettings(const CFileItem &item, CVideoSettings &settings)
{
  const int idFile{GetFileId(item)};
  int idVersion{GetVideoVersionIdByPath(item.GetDynPath())};
  if (idVersion < 0 && item.HasVideoInfoTag())
  {
    const CVideoInfoTag* tag{item.GetVideoInfoTag()};
    idVersion = tag->GetAssetInfo().GetVersionId();
    if (idVersion < 0)
      idVersion = GetVideoVersionId(idFile, tag->m_iDbId, tag->GetMediaType());
  }
  if (idVersion < 0 && !IsVfsMediaPath(item.GetDynPath()))
    idVersion = GetVideoVersionIdByFile(idFile);
  return GetVideoSettings(idFile, settings, idVersion);
}

bool CVideoDatabase::GetVideoSettings(const std::string &filePath, CVideoSettings &settings)
{
  const int idFile{GetFileId(filePath)};
  int idVersion{GetVideoVersionIdByPath(filePath)};
  if (idVersion < 0 && !IsVfsMediaPath(filePath))
    idVersion = GetVideoVersionIdByFile(idFile);
  return GetVideoSettings(idFile, settings, idVersion);
}

bool CVideoDatabase::GetVideoSettings(int idFile, CVideoSettings& settings, int idVersion /*= -1*/)
{
  try
  {
    if (idFile < 0) return false;
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    // a version's own settings, else the file's, never another item's on it
    std::string strSQL;
    if (idVersion >= 0)
      strSQL = PrepareSQL("select * from settings where idFile = %i and idVersion = %i", idFile,
                          idVersion);
    else
      strSQL = PrepareSQL("select * from settings where idFile = %i and idVersion is NULL", idFile);
    m_pDS->query( strSQL );

    if (m_pDS->num_rows() > 0)
    { // get the video settings info
      settings.m_AudioDelay = m_pDS->fv("AudioDelay").get_asFloat();
      settings.m_AudioStream = m_pDS->fv("AudioStream").get_asInt();
      settings.m_Brightness = m_pDS->fv("Brightness").get_asFloat();
      settings.m_Contrast = m_pDS->fv("Contrast").get_asFloat();
      settings.m_Hue = m_pDS->fv("Hue").get_asFloat();
      settings.m_Saturation = m_pDS->fv("Saturation").get_asFloat();
      settings.m_CustomPixelRatio = m_pDS->fv("PixelRatio").get_asFloat();
      settings.m_CustomNonLinStretch = m_pDS->fv("NonLinStretch").get_asBool();
      settings.m_NoiseReduction = m_pDS->fv("NoiseReduction").get_asFloat();
      settings.m_PostProcess = m_pDS->fv("PostProcess").get_asBool();
      settings.m_Sharpness = m_pDS->fv("Sharpness").get_asFloat();
      settings.m_CustomVerticalShift = m_pDS->fv("VerticalShift").get_asFloat();
      settings.m_Gamma = m_pDS->fv("Gamma").get_asFloat();
      settings.m_SubtitleDelay = m_pDS->fv("SubtitleDelay").get_asFloat();
      settings.m_SubtitleOn = m_pDS->fv("SubtitlesOn").get_asBool();
      settings.m_SubtitleStream = m_pDS->fv("SubtitleStream").get_asInt();
      settings.m_ViewMode = ViewModeFromStored(m_pDS->fv("ViewMode").get_asInt());
      settings.m_ResumeTime = m_pDS->fv("ResumeTime").get_asInt();
      settings.m_InterlaceMethod = (EINTERLACEMETHOD)m_pDS->fv("Deinterlace").get_asInt();
      settings.m_VolumeAmplification = m_pDS->fv("VolumeAmplification").get_asFloat();
      settings.m_ScalingMethod = (ESCALINGMETHOD)m_pDS->fv("ScalingMethod").get_asInt();
      settings.m_StereoMode = m_pDS->fv("StereoMode").get_asInt();
      settings.m_StereoInvert = m_pDS->fv("StereoInvert").get_asBool();
      settings.m_VideoStream = m_pDS->fv("VideoStream").get_asInt();
      settings.m_ToneMapMethod =
          static_cast<ETONEMAPMETHOD>(m_pDS->fv("TonemapMethod").get_asInt());
      settings.m_ToneMapParam = m_pDS->fv("TonemapParam").get_asFloat();
      settings.m_Orientation = m_pDS->fv("Orientation").get_asInt();
      settings.m_CenterMixLevel = m_pDS->fv("CenterMixLevel").get_asInt();
      settings.m_declaredAspect = m_pDS->fv("DeclaredAspect").get_asFloat();
      settings.m_declaredOn = m_pDS->fv("DeclaredOn").get_asString();
      settings.m_detectedWhenDeclared = m_pDS->fv("DetectedWhenDeclared").get_asFloat();
      m_pDS->close();
      settings.m_isDefaultVideoSettings = false;
      return true;
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

void CVideoDatabase::SetVideoSettings(const CFileItem &item, const CVideoSettings &settings)
{
  int idFile = AddFile(item);
  int idVersion{GetVideoVersionIdByPath(item.GetDynPath())};
  if (idVersion < 0 && item.HasVideoInfoTag())
  {
    const CVideoInfoTag* tag{item.GetVideoInfoTag()};
    idVersion = tag->GetAssetInfo().GetVersionId();
    if (idVersion < 0)
      idVersion = GetVideoVersionId(idFile, tag->m_iDbId, tag->GetMediaType());
  }
  if (idVersion < 0 && !IsVfsMediaPath(item.GetDynPath()))
    idVersion = GetVideoVersionIdByFile(idFile);
  SetVideoSettings(idFile, settings, idVersion);
}

void CVideoDatabase::SetVideoSettings(int idFile,
                                      const CVideoSettings& setting,
                                      int idVersion /*= -1*/)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;
    if (idFile < 0)
      return;

    // only the version's own row is updated in place; the file's unowned row stays the
    // file's, and a version storing settings for the first time gets its own inserted below
    std::string strSQL;
    if (idVersion >= 0)
      strSQL = PrepareSQL("select idVersion from settings where idFile=%i and idVersion=%i",
                          idFile, idVersion);
    else
      strSQL = PrepareSQL("select idVersion from settings where idFile=%i and idVersion is NULL",
                          idFile);
    m_pDS->query( strSQL );
    if (m_pDS->num_rows() > 0)
    {
      m_pDS->close();
      // update the item
      strSQL = PrepareSQL(
          "update settings set "
          "Deinterlace=%i,ViewMode=%i,PixelRatio=%f,VerticalShift=%f,"
          "AudioStream=%i,SubtitleStream=%i,SubtitleDelay=%f,SubtitlesOn=%i,Brightness=%f,Contrast="
          "%f,Gamma=%f,"
          "VolumeAmplification=%f,AudioDelay=%f,Sharpness=%f,NoiseReduction=%f,NonLinStretch=%i,"
          "PostProcess=%i,ScalingMethod=%i,",
          setting.m_InterlaceMethod, setting.m_ViewMode,
          static_cast<double>(setting.m_CustomPixelRatio),
          static_cast<double>(setting.m_CustomVerticalShift), setting.m_AudioStream,
          setting.m_SubtitleStream, static_cast<double>(setting.m_SubtitleDelay),
          setting.m_SubtitleOn, static_cast<double>(setting.m_Brightness),
          static_cast<double>(setting.m_Contrast), static_cast<double>(setting.m_Gamma),
          static_cast<double>(setting.m_VolumeAmplification),
          static_cast<double>(setting.m_AudioDelay), static_cast<double>(setting.m_Sharpness),
          static_cast<double>(setting.m_NoiseReduction), setting.m_CustomNonLinStretch,
          setting.m_PostProcess, setting.m_ScalingMethod);
      std::string strSQL2;

      strSQL2 = PrepareSQL(
          "ResumeTime=%i,StereoMode=%i,StereoInvert=%i,VideoStream=%i,"
          "TonemapMethod=%i,TonemapParam=%f,Orientation=%i,CenterMixLevel=%i,"
          "Hue=%f,Saturation=%f,"
          "DeclaredAspect=%f,DeclaredOn='%s',DetectedWhenDeclared=%f",
          setting.m_ResumeTime, setting.m_StereoMode, setting.m_StereoInvert, setting.m_VideoStream,
          setting.m_ToneMapMethod, static_cast<double>(setting.m_ToneMapParam),
          setting.m_Orientation, setting.m_CenterMixLevel, static_cast<double>(setting.m_Hue),
          static_cast<double>(setting.m_Saturation), static_cast<double>(setting.m_declaredAspect),
          setting.m_declaredOn.c_str(), static_cast<double>(setting.m_detectedWhenDeclared));
      strSQL += strSQL2;
      if (idVersion >= 0)
        strSQL += PrepareSQL(" where idFile=%i and idVersion=%i\n", idFile, idVersion);
      else
        strSQL += PrepareSQL(" where idFile=%i and idVersion is NULL\n", idFile);
      m_pDS->exec(strSQL);
      return ;
    }
    else
    { // add the items
      m_pDS->close();
      strSQL = "INSERT INTO settings (idFile,Deinterlace,ViewMode,PixelRatio, VerticalShift, "
               "AudioStream,SubtitleStream,SubtitleDelay,SubtitlesOn,Brightness,"
               "Contrast,Gamma,VolumeAmplification,AudioDelay,"
               "ResumeTime,"
               "Sharpness,NoiseReduction,NonLinStretch,PostProcess,ScalingMethod,StereoMode,"
               "StereoInvert,VideoStream,TonemapMethod,TonemapParam,Orientation,CenterMixLevel,"
               "Hue,Saturation,DeclaredAspect,DeclaredOn,DetectedWhenDeclared,idVersion) "
               "VALUES ";
      const std::string idVersionValue{idVersion >= 0 ? std::to_string(idVersion) : "NULL"};
      strSQL += PrepareSQL(
          "(%i,%i,%i,%f,%f,%i,%i,%f,%i,%f,%f,%f,%f,%f,%i,%f,%f,%i,%i,%i,%i,%i,%i,%i,%f,%i,%i,%f,"
          "%f,%f,'%s',%f,%s)",
          idFile, setting.m_InterlaceMethod, setting.m_ViewMode,
          static_cast<double>(setting.m_CustomPixelRatio),
          static_cast<double>(setting.m_CustomVerticalShift), setting.m_AudioStream,
          setting.m_SubtitleStream, static_cast<double>(setting.m_SubtitleDelay),
          setting.m_SubtitleOn, static_cast<double>(setting.m_Brightness),
          static_cast<double>(setting.m_Contrast), static_cast<double>(setting.m_Gamma),
          static_cast<double>(setting.m_VolumeAmplification),
          static_cast<double>(setting.m_AudioDelay), setting.m_ResumeTime,
          static_cast<double>(setting.m_Sharpness), static_cast<double>(setting.m_NoiseReduction),
          setting.m_CustomNonLinStretch, setting.m_PostProcess, setting.m_ScalingMethod,
          setting.m_StereoMode, setting.m_StereoInvert, setting.m_VideoStream,
          setting.m_ToneMapMethod, static_cast<double>(setting.m_ToneMapParam),
          setting.m_Orientation, setting.m_CenterMixLevel, static_cast<double>(setting.m_Hue),
          static_cast<double>(setting.m_Saturation), static_cast<double>(setting.m_declaredAspect),
          setting.m_declaredOn.c_str(), static_cast<double>(setting.m_detectedWhenDeclared),
          idVersionValue.c_str());
      m_pDS->exec(strSQL);
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idFile);
  }
}

void CVideoDatabase::UpdateArtForItem(int mediaId, const std::string& mediaType) const
{
  if (!m_announceUpdates)
    return;

  AnnounceUpdate(mediaType, mediaId);
}

bool CVideoDatabase::GetArtForAsset(int assetId,
                                    ArtFallbackOptions fallback,
                                    KODI::ART::Artwork& art)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS2)
      return false; // using dataset 2 as we're likely called in loops on dataset 1

    std::string sql{PrepareSQL("SELECT art.media_type, art.type, art.url "
                               "FROM art "
                               "WHERE media_id = %i AND media_type = '%s' ",
                               assetId, NameOf(MEDIA::TYPE::VIDEO_VERSION).c_str())};

    if (fallback == ArtFallbackOptions::PARENT)
      sql.append(PrepareSQL("UNION "
                            "SELECT art.media_type, art.type, art.url "
                            "FROM art "
                            "  JOIN videoversion as vv "
                            "  ON art.media_id = vv.idMedia AND art.media_type = vv.media_type "
                            "WHERE vv.idVersion = %i",
                            assetId));

    m_pDS2->query(sql);
    while (!m_pDS2->eof())
    {
      const std::string mediaType{m_pDS2->fv(0).get_asString()};
      std::string key{m_pDS2->fv(1).get_asString()};
      std::string artUrl{m_pDS2->fv(2).get_asString()};

      if (mediaType == NameOf(MEDIA::TYPE::VIDEO_VERSION))
      {
        // version data has priority over owner's data
        if (!artUrl.empty())
          art.insert_or_assign(std::move(key), std::move(artUrl));
      }
      else if (fallback == ArtFallbackOptions::PARENT)
      {
        // insert if not yet present
        art.try_emplace(std::move(key), std::move(artUrl));
      }
      m_pDS2->next();
    }
    m_pDS2->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "retrieval failed ({})", assetId);
  }
  return false;
}

bool CVideoDatabase::GetTvShowSeasons(int showId, std::map<int, int> &seasons)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS2)
      return false; // using dataset 2 as we're likely called in loops on dataset 1

    // get all seasons for this show
    std::string sql = PrepareSQL("select idSeason,season from seasons where idShow=%i", showId);
    m_pDS2->query(sql);

    seasons.clear();
    while (!m_pDS2->eof())
    {
      seasons.insert(std::make_pair(m_pDS2->fv(1).get_asInt(), m_pDS2->fv(0).get_asInt()));
      m_pDS2->next();
    }
    m_pDS2->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", showId);
  }
  return false;
}

//! @todo combine the two GetTvShowSeasons() overloads
bool CVideoDatabase::GetTvShowSeasons(int showId,
                                      std::map<int, CVideoInfoTag::SeasonAttributes>& seasons)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS2)
      return false; // using dataset 2 as we're likely called in loops on dataset 1

    // Specials excluded as their name is generated/translated and don't have a plot
    const std::string sql = PrepareSQL("SELECT season, name, plot "
                                       "FROM seasons "
                                       "WHERE season > 0 "
                                       "AND ((name IS NOT NULL AND name <> '') "
                                       "  OR (plot IS NOT NULL AND plot <> '')) "
                                       "AND idShow = %i",
                                       showId);
    m_pDS2->query(sql);

    seasons.clear();
    while (!m_pDS2->eof())
    {
      seasons.try_emplace(m_pDS2->fv(0).get_asInt(),
                          CVideoInfoTag::SeasonAttributes{.m_name = m_pDS2->fv(1).get_asString(),
                                                          .m_plot = m_pDS2->fv(2).get_asString()});
      m_pDS2->next();
    }
    m_pDS2->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", showId);
  }
  return false;
}

std::string CVideoDatabase::GetTvShowNamedSeasonById(int tvshowId, int seasonId) const
{
  return GetSingleValue("seasons", "name",
                        PrepareSQL("season=%i AND idShow=%i", seasonId, tvshowId));
}

bool CVideoDatabase::GetTvShowSeasonArt(int showId, KODI::ART::SeasonsArtwork& seasonArt)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS2)
      return false; // using dataset 2 as we're likely called in loops on dataset 1

    std::map<int, int> seasons;
    GetTvShowSeasons(showId, seasons);

    for (const auto& [seasonNumber, seasonId] : seasons)
    {
      KODI::ART::Artwork art;
      GetArtForItem(seasonId, MEDIA::TYPE::SEASON, art);
      seasonArt.try_emplace(seasonNumber, art);
    }
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", showId);
  }
  return false;
}

namespace
{
std::vector<std::string> GetBasicItemAvailableArtTypes(int mediaId,
                                                       VideoDbContentType dbType,
                                                       CVideoDatabase& db)
{
  std::vector<std::string> result;
  CVideoInfoTag tag = db.GetDetailsByTypeAndId(dbType, mediaId);

  //! @todo artwork: fanart stored separately, doesn't need to be
  tag.m_fanart.Unpack();
  if (tag.m_fanart.GetNumFanarts() && std::ranges::find(result, ART::TYPE::FANART) == result.cend())
    result.emplace_back(ART::TYPE::FANART);

  // all other images
  tag.m_strPictureURL.Parse();
  for (const auto& urlEntry : tag.m_strPictureURL.GetUrls())
  {
    std::string artType = urlEntry.m_aspect;
    if (artType.empty())
      artType = tag.GetMediaType() == MEDIA::TYPE::EPISODE ? ART::TYPE::THUMB : ART::TYPE::POSTER;
    if (urlEntry.m_type == CScraperUrl::UrlType::General && // exclude season artwork for TV shows
        !StringUtils::StartsWith(artType, "set.") && // exclude movie set artwork for movies
        std::ranges::find(result, artType) == result.cend())
    {
      result.emplace_back(std::move(artType));
    }
  }
  return result;
}

std::vector<std::string> GetSeasonAvailableArtTypes(int mediaId, CVideoDatabase& db)
{
  CVideoInfoTag tag;
  db.GetSeasonInfo(mediaId, tag);

  std::vector<std::string> result;

  CVideoInfoTag sourceShow;
  db.GetTvShowInfo("", sourceShow, tag.m_iIdShow);
  sourceShow.m_strPictureURL.Parse();
  for (const auto& urlEntry : sourceShow.m_strPictureURL.GetUrls())
  {
    std::string artType = urlEntry.m_aspect;
    if (artType.empty())
      artType = ART::TYPE::POSTER;
    if (urlEntry.m_type == CScraperUrl::UrlType::Season && urlEntry.m_season == tag.m_iSeason &&
        std::ranges::find(result, artType) == result.cend())
    {
      result.emplace_back(std::move(artType));
    }
  }
  return result;
}

std::vector<std::string> GetMovieSetAvailableArtTypes(int mediaId, CVideoDatabase& db)
{
  std::vector<std::string> result;
  CFileItemList items;
  std::string baseDir = StringUtils::Format("{}{}", VIDEO::DB_PATH::MOVIE_SETS, mediaId);
  if (db.GetMoviesNav(baseDir, items))
  {
    for (const auto& item : items)
    {
      CVideoInfoTag* pTag = item->GetVideoInfoTag();
      pTag->m_strPictureURL.Parse();

      for (const auto& urlEntry : pTag->m_strPictureURL.GetUrls())
      {
        if (!StringUtils::StartsWith(urlEntry.m_aspect, "set."))
          continue;

        std::string artType = urlEntry.m_aspect.substr(4);
        if (std::ranges::find(result, artType) == result.cend())
          result.emplace_back(std::move(artType));
      }
    }
  }
  return result;
}

std::vector<CScraperUrl::SUrlEntry> GetBasicItemAvailableArt(int mediaId,
                                                             VideoDbContentType dbType,
                                                             std::string_view artType,
                                                             CVideoDatabase& db)
{
  std::vector<CScraperUrl::SUrlEntry> result;
  CVideoInfoTag tag = db.GetDetailsByTypeAndId(dbType, mediaId);

  if (artType.empty() || artType == ART::TYPE::FANART)
  {
    tag.m_fanart.Unpack();
    for (unsigned int i = 0; i < tag.m_fanart.GetNumFanarts(); i++)
    {
      CScraperUrl::SUrlEntry& url = result.emplace_back(tag.m_fanart.GetImageURL(i));
      url.m_preview = tag.m_fanart.GetPreviewURL(i);
      url.m_aspect = ART::TYPE::FANART;
    }
  }
  tag.m_strPictureURL.Parse();
  for (auto urlEntry : tag.m_strPictureURL.GetUrls())
  {
    if (urlEntry.m_aspect.empty())
      urlEntry.m_aspect =
          tag.GetMediaType() == MEDIA::TYPE::EPISODE ? ART::TYPE::THUMB : ART::TYPE::POSTER;
    if ((urlEntry.m_aspect == artType ||
         (artType.empty() && !StringUtils::StartsWith(urlEntry.m_aspect, "set."))) &&
        urlEntry.m_type == CScraperUrl::UrlType::General)
    {
      result.emplace_back(urlEntry);
    }
  }

  return result;
}

std::vector<CScraperUrl::SUrlEntry> GetSeasonAvailableArt(int mediaId,
                                                          std::string_view artType,
                                                          CVideoDatabase& db)
{
  CVideoInfoTag tag;
  db.GetSeasonInfo(mediaId, tag);

  std::vector<CScraperUrl::SUrlEntry> result;

  CVideoInfoTag sourceShow;
  db.GetTvShowInfo("", sourceShow, tag.m_iIdShow);
  sourceShow.m_strPictureURL.Parse();
  for (auto urlEntry : sourceShow.m_strPictureURL.GetUrls())
  {
    if (urlEntry.m_aspect.empty())
      urlEntry.m_aspect = ART::TYPE::POSTER;
    if ((artType.empty() || urlEntry.m_aspect == artType) &&
      urlEntry.m_type == CScraperUrl::UrlType::Season &&
      urlEntry.m_season == tag.m_iSeason)
    {
      result.emplace_back(urlEntry);
    }
  }
  return result;
}

std::vector<CScraperUrl::SUrlEntry> GetMovieSetAvailableArt(
  int mediaId, const std::string& artType, CVideoDatabase& db)
{
  std::vector<CScraperUrl::SUrlEntry> result;
  CFileItemList items;
  std::string baseDir = StringUtils::Format("{}{}", VIDEO::DB_PATH::MOVIE_SETS, mediaId);
  std::unordered_set<std::string, CVideoDatabase::StringHash, std::equal_to<>> addedURLs;
  if (db.GetMoviesNav(baseDir, items))
  {
    for (const auto& item : items)
    {
      CVideoInfoTag* pTag = item->GetVideoInfoTag();
      pTag->m_strPictureURL.Parse();

      for (auto urlEntry : pTag->m_strPictureURL.GetUrls())
      {
        bool isSetArt = !artType.empty() ? urlEntry.m_aspect == "set." + artType :
          StringUtils::StartsWith(urlEntry.m_aspect, "set.");
        if (isSetArt && addedURLs.insert(urlEntry.m_url).second)
        {
          urlEntry.m_aspect = urlEntry.m_aspect.substr(4);
          result.emplace_back(urlEntry);
        }
      }
    }
  }
  return result;
}

} // namespace

std::vector<CScraperUrl::SUrlEntry> CVideoDatabase::GetAvailableArtForItem(
  int mediaId, MEDIA::TYPE mediaType, const std::string& artType)
{
  switch (mediaType)
  {
    case MEDIA::TYPE::SEASON:
      return GetSeasonAvailableArt(mediaId, artType, *this);
    case MEDIA::TYPE::VIDEO_COLLECTION:
      return GetMovieSetAvailableArt(mediaId, artType, *this);
    default:
      break;
  }
  const VideoDbContentType dbType{DatabaseUtils::VideoContentTypeFromMediaType(mediaType)};

  if (dbType != VideoDbContentType::UNKNOWN)
    return GetBasicItemAvailableArt(mediaId, dbType, artType, *this);
  return {};
}

std::vector<std::string> CVideoDatabase::GetAvailableArtTypesForItem(int mediaId,
                                                                     MEDIA::TYPE mediaType)
{
  switch (mediaType)
  {
    case MEDIA::TYPE::SEASON:
      return GetSeasonAvailableArtTypes(mediaId, *this);
    case MEDIA::TYPE::VIDEO_COLLECTION:
      return GetMovieSetAvailableArtTypes(mediaId, *this);
    default:
      break;
  }
  const VideoDbContentType dbType{DatabaseUtils::VideoContentTypeFromMediaType(mediaType)};

  if (dbType != VideoDbContentType::UNKNOWN)
    return GetBasicItemAvailableArtTypes(mediaId, dbType, *this);
  return {};
}

bool CVideoDatabase::GetStackTimes(const std::string& filePath,
                                   std::vector<std::chrono::milliseconds>& times)
{
  try
  {
    // obtain the FileID (if it exists)
    int idFile = GetFileId(filePath);
    if (idFile < 0) return false;
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;
    // ok, now obtain the settings for this file
    std::string strSQL=PrepareSQL("select times from stacktimes where idFile=%i\n", idFile);
    m_pDS->query( strSQL );
    if (m_pDS->num_rows() > 0)
    { // get the video settings info
      std::chrono::milliseconds timeTotal{0ms};
      std::vector<std::string> timeString = StringUtils::Split(m_pDS->fv("times").get_asString(), ",");
      times.clear();
      for (const auto &i : timeString)
      {
        const std::chrono::milliseconds partTime{static_cast<int64_t>(
            std::stod(i) * 1000.0)}; // Convert from seconds to milliseconds keeping fractional part
        times.emplace_back(partTime);
        timeTotal += partTime;
      }
      m_pDS->close();
      return (timeTotal > 0ms);
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

void CVideoDatabase::SetStackTimes(const std::string& filePath,
                                   const std::vector<std::chrono::milliseconds>& times)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;
    int idFile = AddFile(filePath);
    if (idFile < 0)
      return;

    // delete any existing items
    m_pDS->exec( PrepareSQL("delete from stacktimes where idFile=%i", idFile) );

    // add the items
    std::string timeString;
    for (auto time : times)
      timeString += StringUtils::Format("{:.3f},", static_cast<float>(time.count()) / 1000.0f);
    timeString.pop_back(); // remove trailing comma

    m_pDS->exec( PrepareSQL("insert into stacktimes (idFile,times) values (%i,'%s')\n", idFile, timeString.c_str()) );
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
}

void CVideoDatabase::RemoveContentForPath(const std::string& strPath,
                                          CGUIDialogProgress* progress /* = nullptr */)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    // The records under the path, and for a multipath those under each of its paths, so that one
    // progress dialog covers them all
    std::vector<std::pair<int, std::string>> paths;
    std::vector<std::string> pending{strPath};
    while (!pending.empty())
    {
      const std::string pendingPath{std::move(pending.back())};
      pending.pop_back();
      GetSubPaths(pendingPath, paths, false);
      std::vector<std::string> multiPaths;
      if (URIUtils::IsMultiPath(pendingPath) &&
          CMultiPathDirectory::GetPaths(pendingPath, multiPaths))
        pending.insert(pending.end(), multiPaths.begin(), multiPaths.end());
    }
    // Nothing to remove, so no progress to show
    if (paths.empty())
      return;

    if (progress)
    {
      progress->SetHeading(CVariant{700});
      progress->SetLine(0, CVariant{""});
      progress->SetLine(1, CVariant{313});
      progress->SetLine(2, CVariant{330});
      progress->SetPercentage(0);
      progress->Open();
      progress->ShowProgressBar(true);
    }
    int iCurr = 0;
    for (const auto& [pathId, path] : paths)
    {
      bool bMvidsChecked=false;
      if (progress)
      {
        progress->SetPercentage(
            static_cast<int>(static_cast<float>(iCurr) / static_cast<float>(paths.size()) * 100.f));
        iCurr++;
        progress->Progress();
      }

      const auto tvshowId = GetTvShowId(path);
      if (tvshowId > 0)
        DeleteTvShow(tvshowId);
      else
      {
        std::string strSQL = PrepareSQL("select files.strFilename from files join movie on "
                                        "movie.idFile=files.idFile where files.idPath=%i",
                                        pathId);
        m_pDS2->query(strSQL);
        if (m_pDS2->eof())
        {
          strSQL = PrepareSQL("select files.strFilename from files join musicvideo on "
                              "musicvideo.idFile=files.idFile where files.idPath=%i",
                              pathId);
          m_pDS2->query(strSQL);
          bMvidsChecked = true;
        }
        while (!m_pDS2->eof())
        {
          std::string strMoviePath;
          std::string strFileName = m_pDS2->fv("files.strFilename").get_asString();
          ConstructPath(strMoviePath, path, strFileName);
          const auto movieId = GetMovieId(strMoviePath);
          if (movieId > 0)
            DeleteMovie(movieId, DeleteMovieCascadeAction::ALL_ASSETS,
                        DeleteMovieHashAction::HASH_DELETE, DeleteFileAction::DELETE_IF_UNUSED);
          else
          {
            const auto musicvideoId = GetMusicVideoId(strMoviePath);
            if (musicvideoId > 0)
              DeleteMusicVideo(musicvideoId, false, DeleteFileAction::DELETE_IF_UNUSED);
          }
          m_pDS2->next();
          if (m_pDS2->eof() && !bMvidsChecked)
          {
            strSQL = PrepareSQL("select files.strFilename from files join musicvideo on "
                                "musicvideo.idFile=files.idFile where files.idPath=%i",
                                pathId);
            m_pDS2->query(strSQL);
            bMvidsChecked = true;
          }
        }
        m_pDS2->close();
        m_pDS2->exec(
            PrepareSQL("update path set strContent='', strScraper='', "
                       "strHash='',strSettings='',useFolderNames=0,scanRecursive=0 where idPath=%i",
                       pathId));
      }
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strPath);
  }
  if (progress)
    progress->Close();
}

void CVideoDatabase::SetScraperForPath(const std::string& filePath, const ScraperPtr& scraper, const VIDEO::SScanSettings& settings)
{
  // if we have a multipath, set scraper for all contained paths
  if(URIUtils::IsMultiPath(filePath))
  {
    std::vector<std::string> paths;
    CMultiPathDirectory::GetPaths(filePath, paths);

    for (const auto& path : paths)
      SetScraperForPath(path, scraper, settings);

    return;
  }

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    int idPath = AddPath(filePath);
    if (idPath < 0)
      return;

    // Update
    std::string strSQL;
    if (settings.exclude)
    { //NB See note in ::GetScraperForPath about strContent=='none'
      strSQL = PrepareSQL(
          "UPDATE path SET strContent='', strScraper='', scanRecursive=0, useFolderNames=0, "
          "strSettings='', noUpdate=0, exclude=1, allAudio=%i WHERE idPath=%i",
          settings.m_allExtAudio, idPath);
    }
    else if(!scraper)
    { // catch clearing content, but not excluding
      strSQL = PrepareSQL(
          "UPDATE path SET strContent='', strScraper='', scanRecursive=0, useFolderNames=0, "
          "strSettings='', noUpdate=0, exclude=0, allAudio=%i WHERE idPath=%i",
          settings.m_allExtAudio, idPath);
    }
    else
    {
      std::string content = TranslateContent(scraper->Content());
      strSQL = PrepareSQL(
          "UPDATE path SET strContent='%s', strScraper='%s', scanRecursive=%i, useFolderNames=%i, "
          "strSettings='%s', noUpdate=%i, exclude=0, allAudio=%i WHERE idPath=%i",
          content.c_str(), scraper->ID().c_str(), settings.recurse, settings.parent_name,
          scraper->GetPathSettings().c_str(), settings.noupdate, settings.m_allExtAudio, idPath);
    }
    m_pDS->exec(strSQL);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", filePath);
  }
}

bool CVideoDatabase::ScraperInUse(const std::string &scraperID) const
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    std::string sql = PrepareSQL("select count(1) from path where strScraper='%s'", scraperID.c_str());
    if (!m_pDS->query(sql) || m_pDS->num_rows() == 0)
      return false;
    bool found = m_pDS->fv(0).get_asInt() > 0;
    m_pDS->close();
    return found;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", scraperID);
  }
  return false;
}

bool CVideoDatabase::LookupByFolders(const std::string &path, bool shows)
{
  // A playlist's path (bluray://.../BDMV/PLAYLIST/) is deeper than its disc's, so would be taken
  // for a folder below the source's root
  const std::string itemPath{URIUtils::IsBlurayPath(path) ? URIUtils::GetDiscFile(path) : path};
  SScanSettings settings;
  bool foundDirectly = false;
  ScraperPtr scraper = GetScraperForPath(itemPath, settings, foundDirectly);
  if (scraper && scraper->Content() == ContentType::TVSHOWS && !shows)
    return false; // episodes
  return settings.parent_name_root; // shows, movies, musicvids
}

bool CVideoDatabase::GetPlayCounts(const std::string &strPath, CFileItemList &items)
{
  std::vector<std::string> paths;
  FlattenMultiPath(strPath, paths);

  // Items listed by a plugin may have any URL, so if a plugin contributed to the listing every
  // playable item is looked up individually
  const bool hasPlugin{std::ranges::any_of(paths, URIUtils::IsPlugin)};

  // Paths whose files are fetched with a single query each
  std::vector<std::pair<std::string, int>> bulkPaths;
  for (auto& path : paths)
  {
    if (URIUtils::IsPlugin(path))
      continue;
    const int pathID{GetArchiveOrAliasPathId(path)};
    URIUtils::AddSlashAtEnd(path);
    bulkPaths.emplace_back(std::move(path), pathID);
  }

  try
  {
    // error!
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    // a file can hold one resume point per version; pick one deterministically
    // for this file-level overlay, preferring an owned one: an unowned original
    // stays behind unchanged once a version has adopted a copy
    std::string sql =
      "SELECT"
      "  files.strFilename, files.playCount,"
      "  bookmark.timeInSeconds, bookmark.totalTimeInSeconds "
      "FROM files"
      "  LEFT JOIN bookmark ON"
      "    bookmark.idBookmark = (SELECT b2.idBookmark FROM bookmark b2"
      "    WHERE b2.idFile = files.idFile AND b2.type = %i"
      "    ORDER BY b2.idVersion IS NULL, b2.idBookmark LIMIT 1) ";

    // Playable plugin items, and files inside an archive that is not itself a path being listed
    // (they are stored under the archive's own path row), are looked up individually using the
    // same path split as AddFile(). Once a plugin is involved, an archive item is only known to
    // have come from the filesystem if the archive lives in one of the listed folders.
    const auto isListedFolder = [&bulkPaths](const std::string& folder)
    {
      return std::ranges::any_of(bulkPaths, [&folder](const auto& bulk)
                                 { return URIUtils::PathEquals(bulk.first, folder, true); });
    };

    bool found{false};
    for (const auto& item : items)
    {
      if (!item || item->IsFolder())
        continue;
      const bool pluginItem{hasPlugin &&
                            item->GetProperty(ITEM::PROPERTY::IS_PLAYABLE).asBoolean()};
      const CURL itemUrl(item->GetPath());
      bool archiveItem{!pluginItem && URIUtils::IsArchive(itemUrl) &&
                       !itemUrl.GetFileName().empty()};
      if (archiveItem && hasPlugin)
      {
        std::string archiveFolder;
        URIUtils::GetParentPath(item->GetPath(), archiveFolder);
        archiveItem = isListedFolder(archiveFolder);
      }
      if (!pluginItem && !archiveItem)
        continue;

      std::string path;
      std::string filename;
      SplitPath(item->GetPath(), path, filename);
      if (archiveItem && isListedFolder(path))
        continue;

      std::string alias{GetArchiveAliasPath(path)};
      if (alias.empty())
        alias = path;
      m_pDS->query(PrepareSQL(sql + "INNER JOIN path ON files.idPath = path.idPath "
                                    "WHERE files.strFilename='%s' AND path.strPath IN ('%s','%s') "
                                    "ORDER BY path.strPath='%s' DESC",
                              static_cast<int>(CBookmark::RESUME), filename.c_str(), path.c_str(),
                              alias.c_str(), path.c_str()));

      if (!m_pDS->eof())
      {
        found = true;
        // A plugin may supply its own play count
        if (!pluginItem || !item->GetVideoInfoTag()->IsPlayCountSet())
          item->GetVideoInfoTag()->SetPlayCount(m_pDS->fv(1).get_asInt());
        if (!item->GetVideoInfoTag()->GetResumePoint().IsSet())
          item->GetVideoInfoTag()->SetResumePoint(m_pDS->fv(2).get_asInt(),
                                                  m_pDS->fv(3).get_asInt(), "");
      }
      m_pDS->close();
    }

    //! @todo also test a single query for the above and below
    for (const auto& [path, pathID] : bulkPaths)
    {
      if (pathID < 0)
        continue; // path (and thus files) aren't in the database

      if (RunQuery(PrepareSQL(sql + "WHERE files.idPath=%i", static_cast<int>(CBookmark::RESUME),
                              pathID)) <= 0)
        continue;

      found = true;
      items.SetFastLookup(true); // note: it's possibly quicker the other way around (map on db returned items)?
      while (!m_pDS->eof())
      {
        std::string itemPath;
        ConstructPath(itemPath, path, m_pDS->fv(0).get_asString());
        CFileItemPtr item = items.Get(itemPath);
        if (item)
        {
          item->GetVideoInfoTag()->SetPlayCount(m_pDS->fv(1).get_asInt());

          if (!item->GetVideoInfoTag()->GetResumePoint().IsSet())
          {
            item->GetVideoInfoTag()->SetResumePoint(m_pDS->fv(2).get_asInt(), m_pDS->fv(3).get_asInt(), "");
          }
        }
        m_pDS->next();
      }
    }

    return found || hasPlugin;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

int CVideoDatabase::GetPlayCount(int iFileId)
{
  if (iFileId < 0)
    return 0;  // not in db, so not watched

  try
  {
    // error!
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string strSQL = PrepareSQL("select playCount from files WHERE idFile=%i", iFileId);
    int count = 0;
    if (m_pDS->query(strSQL))
    {
      // there should only ever be one row returned
      if (m_pDS->num_rows() == 1)
        count = m_pDS->fv(0).get_asInt();
      m_pDS->close();
    }
    return count;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return -1;
}

int CVideoDatabase::GetPlayCount(int iFileId, int idVersion)
{
  // a version owns its watched state: NULL means unwatched, so versions sharing a
  // physical file cannot inherit each other's state through the file
  if (idVersion >= 0)
  {
    const std::string value{GetSingleValue(
        PrepareSQL("SELECT playCount FROM videoversion WHERE idVersion=%i", idVersion))};
    return value.empty() ? 0 : std::atoi(value.c_str());
  }
  return GetPlayCount(iFileId);
}

int CVideoDatabase::GetPlayCount(const std::string& strFilenameAndPath)
{
  const int idFile{GetFileId(strFilenameAndPath)};
  int idVersion{GetVideoVersionIdByPath(strFilenameAndPath)};
  if (idVersion < 0 && !IsVfsMediaPath(strFilenameAndPath))
    idVersion = GetVideoVersionIdByFile(idFile);
  return GetPlayCount(idFile, idVersion);
}

bool CVideoDatabase::IsWatched(MEDIA::TYPE type, int id) const
{
  std::string value;
  switch (type)
  {
    using enum MEDIA::TYPE;
    case TV_SHOW:
      value = GetSingleValue("tvshow_view", "watchedcount", PrepareSQL("idShow = %i", id));
      break;
    case MOVIE:
      value = GetSingleValue("movie_view", "playCount", PrepareSQL("idMovie = %i", id));
      break;
    case EPISODE:
      value = GetSingleValue("episode_view", "playCount", PrepareSQL("idEpisode = %i", id));
      break;
    case MUSIC_VIDEO:
      value = GetSingleValue("musicvideo_view", "playCount", PrepareSQL("idMVideo = %i", id));
      break;
    default:
      return false;
  }
  return std::atoi(value.c_str()) > 0;
}

bool CVideoDatabase::CanClearLastPlayed(MEDIA::TYPE type,
                                        int id,
                                        std::optional<int> playCount) const
{
  return playCount ? *playCount <= 0 : !IsWatched(type, id);
}

bool CVideoDatabase::CanClearLastPlayed(const std::string& file, std::optional<int> playCount)
{
  return playCount ? *playCount <= 0 : GetPlayCount(file) <= 0;
}

int CVideoDatabase::GetPlayCount(const CFileItem &item)
{
  const int idFile{GetFileId(item)};
  int idVersion{GetVideoVersionIdByPath(item.GetDynPath())};
  if (idVersion < 0 && item.HasVideoInfoTag())
  {
    const CVideoInfoTag* tag{item.GetVideoInfoTag()};
    idVersion = tag->GetAssetInfo().GetVersionId();
    if (idVersion < 0)
      idVersion = GetVideoVersionId(idFile, tag->m_iDbId, tag->GetMediaType());
  }
  if (idVersion < 0 && !IsVfsMediaPath(item.GetDynPath()))
    idVersion = GetVideoVersionIdByFile(idFile);
  return GetPlayCount(idFile, idVersion);
}

CDateTime CVideoDatabase::GetLastPlayed(int iFileId)
{
  if (iFileId < 0)
    return {}; // not in db, so not watched

  try
  {
    // error!
    if (nullptr == m_pDB)
      return {};
    if (nullptr == m_pDS)
      return {};

    std::string strSQL = PrepareSQL("select lastPlayed from files WHERE idFile=%i", iFileId);
    CDateTime lastPlayed;
    if (m_pDS->query(strSQL))
    {
      // there should only ever be one row returned
      if (m_pDS->num_rows() == 1)
        lastPlayed.SetFromDBDateTime(m_pDS->fv(0).get_asString());
      m_pDS->close();
    }
    return lastPlayed;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return {};
}

CDateTime CVideoDatabase::GetLastPlayed(const std::string& strFilenameAndPath)
{
  return GetLastPlayed(GetFileId(strFilenameAndPath));
}

void CVideoDatabase::UpdateFanart(const CFileItem& item, VideoDbContentType type)
{
  if (nullptr == m_pDB)
    return;
  if (nullptr == m_pDS)
    return;
  if (!item.HasVideoInfoTag())
    return;

  int mediaId{item.GetVideoInfoTag()->m_iDbId};
  if (mediaId < 0)
    return;

  std::string exec;
  MEDIA::TYPE mediaType{MEDIA::TYPE::NONE};

  if (type == VideoDbContentType::TVSHOWS)
  {
    mediaType = MEDIA::TYPE::TV_SHOW;

    exec = PrepareSQL("UPDATE tvshow set c%02d='%s' WHERE idShow=%i", VIDEODB_ID_TV_FANART,
                      item.GetVideoInfoTag()->m_fanart.m_xml.c_str(), mediaId);
  }
  else if (type == VideoDbContentType::MOVIES)
  {
    // Fanart candidates are shared by all versions of a movie
    // Updating art with the video versions manager dialog uses special items/tag that don't store
    // the movie id as the m_iDbId, special processing to retrieve from the item's path instead.
    //! @todo use standard items and tags in the video versions manager dialog, now that nodes
    //! representing versions and extras exist.
    if (item.GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::VIDEO_VERSION)
    {
      CVideoDbUrl videoUrl;
      if (!videoUrl.FromString(item.GetPath()))
        return;

      CVariant movieIdVariant;
      if (!videoUrl.GetOption("mediaid", movieIdVariant))
        return;

      mediaId = movieIdVariant.asInteger(-1);
      if (mediaId < 0)
        return;
    }
    mediaType = MEDIA::TYPE::MOVIE;

    exec = PrepareSQL("UPDATE movie set c%02d='%s' WHERE idMovie=%i", VIDEODB_ID_FANART,
                      item.GetVideoInfoTag()->m_fanart.m_xml.c_str(), mediaId);
  }
  else
    return;

  try
  {
    m_pDS->exec(exec);

    AnnounceUpdate(mediaType, mediaId);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "error updating fanart for {}", item.GetPath());
  }
}

CDateTime CVideoDatabase::SetPlayCount(const CFileItem& item, int count, const CDateTime& date)
{
  const std::string file{PlayCountFileOf(item)};
  const int held{std::max(GetPlayCount(file), 0)};
  const CDateTime lastPlayed{WritePlayCount(item, count, date)};
  // An add-on's item can show a play count the database never had
  if (lastPlayed.IsValid() && m_announceFileChanges &&
      (held != count ||
       (item.HasVideoInfoTag() && item.GetVideoInfoTag()->GetPlayCount() != count)))
    AnnouncePlayCountChanged(file, count);
  return lastPlayed;
}

CDateTime CVideoDatabase::WritePlayCount(const CFileItem& item, int count, const CDateTime& date)
{
  int id{-1};
  if (item.HasProperty(ITEM::PROPERTY::ORIGINAL_LISTITEM_URL) &&
      URIUtils::IsPlugin(item.GetProperty(ITEM::PROPERTY::ORIGINAL_LISTITEM_URL).asString()))
  {
    CFileItem item2(item);
    item2.SetPath(item.GetProperty(ITEM::PROPERTY::ORIGINAL_LISTITEM_URL).asString());
    id = AddFile(item2);
  }
  else
    id = AddFile(item);
  if (id < 0)
    return {};

  // and mark as watched
  try
  {
    const CDateTime lastPlayed(date.IsValid() ? date : CDateTime::GetCurrentDateTime());

    if (nullptr == m_pDB)
      return {};
    if (nullptr == m_pDS)
      return {};

    std::string setClause;
    if (count)
      setClause = PrepareSQL("playCount=%i,lastPlayed='%s'", count,
                             lastPlayed.GetAsDBDateTime().c_str());
    else if (date.IsValid())
      setClause = PrepareSQL("playCount=NULL,lastPlayed='%s'",
                             lastPlayed.GetAsDBDateTime().c_str());
    else
      setClause = "playCount=NULL,lastPlayed=NULL";

    // the file keeps the values as fallback for its other media items and for file-level queries
    m_pDS->exec("update files set " + setClause + PrepareSQL(" where idFile=%i", id));

    int idVersion{GetVideoVersionIdByPath(item.GetDynPath())};
    if (idVersion < 0 && item.HasVideoInfoTag())
    {
      const CVideoInfoTag* tag{item.GetVideoInfoTag()};
      idVersion = tag->GetAssetInfo().GetVersionId();
      if (idVersion < 0)
        idVersion = GetVideoVersionId(id, tag->m_iDbId, tag->GetMediaType());
    }
    if (idVersion < 0 && !IsVfsMediaPath(item.GetDynPath()))
      idVersion = GetVideoVersionIdByFile(id);
    if (idVersion >= 0)
      m_pDS->exec("update videoversion set " + setClause +
                  PrepareSQL(" where idVersion=%i", idVersion));

    // A file holding several versions is watched while any of them is. Its extras are not what
    // the file is, so they count only on a file holding nothing else.
    if (idVersion >= 0 &&
        GetSingleValueInt(PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE idFile=%i", id)) > 1)
    {
      const std::string counted{PrepareSQL(
          "FROM videoversion WHERE idFile=%i AND (itemType<>%i OR NOT EXISTS (SELECT 1 FROM "
          "videoversion other WHERE other.idFile=%i AND other.itemType<>%i))",
          id, VideoAssetType::EXTRA, id, VideoAssetType::EXTRA)};
      m_pDS->exec("UPDATE files SET playCount=(SELECT MAX(playCount) " + counted +
                  "), lastPlayed=(SELECT MAX(lastPlayed) " + counted + ")" +
                  PrepareSQL(" WHERE idFile=%i", id));
    }

    // We only need to announce changes to video items in the library
    if (item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId > 0)
    {
      ANNOUNCEMENT::EVENT::LIBRARY::Update update{
          .type = item.GetVideoInfoTag()->GetMediaType(),
          .id = item.GetVideoInfoTag()->m_iDbId,
          .item = std::make_shared<CFileItem>(item),
          .transaction = CVideoLibraryQueue::GetInstance().IsScanningLibrary()};
      // Only provide the play count if it has actually changed
      if (item.GetVideoInfoTag()->GetPlayCount() != count)
        update.playCount = count;
      CServiceBroker::GetAnnouncementManager()->Announce(
          ANNOUNCEMENT::VideoLibraryEvent{std::move(update)});
    }

    return lastPlayed;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }

  return {};
}

CDateTime CVideoDatabase::IncrementPlayCount(const CFileItem& item)
{
  return SetPlayCount(item, GetPlayCount(item) + 1);
}

CDateTime CVideoDatabase::UpdateLastPlayed(const CFileItem& item)
{
  return WritePlayCount(item, GetPlayCount(item), CDateTime::GetCurrentDateTime());
}

void CVideoDatabase::UpdateMovieTitle(int idMovie,
                                      const std::string& strNewMovieTitle,
                                      VideoDbContentType iType)
{
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;
    MEDIA::TYPE content{MEDIA::TYPE::NONE};
    if (iType == VideoDbContentType::MOVIES)
    {
      CLog::Log(LOGINFO, "Changing Movie:id:{} New Title:{}", idMovie, strNewMovieTitle);
      content = MEDIA::TYPE::MOVIE;
    }
    else if (iType == VideoDbContentType::EPISODES)
    {
      CLog::Log(LOGINFO, "Changing Episode:id:{} New Title:{}", idMovie, strNewMovieTitle);
      content = MEDIA::TYPE::EPISODE;
    }
    else if (iType == VideoDbContentType::TVSHOWS)
    {
      CLog::Log(LOGINFO, "Changing TvShow:id:{} New Title:{}", idMovie, strNewMovieTitle);
      content = MEDIA::TYPE::TV_SHOW;
    }
    else if (iType == VideoDbContentType::MUSICVIDEOS)
    {
      CLog::Log(LOGINFO, "Changing MusicVideo:id:{} New Title:{}", idMovie, strNewMovieTitle);
      content = MEDIA::TYPE::MUSIC_VIDEO;
    }
    else if (iType == VideoDbContentType::MOVIE_SETS)
    {
      CLog::Log(LOGINFO, "Changing Movie set:id:{} New Title:{}", idMovie, strNewMovieTitle);
      std::string strSQL = PrepareSQL("UPDATE `sets` SET strSet='%s' WHERE idSet=%i",
                                      strNewMovieTitle.c_str(), idMovie);
      m_pDS->exec(strSQL);
    }

    if (content != MEDIA::TYPE::NONE)
    {
      SetSingleValue(iType, idMovie, Field::TITLE, strNewMovieTitle);
      AnnounceUpdate(content, idMovie);
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed on MovieID:{} and Title:{}", idMovie, strNewMovieTitle);
  }
}

bool CVideoDatabase::UpdateVideoSortTitle(int idDb,
                                          const std::string& strNewSortTitle,
                                          VideoDbContentType iType /* = MOVIES */)
{
  try
  {
    if (nullptr == m_pDB || nullptr == m_pDS)
      return false;

    if (iType == VideoDbContentType::MOVIE_SETS)
    {
      // sets have named columns rather than the c%02d columns SetSingleValue writes to
      CLog::Log(LOGINFO, "Changing Movie set:id:{} New Sort Title:{}", idDb, strNewSortTitle);
      m_pDS->exec(PrepareSQL("UPDATE `sets` SET strSortSet = '%s' WHERE idSet = %i",
                             strNewSortTitle.c_str(), idDb));
      AnnounceUpdate(MEDIA::TYPE::VIDEO_COLLECTION, idDb);
      return true;
    }

    if (iType != VideoDbContentType::MOVIES && iType != VideoDbContentType::TVSHOWS)
      return false;

    const MEDIA::TYPE content{iType == VideoDbContentType::TVSHOWS ? MEDIA::TYPE::TV_SHOW
                                                                 : MEDIA::TYPE::MOVIE};

    if (SetSingleValue(iType, idDb, Field::SORT_TITLE, strNewSortTitle))
    {
      AnnounceUpdate(content, idDb);
      return true;
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed on ID: {} and Sort Title: {}", idDb, strNewSortTitle);
  }

  return false;
}

void CVideoDatabase::EraseVideoSettings(const CFileItem &item)
{
  int idFile = GetFileId(item);
  if (idFile < 0)
    return;

  try
  {
    int idVersion{GetVideoVersionIdByPath(item.GetDynPath())};
    if (idVersion < 0 && item.HasVideoInfoTag())
    {
      const CVideoInfoTag* tag{item.GetVideoInfoTag()};
      idVersion = tag->GetAssetInfo().GetVersionId();
      if (idVersion < 0)
        idVersion = GetVideoVersionId(idFile, tag->m_iDbId, tag->GetMediaType());
    }
    if (idVersion < 0 && !IsVfsMediaPath(item.GetDynPath()))
      idVersion = GetVideoVersionIdByFile(idFile);

    // as GetVideoSettings() reads them: the version's own, else the file's, so that the other
    // items on the file keep theirs and the version is left with none
    std::string sql = PrepareSQL("DELETE FROM settings WHERE idFile=%i", idFile);
    sql += idVersion >= 0 ? PrepareSQL(" AND idVersion=%i", idVersion) : " AND idVersion IS NULL";

    CLog::Log(LOGINFO, "Deleting settings information for files {}",
              CURL::GetRedacted(item.GetPath()));
    m_pDS->exec(sql);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
}

void CVideoDatabase::EraseAllVideoSettings()
{
  try
  {
    std::string sql = "DELETE FROM settings";

    CLog::Log(LOGINFO, "Deleting all video settings");
    m_pDS->exec(sql);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
}

void CVideoDatabase::EraseAllVideoSettings(const std::string& path)
{
  std::string itemsToDelete;

  try
  {
    std::string sql = PrepareSQL("SELECT files.idFile FROM files WHERE idFile IN (SELECT idFile FROM files INNER JOIN path ON path.idPath = files.idPath AND path.strPath LIKE \"%s%%\")", path.c_str());
    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      std::string file = m_pDS->fv("files.idFile").get_asString() + ",";
      itemsToDelete += file;
      m_pDS->next();
    }
    m_pDS->close();

    if (!itemsToDelete.empty())
    {
      itemsToDelete = "(" + StringUtils::TrimRight(itemsToDelete, ",") + ")";

      sql = "DELETE FROM settings WHERE idFile IN " + itemsToDelete;
      m_pDS->exec(sql);
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
}

bool CVideoDatabase::GetGenresNav(const std::string& strBaseDir,
                                  CFileItemList& items,
                                  VideoDbContentType idContent /* = UNKNOWN */,
                                  const Filter& filter /* = Filter() */,
                                  bool countOnly /* = false */)
{
  return GetNavCommon(strBaseDir, items, MEDIA::TYPE::GENRE, idContent, filter, countOnly);
}

bool CVideoDatabase::GetCountriesNav(const std::string& strBaseDir,
                                     CFileItemList& items,
                                     VideoDbContentType idContent /* = UNKNOWN */,
                                     const Filter& filter /* = Filter() */,
                                     bool countOnly /* = false */)
{
  return GetNavCommon(strBaseDir, items, MEDIA::TYPE::COUNTRY, idContent, filter, countOnly);
}

bool CVideoDatabase::GetStudiosNav(const std::string& strBaseDir,
                                   CFileItemList& items,
                                   VideoDbContentType idContent /* = UNKNOWN */,
                                   const Filter& filter /* = Filter() */,
                                   bool countOnly /* = false */)
{
  return GetNavCommon(strBaseDir, items, MEDIA::TYPE::STUDIO, idContent, filter, countOnly);
}

bool CVideoDatabase::GetNavCommon(const std::string& strBaseDir,
                                  CFileItemList& items,
                                  MEDIA::TYPE kind,
                                  VideoDbContentType idContent /* = UNKNOWN */,
                                  const Filter& filter /* = Filter() */,
                                  bool countOnly /* = false */)
{
  const char* type{NavTableOf(kind)};
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    std::string strSQL;
    Filter extFilter = filter;
    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
    {
      std::string view;
      const std::string view_id{
          IdColumnOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      const std::string media_type{NameOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      std::string extraField;
      std::string extraJoin;
      if (idContent == VideoDbContentType::MOVIES)
      {
        view       = NameOf(MEDIA::TYPE::MOVIE);
        extraField = "movie_view.playCount";
      }
      else if (idContent == VideoDbContentType::TVSHOWS) //this will not get tvshows with 0 episodes
      {
        view       = NameOf(MEDIA::TYPE::EPISODE);
        // in order to make use of FieldPlaycount in smart playlists we need an extra join
        if (kind == MEDIA::TYPE::TAG)
          extraJoin  = PrepareSQL("JOIN tvshow_view ON tvshow_view.idShow = tag_link.media_id AND tag_link.media_type='tvshow'");
      }
      else if (idContent == VideoDbContentType::MUSICVIDEOS)
      {
        view       = NameOf(MEDIA::TYPE::MUSIC_VIDEO);
        extraField = "musicvideo_view.playCount";
      }
      else
        return false;

      strSQL = "SELECT {} " + PrepareSQL("FROM %s ", type);
      extFilter.fields = PrepareSQL("%s.%s_id, %s.name, path.strPath", type, type, type);
      extFilter.AppendField(extraField);
      extFilter.AppendJoin(PrepareSQL("JOIN %s_link ON %s.%s_id = %s_link.%s_id", type, type, type, type, type));
      extFilter.AppendJoin(PrepareSQL("JOIN %s_view ON %s_link.media_id = %s_view.%s AND %s_link.media_type='%s'", view.c_str(), type, view.c_str(), view_id.c_str(), type, media_type.c_str()));
      extFilter.AppendJoin(PrepareSQL("JOIN files ON files.idFile = %s_view.idFile", view.c_str()));
      extFilter.AppendJoin("JOIN path ON path.idPath = files.idPath");
      extFilter.AppendJoin(extraJoin);
    }
    else
    {
      std::string view, extraField, extraJoin;
      const std::string view_id{
          IdColumnOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      const std::string media_type{NameOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      if (idContent == VideoDbContentType::MOVIES)
      {
        view       = NameOf(MEDIA::TYPE::MOVIE);
        extraField = PrepareSQL("count(1), count(NULLIF(%s_view.playCount, 0))", view.c_str());
      }
      else if (idContent == VideoDbContentType::TVSHOWS)
      {
        view       = NameOf(MEDIA::TYPE::TV_SHOW);
      }
      else if (idContent == VideoDbContentType::MUSICVIDEOS)
      {
        view       = NameOf(MEDIA::TYPE::MUSIC_VIDEO);
        extraField = PrepareSQL("count(1), count(NULLIF(%s_view.playCount, 0))", view.c_str());
      }
      else
        return false;

      strSQL = "SELECT {} " + PrepareSQL("FROM %s ", type);
      extFilter.fields = PrepareSQL("%s.%s_id, %s.name", type, type, type);
      extFilter.AppendField(extraField);
      extFilter.AppendJoin(PrepareSQL("JOIN %s_link ON %s.%s_id = %s_link.%s_id", type, type, type, type, type));
      extFilter.AppendJoin(PrepareSQL("JOIN %s_view ON %s_link.media_id = %s_view.%s AND %s_link.media_type='%s'",
                                      view.c_str(), type, view.c_str(), view_id.c_str(), type, media_type.c_str()));
      extFilter.AppendJoin(extraJoin);
      extFilter.AppendGroup(PrepareSQL("%s.%s_id", type, type));
    }

    if (countOnly)
    {
      extFilter.fields = PrepareSQL("COUNT(DISTINCT %s.%s_id)", type, type);
      extFilter.group.clear();
      extFilter.order.clear();
    }
    strSQL = StringUtils::Format(strSQL, !extFilter.fields.empty() ? extFilter.fields : "*");

    CVideoDbUrl videoUrl;
    if (!BuildSQL(strBaseDir, strSQL, extFilter, strSQL, videoUrl))
      return false;

    int iRowsFound = RunQuery(strSQL);
    if (iRowsFound <= 0)
      return iRowsFound == 0;

    if (countOnly)
    {
      auto item = std::make_shared<CFileItem>();
      item->SetProperty("total", iRowsFound == 1 ? m_pDS->fv(0).get_asInt() : iRowsFound);
      items.Add(std::move(item));

      m_pDS->close();
      return true;
    }

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
    {
      std::map<int, std::pair<std::string,int> > mapItems;
      while (!m_pDS->eof())
      {
        int id = m_pDS->fv(0).get_asInt();
        std::string str = m_pDS->fv(1).get_asString();

        // was this already found?
        auto it = mapItems.find(id);
        if (it == mapItems.end())
        {
          // check path
          if (g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv(2).get_asString(),
                  CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
          {
            if (idContent == VideoDbContentType::MOVIES ||
                idContent == VideoDbContentType::MUSICVIDEOS)
              mapItems.try_emplace(id, str, m_pDS->fv(3).get_asInt()); //fv(3) is file.playCount
            else if (idContent == VideoDbContentType::TVSHOWS)
              mapItems.try_emplace(id, str, 0);
          }
        }
        m_pDS->next();
      }
      m_pDS->close();

      for (const auto& [dbId, details] : mapItems)
      {
        const auto& [label, playcount] = details;

        auto pItem = std::make_shared<CFileItem>(label);
        pItem->GetVideoInfoTag()->m_iDbId = dbId;
        pItem->GetVideoInfoTag()->SetMediaType(kind);

        CVideoDbUrl itemUrl = videoUrl;
        const std::string path = StringUtils::Format("{}/", dbId);
        itemUrl.AppendPath(path);
        pItem->SetPath(itemUrl.ToString());

        pItem->SetFolder(true);
        if (idContent == VideoDbContentType::MOVIES || idContent == VideoDbContentType::MUSICVIDEOS)
          pItem->GetVideoInfoTag()->SetPlayCount(playcount);
        if (!items.Contains(pItem->GetPath()))
        {
          pItem->SetLabelPreformatted(true);
          items.Add(std::move(pItem));
        }
      }
    }
    else
    {
      while (!m_pDS->eof())
      {
        auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
        pItem->GetVideoInfoTag()->m_iDbId = m_pDS->fv(0).get_asInt();
        pItem->GetVideoInfoTag()->SetMediaType(kind);

        CVideoDbUrl itemUrl = videoUrl;
        std::string path = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
        itemUrl.AppendPath(path);
        pItem->SetPath(itemUrl.ToString());

        pItem->SetFolder(true);
        pItem->SetLabelPreformatted(true);
        if (idContent == VideoDbContentType::MOVIES || idContent == VideoDbContentType::MUSICVIDEOS)
        { // fv(3) is the number of videos watched, fv(2) is the total number.  We set the playcount
          // only if the number of videos watched is equal to the total number (i.e. every video watched)
          pItem->GetVideoInfoTag()->SetPlayCount((m_pDS->fv(3).get_asInt() == m_pDS->fv(2).get_asInt()) ? 1 : 0);
        }
        items.Add(std::move(pItem));
        m_pDS->next();
      }
      m_pDS->close();
    }
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetTagsNav(const std::string& strBaseDir,
                                CFileItemList& items,
                                VideoDbContentType idContent /* = UNKNOWN */,
                                const Filter& filter /* = Filter() */,
                                bool countOnly /* = false */)
{
  return GetNavCommon(strBaseDir, items, MEDIA::TYPE::TAG, idContent, filter, countOnly);
}

bool CVideoDatabase::GetSetsNav(const std::string& strBaseDir,
                                CFileItemList& items,
                                VideoDbContentType idContent /* = UNKNOWN */,
                                const Filter& filter /* = Filter() */,
                                bool ignoreSingleMovieSets /* = false */)
{
  if (idContent != VideoDbContentType::MOVIES)
    return false;

  return GetSetsByWhere(strBaseDir, filter, items, ignoreSingleMovieSets);
}

bool CVideoDatabase::GetSetsByWhere(const std::string& strBaseDir, const Filter &filter, CFileItemList& items, bool ignoreSingleMovieSets /* = false */)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    CVideoDbUrl videoUrl;
    if (!videoUrl.FromString(strBaseDir))
      return false;

    Filter setFilter = filter;
    setFilter.join += " JOIN `sets` ON movie_view.idSet = `sets`.idSet";
    if (!setFilter.order.empty())
      setFilter.order += ",";
    setFilter.order += "`sets`.idSet";

    if (!GetMoviesByWhere(strBaseDir, setFilter, items))
      return false;

    CFileItemList sets;
    GroupAttribute groupingAttributes;
    const CUrlOptions::UrlOptions& options = videoUrl.GetOptions();
    auto option = options.find("ignoreSingleMovieSets");

    if (option != options.end())
    {
      groupingAttributes =
          option->second.asBoolean() ? GroupAttributeIgnoreSingleItems : GroupAttributeNone;
    }
    else
    {
      groupingAttributes =
          ignoreSingleMovieSets ? GroupAttributeIgnoreSingleItems : GroupAttributeNone;
    }

    if (!GroupUtils::Group(GroupBySet, strBaseDir, items, sets, groupingAttributes))
      return false;

    items.ClearItems();
    items.Append(sets);

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetMusicVideoAlbumsNav(const std::string& strBaseDir, CFileItemList& items, const Filter &filter /* = Filter() */, bool countOnly /* = false */)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    CVideoDbUrl videoUrl;
    if (!videoUrl.FromString(strBaseDir))
      return false;

    std::string strSQL = "select {} from musicvideo_view ";
    Filter extFilter = filter;
    extFilter.fields = PrepareSQL("musicvideo_view.c%02d, musicvideo_view.idMVideo, actor.name, "
                                  "musicvideo_view.c%02d, musicvideo_view.c%02d, musicvideo_view.c%02d ",
                                  VIDEODB_ID_MUSICVIDEO_ALBUM, VIDEODB_ID_MUSICVIDEO_TITLE,
                                  VIDEODB_ID_MUSICVIDEO_PLOT, VIDEODB_ID_MUSICVIDEO_ARTIST);
    extFilter.AppendJoin(
        PrepareSQL("JOIN actor_link ON actor_link.media_id=musicvideo_view.idMVideo "));
    extFilter.AppendJoin(PrepareSQL("JOIN actor ON actor.actor_id = actor_link.actor_id"));
    extFilter.fields += ", path.strPath";
    extFilter.AppendJoin("join files on files.idFile = musicvideo_view.idFile join path on path.idPath = files.idPath");

    if (StringUtils::EndsWith(strBaseDir,"albums/"))
      extFilter.AppendWhere(PrepareSQL("musicvideo_view.c%02d != ''", VIDEODB_ID_MUSICVIDEO_ALBUM));

    extFilter.AppendGroup(PrepareSQL(" CASE WHEN musicvideo_view.c09 !='' THEN musicvideo_view.c09 "
                                     "ELSE musicvideo_view.c00 END"));

    if (countOnly)
    {
      extFilter.fields = "COUNT(1)";
      extFilter.group.clear();
      extFilter.order.clear();
    }
    strSQL = StringUtils::Format(strSQL, !extFilter.fields.empty() ? extFilter.fields : "*");

    if (!BuildSQL(videoUrl.ToString(), strSQL, extFilter, strSQL, videoUrl))
      return false;

    int iRowsFound = RunQuery(strSQL);
    /* fields returned by query are :-
    (0) - Album title (if any)
    (1) - idMVideo
    (2) - Artist name
    (3) - Music video title
    (4) - Music video plot
    (5) - Music Video artist
    (6) - Path to video
    */
    if (iRowsFound <= 0)
      return iRowsFound == 0;

    if (countOnly)
    {
      auto item = std::make_shared<CFileItem>();
      item->SetProperty("total", iRowsFound == 1 ? m_pDS->fv(0).get_asInt() : iRowsFound);
      items.Add(std::move(item));

      m_pDS->close();
      return true;
    }

    std::list <int> idMVideoList;
    std::list <std::pair<std::string, std::string>> idData;

    while (!m_pDS->eof())
    {
      bool isAlbum = true;
      std::string strAlbum = m_pDS->fv(0).get_asString(); //Album title
      int idMVideo = m_pDS->fv(1).get_asInt();
      if (strAlbum.empty())
      {
        strAlbum = m_pDS->fv(3).get_asString(); // video title if not an album
        isAlbum = false;
      }

      CFileItemPtr pItem(new CFileItem(strAlbum));

      CVideoDbUrl itemUrl = videoUrl;
      std::string path = StringUtils::Format("{}/", idMVideo);
      if (!isAlbum)
      {
        itemUrl.AddOption("albumid", idMVideo);
        path += std::to_string(idMVideo);

        strSQL = PrepareSQL(
            "SELECT type, url FROM art WHERE media_id = %i AND media_type = 'musicvideo'",
            idMVideo);
        m_pDS2->query(strSQL);
        while (!m_pDS2->eof())
        {
          pItem->SetArt(m_pDS2->fv(0).get_asString(), m_pDS2->fv(1).get_asString());
          m_pDS2->next();
        }
        m_pDS2->close();
      }
      itemUrl.AppendPath(path);
      pItem->SetPath(itemUrl.ToString());
      pItem->SetFolder(isAlbum);
      pItem->SetLabelPreformatted(true);

      if (!items.Contains(pItem->GetPath()))
        if (g_passwordManager.IsDatabasePathUnlocked(
                m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          pItem->GetVideoInfoTag()->m_iDbId = idMVideo;
          items.Add(pItem);
          idMVideoList.emplace_back(idMVideo);
          idData.emplace_back(m_pDS->fv(0).get_asString(), m_pDS->fv(5).get_asString());
        }
      m_pDS->next();
    }
    m_pDS->close();

    for (int i = 0; i < items.Size(); i++)
    {
      CVideoInfoTag details;

      if (items[i]->IsFolder())
      {
        details.SetPath(items[i]->GetPath());
        details.m_strAlbum = idData.front().first;
        details.SetMediaType(MEDIA::TYPE::ALBUM);
        details.m_artist.emplace_back(idData.front().second);
        details.m_iDbId = idMVideoList.front();
        items[i]->SetProperty(ITEM::PROPERTY::MUSICVIDEO_MEDIA_TYPE, NameOf(MEDIA::TYPE::ALBUM));
        items[i]->SetLabel(idData.front().first);
        items[i]->SetFromVideoInfoTag(details);

        idMVideoList.pop_front();
        idData.pop_front();
        continue;
      }
      else
      {
        GetMusicVideoInfo("", details, idMVideoList.front());
        items[i]->SetFromVideoInfoTag(details);
        idMVideoList.pop_front();
        idData.pop_front();
      }
    }

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetWritersNav(const std::string& strBaseDir,
                                   CFileItemList& items,
                                   VideoDbContentType idContent /* = UNKNOWN */,
                                   const Filter& filter /* = Filter() */,
                                   bool countOnly /* = false */)
{
  return GetPeopleNav(strBaseDir, items, MEDIA::TYPE::WRITER, idContent, filter, countOnly);
}

bool CVideoDatabase::GetDirectorsNav(const std::string& strBaseDir,
                                     CFileItemList& items,
                                     VideoDbContentType idContent /* = UNKNOWN */,
                                     const Filter& filter /* = Filter() */,
                                     bool countOnly /* = false */)
{
  return GetPeopleNav(strBaseDir, items, MEDIA::TYPE::DIRECTOR, idContent, filter, countOnly);
}

bool CVideoDatabase::GetActorsNav(const std::string& strBaseDir,
                                  CFileItemList& items,
                                  VideoDbContentType idContent /* = UNKNOWN */,
                                  const Filter& filter /* = Filter() */,
                                  bool countOnly /* = false */)
{
  if (GetPeopleNav(strBaseDir, items, MEDIA::TYPE::ACTOR, idContent, filter, countOnly))
  { // set thumbs - ideally this should be in the normal thumb setting routines
    for (int i = 0; i < items.Size() && !countOnly; i++)
    {
      CFileItemPtr pItem = items[i];
      if (idContent == VideoDbContentType::MUSICVIDEOS)
        pItem->SetArt(ART::TYPE::ICON, ART::DEFAULT::ARTIST);
      else
        pItem->SetArt(ART::TYPE::ICON, ART::DEFAULT::ACTOR);
    }
    return true;
  }
  return false;
}

bool CVideoDatabase::GetPeopleNav(const std::string& strBaseDir,
                                  CFileItemList& items,
                                  MEDIA::TYPE kind,
                                  VideoDbContentType idContent /* = UNKNOWN */,
                                  const Filter& filter /* = Filter() */,
                                  bool countOnly /* = false */)
{
  const char* type{NavTableOf(kind)};
  if (nullptr == m_pDB)
    return false;
  if (nullptr == m_pDS)
    return false;

  try
  {
    //! @todo This routine (and probably others at this same level) use playcount as a reference to filter on at a later
    //!       point.  This means that we *MUST* filter these levels as you'll get double ups.  Ideally we'd allow playcount
    //!       to filter through as we normally do for tvshows to save this happening.
    //!       Also, we apply this same filtering logic to the locked or unlocked paths to prevent these from showing.
    //!       Whether or not this should happen is a tricky one - it complicates all the high level categories (everything
    //!       above titles).

    // General routine that the other actor/director/writer routines call

    // get primary genres for movies
    std::string strSQL;
    bool bMainArtistOnly = false;
    Filter extFilter = filter;
    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
    {
      std::string view;
      const std::string view_id{
          IdColumnOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      const std::string media_type{NameOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      std::string extraField;
      std::string extraJoin;
      std::string group;
      if (idContent == VideoDbContentType::MOVIES)
      {
        view       = NameOf(MEDIA::TYPE::MOVIE);
        extraField = "movie_view.playCount";
      }
      else if (idContent == VideoDbContentType::TVSHOWS)
      {
        view       = NameOf(MEDIA::TYPE::EPISODE);
        extraField = "count(DISTINCT idShow)";
        group = "actor.actor_id";
      }
      else if (idContent == VideoDbContentType::EPISODES)
      {
        view       = NameOf(MEDIA::TYPE::EPISODE);
        extraField = "episode_view.playCount";
      }
      else if (idContent == VideoDbContentType::MUSICVIDEOS)
      {
        bMainArtistOnly = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_VIDEOLIBRARY_SHOWPERFORMERS);
        if (StringUtils::EndsWith(strBaseDir, "directors/"))
          // only set this to true if getting artists and show all performers is false
          bMainArtistOnly = false;
        view       = NameOf(MEDIA::TYPE::MUSIC_VIDEO);
        extraField = "count(1), count(NULLIF(musicvideo_view.playCount, 0))";
        if (bMainArtistOnly)
          extraJoin =
              PrepareSQL(" WHERE actor.name IN (SELECT musicvideo_view.c10 from musicvideo_view)");
        group = "actor.actor_id";
      }
      else
        return false;

      strSQL = "SELECT {} FROM actor ";
      extFilter.fields = "actor.actor_id, actor.name, actor.art_urls, path.strPath";
      extFilter.AppendField(extraField);
      extFilter.AppendJoin(PrepareSQL("JOIN %s_link ON actor.actor_id = %s_link.actor_id", type, type));
      extFilter.AppendJoin(PrepareSQL("JOIN %s_view ON %s_link.media_id = %s_view.%s AND %s_link.media_type='%s'", view.c_str(), type, view.c_str(), view_id.c_str(), type, media_type.c_str()));
      extFilter.AppendJoin(PrepareSQL("JOIN files ON files.idFile = %s_view.idFile", view.c_str()));
      extFilter.AppendJoin("JOIN path ON path.idPath = files.idPath");
      extFilter.AppendJoin(extraJoin);
      extFilter.AppendGroup(group);
    }
    else
    {
      std::string view;
      const std::string view_id{
          IdColumnOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      const std::string media_type{NameOf(DatabaseUtils::MediaTypeFromVideoContentType(idContent))};
      std::string extraField;
      std::string extraJoin;
      if (idContent == VideoDbContentType::MOVIES)
      {
        view       = NameOf(MEDIA::TYPE::MOVIE);
        extraField = PrepareSQL("count(1), count(NULLIF(%s_view.playCount, 0))", view.c_str());
      }
      else if (idContent == VideoDbContentType::TVSHOWS)
      {
        view       = NameOf(MEDIA::TYPE::TV_SHOW);
        extraField = "count(idShow)";
      }
      else if (idContent == VideoDbContentType::EPISODES)
      {
        view       = NameOf(MEDIA::TYPE::EPISODE);
        extraField = PrepareSQL("count(1), count(NULLIF(%s_view.playCount, 0))", view.c_str());
      }
      else if (idContent == VideoDbContentType::MUSICVIDEOS)
      {
        bMainArtistOnly = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_VIDEOLIBRARY_SHOWPERFORMERS);
        if (StringUtils::EndsWith(strBaseDir, "directors/"))
          // only set this to true if getting artists and show all performers is false
          bMainArtistOnly = false;
        view       = NameOf(MEDIA::TYPE::MUSIC_VIDEO);
        extraField = PrepareSQL("count(1), count(NULLIF(%s_view.playCount, 0))", view.c_str());
        if (bMainArtistOnly)
          extraJoin =
              extraJoin +
              PrepareSQL(" WHERE actor.name IN (SELECT musicvideo_view.c10 from musicvideo_view)");
      }
      else
        return false;

      strSQL = "SELECT {} FROM actor ";
      extFilter.fields = "actor.actor_id, actor.name, actor.art_urls";
      extFilter.AppendField(extraField);
      extFilter.AppendJoin(PrepareSQL("JOIN %s_link on actor.actor_id = %s_link.actor_id", type, type));
      extFilter.AppendJoin(PrepareSQL("JOIN %s_view on %s_link.media_id = %s_view.%s AND %s_link.media_type='%s'", view.c_str(), type, view.c_str(), view_id.c_str(), type, media_type.c_str()));
      extFilter.AppendJoin(extraJoin);
      extFilter.AppendGroup("actor.actor_id");
    }

    if (countOnly)
    {
      extFilter.fields = "COUNT(1)";
      extFilter.group.clear();
      extFilter.order.clear();
    }
    strSQL = StringUtils::Format(strSQL, !extFilter.fields.empty() ? extFilter.fields : "*");

    CVideoDbUrl videoUrl;
    if (!BuildSQL(strBaseDir, strSQL, extFilter, strSQL, videoUrl))
      return false;

    // run query
    auto start = std::chrono::steady_clock::now();

    if (!m_pDS->query(strSQL)) return false;

    auto end = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    CLog::LogFC(LOGDEBUG, LOGDATABASE, "query took {} ms", duration.count());

    start = std::chrono::steady_clock::now();

    int iRowsFound = m_pDS->num_rows();
    if (iRowsFound == 0)
    {
      m_pDS->close();
      return true;
    }

    if (countOnly)
    {
      CFileItemPtr pItem(new CFileItem());
      pItem->SetProperty("total", iRowsFound == 1 ? m_pDS->fv(0).get_asInt() : iRowsFound);
      items.Add(pItem);

      m_pDS->close();
      return true;
    }

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
    {
      std::map<int, CActor> mapActors;

      while (!m_pDS->eof())
      {
        int idActor = m_pDS->fv(0).get_asInt();
        CActor actor;
        actor.name = m_pDS->fv(1).get_asString();
        actor.thumb = m_pDS->fv(2).get_asString();
        if (idContent != VideoDbContentType::TVSHOWS &&
            idContent != VideoDbContentType::MUSICVIDEOS)
        {
          actor.playcount = m_pDS->fv(3).get_asInt();
          actor.appearances = 1;
        }
        else actor.appearances = m_pDS->fv(4).get_asInt();
        auto it = mapActors.find(idActor);
        // is this actor already known?
        if (it == mapActors.end())
        {
          // check path
          if (g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                  CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
            mapActors.try_emplace(idActor, actor);
        }
        else if (idContent != VideoDbContentType::TVSHOWS &&
                 idContent != VideoDbContentType::MUSICVIDEOS)
          it->second.appearances++;
        m_pDS->next();
      }
      m_pDS->close();

      for (const auto& [actorId, actor] : mapActors)
      {
        auto pItem = std::make_shared<CFileItem>(actor.name);

        CVideoDbUrl itemUrl = videoUrl;
        std::string path = StringUtils::Format("{}/", actorId);
        itemUrl.AppendPath(path);
        pItem->SetPath(itemUrl.ToString());

        pItem->SetFolder(true);
        pItem->GetVideoInfoTag()->SetPlayCount(actor.playcount);
        pItem->GetVideoInfoTag()->m_strPictureURL.ParseFromData(actor.thumb);
        pItem->GetVideoInfoTag()->m_iDbId = actorId;
        pItem->GetVideoInfoTag()->SetMediaType(kind);
        pItem->GetVideoInfoTag()->m_relevance = actor.appearances;
        if (idContent == VideoDbContentType::MUSICVIDEOS)
        {
          // Get artist bio from music db later if available
          pItem->GetVideoInfoTag()->m_artist.emplace_back(actor.name);
          pItem->SetProperty(ITEM::PROPERTY::MUSICVIDEO_MEDIA_TYPE, NameOf(MEDIA::TYPE::ARTIST));
        }
        items.Add(std::move(pItem));
      }
    }
    else
    {
      while (!m_pDS->eof())
      {
        try
        {
          auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());

          CVideoDbUrl itemUrl = videoUrl;
          std::string path = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
          itemUrl.AppendPath(path);
          pItem->SetPath(itemUrl.ToString());

          pItem->SetFolder(true);
          pItem->GetVideoInfoTag()->m_strPictureURL.ParseFromData(m_pDS->fv(2).get_asString());
          pItem->GetVideoInfoTag()->m_iDbId = m_pDS->fv(0).get_asInt();
          pItem->GetVideoInfoTag()->SetMediaType(kind);
          if (idContent != VideoDbContentType::TVSHOWS)
          {
            // fv(4) is the number of videos watched, fv(3) is the total number.  We set the playcount
            // only if the number of videos watched is equal to the total number (i.e. every video watched)
            pItem->GetVideoInfoTag()->SetPlayCount((m_pDS->fv(4).get_asInt() == m_pDS->fv(3).get_asInt()) ? 1 : 0);
          }
          pItem->GetVideoInfoTag()->m_relevance = m_pDS->fv(3).get_asInt();
          if (idContent == VideoDbContentType::MUSICVIDEOS)
          {
            pItem->GetVideoInfoTag()->m_artist.emplace_back(pItem->GetLabel());
            pItem->SetProperty(ITEM::PROPERTY::MUSICVIDEO_MEDIA_TYPE, NameOf(MEDIA::TYPE::ARTIST));
          }
          items.Add(std::move(pItem));
          m_pDS->next();
        }
        catch (...)
        {
          m_pDS->close();
          CLog::LogF(LOGERROR, "out of memory - retrieved {} items", items.Size());
          return !items.IsEmpty();
        }
      }
      m_pDS->close();
    }

    end = std::chrono::steady_clock::now();
    duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    CLog::LogFC(LOGDEBUG, LOGDATABASE, "item retrieval took {} ms", duration.count());

    return true;
  }
  catch (...)
  {
    m_pDS->close();
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetYearsNav(const std::string& strBaseDir,
                                 CFileItemList& items,
                                 VideoDbContentType idContent /* = UNKNOWN */,
                                 const Filter& filter /* = Filter() */)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    std::string strSQL;
    Filter extFilter = filter;
    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
    {
      if (idContent == VideoDbContentType::MOVIES)
      {
        strSQL = "select movie_view.premiered, path.strPath, movie_view.playCount from movie_view ";
        extFilter.AppendJoin("join files on files.idFile = movie_view.idFile join path on files.idPath = path.idPath");
      }
      else if (idContent == VideoDbContentType::TVSHOWS)
      {
        strSQL = PrepareSQL("select tvshow_view.c%02d, path.strPath from tvshow_view ", VIDEODB_ID_TV_PREMIERED);
        extFilter.AppendJoin("join episode_view on episode_view.idShow = tvshow_view.idShow join files on files.idFile = episode_view.idFile join path on files.idPath = path.idPath");
      }
      else if (idContent == VideoDbContentType::MUSICVIDEOS)
      {
        strSQL = "select musicvideo_view.premiered, path.strPath, musicvideo_view.playCount from musicvideo_view ";
        extFilter.AppendJoin("join files on files.idFile = musicvideo_view.idFile join path on files.idPath = path.idPath");
      }
      else
        return false;
    }
    else
    {
      std::string group;
      if (idContent == VideoDbContentType::MOVIES)
      {
        strSQL =
            "select movie_view.premiered, count(1), count(NULLIF(movie_view.playCount, 0)) "
            "from movie_view ";
        extFilter.AppendGroup("movie_view.premiered");
      }
      else if (idContent == VideoDbContentType::TVSHOWS)
      {
        strSQL = PrepareSQL("select distinct tvshow_view.c%02d from tvshow_view", VIDEODB_ID_TV_PREMIERED);
        extFilter.AppendGroup(PrepareSQL("tvshow_view.c%02d", VIDEODB_ID_TV_PREMIERED));
      }
      else if (idContent == VideoDbContentType::MUSICVIDEOS)
      {
        strSQL = "select musicvideo_view.premiered, "
                 "count(1), count(NULLIF(musicvideo_view.playCount, 0)) from musicvideo_view ";
        extFilter.AppendGroup("musicvideo_view.premiered");
      }
      else
        return false;
    }

    CVideoDbUrl videoUrl;
    if (!BuildSQL(strBaseDir, strSQL, extFilter, strSQL, videoUrl))
      return false;

    int iRowsFound = RunQuery(strSQL);
    if (iRowsFound <= 0)
      return iRowsFound == 0;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
    {
      std::map<int, std::pair<std::string,int> > mapYears;
      while (!m_pDS->eof())
      {
        int lYear = 0;
        std::string dateString = m_pDS->fv(0).get_asString();
        if (dateString.size() == 4)
          lYear = m_pDS->fv(0).get_asInt();
        else
        {
          CDateTime time;
          time.SetFromDateString(dateString);
          if (time.IsValid())
            lYear = time.GetYear();
        }
        auto it = mapYears.find(lYear);
        if (it == mapYears.end())
        {
          // check path
          if (g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                  CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
          {
            std::string year = std::to_string(lYear);
            if (idContent == VideoDbContentType::MOVIES ||
                idContent == VideoDbContentType::MUSICVIDEOS)
              mapYears.try_emplace(lYear, year, m_pDS->fv(2).get_asInt());
            else
              mapYears.try_emplace(lYear, year, 0);
          }
        }
        m_pDS->next();
      }
      m_pDS->close();

      for (const auto& [year, details] : mapYears)
      {
        if (year == 0)
          continue;

        const auto& [yearAsString, playCount] = details;

        auto pItem = std::make_shared<CFileItem>(yearAsString);

        CVideoDbUrl itemUrl = videoUrl;
        std::string path = StringUtils::Format("{}/", year);
        itemUrl.AppendPath(path);
        pItem->SetPath(itemUrl.ToString());

        pItem->SetFolder(true);
        if (idContent == VideoDbContentType::MOVIES || idContent == VideoDbContentType::MUSICVIDEOS)
          pItem->GetVideoInfoTag()->SetPlayCount(playCount);
        items.Add(std::move(pItem));
      }
    }
    else
    {
      while (!m_pDS->eof())
      {
        int lYear = 0;
        std::string strLabel = m_pDS->fv(0).get_asString();
        if (strLabel.size() == 4)
          lYear = m_pDS->fv(0).get_asInt();
        else
        {
          CDateTime time;
          time.SetFromDateString(strLabel);
          if (time.IsValid())
          {
            lYear = time.GetYear();
            strLabel = std::to_string(lYear);
          }
        }
        if (lYear == 0)
        {
          m_pDS->next();
          continue;
        }
        auto pItem = std::make_shared<CFileItem>(strLabel);

        CVideoDbUrl itemUrl = videoUrl;
        std::string path = StringUtils::Format("{}/", lYear);
        itemUrl.AppendPath(path);
        pItem->SetPath(itemUrl.ToString());

        pItem->SetFolder(true);
        if (idContent == VideoDbContentType::MOVIES || idContent == VideoDbContentType::MUSICVIDEOS)
        {
          // fv(2) is the number of videos watched, fv(1) is the total number.  We set the playcount
          // only if the number of videos watched is equal to the total number (i.e. every video watched)
          pItem->GetVideoInfoTag()->SetPlayCount((m_pDS->fv(2).get_asInt() == m_pDS->fv(1).get_asInt()) ? 1 : 0);
        }

        // take care of dupes ..
        if (!items.Contains(pItem->GetPath()))
          items.Add(std::move(pItem));

        m_pDS->next();
      }
      m_pDS->close();
    }

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetSeasonsNav(const std::string& strBaseDir, CFileItemList& items, int idActor, int idDirector, int idGenre, int idYear, int idShow, bool getLinkedMovies /* = true */)
{
  // parse the base path to get additional filters
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  if (idShow != -1)
    videoUrl.AddOption("tvshowid", idShow);
  if (idActor != -1)
    videoUrl.AddOption("actorid", idActor);
  else if (idDirector != -1)
    videoUrl.AddOption("directorid", idDirector);
  else if (idGenre != -1)
    videoUrl.AddOption("genreid", idGenre);
  else if (idYear != -1)
    videoUrl.AddOption("year", idYear);

  if (!GetSeasonsByWhere(videoUrl.ToString(), Filter(), items, false))
    return false;

  // now add any linked movies
  if (getLinkedMovies && idShow != -1)
  {
    Filter movieFilter;
    movieFilter.join = PrepareSQL("join movielinktvshow on movielinktvshow.idMovie=movie_view.idMovie");
    movieFilter.where = PrepareSQL("movielinktvshow.idShow = %i", idShow);
    CFileItemList movieItems;
    GetMoviesByWhere(VIDEO::DB_PATH::MOVIE_TITLES, movieFilter, movieItems);

    if (!movieItems.IsEmpty())
      items.Append(movieItems);
  }

  return true;
}

bool CVideoDatabase::GetSeasonsByWhere(const std::string& strBaseDir, const Filter &filter, CFileItemList& items, bool appendFullShowPath /* = true */, const SortDescription &sortDescription /* = SortDescription() */)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    int total = -1;

    std::string strSQL = "SELECT %s FROM season_view ";
    CVideoDbUrl videoUrl;
    std::string strSQLExtra;
    Filter extFilter = filter;
    SortDescription sorting = sortDescription;
    if (!BuildSQL(strBaseDir, strSQLExtra, extFilter, strSQLExtra, videoUrl, sorting))
      return false;

    // Apply the limiting directly here if there's no special sorting but limiting
    if (extFilter.limit.empty() && sorting.sortBy == SortBy::NONE &&
        (sorting.limitStart > 0 || sorting.limitEnd > 0 ||
         (sorting.limitStart == 0 && sorting.limitEnd == 0)))
    {
      total = GetSingleValueInt(PrepareSQL(strSQL, "COUNT(1)") + strSQLExtra, *m_pDS);
      strSQLExtra += DatabaseUtils::BuildLimitClause(sorting.limitEnd, sorting.limitStart);
    }

    strSQL = PrepareSQL(strSQL, !extFilter.fields.empty() ? extFilter.fields.c_str() : "*") + strSQLExtra;

    int iRowsFound = RunQuery(strSQL);

    // store the total value of items as a property
    if (total < iRowsFound)
      total = iRowsFound;
    items.SetProperty("total", total);

    if (iRowsFound <= 0)
      return iRowsFound == 0;

    std::set<std::pair<int, int>> mapSeasons;
    while (!m_pDS->eof())
    {
      int id = m_pDS->fv(VIDEODB_ID_SEASON_ID).get_asInt();
      int showId = m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_ID).get_asInt();
      int iSeason = m_pDS->fv(VIDEODB_ID_SEASON_NUMBER).get_asInt();
      std::string name = m_pDS->fv(VIDEODB_ID_SEASON_NAME).get_asString();
      std::string path = m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_PATH).get_asString();

      if (!mapSeasons.contains(std::make_pair(showId, iSeason)) &&
          (m_profileManager.GetMasterProfile().getLockMode() == LockMode::EVERYONE ||
           g_passwordManager.bMasterUser ||
           g_passwordManager.IsDatabasePathUnlocked(
               path, CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO))))
      {
        mapSeasons.insert(std::make_pair(showId, iSeason));

        std::string strLabel = name;
        if (strLabel.empty())
        {
          if (iSeason == 0)
            strLabel = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20381);
          else
            strLabel = StringUtils::Format(
                CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20358), iSeason);
        }
        auto pItem = std::make_shared<CFileItem>(strLabel);

        CVideoDbUrl itemUrl = videoUrl;
        std::string strDir;
        if (appendFullShowPath)
          strDir += StringUtils::Format("{}/", showId);
        strDir += StringUtils::Format("{}/", iSeason);
        itemUrl.AppendPath(strDir);
        pItem->SetPath(itemUrl.ToString());

        pItem->SetFolder(true);
        pItem->GetVideoInfoTag()->m_strTitle = strLabel;
        if (!name.empty())
          pItem->GetVideoInfoTag()->m_strSortTitle = name;
        pItem->GetVideoInfoTag()->m_iSeason = iSeason;
        pItem->GetVideoInfoTag()->m_iDbId = id;
        pItem->GetVideoInfoTag()->m_iIdSeason = id;
        pItem->GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::SEASON);
        pItem->GetVideoInfoTag()->m_strPath = path;
        pItem->GetVideoInfoTag()->m_strShowTitle = m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_TITLE).get_asString();
        pItem->GetVideoInfoTag()->m_strPlot = m_pDS->fv(VIDEODB_ID_SEASON_PLOT).get_asString();
        pItem->GetVideoInfoTag()->SetPremieredFromDBDate(
            m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_PREMIERED).get_asString());
        pItem->GetVideoInfoTag()->m_firstAired.SetFromDBDate(m_pDS->fv(VIDEODB_ID_SEASON_PREMIERED).get_asString());
        pItem->GetVideoInfoTag()->m_iUserRating = m_pDS->fv(VIDEODB_ID_SEASON_USER_RATING).get_asInt();
        // season premiered date based on first episode airdate associated to the season
        // tvshow premiered date is used as a fallback
        if (pItem->GetVideoInfoTag()->m_firstAired.IsValid())
          pItem->GetVideoInfoTag()->SetPremiered(pItem->GetVideoInfoTag()->m_firstAired);
        else if (pItem->GetVideoInfoTag()->HasPremiered())
          pItem->GetVideoInfoTag()->SetPremiered(pItem->GetVideoInfoTag()->GetPremiered());
        else if (pItem->GetVideoInfoTag()->HasYear())
          pItem->GetVideoInfoTag()->SetYear(pItem->GetVideoInfoTag()->GetYear());
        pItem->GetVideoInfoTag()->m_genre = StringUtils::Split(m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_GENRE).get_asString(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
        pItem->GetVideoInfoTag()->m_studio = StringUtils::Split(m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_STUDIO).get_asString(), CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator);
        pItem->GetVideoInfoTag()->m_strMPAARating = m_pDS->fv(VIDEODB_ID_SEASON_TVSHOW_MPAA).get_asString();
        pItem->GetVideoInfoTag()->m_iIdShow = showId;

        const int totalEpisodes = m_pDS->fv(VIDEODB_ID_SEASON_EPISODES_TOTAL).get_asInt();
        const int watchedEpisodes = m_pDS->fv(VIDEODB_ID_SEASON_EPISODES_WATCHED).get_asInt();
        const int inProgressEpisodes = m_pDS->fv(VIDEODB_ID_SEASON_EPISODES_INPROGRESS).get_asInt();

        pItem->GetVideoInfoTag()->m_iEpisode = totalEpisodes;
        VIDEO::UTILS::SetEpisodeCounts(*pItem, totalEpisodes, watchedEpisodes);
        pItem->SetProperty(ITEM::PROPERTY::IN_PROGRESS_EPISODES, inProgressEpisodes);
        if (iSeason == 0)
          pItem->SetProperty("isspecial", true);
        pItem->GetVideoInfoTag()->SetPlayCount((totalEpisodes == watchedEpisodes) ? 1 : 0);
        pItem->SetOverlayImage((pItem->GetVideoInfoTag()->GetPlayCount() > 0) &&
                                       (pItem->GetVideoInfoTag()->m_iEpisode > 0)
                                   ? CGUIListItem::ICON_OVERLAY_WATCHED
                                   : CGUIListItem::ICON_OVERLAY_UNWATCHED);

        items.Add(std::move(pItem));
      }

      m_pDS->next();
    }
    m_pDS->close();

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetSortedVideos(MEDIA::TYPE mediaType,
                                     const std::string& strBaseDir,
                                     const SortDescription& sortDescription,
                                     CFileItemList& items,
                                     const Filter& filter /* = Filter() */,
                                     int getDetails /* = VideoDbDetailsNone */)
{
  if (nullptr == m_pDB || nullptr == m_pDS)
    return false;

  if (mediaType != MEDIA::TYPE::MOVIE && mediaType != MEDIA::TYPE::TV_SHOW &&
      mediaType != MEDIA::TYPE::EPISODE && mediaType != MEDIA::TYPE::MUSIC_VIDEO)
    return false;

  SortDescription sorting{sortDescription};
  if (sorting.sortAttributes & SortAttributeForceConsiderFolders)
  {
    sorting.sortAttributes =
        static_cast<SortAttribute>(sorting.sortAttributes & ~SortAttributeIgnoreFolders);
  }
  else if (sortDescription.sortBy == SortBy::FILE || sortDescription.sortBy == SortBy::TITLE ||
           sortDescription.sortBy == SortBy::SORT_TITLE ||
           sortDescription.sortBy == SortBy::ORIGINAL_TITLE ||
           sortDescription.sortBy == SortBy::LABEL ||
           sortDescription.sortBy == SortBy::DATE_ADDED ||
           sortDescription.sortBy == SortBy::RATING ||
           sortDescription.sortBy == SortBy::USER_RATING ||
           sortDescription.sortBy == SortBy::YEAR ||
           sortDescription.sortBy == SortBy::LAST_PLAYED ||
           sortDescription.sortBy == SortBy::PLAYCOUNT)
  {
    sorting.sortAttributes =
        static_cast<SortAttribute>(sortDescription.sortAttributes | SortAttributeIgnoreFolders);
  }

  bool success = false;
  if (mediaType == MEDIA::TYPE::MOVIE)
    success = GetMoviesByWhere(strBaseDir, filter, items, sorting, getDetails);
  else if (mediaType == MEDIA::TYPE::TV_SHOW)
    success = GetTvShowsByWhere(strBaseDir, filter, items, sorting, getDetails);
  else if (mediaType == MEDIA::TYPE::EPISODE)
    success = GetEpisodesByWhere(strBaseDir, filter, items, sorting, getDetails);
  else if (mediaType == MEDIA::TYPE::MUSIC_VIDEO)
    success = GetMusicVideosByWhere(strBaseDir, filter, items, sorting, getDetails);
  else
    return false;

  items.SetContent(PluralNameOf(mediaType));
  return success;
}

bool CVideoDatabase::GetItems(const std::string &strBaseDir, CFileItemList &items, const Filter &filter /* = Filter() */, const SortDescription &sortDescription /* = SortDescription() */)
{
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  return GetItems(strBaseDir, videoUrl.GetType(), videoUrl.GetItemType(), items, filter, sortDescription);
}

bool CVideoDatabase::GetItems(const std::string &strBaseDir, const std::string &mediaType, const std::string &itemType, CFileItemList &items, const Filter &filter /* = Filter() */, const SortDescription &sortDescription /* = SortDescription() */)
{
  VideoDbContentType contentType;
  if (StringUtils::EqualsNoCase(mediaType, MEDIA::CONTENT::MOVIES))
    contentType = VideoDbContentType::MOVIES;
  else if (StringUtils::EqualsNoCase(mediaType, MEDIA::CONTENT::TVSHOWS))
  {
    if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::EPISODES))
      contentType = VideoDbContentType::EPISODES;
    else
      contentType = VideoDbContentType::TVSHOWS;
  }
  else if (StringUtils::EqualsNoCase(mediaType, MEDIA::CONTENT::MUSICVIDEOS))
    contentType = VideoDbContentType::MUSICVIDEOS;
  else
    return false;

  return GetItems(strBaseDir, contentType, itemType, items, filter, sortDescription);
}

bool CVideoDatabase::GetItems(const std::string& strBaseDir,
                              VideoDbContentType mediaType,
                              const std::string& itemType,
                              CFileItemList& items,
                              const Filter& filter /* = Filter() */,
                              const SortDescription& sortDescription /* = SortDescription() */)
{
  if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::MOVIES) &&
      (mediaType == VideoDbContentType::MOVIES || mediaType == VideoDbContentType::MOVIE_SETS))
    return GetMoviesByWhere(strBaseDir, filter, items, sortDescription);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::TVSHOWS) &&
           mediaType == VideoDbContentType::TVSHOWS)
  {
    Filter extFilter = filter;
    if (!CServiceBroker::GetSettingsComponent()->GetSettings()->
        GetBool(CSettings::SETTING_VIDEOLIBRARY_SHOWEMPTYTVSHOWS))
      extFilter.AppendWhere("totalCount IS NOT NULL AND totalCount > 0");
    return GetTvShowsByWhere(strBaseDir, extFilter, items, sortDescription);
  }
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::MUSICVIDEOS) &&
           mediaType == VideoDbContentType::MUSICVIDEOS)
    return GetMusicVideosByWhere(strBaseDir, filter, items, sortDescription);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::EPISODES) &&
           mediaType == VideoDbContentType::EPISODES)
    return GetEpisodesByWhere(strBaseDir, filter, items, sortDescription);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::SEASONS) &&
           mediaType == VideoDbContentType::TVSHOWS)
    return GetSeasonsNav(strBaseDir, items);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::GENRES))
    return GetGenresNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::YEARS))
    return GetYearsNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::ACTORS))
    return GetActorsNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::DIRECTORS))
    return GetDirectorsNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::WRITERS))
    return GetWritersNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::STUDIOS))
    return GetStudiosNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::SETS))
    return GetSetsNav(strBaseDir, items, mediaType, filter, !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOLIBRARY_GROUPSINGLEITEMSETS));
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::COUNTRIES))
    return GetCountriesNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::TAGS))
    return GetTagsNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::VIDEOVERSIONS))
    return GetVideoVersionsNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::ARTISTS) &&
           mediaType == VideoDbContentType::MUSICVIDEOS)
    return GetActorsNav(strBaseDir, items, mediaType, filter);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::ALBUMS) &&
           mediaType == VideoDbContentType::MUSICVIDEOS)
    return GetMusicVideoAlbumsNav(strBaseDir, items, filter);

  return false;
}

std::string CVideoDatabase::GetItemById(const std::string &itemType, int id)
{
  if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::GENRES))
    return GetGenreById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::YEARS))
    return std::to_string(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::ACTORS) ||
           StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::DIRECTORS) ||
           StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::ARTISTS))
    return GetPersonById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::STUDIOS))
    return GetStudioById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::SETS))
    return GetSetById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::COUNTRIES))
    return GetCountryById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::TAGS))
    return GetTagById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::VIDEOVERSIONS))
    return GetVideoVersionById(id);
  else if (StringUtils::EqualsNoCase(itemType, MEDIA::CONTENT::ALBUMS))
    return GetMusicVideoAlbumById(id);

  return "";
}

bool CVideoDatabase::GetMoviesNav(const std::string& strBaseDir, CFileItemList& items,
                                  int idGenre /* = -1 */, int idYear /* = -1 */, int idActor /* = -1 */, int idDirector /* = -1 */,
                                  int idStudio /* = -1 */, int idCountry /* = -1 */, int idSet /* = -1 */, int idTag /* = -1 */,
                                  const SortDescription &sortDescription /* = SortDescription() */, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  if (idGenre > 0)
    videoUrl.AddOption("genreid", idGenre);
  else if (idCountry > 0)
    videoUrl.AddOption("countryid", idCountry);
  else if (idStudio > 0)
    videoUrl.AddOption("studioid", idStudio);
  else if (idDirector > 0)
    videoUrl.AddOption("directorid", idDirector);
  else if (idYear > 0)
    videoUrl.AddOption("year", idYear);
  else if (idActor > 0)
    videoUrl.AddOption("actorid", idActor);
  else if (idSet > 0)
    videoUrl.AddOption("setid", idSet);
  else if (idTag > 0)
    videoUrl.AddOption("tagid", idTag);

  Filter filter;
  return GetMoviesByWhere(videoUrl.ToString(), filter, items, sortDescription, getDetails);
}

bool CVideoDatabase::GetMoviesBySet(const std::string& baseDir, CFileItemList& items, int idSet)
{
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(baseDir))
    return false;

  if (idSet > 0)
    videoUrl.AddOption("setid", idSet);

  Filter filter;
  return GetMoviesByWhere(videoUrl.ToString(), filter, items, SortDescription(), VideoDbDetailsAll);
}

bool CVideoDatabase::IsUnlocked(const std::string& path) const
{
  return m_profileManager.GetMasterProfile().getLockMode() == LockMode::EVERYONE ||
         g_passwordManager.bMasterUser ||
         g_passwordManager.IsDatabasePathUnlocked(
             path, CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO));
}

bool CVideoDatabase::ListVideos(MEDIA::TYPE type,
                                const std::string& baseDir,
                                const Filter& filter,
                                CFileItemList& items,
                                const SortDescription& sortDescription,
                                int getDetails,
                                const ListRows& rows)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    int total = -1;

    std::string strSQL{"SELECT %s FROM " + std::string{DatabaseUtils::ViewNameOf(type)} + " "};
    CVideoDbUrl videoUrl;
    std::string strSQLExtra;
    Filter extFilter = filter;
    SortDescription sorting = sortDescription;
    if (!BuildSQL(baseDir, strSQLExtra, extFilter, strSQLExtra, videoUrl, sorting))
      return false;

    // Apply the limiting directly here if there's no special sorting but limiting
    if (extFilter.limit.empty() && sorting.sortBy == SortBy::NONE &&
        (sorting.limitStart > 0 || sorting.limitEnd > 0 ||
         (sorting.limitStart == 0 && sorting.limitEnd == 0)))
    {
      total = GetSingleValueInt(PrepareSQL(strSQL, "COUNT(1)") + strSQLExtra, *m_pDS);
      strSQLExtra += DatabaseUtils::BuildLimitClause(sorting.limitEnd, sorting.limitStart);
    }

    strSQL = PrepareSQL(strSQL, !extFilter.fields.empty() ? extFilter.fields.c_str() : "*") + strSQLExtra;

    // Made before the query, as making it can ask the database
    const ListRow row{rows(videoUrl)};

    int iRowsFound = RunQuery(strSQL);

    // store the total value of items as a property
    if (total < iRowsFound)
      total = iRowsFound;
    items.SetProperty("total", total);

    if (iRowsFound <= 0)
      return iRowsFound == 0;

    DatabaseResults results;
    results.reserve(iRowsFound);
    if (!SortUtils::SortFromDataset(sorting, type, *m_pDS, results))
      return false;

    // get data from returned rows
    items.Reserve(results.size());
    std::vector<CVideoInfoTag*> listTags;
    listTags.reserve(results.size());
    const query_data& data = m_pDS->get_result_set().records;
    for (const auto& i : results)
    {
      const auto targetRow = static_cast<unsigned int>(i.at(Field::ROW).asInteger());
      if (CVideoInfoTag * tag{row(data.at(targetRow), getDetails & ~LIST_DETAILS, items)})
        listTags.push_back(tag);
    }
    GetDetailsForList(listTags, type, getDetails);

    // cleanup
    m_pDS->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", type);
  }
  return false;
}

bool CVideoDatabase::GetMoviesByWhere(
    const std::string& strBaseDir,
    const Filter& filter,
    CFileItemList& items,
    const SortDescription& sortDescription /* = SortDescription() */,
    int getDetails /* = VideoDbDetailsNone */)
{
  const ListRows rows{
      [this](const CVideoDbUrl& videoUrl) -> ListRow
      {
        const CUrlOptions::UrlOptions& options = videoUrl.GetOptions();

        // navigation = from videoversions node
        const bool videoVersionNav{options.contains("videoversionid")};
        // navigation = list of assets of the movie
        const bool assetsNav{options.contains("assetType")};
        const bool flattenVersions{CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_VIDEOLIBRARY_FLATTENVERSIONS)};

        return [this, videoUrl, videoVersionNav, assetsNav,
                flattenVersions](const dbiplus::sql_record* record, int details,
                                 CFileItemList& items) -> CVideoInfoTag*
        {
          CVideoInfoTag movie = GetDetailsForMovie(record, details);
          if (!IsUnlocked(movie.m_strPath))
            return nullptr;

          const auto item{std::make_shared<CFileItem>(movie)};

          CVideoDbUrl itemUrl{videoUrl};
          if (videoVersionNav)
          {
            itemUrl.AppendPath(std::to_string(movie.m_iDbId));
          }
          else if (assetsNav)
          {
            // Display the name of the movie for a collection of movie assets rather than "Assets"
            if (!items.HasProperty(ITEM::PROPERTY::CUSTOM_TITLE))
              items.SetProperty(ITEM::PROPERTY::CUSTOM_TITLE, movie.GetTitle());

            if (movie.IsDefaultVideoVersion())
              item->Select(true);

            itemUrl.AppendPath(std::to_string(movie.GetAssetInfo().GetVersionId()));

            // Adjust item fields
            // Use asset name as label instead of the movie name
            item->SetLabel(movie.GetAssetInfo().GetTitle());
          }
          else
          {
            itemUrl.AppendPath(std::to_string(movie.m_iDbId));

            if (flattenVersions && movie.HasVideoVersions())
            {
              static std::string versionPath{
                  std::to_string(static_cast<int>(VideoAssetType::VERSION)) + "/"};
              itemUrl.AppendPath(versionPath);
              itemUrl.AppendPath(std::to_string(movie.GetAssetInfo().GetVersionId()));
              // for recognition by IsVideoAssetFile()
              //! @todo figure out a more efficient and robust way
              itemUrl.AddOption("assetType", static_cast<int>(VideoAssetType::VERSION));
              //! @todo reset hasvideoversions/hasvideoextras or not? have to let the implementation
              //! mature to decide.
            }
            else if (!flattenVersions && (movie.HasVideoVersions() || movie.HasVideoExtras()))
            {
              // Turn a movie with versions or extras into a folder item that navigates to a list of
              // the versions and a virtual Extras folder (special assetType -2 value).
              static std::string hybridFolderPath{
                  std::to_string(static_cast<int>(VideoAssetType::VERSIONSANDEXTRASFOLDER)) + "/"};
              item->SetProperty(ITEM::PROPERTY::IS_HYBRID_FOLDER, true);
              item->SetFolder(true);
              itemUrl.AppendPath(hybridFolderPath);
            }
          }

          item->SetPath(itemUrl.ToString());
          item->SetDynPath(std::move(movie.m_strFileNameAndPath));

          item->SetOverlayImage(movie.GetPlayCount() > 0 ? CGUIListItem::ICON_OVERLAY_WATCHED
                                                         : CGUIListItem::ICON_OVERLAY_UNWATCHED);
          items.Add(item);
          return item->GetVideoInfoTag();
        };
      }};
  return ListVideos(MEDIA::TYPE::MOVIE, strBaseDir, filter, items, sortDescription, getDetails,
                    rows);
}

bool CVideoDatabase::GetTvShowsNav(const std::string& strBaseDir, CFileItemList& items,
                                  int idGenre /* = -1 */, int idYear /* = -1 */, int idActor /* = -1 */, int idDirector /* = -1 */, int idStudio /* = -1 */, int idTag /* = -1 */,
                                  const SortDescription &sortDescription /* = SortDescription() */, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  if (idGenre != -1)
    videoUrl.AddOption("genreid", idGenre);
  else if (idStudio != -1)
    videoUrl.AddOption("studioid", idStudio);
  else if (idDirector != -1)
    videoUrl.AddOption("directorid", idDirector);
  else if (idYear != -1)
    videoUrl.AddOption("year", idYear);
  else if (idActor != -1)
    videoUrl.AddOption("actorid", idActor);
  else if (idTag != -1)
    videoUrl.AddOption("tagid", idTag);

  Filter filter;
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOLIBRARY_SHOWEMPTYTVSHOWS))
    filter.AppendWhere("totalCount IS NOT NULL AND totalCount > 0");
  return GetTvShowsByWhere(videoUrl.ToString(), filter, items, sortDescription, getDetails);
}

bool CVideoDatabase::GetTvShowsByWhere(const std::string& strBaseDir, const Filter &filter, CFileItemList& items, const SortDescription &sortDescription /* = SortDescription() */, int getDetails /* = VideoDbDetailsNone */)
{
  const ListRows rows{[this](const CVideoDbUrl& videoUrl) -> ListRow
                      {
                        return [this, videoUrl](const dbiplus::sql_record* record, int details,
                                                CFileItemList& items) -> CVideoInfoTag*
                        {
                          auto pItem = std::make_shared<CFileItem>();
                          CVideoInfoTag movie = GetDetailsForTvShow(record, details, pItem.get());
                          if (!IsUnlocked(movie.m_strPath))
                            return nullptr;

                          pItem->SetFromVideoInfoTag(movie);

                          CVideoDbUrl itemUrl = videoUrl;
                          std::string path = StringUtils::Format("{}/", record->at(0).get_asInt());
                          itemUrl.AppendPath(path);
                          pItem->SetPath(itemUrl.ToString());

                          pItem->SetOverlayImage((pItem->GetVideoInfoTag()->GetPlayCount() > 0) &&
                                                         (pItem->GetVideoInfoTag()->m_iEpisode > 0)
                                                     ? CGUIListItem::ICON_OVERLAY_WATCHED
                                                     : CGUIListItem::ICON_OVERLAY_UNWATCHED);
                          CVideoInfoTag* tag{pItem->GetVideoInfoTag()};
                          items.Add(std::move(pItem));
                          return tag;
                        };
                      }};
  return ListVideos(MEDIA::TYPE::TV_SHOW, strBaseDir, filter, items, sortDescription, getDetails,
                    rows);
}

bool CVideoDatabase::GetEpisodesNav(const std::string& strBaseDir, CFileItemList& items, int idGenre, int idYear, int idActor, int idDirector, int idShow, int idSeason, const SortDescription &sortDescription /* = SortDescription() */, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  if (idShow != -1)
  {
    videoUrl.AddOption("tvshowid", idShow);
    if (idSeason >= 0)
      videoUrl.AddOption("season", idSeason);

    if (idGenre != -1)
      videoUrl.AddOption("genreid", idGenre);
    else if (idYear !=-1)
      videoUrl.AddOption("year", idYear);
    else if (idActor != -1)
      videoUrl.AddOption("actorid", idActor);
  }
  else if (idYear != -1)
    videoUrl.AddOption("year", idYear);

  if (idDirector != -1)
    videoUrl.AddOption("directorid", idDirector);

  Filter filter;
  bool ret = GetEpisodesByWhere(videoUrl.ToString(), filter, items, sortDescription, getDetails);

  if (idSeason == -1 && idShow != -1)
  { // add any linked movies
    Filter movieFilter;
    movieFilter.join  = PrepareSQL("join movielinktvshow on movielinktvshow.idMovie=movie_view.idMovie");
    movieFilter.where = PrepareSQL("movielinktvshow.idShow = %i", idShow);
    CFileItemList movieItems;
    GetMoviesByWhere(VIDEO::DB_PATH::MOVIE_TITLES, movieFilter, movieItems);

    if (!movieItems.IsEmpty())
      items.Append(movieItems);
  }

  return ret;
}

bool CVideoDatabase::GetEpisodesByWhere(
    const std::string& strBaseDir,
    const Filter& filter,
    CFileItemList& items,
    const SortDescription& sortDescription /* = SortDescription() */,
    int getDetails /* = VideoDbDetailsNone */)
{
  const ListRows rows{
      [this](const CVideoDbUrl& videoUrl) -> ListRow
      {
        const auto formatter{std::make_shared<CLabelFormatter>("%H. %T", "")};
        return [this, videoUrl, formatter](const dbiplus::sql_record* record, int details,
                                           CFileItemList& items) -> CVideoInfoTag*
        {
          CVideoInfoTag episode = GetDetailsForEpisode(record, details);
          if (!IsUnlocked(episode.m_strPath))
            return nullptr;

          auto pItem = std::make_shared<CFileItem>(episode);
          formatter->FormatLabel(pItem.get());

          int idEpisode = record->at(0).get_asInt();

          CVideoDbUrl itemUrl = videoUrl;
          std::string path;
          if (videoUrl.GetItemType() != MEDIA::CONTENT::EPISODES)
            path = StringUtils::Format("{}/{}/{}",
                                       record->at(VIDEODB_DETAILS_EPISODE_TVSHOW_ID).get_asInt(),
                                       episode.m_iSeason, idEpisode);
          else
            path = std::to_string(idEpisode);
          itemUrl.AppendPath(path);
          pItem->SetPath(itemUrl.ToString());
          pItem->SetDynPath(std::move(episode.m_strFileNameAndPath));

          pItem->SetOverlayImage(episode.GetPlayCount() > 0 ? CGUIListItem::ICON_OVERLAY_WATCHED
                                                            : CGUIListItem::ICON_OVERLAY_UNWATCHED);
          pItem->SetDateTime(episode.m_firstAired);
          CVideoInfoTag* tag{pItem->GetVideoInfoTag()};
          items.Add(std::move(pItem));
          return tag;
        };
      }};
  return ListVideos(MEDIA::TYPE::EPISODE, strBaseDir, filter, items, sortDescription, getDetails,
                    rows);
}

bool CVideoDatabase::GetMusicVideosNav(const std::string& strBaseDir, CFileItemList& items, int idGenre, int idYear, int idArtist, int idDirector, int idStudio, int idAlbum, int idTag /* = -1 */, const SortDescription &sortDescription /* = SortDescription() */, int getDetails /* = VideoDbDetailsNone */)
{
  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  if (idGenre != -1)
    videoUrl.AddOption("genreid", idGenre);
  else if (idStudio != -1)
    videoUrl.AddOption("studioid", idStudio);
  else if (idDirector != -1)
    videoUrl.AddOption("directorid", idDirector);
  else if (idYear !=-1)
    videoUrl.AddOption("year", idYear);
  else if (idArtist != -1)
    videoUrl.AddOption("artistid", idArtist);
  else if (idTag != -1)
    videoUrl.AddOption("tagid", idTag);
  if (idAlbum != -1)
    videoUrl.AddOption("albumid", idAlbum);

  Filter filter;
  return GetMusicVideosByWhere(videoUrl.ToString(), filter, items, sortDescription, getDetails);
}

bool CVideoDatabase::GetRecentlyAdded(MEDIA::TYPE type,
                                      CFileItemList& items,
                                      unsigned int limit /* = 0 */,
                                      int getDetails /* = VideoDbDetailsNone */,
                                      const std::string& strBaseDir /* = {} */)
{
  std::string baseDir{strBaseDir};
  if (baseDir.empty())
  {
    switch (type)
    {
      case MEDIA::TYPE::MOVIE:
        baseDir = VIDEO::DB_PATH::RECENTLY_ADDED_MOVIES;
        break;
      case MEDIA::TYPE::EPISODE:
        baseDir = VIDEO::DB_PATH::RECENTLY_ADDED_EPISODES;
        break;
      case MEDIA::TYPE::MUSIC_VIDEO:
        baseDir = VIDEO::DB_PATH::RECENTLY_ADDED_MUSICVIDEOS;
        break;
      default:
        return false;
    }
  }

  Filter filter;
  filter.order = PrepareSQL("dateAdded desc, %s desc", std::string{IdColumnOf(type)}.c_str());
  filter.limit = PrepareSQL("%u", limit ? limit : CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iVideoLibraryRecentlyAddedItems);
  return GetSortedVideos(type, baseDir, SortDescription(), items, filter, getDetails);
}

bool CVideoDatabase::GetInProgressTvShowsNav(const std::string& strBaseDir,
                                             CFileItemList& items,
                                             int getDetails /* = VideoDbDetailsNone */)
{
  Filter filter;
  filter.order = PrepareSQL("c%02d", VIDEODB_ID_TV_TITLE);
  filter.where = "totalCount != watchedCount AND (inProgressCount > 0 OR watchedCount != 0)";
  return GetTvShowsByWhere(strBaseDir, filter, items, SortDescription(), getDetails);
}

std::string CVideoDatabase::GetGenreById(int id) const
{
  return GetSingleValue("genre", "name", PrepareSQL("genre_id=%i", id));
}

std::string CVideoDatabase::GetCountryById(int id) const
{
  return GetSingleValue("country", "name", PrepareSQL("country_id=%i", id));
}

std::string CVideoDatabase::GetSetById(int id) const
{
  return GetSingleValue("sets", "strSet", PrepareSQL("idSet=%i", id));
}

std::string CVideoDatabase::GetOriginalSetById(int id) const
{
  return GetSingleValue("sets", "strOriginalSet", PrepareSQL("idSet=%i", id));
}

std::string CVideoDatabase::GetSetByNameLike(const std::string& nameLike) const
{
  return GetSingleValue("sets", "strSet", PrepareSQL("strSet LIKE '%s'", nameLike.c_str()));
}

std::string CVideoDatabase::GetTagById(int id) const
{
  return GetSingleValue("tag", "name", PrepareSQL("tag_id = %i", id));
}

std::string CVideoDatabase::GetPersonById(int id) const
{
  return GetSingleValue("actor", "name", PrepareSQL("actor_id=%i", id));
}

std::string CVideoDatabase::GetStudioById(int id) const
{
  return GetSingleValue("studio", "name", PrepareSQL("studio_id=%i", id));
}

std::string CVideoDatabase::GetTvShowTitleById(int id) const
{
  return GetSingleValue("tvshow", PrepareSQL("c%02d", VIDEODB_ID_TV_TITLE), PrepareSQL("idShow=%i", id));
}

std::string CVideoDatabase::GetMusicVideoAlbumById(int id) const
{
  return GetSingleValue("musicvideo", PrepareSQL("c%02d", VIDEODB_ID_MUSICVIDEO_ALBUM), PrepareSQL("idMVideo=%i", id));
}

bool CVideoDatabase::HasSets() const
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    m_pDS->query("SELECT movie_view.idSet,COUNT(1) AS c FROM movie_view "
                 "JOIN `sets` ON `sets`.idSet = movie_view.idSet "
                 "GROUP BY movie_view.idSet HAVING c>1");

    bool bResult = (m_pDS->num_rows() > 0);
    m_pDS->close();
    return bResult;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

int CVideoDatabase::GetTvShowForEpisode(int idEpisode) const
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS2)
      return false;

    // make sure we use m_pDS2, as this is called in loops using m_pDS
    std::string strSQL=PrepareSQL("select idShow from episode where idEpisode=%i", idEpisode);
    m_pDS2->query( strSQL );

    int result=-1;
    if (!m_pDS2->eof())
      result=m_pDS2->fv(0).get_asInt();
    m_pDS2->close();

    return result;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idEpisode);
  }
  return false;
}

int CVideoDatabase::GetSeasonForEpisode(int idEpisode) const
{
  const std::string column = StringUtils::Format("c{}", VIDEODB_ID_EPISODE_SEASON);
  const std::string id = GetSingleValue("episode", column, PrepareSQL("idEpisode=%i", idEpisode));
  if (id.empty())
    return -1;

  return std::atoi(id.c_str());
}

bool CVideoDatabase::HasContent()
{
  return (HasContent(VideoDbContentType::MOVIES) || HasContent(VideoDbContentType::TVSHOWS) ||
          HasContent(VideoDbContentType::MUSICVIDEOS));
}

bool CVideoDatabase::HasContent(VideoDbContentType type)
{
  bool result = false;
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    const MEDIA::TYPE mediaType{DatabaseUtils::MediaTypeFromVideoContentType(type)};
    if (IdColumnOf(mediaType).empty())
      return false;
    m_pDS->query("SELECT 1 FROM " + NameOf(mediaType) + " LIMIT 1");
    result = !m_pDS->eof();

    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return result;
}

CVideoDatabase::Totals CVideoDatabase::GetTotals() const
{
  return {.movies = GetSingleValueInt("movie_view", "count(1)"),
          .moviesWatched = GetSingleValueInt("movie_view", "count(playCount)"),
          .tvShows = GetSingleValueInt("tvshow_view", "count(1)"),
          .tvShowsWatched = GetSingleValueInt("tvshow_view", "sum(watchedcount = totalcount)"),
          .episodes = GetSingleValueInt("tvshow_view", "sum(totalcount)"),
          .episodesWatched = GetSingleValueInt("tvshow_view", "sum(watchedcount)"),
          .musicVideos = GetSingleValueInt("musicvideo_view", "count(1)"),
          .musicVideosWatched = GetSingleValueInt("musicvideo_view", "count(playCount)")};
}

ScraperPtr CVideoDatabase::GetScraperForPath(const std::string& strPath,
                                             ScraperCache* scraperCache /*= nullptr*/)
{
  SScanSettings settings;
  return GetScraperForPath(strPath, settings, scraperCache);
}

ScraperPtr CVideoDatabase::GetScraperForPath(const std::string& strPath,
                                             SScanSettings& settings,
                                             ScraperCache* scraperCache /*= nullptr*/)
{
  bool dummy;
  return GetScraperForPath(strPath, settings, dummy, scraperCache);
}

ScraperPtr CVideoDatabase::GetScraperForPath(const std::string& strPath,
                                             SScanSettings& settings,
                                             bool& foundDirectly,
                                             ScraperCache* scraperCache /*= nullptr*/)
{
  // Returns a pair of bool and CScraperPtr.
  // The boolean is true if an addon matching the scraperID exists.
  // If true the CScraper can still be nullptr if the addon isn't a CScraper.
  auto getScraper = [scraperCache](ContentType content, const std::string& scraperID,
                                   const std::string& pathSettings)
  {
    if (scraperCache)
    {
      auto key = scraperID + pathSettings + TranslateContent(content);
      if (auto iter = scraperCache->find(key); iter != scraperCache->end())
        return std::make_pair(true, iter->second);
    }

    AddonPtr addon;
    const bool found =
        CServiceBroker::GetAddonMgr().GetAddon(scraperID, addon, ADDON::OnlyEnabled::CHOICE_YES);
    if (!found)
      LogMissingScraper(scraperID);
    auto scraper = found ? std::dynamic_pointer_cast<CScraper>(addon) : nullptr;

    if (scraper)
    {
      scraper->SetPathSettings(content, pathSettings);
      if (scraperCache)
      {
        auto key = scraperID + pathSettings + TranslateContent(content);
        scraperCache->emplace(std::move(key), scraper);
      }
    }

    return std::make_pair(found, scraper);
  };

  foundDirectly = false;
  try
  {
    if (strPath.empty() || !m_pDB || !m_pDS)
      return ScraperPtr();

    ScraperPtr scraper;
    std::string strPath2;

    if (URIUtils::IsMultiPath(strPath))
      strPath2 = CMultiPathDirectory::GetFirstPath(strPath);
    else if (URIUtils::IsStack(strPath))
      strPath2 = CStackDirectory::GetFirstStackedFile(strPath);
    else
      strPath2 = strPath;

    std::string strPath1 = URIUtils::GetDirectory(strPath2);
    int idPath = GetPathId(strPath1);

    if (idPath > -1)
    {
      std::string strSQL = PrepareSQL(
          "SELECT path.strContent, path.strScraper, path.scanRecursive, path.useFolderNames, "
          "path.strSettings, path.noUpdate, path.exclude, path.allAudio FROM path WHERE idPath=%i",
          idPath);
      m_pDS->query( strSQL );
    }

    int iFound = 1;
    ContentType content = ContentType::NONE;
    if (!m_pDS->eof())
    { // path is stored in db

      settings.m_allExtAudio = m_pDS->fv("path.allAudio").get_asBool();

      if (m_pDS->fv("path.exclude").get_asBool())
      {
        settings.exclude = true;
        m_pDS->close();
        return ScraperPtr();
      }
      settings.exclude = false;

      // try and ascertain scraper for this path
      std::string strcontent = m_pDS->fv("path.strContent").get_asString();
      StringUtils::ToLower(strcontent);
      content = TranslateContent(strcontent);

      //FIXME paths stored should not have empty strContent
      std::string scraperID = m_pDS->fv("path.strScraper").get_asString();

      if (!scraperID.empty())
      {
        bool found = false;
        std::tie(found, scraper) =
            getScraper(content, scraperID, m_pDS->fv("path.strSettings").get_asString());

        if (found && !scraper)
          return ScraperPtr();

        if (scraper)
        {
          settings.parent_name = m_pDS->fv("path.useFolderNames").get_asBool();
          settings.recurse = m_pDS->fv("path.scanRecursive").get_asInt();
          settings.noupdate = m_pDS->fv("path.noUpdate").get_asBool();
        }
      }
    }

    if (content == ContentType::NONE)
    { // this path is not saved in db
      // we must drill up until a scraper is configured
      std::string strParent;
      while (URIUtils::GetParentPath(strPath1, strParent))
      {
        iFound++;

        std::string strSQL =
            PrepareSQL("SELECT path.strContent, path.strScraper, path.scanRecursive, "
                       "path.useFolderNames, path.strSettings, path.noUpdate, path.exclude, "
                       "path.allAudio FROM path WHERE strPath='%s'",
                       strParent.c_str());
        m_pDS->query(strSQL);

        ContentType content2 = ContentType::NONE;
        if (!m_pDS->eof())
        {
          settings.m_allExtAudio = m_pDS->fv("path.allAudio").get_asBool();
          std::string strcontent = m_pDS->fv("path.strContent").get_asString();
          StringUtils::ToLower(strcontent);
          if (m_pDS->fv("path.exclude").get_asBool())
          {
            settings.exclude = true;
            scraper.reset();
            m_pDS->close();
            break;
          }

          content2 = TranslateContent(strcontent);

          if (content2 != ContentType::NONE)
          {
            bool found = false;
            std::tie(found, scraper) =
                getScraper(content2, m_pDS->fv("path.strScraper").get_asString(),
                           m_pDS->fv("path.strSettings").get_asString());
            if (found)
            {
              settings.parent_name = m_pDS->fv("path.useFolderNames").get_asBool();
              settings.recurse = m_pDS->fv("path.scanRecursive").get_asInt();
              settings.noupdate = m_pDS->fv("path.noUpdate").get_asBool();
              settings.exclude = false;
            }
            // The first folder up with content decides, as the path's own row does. Without its
            // scraper there is none, rather than one set further up for other folders.
            break;
          }
        }
        strPath1 = strParent;
      }
    }
    m_pDS->close();

    if (!scraper || scraper->Content() == ContentType::NONE)
      return ScraperPtr();

    if (scraper->Content() == ContentType::TVSHOWS)
    {
      settings.recurse = 0;
      if(settings.parent_name) // single show
      {
        settings.parent_name_root = settings.parent_name = (iFound == 1);
      }
      else // show root
      {
        settings.parent_name_root = settings.parent_name = (iFound == 2);
      }
    }
    else if (scraper->Content() == ContentType::MOVIES ||
             scraper->Content() == ContentType::MUSICVIDEOS)
    {
      settings.recurse = settings.recurse - (iFound-1);
      settings.parent_name_root = settings.parent_name && (!settings.recurse || iFound > 1);
    }
    else
    {
      return ScraperPtr();
    }
    foundDirectly = (iFound == 1);
    return scraper;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return ScraperPtr();
}

bool CVideoDatabase::GetUseAllExternalAudioForVideo(const std::string& videoPath)
{
  // Find longest configured source path for given video path
  std::string strSQL = PrepareSQL("SELECT allAudio FROM path WHERE allAudio IS NOT NULL AND "
                                  "instr('%s', strPath) = 1 ORDER BY length(strPath) DESC LIMIT 1",
                                  videoPath.c_str());
  m_pDS->query(strSQL);

  if (!m_pDS->eof())
    return m_pDS->fv("allAudio").get_asBool();

  return false;
}

std::string CVideoDatabase::GetContentForPath(const std::string& strPath)
{
  SScanSettings settings;
  bool foundDirectly = false;
  ScraperPtr scraper = GetScraperForPath(strPath, settings, foundDirectly);
  if (scraper)
  {
    if (scraper->Content() == ContentType::TVSHOWS)
    {
      // For TV shows scraped with 'Single TV show in folder OFF' - pointing to folder /TV Shows/
      // For TV shows scraped with 'Single TV show in folder ON' - pointing to folder /Show (2002)/
      //
      // Contents of:                                                   Return
      // ------------                                                   ------
      // /TV Shows/                                                     tvshows (NB first case only)
      // /TV Shows/Show (2002)/                                         seasons - if folder does NOT contain any episodes (eg. Season subfolders only)
      // /TV Shows/Show (2002)/                                         episodes - if folder DOES contain episode(s)
      // /TV Shows/Show (2002)/Season 1/                                episodes - if folder DOES contain episode(s)
      // /TV Shows/Show (2002)/Season 1/                                seasons - if folder does NOT contain episode(s)
      //                                                                @todo - this currently returns episodes if there is a single archive containing multiple episodes
      //                                                                @todo - (although of no functional consequence)
      // /TV Shows/Show (2002)/Season 1/episode.rar                     episodes - if the archive(s) contains an episode (the .rar is expanded by the vfs automatically)
      // /TV Shows/Show (2002)/Season 1/episodes.rar                    seasons - if the archive does NOT contain any episodes (ie. they are in a subfolder of the archive)
      // /TV Shows/Show (2002)/episodes.rar/Season 1                    episodes - if the archive contains episode(s) (expanded by the vfs)
      // /TV Shows/Show (2002)/Seasons 1 and 2/episodes.rar/Season 1    episodes - if the archive contains episode(s) (expanded by the vfs)

      std::string sql = PrepareSQL("SELECT 1 FROM episode_view "
                                   "WHERE strPath = '%s' "
                                   "LIMIT 1",
                                   strPath.c_str());

      m_pDS->query(sql);
      if (m_pDS->num_rows())
        return MEDIA::CONTENT::EPISODES;

      // If the episodes are in individual archives
      // then strPath may point to the directory containing the archive
      // rather than the archive itself (eg. rar://).
      // So see if there are any matches using the parentpathid.
      sql = PrepareSQL("SELECT DISTINCT e.strPath FROM episode_view e "
                       "JOIN path p ON e.c%02d = p.idPath "
                       "WHERE p.strPath = '%s' ",
                       VIDEODB_ID_EPISODE_PARENTPATHID, strPath.c_str());
      m_pDS->query(sql);
      if (m_pDS->num_rows())
      {
        while (!m_pDS->eof())
        {
          const CURL url(m_pDS->fv(0).get_asString());
          if ((url.GetFileName().empty() && URIUtils::IsArchive(url)) || url.IsBlurayPath())
            return MEDIA::CONTENT::EPISODES; // Episodes in root of archive
          m_pDS->next();
        }
      }

      // If the scraper was set directly on this path, it is a tvshows root
      // unless the scraper is set for a single tv show in this folder
      return foundDirectly && !settings.parent_name ? MEDIA::CONTENT::TVSHOWS
                                                    : MEDIA::CONTENT::SEASONS;
    }
    return TranslateContent(scraper->Content());
  }
  return "";
}

void CVideoDatabase::GetMovieGenresByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT genre.genre_id, genre.name, path.strPath FROM genre INNER JOIN genre_link ON genre_link.genre_id = genre.genre_id INNER JOIN movie ON (genre_link.media_type='movie' = genre_link.media_id=movie.idMovie) INNER JOIN files ON files.idFile=movie.idFile INNER JOIN path ON path.idPath=files.idPath WHERE genre.name LIKE '%%%s%%'",strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT genre.genre_id, genre.name FROM genre INNER JOIN genre_link ON genre_link.genre_id=genre.genre_id WHERE genre_link.media_type='movie' AND name LIKE '%%%s%%'", strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::MOVIE_GENRES + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMovieCountriesByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT country.country_id, country.name, path.strPath FROM country INNER JOIN country_link ON country_link.country_id=country.country_id INNER JOIN movie ON country_link.media_id=movie.idMovie INNER JOIN files ON files.idFile=movie.idFile INNER JOIN path ON path.idPath=files.idPath WHERE country_link.media_type='movie' AND country.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT country.country_id, country.name FROM country INNER JOIN country_link ON country_link.country_id=country.country_id WHERE country_link.media_type='movie' AND name like '%%%s%%'", strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::MOVIE_GENRES + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetTvShowGenresByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT genre.genre_id, genre.name, path.strPath FROM genre INNER JOIN genre_link ON genre_link.genre_id=genre.genre_id INNER JOIN tvshow ON genre_link.media_id=tvshow.idShow INNER JOIN tvshowlinkpath ON tvshowlinkpath.idShow=tvshow.idShow INNER JOIN path ON path.idPath=tvshowlinkpath.idPath WHERE genre_link.media_type='tvshow' AND genre.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT genre.genre_id, genre.name FROM genre INNER JOIN genre_link ON genre_link.genre_id=genre.genre_id WHERE genre_link.media_type='tvshow' AND name LIKE '%%%s%%'", strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::TVSHOW_GENRES + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMovieActorsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT actor.actor_id, actor.name, path.strPath FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN movie ON actor_link.media_id=movie.idMovie INNER JOIN files ON files.idFile=movie.idFile INNER JOIN path ON path.idPath=files.idPath WHERE actor_link.media_type='movie' AND actor.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT actor.actor_id, actor.name FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN movie ON actor_link.media_id=movie.idMovie WHERE actor_link.media_type='movie' AND actor.name LIKE '%%%s%%'", strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::MOVIE_ACTORS + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetTvShowsActorsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT actor.actor_id, actor.name, path.strPath FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN tvshow ON actor_link.media_id=tvshow.idShow INNER JOIN tvshowlinkpath ON tvshowlinkpath.idPath=tvshow.idShow INNER JOIN path ON path.idPath=tvshowlinkpath.idPath WHERE actor_link.media_type='tvshow' AND actor.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT actor.actor_id, actor.name FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN tvshow ON actor_link.media_id=tvshow.idShow WHERE actor_link.media_type='tvshow' AND actor.name LIKE '%%%s%%'",strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::TVSHOW_ACTORS + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMusicVideoArtistsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    std::string strLike;
    if (!strSearch.empty())
      strLike = "and actor.name like '%%%s%%'";
    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT actor.actor_id, actor.name, path.strPath FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN musicvideo ON actor_link.media_id=musicvideo.idMVideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE actor_link.media_type='musicvideo' "+strLike, strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT actor.actor_id, actor.name from actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id WHERE actor_link.media_type='musicvideo' "+strLike,strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::MUSICVIDEO_ARTISTS + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMusicVideoGenresByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL=PrepareSQL("SELECT genre.genre_id, genre.name, path.strPath FROM genre INNER JOIN genre_link ON genre_link.genre_id=genre.genre_id INNER JOIN musicvideo ON genre_link.media_id=musicvideo.idMVideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE genre_link.media_type='musicvideo' AND genre.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL=PrepareSQL("SELECT DISTINCT genre.genre_id, genre.name FROM genre INNER JOIN genre_link ON genre_link.genre_id=genre.genre_id WHERE genre_link.media_type='musicvideo' AND genre.name LIKE '%%%s%%'", strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::MUSICVIDEO_GENRES + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMusicVideoAlbumsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    strSQL = StringUtils::Format("SELECT DISTINCT"
                                 "  musicvideo.c{:02},"
                                 "  musicvideo.idMVideo,"
                                 "  path.strPath"
                                 " FROM"
                                 "  musicvideo"
                                 " JOIN files ON"
                                 "  files.idFile=musicvideo.idFile"
                                 " JOIN path ON"
                                 "  path.idPath=files.idPath",
                                 VIDEODB_ID_MUSICVIDEO_ALBUM);
    if (!strSearch.empty())
      strSQL += PrepareSQL(" WHERE musicvideo.c%02d like '%%%s%%'",VIDEODB_ID_MUSICVIDEO_ALBUM, strSearch.c_str());

    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_pDS->fv(0).get_asString().empty())
      {
        m_pDS->next();
        continue;
      }

      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv(2).get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(0).get_asString());
      std::string strDir = std::to_string(m_pDS->fv(1).get_asInt());
      pItem->SetPath(VIDEO::DB_PATH::MUSICVIDEO_TITLES + strDir);
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMusicVideosByAlbum(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT musicvideo.idMVideo, musicvideo.c%02d,musicvideo.c%02d, path.strPath FROM musicvideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE musicvideo.c%02d LIKE '%%%s%%'", VIDEODB_ID_MUSICVIDEO_ALBUM, VIDEODB_ID_MUSICVIDEO_TITLE, VIDEODB_ID_MUSICVIDEO_ALBUM, strSearch.c_str());
    else
      strSQL = PrepareSQL("select musicvideo.idMVideo,musicvideo.c%02d,musicvideo.c%02d from musicvideo where musicvideo.c%02d like '%%%s%%'",VIDEODB_ID_MUSICVIDEO_ALBUM,VIDEODB_ID_MUSICVIDEO_TITLE,VIDEODB_ID_MUSICVIDEO_ALBUM,strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString() + " - " +
                                               m_pDS->fv(2).get_asString());
      std::string strDir =
          StringUtils::Format("3/2/{}", m_pDS->fv("musicvideo.idMVideo").get_asInt());

      pItem->SetPath(VIDEO::DB_PATH::ROOT + strDir);
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

bool CVideoDatabase::GetMusicVideosByWhere(
    const std::string& baseDir,
    const Filter& filter,
    CFileItemList& items,
    const SortDescription& sortDescription /* = SortDescription() */,
    int getDetails /* = VideoDbDetailsNone */)
{
  const ListRows rows{
      [this](const CVideoDbUrl& videoUrl) -> ListRow
      {
        const CUrlOptions::UrlOptions& options = videoUrl.GetOptions();
        std::string strArtist;
        // If we have an artistid then get the artist name and use that to fix up the path displayed
        // in the GUI (musicvideos/artist-name instead of musicvideos/artistid)
        auto option = options.find("artistid");
        if (option != options.end())
        {
          const int idArtist{static_cast<int>(option->second.asInteger())};
          strArtist =
              GetSingleValue(PrepareSQL("SELECT name FROM actor where actor_id = '%i'", idArtist),
                             *m_pDS)
                  .c_str();
        }

        return [this, videoUrl, strArtist](const dbiplus::sql_record* record, int details,
                                           CFileItemList& items) -> CVideoInfoTag*
        {
          if (!strArtist.empty() && !items.HasProperty(ITEM::PROPERTY::CUSTOM_TITLE))
            items.SetProperty(ITEM::PROPERTY::CUSTOM_TITLE, strArtist);

          CVideoInfoTag musicvideo = GetDetailsForMusicVideo(record, details);
          if (!IsUnlocked(musicvideo.m_strPath))
            return nullptr;

          auto item = std::make_shared<CFileItem>(musicvideo);

          CVideoDbUrl itemUrl = videoUrl;
          std::string path = std::to_string(record->at(0).get_asInt());
          itemUrl.AppendPath(path);
          item->SetPath(itemUrl.ToString());
          item->SetDynPath(std::move(musicvideo.m_strFileNameAndPath));

          item->SetOverlayImage(musicvideo.GetPlayCount() > 0
                                    ? CGUIListItem::ICON_OVERLAY_WATCHED
                                    : CGUIListItem::ICON_OVERLAY_UNWATCHED);
          CVideoInfoTag* tag{item->GetVideoInfoTag()};
          items.Add(std::move(item));
          return tag;
        };
      }};
  return ListVideos(MEDIA::TYPE::MUSIC_VIDEO, baseDir, filter, items, sortDescription, getDetails,
                    rows);
}

unsigned int CVideoDatabase::GetRandomMusicVideoIDs(const std::string& strWhere, std::vector<std::pair<int,int> > &songIDs)
{
  try
  {
    if (nullptr == m_pDB)
      return 0;
    if (nullptr == m_pDS)
      return 0;

    std::string strSQL = "select distinct idMVideo from musicvideo_view";
    if (!strWhere.empty())
      strSQL += " where " + strWhere;
    strSQL += PrepareSQL(" ORDER BY RANDOM()");

    if (!m_pDS->query(strSQL)) return 0;
    songIDs.clear();
    if (m_pDS->num_rows() == 0)
    {
      m_pDS->close();
      return 0;
    }
    songIDs.reserve(m_pDS->num_rows());
    while (!m_pDS->eof())
    {
      songIDs.emplace_back(std::make_pair<int, int>(2, m_pDS->fv(0).get_asInt()));
      m_pDS->next();
    }    // cleanup
    m_pDS->close();
    return static_cast<unsigned int>(songIDs.size());
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strWhere);
  }
  return 0;
}

int CVideoDatabase::GetMatchingMusicVideo(const std::string& strArtist, const std::string& strAlbum, const std::string& strTitle)
{
  try
  {
    if (nullptr == m_pDB)
      return -1;
    if (nullptr == m_pDS)
      return -1;

    std::string strSQL;
    if (strAlbum.empty() && strTitle.empty())
    { // we want to return matching artists only
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        strSQL=PrepareSQL("SELECT DISTINCT actor.actor_id, path.strPath FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN musicvideo ON actor_link.media_id=musicvideo.idMVideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE actor_link.media_type='musicvideo' AND actor.name like '%s'", strArtist.c_str());
      else
        strSQL=PrepareSQL("SELECT DISTINCT actor.actor_id FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id WHERE actor_link.media_type='musicvideo' AND actor.name LIKE '%s'", strArtist.c_str());
    }
    else
    { // we want to return the matching musicvideo
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        strSQL = PrepareSQL("SELECT musicvideo.idMVideo FROM actor INNER JOIN actor_link ON actor_link.actor_id=actor.actor_id INNER JOIN musicvideo ON actor_link.media_id=musicvideo.idMVideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE actor_link.media_type='musicvideo' AND musicvideo.c%02d LIKE '%s' AND musicvideo.c%02d LIKE '%s' AND actor.name LIKE '%s'", VIDEODB_ID_MUSICVIDEO_ALBUM, strAlbum.c_str(), VIDEODB_ID_MUSICVIDEO_TITLE, strTitle.c_str(), strArtist.c_str());
      else
        strSQL = PrepareSQL("select musicvideo.idMVideo from musicvideo join actor_link on actor_link.media_id=musicvideo.idMVideo AND actor_link.media_type='musicvideo' join actor on actor.actor_id=actor_link.actor_id where musicvideo.c%02d like '%s' and musicvideo.c%02d like '%s' and actor.name like '%s'",VIDEODB_ID_MUSICVIDEO_ALBUM,strAlbum.c_str(),VIDEODB_ID_MUSICVIDEO_TITLE,strTitle.c_str(),strArtist.c_str());
    }
    m_pDS->query( strSQL );

    if (m_pDS->eof())
      return -1;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
              CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
      {
        m_pDS->close();
        return -1;
      }

    int lResult = m_pDS->fv(0).get_asInt();
    m_pDS->close();
    return lResult;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return -1;
}

void CVideoDatabase::GetMoviesByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT movie.idMovie, movie.c%02d, movie.c%02d, "
                          "movie.c%02d LIKE '%%%s%%', path.strPath, movie.idSet FROM movie "
                          "INNER JOIN files ON files.idFile=movie.idFile INNER JOIN path ON "
                          "path.idPath=files.idPath "
                          "WHERE movie.c%02d LIKE '%%%s%%' OR movie.c%02d LIKE '%%%s%%'",
                          VIDEODB_ID_TITLE, VIDEODB_ID_ORIGINALTITLE, VIDEODB_ID_TITLE,
                          strSearch.c_str(), VIDEODB_ID_TITLE, strSearch.c_str(),
                          VIDEODB_ID_ORIGINALTITLE, strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT movie.idMovie,movie.c%02d, movie.c%02d, "
                          "movie.c%02d LIKE '%%%s%%', movie.idSet FROM movie "
                          "WHERE movie.c%02d like '%%%s%%' OR movie.c%02d LIKE '%%%s%%'",
                          VIDEODB_ID_TITLE, VIDEODB_ID_ORIGINALTITLE, VIDEODB_ID_TITLE,
                          strSearch.c_str(), VIDEODB_ID_TITLE, strSearch.c_str(),
                          VIDEODB_ID_ORIGINALTITLE, strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      int movieId = m_pDS->fv("movie.idMovie").get_asInt();
      int setId = m_pDS->fv("movie.idSet").get_asInt();
      const std::string title = m_pDS->fv(1).get_asString();
      const std::string originalTitle = m_pDS->fv(2).get_asString();
      // The query reports whether the title matched, so this follows the
      // database's own matching semantics rather than a separate C++ test.
      const bool titleMatched = m_pDS->fv(3).get_asBool();
      // Append the original title when the row matched on it alone, otherwise
      // the result is not identifiable to a user who searched by that title.
      std::string label = title;
      if (!titleMatched && !originalTitle.empty())
        label = StringUtils::Format("{} ({})", title, originalTitle);
      auto pItem = std::make_shared<CFileItem>(label);
      std::string path;
      if (setId <= 0 || !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOLIBRARY_GROUPMOVIESETS))
        path = StringUtils::Format("{}{}", VIDEO::DB_PATH::MOVIE_TITLES, movieId);
      else
        path = StringUtils::Format("{}{}/{}", VIDEO::DB_PATH::MOVIE_SETS, setId, movieId);
      pItem->SetPath(std::move(path));
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetTvShowsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT tvshow.idShow, tvshow.c%02d, path.strPath FROM tvshow INNER JOIN tvshowlinkpath ON tvshowlinkpath.idShow=tvshow.idShow INNER JOIN path ON path.idPath=tvshowlinkpath.idPath WHERE tvshow.c%02d LIKE '%%%s%%'", VIDEODB_ID_TV_TITLE, VIDEODB_ID_TV_TITLE, strSearch.c_str());
    else
      strSQL = PrepareSQL("select tvshow.idShow,tvshow.c%02d from tvshow where tvshow.c%02d like '%%%s%%'",VIDEODB_ID_TV_TITLE,VIDEODB_ID_TV_TITLE,strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir =
          StringUtils::Format("tvshows/titles/{}/", m_pDS->fv("tvshow.idShow").get_asInt());

      pItem->SetPath(VIDEO::DB_PATH::ROOT + strDir);
      pItem->SetFolder(true);
      pItem->GetVideoInfoTag()->m_iDbId = m_pDS->fv("tvshow.idShow").get_asInt();
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetEpisodesByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT episode.idEpisode, episode.c%02d, episode.c%02d, episode.idShow, tvshow.c%02d, path.strPath FROM episode INNER JOIN tvshow ON tvshow.idShow=episode.idShow INNER JOIN files ON files.idFile=episode.idFile INNER JOIN path ON path.idPath=files.idPath WHERE episode.c%02d LIKE '%%%s%%'", VIDEODB_ID_EPISODE_TITLE, VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_TV_TITLE, VIDEODB_ID_EPISODE_TITLE, strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT episode.idEpisode, episode.c%02d, episode.c%02d, episode.idShow, tvshow.c%02d FROM episode INNER JOIN tvshow ON tvshow.idShow=episode.idShow WHERE episode.c%02d like '%%%s%%'", VIDEODB_ID_EPISODE_TITLE, VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_TV_TITLE, VIDEODB_ID_EPISODE_TITLE, strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString() + " (" +
                                               m_pDS->fv(4).get_asString() + ")");
      std::string path = StringUtils::Format("{}{}/{}/{}", VIDEO::DB_PATH::TVSHOW_TITLES,
                                             m_pDS->fv("episode.idShow").get_asInt(),
                                             m_pDS->fv(2).get_asInt(), m_pDS->fv(0).get_asInt());
      pItem->SetPath(std::move(path));
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMusicVideosByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT musicvideo.idMVideo, musicvideo.c%02d, path.strPath FROM musicvideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE musicvideo.c%02d LIKE '%%%s%%'", VIDEODB_ID_MUSICVIDEO_TITLE, VIDEODB_ID_MUSICVIDEO_TITLE, strSearch.c_str());
    else
      strSQL = PrepareSQL("select musicvideo.idMVideo,musicvideo.c%02d from musicvideo where musicvideo.c%02d like '%%%s%%'",VIDEODB_ID_MUSICVIDEO_TITLE,VIDEODB_ID_MUSICVIDEO_TITLE,strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string strDir =
          StringUtils::Format("3/2/{}", m_pDS->fv("musicvideo.idMVideo").get_asInt());

      pItem->SetPath(VIDEO::DB_PATH::ROOT + strDir);
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

std::string CVideoDatabase::GetPlotByShowId(int idShow)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return "";
    if (nullptr == m_pDS)
      return "";

    strSQL = PrepareSQL("SELECT c%02d FROM tvshow WHERE idShow = %i", VIDEODB_ID_TV_PLOT, idShow);
    m_pDS->query(strSQL);

    std::string plot{};
    if (!m_pDS->eof())
      plot = m_pDS->fv(0).get_asString();

    m_pDS->close();
    return plot;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
  return {};
}

void CVideoDatabase::GetEpisodesByPlot(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT episode.idEpisode, episode.c%02d, episode.c%02d, episode.idShow, tvshow.c%02d, path.strPath FROM episode INNER JOIN tvshow ON tvshow.idShow=episode.idShow INNER JOIN files ON files.idFile=episode.idFile INNER JOIN path ON path.idPath=files.idPath WHERE episode.c%02d LIKE '%%%s%%'", VIDEODB_ID_EPISODE_TITLE, VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_TV_TITLE, VIDEODB_ID_EPISODE_PLOT, strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT episode.idEpisode, episode.c%02d, episode.c%02d, episode.idShow, tvshow.c%02d FROM episode INNER JOIN tvshow ON tvshow.idShow=episode.idShow WHERE episode.c%02d LIKE '%%%s%%'", VIDEODB_ID_EPISODE_TITLE, VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_TV_TITLE, VIDEODB_ID_EPISODE_PLOT, strSearch.c_str());
    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString() + " (" +
                                               m_pDS->fv(4).get_asString() + ")");
      std::string path = StringUtils::Format("{}{}/{}/{}", VIDEO::DB_PATH::TVSHOW_TITLES,
                                             m_pDS->fv("episode.idShow").get_asInt(),
                                             m_pDS->fv(2).get_asInt(), m_pDS->fv(0).get_asInt());
      pItem->SetPath(std::move(path));
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMoviesByPlot(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("select movie.idMovie, movie.c%02d, path.strPath FROM movie INNER JOIN files ON files.idFile=movie.idFile INNER JOIN path ON path.idPath=files.idPath WHERE movie.c%02d LIKE '%%%s%%' OR movie.c%02d LIKE '%%%s%%' OR movie.c%02d LIKE '%%%s%%'", VIDEODB_ID_TITLE,VIDEODB_ID_PLOT, strSearch.c_str(), VIDEODB_ID_PLOTOUTLINE, strSearch.c_str(), VIDEODB_ID_TAGLINE,strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT movie.idMovie, movie.c%02d FROM movie WHERE (movie.c%02d LIKE '%%%s%%' OR movie.c%02d LIKE '%%%s%%' OR movie.c%02d LIKE '%%%s%%')", VIDEODB_ID_TITLE, VIDEODB_ID_PLOT, strSearch.c_str(), VIDEODB_ID_PLOTOUTLINE, strSearch.c_str(), VIDEODB_ID_TAGLINE, strSearch.c_str());

    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv(2).get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());
      std::string path =
          StringUtils::Format("{}{}", VIDEO::DB_PATH::MOVIE_TITLES, m_pDS->fv(0).get_asInt());
      pItem->SetPath(std::move(path));
      pItem->SetFolder(false);

      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();

  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMovieDirectorsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT DISTINCT director_link.actor_id, actor.name, path.strPath FROM movie INNER JOIN director_link ON (director_link.media_id=movie.idMovie AND director_link.media_type='movie') INNER JOIN actor ON actor.actor_id=director_link.actor_id INNER JOIN files ON files.idFile=movie.idFile INNER JOIN path ON path.idPath=files.idPath WHERE actor.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT DISTINCT director_link.actor_id, actor.name FROM actor INNER JOIN director_link ON director_link.actor_id=actor.actor_id INNER JOIN movie ON director_link.media_id=movie.idMovie WHERE director_link.media_type='movie' AND actor.name like '%%%s%%'", strSearch.c_str());

    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());

      pItem->SetPath(VIDEO::DB_PATH::MOVIE_DIRECTORS + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetTvShowsDirectorsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT DISTINCT director_link.actor_id, actor.name, path.strPath FROM actor INNER JOIN director_link ON director_link.actor_id=actor.actor_id INNER JOIN tvshow ON director_link.media_id=tvshow.idShow INNER JOIN tvshowlinkpath ON tvshowlinkpath.idShow=tvshow.idShow INNER JOIN path ON path.idPath=tvshowlinkpath.idPath WHERE director_link.media_type='tvshow' AND actor.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT DISTINCT director_link.actor_id, actor.name FROM actor INNER JOIN director_link ON director_link.actor_id=actor.actor_id INNER JOIN tvshow ON director_link.media_id=tvshow.idShow WHERE director_link.media_type='tvshow' AND actor.name LIKE '%%%s%%'", strSearch.c_str());

    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());

      // TV shows have no directors node, so the director's shows are their titles filtered
      pItem->SetPath(
          StringUtils::Format("videodb://tvshows/titles/?directorid={}", m_pDS->fv(0).get_asInt()));
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMusicVideoDirectorsByName(const std::string& strSearch, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
        !g_passwordManager.bMasterUser)
      strSQL = PrepareSQL("SELECT DISTINCT director_link.actor_id, actor.name, path.strPath FROM actor INNER JOIN director_link ON director_link.actor_id=actor.actor_id INNER JOIN musicvideo ON director_link.media_id=musicvideo.idMVideo INNER JOIN files ON files.idFile=musicvideo.idFile INNER JOIN path ON path.idPath=files.idPath WHERE director_link.media_type='musicvideo' AND actor.name LIKE '%%%s%%'", strSearch.c_str());
    else
      strSQL = PrepareSQL("SELECT DISTINCT director_link.actor_id, actor.name FROM actor INNER JOIN director_link ON director_link.actor_id=actor.actor_id INNER JOIN musicvideo ON director_link.media_id=musicvideo.idMVideo WHERE director_link.media_type='musicvideo' AND actor.name LIKE '%%%s%%'", strSearch.c_str());

    m_pDS->query( strSQL );

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(m_pDS->fv("path.strPath").get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      std::string strDir = StringUtils::Format("{}/", m_pDS->fv(0).get_asInt());
      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(1).get_asString());

      pItem->SetPath(VIDEO::DB_PATH::MUSICVIDEO_ALBUMS + strDir);
      pItem->SetFolder(true);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
}

void CVideoDatabase::GetMovieExtrasByName(const std::string& name, CFileItemList& items)
{
  std::string strSQL;

  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    strSQL =
        PrepareSQL("SELECT movie.idMovie, vvt.name, path.strPath, vv.idVersion, vv.filePath, "
                   "files.strFilename "
                   "FROM movie "
                   "  JOIN videoversion vv ON "
                   "    vv.idMedia = movie.idMovie AND vv.media_type = '%s' AND vv.itemType = %i "
                   "  JOIN videoversiontype vvt ON "
                   "    vvt.id = vv.idType AND vvt.itemType = vv.itemType "
                   "  JOIN files ON files.idFile = vv.idFile "
                   "  JOIN path ON path.idPath = files.idPath "
                   "WHERE vvt.name LIKE '%%%s%%'",
                   NameOf(MEDIA::TYPE::MOVIE).c_str(), VideoAssetType::EXTRA, name.c_str());

    m_pDS->query(strSQL);

    static const int idxMovieId = m_pDS->fieldIndex("idMovie");
    static const int idxName = m_pDS->fieldIndex("name");
    static const int idxPath = m_pDS->fieldIndex("strPath");
    static const int idxVersionId = m_pDS->fieldIndex("idVersion");
    static const int idxFilePath = m_pDS->fieldIndex("filePath");
    static const int idxFileName = m_pDS->fieldIndex("strFilename");

    if (idxMovieId == -1 || idxName == -1 || idxPath == -1 || idxVersionId == -1 ||
        idxFilePath == -1 || idxFileName == -1)
    {
      CLog::LogF(LOGERROR, "column index not found");
      m_pDS->close();
      return;
    }

    while (!m_pDS->eof())
    {
      if (m_profileManager.GetMasterProfile().getLockMode() != LockMode::EVERYONE &&
          !g_passwordManager.bMasterUser)
        if (!g_passwordManager.IsDatabasePathUnlocked(
                m_pDS->fv(idxPath).get_asString(),
                CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO)))
        {
          m_pDS->next();
          continue;
        }

      const int movieId = m_pDS->fv(idxMovieId).get_asInt();
      const int idVersion = m_pDS->fv(idxVersionId).get_asInt();
      std::string path = StringUtils::Format("{}{}/{}/{}", VIDEO::DB_PATH::MOVIE_TITLES, movieId,
                                             VideoAssetType::EXTRA, idVersion);

      auto pItem = std::make_shared<CFileItem>(m_pDS->fv(idxName).get_asString());
      pItem->SetPath(std::move(path));
      // The path ends in a version id, not a movie id, so the extra is played from its file: the
      // version's own path where it has one, else the file's
      std::string file{m_pDS->fv(idxFilePath).get_asString()};
      if (file.empty())
        ConstructPath(file, m_pDS->fv(idxPath).get_asString(),
                      m_pDS->fv(idxFileName).get_asString());
      pItem->SetDynPath(file);
      pItem->SetFolder(false);
      items.Add(std::move(pItem));
      m_pDS->next();
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
    m_pDS->close();
  }
}

void CVideoDatabase::CleanDatabase(CGUIDialogProgressBarHandle* handle,
                                   const std::set<int>& paths,
                                   bool showProgress)
{
  CGUIDialogProgress* progress = nullptr;
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;
    if (nullptr == m_pDS2)
      return;

    auto start = std::chrono::steady_clock::now();
    CLog::Log(LOGINFO, "Starting videodatabase cleanup ..");
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::CleanStarted{}});

    if (handle)
    {
      handle->SetTitle(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(700));
      handle->SetText("");
    }
    else if (showProgress)
    {
      progress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(
          WINDOW_DIALOG_PROGRESS);
      if (progress)
      {
        progress->SetHeading(CVariant{700});
        progress->SetLine(0, CVariant{""});
        progress->SetLine(1, CVariant{313});
        progress->SetLine(2, CVariant{330});
        progress->SetPercentage(0);
        progress->Open();
        progress->ShowProgressBar(true);
      }
    }

    BeginTransaction();

    // find all the files
    std::string sql = "SELECT files.idFile, files.strFileName, path.strPath FROM files "
                      "INNER JOIN path ON path.idPath=files.idPath";
    if (!paths.empty())
    {
      std::string strPaths;
      for (const auto& i : paths)
        strPaths += StringUtils::Format(",{}", i);
      sql += PrepareSQL(" AND path.idPath IN (%s)", strPaths.substr(1).c_str());
    }

    // For directory caching to work properly, we need to sort the files by path
    sql += " ORDER BY path.strPath";

    m_pDS2->query(sql);
    // A full clean goes on to the media whose files have all gone
    if (m_pDS2->num_rows() > 0 || paths.empty())
    {
      std::string filesToTestForDelete;
      // missing files in a source, with the path of the source that held them
      std::map<int, std::string> missingFiles;
      std::vector<CMediaSource> videoSources(
          CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO));
      CServiceBroker::GetMediaManager().GetRemovableDrives(videoSources);

      // Versions and extras, which can be added from outside the video sources
      std::unordered_set<int> assetFiles;
      m_pDS->query(PrepareSQL("SELECT idFile FROM videoversion WHERE media_type = '%s' AND "
                              "NOT EXISTS (SELECT 1 FROM movie WHERE movie.idFile = "
                              "videoversion.idFile)",
                              NameOf(MEDIA::TYPE::MOVIE).c_str()));
      while (!m_pDS->eof())
      {
        assetFiles.insert(m_pDS->fv(0).get_asInt());
        m_pDS->next();
      }
      m_pDS->close();

      int total = m_pDS2->num_rows();
      int current = 0;
      std::string lastDir;
      bool gotDir = true;

      while (!m_pDS2->eof())
      {
        std::string path = m_pDS2->fv("path.strPath").get_asString();
        std::string fileName = m_pDS2->fv("files.strFileName").get_asString();
        std::string fullPath;
        ConstructPath(fullPath, path, fileName);
        fullPath = GetFileToCheck(fullPath);

        bool del = true;
        if (URIUtils::IsPlugin(fullPath))
        {
          SScanSettings settings;
          bool foundDirectly = false;
          ScraperPtr scraper = GetScraperForPath(fullPath, settings, foundDirectly);
          if (scraper &&
              CPluginDirectory::CheckExists(TranslateContent(scraper->Content()), fullPath))
            del = false;
        }
        else
        {
          // Only consider keeping this file if not optical. Outside the sources, which may be
          // another client's, a file that exists is kept too, unless it is a stream or virtual.
          bool bIsSource;
          const int sourceIndex = URIUtils::IsOnDVD(fullPath)
                                      ? -1
                                      : CUtil::GetMatchingSource(fullPath, videoSources, bIsSource);
          if (sourceIndex >= 0 ||
              (!URIUtils::IsOnDVD(fullPath) &&
               (assetFiles.contains(m_pDS2->fv("files.idFile").get_asInt()) ||
                (!URIUtils::IsInternetStream(fullPath, true) && !URIUtils::IsPVR(fullPath) &&
                 !URIUtils::IsVideoDb(fullPath)))))
          {
            const std::string pathDir = URIUtils::GetDirectory(fullPath);

            // Cache file's directory in case it's different from the previous file
            if (lastDir != pathDir)
            {
              lastDir = pathDir;
              CFileItemList items; // Dummy list
              gotDir = CDirectory::GetDirectory(pathDir, items, "",
                                                DIR_FLAG_NO_FILE_DIRS | DIR_FLAG_NO_FILE_INFO);
            }

            // Keep existing files
            if (gotDir && CFile::Exists(fullPath, true))
              del = false;
            // an entry for a folder has no file name, and is still there if it can be listed
            else if ((!gotDir || !fileName.empty()) && !URIUtils::IsInternetStream(fullPath) &&
                     static_cast<size_t>(sourceIndex) < videoSources.size())
              missingFiles.try_emplace(m_pDS2->fv("files.idFile").get_asInt(),
                                       GetSourcePathOfFile(videoSources[sourceIndex], fullPath));
          }
        }
        if (del)
          filesToTestForDelete += m_pDS2->fv("files.idFile").get_asString() + ",";

        if (!handle && progress)
        {
          int percentage = current * 100 / total;
          if (percentage > progress->GetPercentage())
          {
            progress->SetPercentage(percentage);
            progress->Progress();
          }
          if (progress->IsCanceled())
          {
            progress->Close();
            m_pDS2->close();
            RollbackTransaction();
            CServiceBroker::GetAnnouncementManager()->Announce(
                ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::CleanFinished{}});
            return;
          }
        }
        else if (handle)
          handle->SetPercentage(current * 100 / (float)total);

        m_pDS2->next();
        current++;
      }
      m_pDS2->close();

      std::string filesToDelete;

      std::map<int, bool> pathsDeleteDecisions;
      std::vector<int> movieIDs;
      std::vector<int> tvshowIDs;
      std::vector<int> episodeIDs;
      std::vector<int> musicVideoIDs;
      std::vector<int> videoVersionIDs;

      if (!filesToTestForDelete.empty())
      {
        StringUtils::TrimRight(filesToTestForDelete, ",");

        movieIDs = CleanMediaType(MEDIA::TYPE::MOVIE, filesToTestForDelete, pathsDeleteDecisions,
                                  filesToDelete, !showProgress);
        episodeIDs = CleanMediaType(MEDIA::TYPE::EPISODE, filesToTestForDelete,
                                    pathsDeleteDecisions,
                                    filesToDelete, !showProgress);
        musicVideoIDs = CleanMediaType(MEDIA::TYPE::MUSIC_VIDEO, filesToTestForDelete,
                                       pathsDeleteDecisions, filesToDelete, !showProgress);
        videoVersionIDs = CleanMediaType(MEDIA::TYPE::VIDEO_VERSION, filesToTestForDelete,
                                         pathsDeleteDecisions, filesToDelete, !showProgress);
      }

      // A file whose path has gone, and media or a version whose file has gone, aren't
      // reached through the files, and belong to no source a clean could be limited to
      if (paths.empty())
      {
        m_pDS->query("SELECT idFile FROM files WHERE NOT EXISTS (SELECT 1 FROM path "
                     "WHERE path.idPath = files.idPath)");
        while (!m_pDS->eof())
        {
          filesToDelete += m_pDS->fv(0).get_asString() + ",";
          m_pDS->next();
        }
        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning {} files without a path", m_pDS->num_rows());
        m_pDS->close();

        const auto addWithoutFile = [this, &filesToDelete](MEDIA::TYPE mediaType,
                                                           const char* idField,
                                                           std::vector<int>& ids)
        {
          const std::string& table = NameOf(mediaType);
          m_pDS->query(PrepareSQL("SELECT %s, idFile FROM %s WHERE NOT EXISTS (SELECT 1 FROM "
                                  "files JOIN path ON path.idPath = files.idPath "
                                  "WHERE files.idFile = %s.idFile)",
                                  idField, table.c_str(), table.c_str()));
          while (!m_pDS->eof())
          {
            ids.emplace_back(m_pDS->fv(0).get_asInt());
            filesToDelete += m_pDS->fv(1).get_asString() + ",";
            m_pDS->next();
          }
          CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning {} {} items without a file",
                      m_pDS->num_rows(), table);
          m_pDS->close();
        };
        addWithoutFile(MEDIA::TYPE::MOVIE, "idMovie", movieIDs);
        addWithoutFile(MEDIA::TYPE::EPISODE, "idEpisode", episodeIDs);
        addWithoutFile(MEDIA::TYPE::MUSIC_VIDEO, "idMVideo", musicVideoIDs);

        // The movie of a default version is dealt with above, so only its row goes here
        std::string assetsWithoutFile;
        // Episode and music video rows go with their own items above
        m_pDS->query(PrepareSQL("SELECT idMedia, idFile FROM videoversion WHERE media_type = '%s' "
                                "AND NOT EXISTS (SELECT 1 FROM files JOIN path ON "
                                "path.idPath = files.idPath WHERE files.idFile = videoversion.idFile)",
                                NameOf(MEDIA::TYPE::MOVIE).c_str()));
        while (!m_pDS->eof())
        {
          videoVersionIDs.emplace_back(m_pDS->fv(0).get_asInt());
          assetsWithoutFile += m_pDS->fv(1).get_asString() + ",";
          m_pDS->next();
        }
        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning {} versions and extras without a file",
                    m_pDS->num_rows());
        m_pDS->close();
        if (!assetsWithoutFile.empty())
          m_pDS->exec(PrepareSQL("DELETE FROM videoversion WHERE media_type = '%s' AND idFile IN (",
                                 NameOf(MEDIA::TYPE::MOVIE).c_str()) +
                      StringUtils::TrimRight(assetsWithoutFile, ",") + ")");
      }

      // A file outside the library only holds history, such as its watched state and resume
      // point. Nothing can reach that once the file has gone, so remove it when the source
      // that held the file is still available, or the user chose to remove its media.
      if (!missingFiles.empty())
      {
        std::string candidates;
        for (const auto& [idFile, sourcePath] : missingFiles)
          candidates += StringUtils::Format("{},", idFile);

        m_pDS->query(PrepareSQL(
            "SELECT idFile FROM files WHERE idFile IN (%s) "
            "AND NOT EXISTS (SELECT 1 FROM movie WHERE movie.idFile = files.idFile) "
            "AND NOT EXISTS (SELECT 1 FROM episode WHERE episode.idFile = files.idFile) "
            "AND NOT EXISTS (SELECT 1 FROM musicvideo WHERE musicvideo.idFile = files.idFile) "
            "AND NOT EXISTS (SELECT 1 FROM videoversion WHERE videoversion.idFile = files.idFile)",
            StringUtils::TrimRight(candidates, ",").c_str()));
        std::vector<int> unlinkedFiles;
        while (!m_pDS->eof())
        {
          unlinkedFiles.emplace_back(m_pDS->fv(0).get_asInt());
          m_pDS->next();
        }
        m_pDS->close();

        std::map<std::string, bool> removeFromSource;
        int removed = 0;
        for (const int idFile : unlinkedFiles)
        {
          const std::string& sourcePath = missingFiles[idFile];
          auto decided = removeFromSource.find(sourcePath);
          if (decided == removeFromSource.end())
          {
            bool remove{!sourcePath.empty() && CDirectory::Exists(sourcePath, false)};
            // Unavailable, so follow what the user chose for the library items of the source
            if (!remove && !sourcePath.empty())
            {
              const auto decision = pathsDeleteDecisions.find(GetPathId(sourcePath));
              remove = decision != pathsDeleteDecisions.end() && decision->second;
            }
            decided = removeFromSource.emplace(sourcePath, remove).first;
          }

          if (decided->second)
          {
            filesToDelete += StringUtils::Format("{},", idFile);
            ++removed;
          }
        }
        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning {} files outside the library that have gone",
                    removed);
      }

      if (progress)
      {
        progress->SetPercentage(100);
        progress->Progress();
      }

      std::vector<std::string> pathsToInvalidate;
      if (!filesToDelete.empty())
      {
        filesToDelete = "(" + StringUtils::TrimRight(filesToDelete, ",") + ")";

        // Note the paths of the deleted files to have their hashes invalidated once
        // the paths no longer on disk have been cleaned below - blanking a hash first would
        // hide a path that no longer exists from the pass that deletes it.
        m_pDS->query("SELECT DISTINCT strPath FROM path JOIN files ON files.idPath=path.idPath "
                     "WHERE files.idFile IN " +
                     filesToDelete);
        while (!m_pDS->eof())
        {
          pathsToInvalidate.emplace_back(m_pDS->fv("strPath").get_asString());
          m_pDS->next();
        }
        m_pDS->close();

        // The hash of a show folder covers every folder below it, and a show can have more
        // than one folder. Clear them all for a show that loses episodes, or the scanner skips
        // the whole show when its files come back unchanged.
        if (!episodeIDs.empty())
        {
          std::string episodes;
          for (const int idEpisode : episodeIDs)
            episodes += StringUtils::Format("{},", idEpisode);

          std::vector<std::string> showPaths;
          m_pDS->query(PrepareSQL("SELECT DISTINCT path.strPath FROM path "
                                  "JOIN tvshowlinkpath ON tvshowlinkpath.idPath = path.idPath "
                                  "JOIN episode ON episode.idShow = tvshowlinkpath.idShow "
                                  "WHERE episode.idEpisode IN (%s)",
                                  StringUtils::TrimRight(episodes, ",").c_str()));
          while (!m_pDS->eof())
          {
            showPaths.emplace_back(m_pDS->fv(0).get_asString());
            m_pDS->next();
          }
          m_pDS->close();

          size_t cleared = 0;
          for (const auto& showPath : showPaths)
          {
            // A folder that has gone keeps its hash, so the path pass below can still remove it
            if (CDirectory::Exists(showPath, false))
            {
              ClearPathHash(showPath);
              ++cleared;
            }
          }
          CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaned {} show path hashes", cleared);
        }

        // If a movie is listed for deletion because the file of its default version has gone,
        // promote a different version (first one written) and keep the movie
        for (auto it = movieIDs.begin(); it != movieIDs.end();)
        {
          const int idVersion{
              GetDbId(PrepareSQL("SELECT idVersion FROM videoversion WHERE idMedia=%i AND "
                                 "media_type='%s' AND itemType=%i AND idFile NOT IN %s "
                                 "ORDER BY idVersion LIMIT 1",
                                 *it, NameOf(MEDIA::TYPE::MOVIE).c_str(),
                                 static_cast<int>(VideoAssetType::VERSION),
                                 filesToDelete.c_str()))};
          if (idVersion < 0)
          {
            ++it;
            continue;
          }

          if (!SetDefaultVideoVersion(VideoDbContentType::MOVIES, *it, idVersion))
          {
            // Leave the movie to be removed below rather than keep one whose default
            // version is a file that has gone
            CLog::LogF(LOGERROR, "Unable to promote version id {} of movie {}", idVersion, *it);
            ++it;
            continue;
          }

          CLog::LogFC(LOGDEBUG, LOGDATABASE,
                      "Default version of movie {} has gone, promoted version id {}", *it,
                      idVersion);
          // Announced as a movie that lost a version
          videoVersionIDs.emplace_back(*it);
          it = movieIDs.erase(it);
        }

        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning files table");
        sql = "DELETE FROM files WHERE idFile IN " + filesToDelete;
        m_pDS->exec(sql);
      }

      if (!movieIDs.empty())
      {
        std::string moviesToDelete;
        for (const auto& i : movieIDs)
          moviesToDelete += StringUtils::Format("{},", i);
        moviesToDelete = "(" + StringUtils::TrimRight(moviesToDelete, ",") + ")";

        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning movie table");
        sql = "DELETE FROM movie WHERE idMovie IN " + moviesToDelete;
        m_pDS->exec(sql);

        // Any asset still attached to the movie goes with it. The delete_movie trigger only
        // takes the versions on the movie's own file, so remove the rest as assets. Their files
        // are not deleted outright: a physical container can hold other media items, whose
        // version rows the file's delete trigger would take with it.
        // need local dataset due to nested UnlinkVideoAsset query
        const std::unique_ptr<Dataset> pDS{m_pDB->CreateDataset()};
        pDS->query(PrepareSQL("SELECT idVersion, idFile FROM videoversion "
                              "WHERE media_type='%s' AND idMedia IN %s",
                              NameOf(MEDIA::TYPE::MOVIE).c_str(), moviesToDelete.c_str()));
        if (!pDS->eof())
          CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning assets of removed movies");
        while (!pDS->eof())
        {
          if (UnlinkVideoAsset(pDS->fv(0).get_asInt()))
            DeleteFile(pDS->fv(1).get_asInt());
          pDS->next();
        }
        pDS->close();
      }

      if (!episodeIDs.empty())
      {
        std::string episodesToDelete;
        for (const auto& i : episodeIDs)
          episodesToDelete += StringUtils::Format("{},", i);
        episodesToDelete = "(" + StringUtils::TrimRight(episodesToDelete, ",") + ")";

        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning episode table");
        sql = "DELETE FROM episode WHERE idEpisode IN " + episodesToDelete;
        m_pDS->exec(sql);
      }

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning paths that don't exist and have content set...");
      sql = "SELECT path.idPath, path.strPath, path.idParentPath FROM path "
            "WHERE NOT ((strContent IS NULL OR strContent = '') "
            "AND (strSettings IS NULL OR strSettings = '') "
            "AND (strHash IS NULL OR strHash = '') "
            "AND (exclude IS NULL OR exclude != 1)) "
            // Media that still points at a path has not been cleaned, so the path stays
            "AND NOT EXISTS (SELECT 1 FROM files WHERE files.idPath = path.idPath) "
            "AND NOT EXISTS (SELECT 1 FROM tvshowlinkpath JOIN episode ON "
            "episode.idShow = tvshowlinkpath.idShow WHERE tvshowlinkpath.idPath = path.idPath)";
      m_pDS2->query(sql);
      std::string strIds;
      std::map<std::string, bool> sourcesReachable;
      while (!m_pDS2->eof())
      {
        auto pathsDeleteDecision = pathsDeleteDecisions.find(m_pDS2->fv(0).get_asInt());
        // Check if we have a decision for the parent path
        auto pathsDeleteDecisionByParent = pathsDeleteDecisions.find(m_pDS2->fv(2).get_asInt());
        std::string path = m_pDS2->fv(1).get_asString();

        bool exists = false;
        if (URIUtils::IsPlugin(path))
        {
          SScanSettings settings;
          bool foundDirectly = false;
          ScraperPtr scraper = GetScraperForPath(path, settings, foundDirectly);
          if (scraper && CPluginDirectory::CheckExists(TranslateContent(scraper->Content()), path))
            exists = true;
        }
        else
        {
          exists = CDirectory::Exists(path, false);

          // Under a source that can't be reached a path is unavailable rather than gone,
          // unless removing that source's contents was asked for
          std::string sourcePath;
          if (!exists && GetSourcePath(path, sourcePath))
          {
            auto reachable = sourcesReachable.find(sourcePath);
            if (reachable == sourcesReachable.end())
              reachable =
                  sourcesReachable.emplace(sourcePath, CDirectory::Exists(sourcePath, false)).first;
            if (!reachable->second)
            {
              const auto sourceDecision = pathsDeleteDecisions.find(GetPathId(sourcePath));
              exists = sourceDecision == pathsDeleteDecisions.end() || !sourceDecision->second;
            }
          }
        }

        // A true decision means the media in the path went, not the path itself
        if (!exists &&
            (pathsDeleteDecision == pathsDeleteDecisions.end() || pathsDeleteDecision->second) &&
            (pathsDeleteDecisionByParent == pathsDeleteDecisions.end() ||
             pathsDeleteDecisionByParent->second))
          strIds += m_pDS2->fv(0).get_asString() + ",";

        m_pDS2->next();
      }
      m_pDS2->close();

      if (!strIds.empty())
      {
        sql = PrepareSQL("DELETE FROM path WHERE idPath IN (%s)",
                         StringUtils::TrimRight(strIds, ",").c_str());
        m_pDS->exec(sql);
        sql = "DELETE FROM tvshowlinkpath "
              "WHERE NOT EXISTS (SELECT 1 FROM path WHERE path.idPath = tvshowlinkpath.idPath)";
        m_pDS->exec(sql);
      }

      // A show that moved keeps its link to the old folder, and the path cleaning above keeps
      // any folder linked to a show that still has episodes. Remove links to folders that have
      // gone from a source that is still available, as long as the show keeps another link.
      {
        std::string linksSql{
            "SELECT tvshowlinkpath.idShow, path.idPath, path.strPath, "
            "(SELECT COUNT(*) FROM tvshowlinkpath AS showLinks "
            "WHERE showLinks.idShow = tvshowlinkpath.idShow) AS links "
            "FROM tvshowlinkpath JOIN path ON path.idPath = tvshowlinkpath.idPath "
            "WHERE tvshowlinkpath.idShow IN "
            "(SELECT idShow FROM tvshowlinkpath GROUP BY idShow HAVING COUNT(*) > 1)"};
        if (!paths.empty())
        {
          std::string pathIds;
          for (const int idPath : paths)
            pathIds += StringUtils::Format("{},", idPath);
          linksSql +=
              PrepareSQL(" AND path.idPath IN (%s)", StringUtils::TrimRight(pathIds, ",").c_str());
        }

        struct ShowLink
        {
          int idShow;
          int idPath;
          std::string path;
          int links;
        };
        std::vector<ShowLink> showLinks;
        m_pDS2->query(linksSql);
        while (!m_pDS2->eof())
        {
          showLinks.push_back({m_pDS2->fv(0).get_asInt(), m_pDS2->fv(1).get_asInt(),
                               m_pDS2->fv(2).get_asString(), m_pDS2->fv(3).get_asInt()});
          m_pDS2->next();
        }
        m_pDS2->close();

        std::map<std::string, bool> sourceAvailable;
        std::map<int, std::vector<int>> goneLinks; // idShow -> idPath
        std::map<int, int> linkCount; // idShow -> number of links
        for (const auto& link : showLinks)
        {
          bool isSource;
          if (URIUtils::IsPlugin(link.path) || URIUtils::IsOnDVD(link.path))
            continue;
          const int sourceIndex{CUtil::GetMatchingSource(link.path, videoSources, isSource)};
          if (sourceIndex < 0)
            continue;

          std::string root;
          if (!GetSourcePath(link.path, root))
            continue;

          auto available = sourceAvailable.find(root);
          if (available == sourceAvailable.end())
            available = sourceAvailable.emplace(root, CDirectory::Exists(root, false)).first;

          if (available->second && !CDirectory::Exists(link.path, false))
          {
            goneLinks[link.idShow].emplace_back(link.idPath);
            linkCount[link.idShow] = link.links;
          }
        }

        int removed = 0;
        for (const auto& [idShow, idPaths] : goneLinks)
        {
          if (static_cast<int>(idPaths.size()) >= linkCount[idShow])
            continue; // removing every link would delete the show below

          for (const int idPath : idPaths)
          {
            m_pDS->exec(PrepareSQL("DELETE FROM tvshowlinkpath WHERE idShow=%i AND idPath=%i",
                                   idShow, idPath));
            ++removed;
          }
        }
        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaned {} links to show folders that have gone",
                    removed);
      }

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning tvshow table");

      std::string tvshowsToDelete;
      sql = "SELECT idShow FROM tvshow "
            "WHERE NOT EXISTS (SELECT 1 FROM tvshowlinkpath WHERE tvshowlinkpath.idShow = "
            "tvshow.idShow)";
      m_pDS->query(sql);
      while (!m_pDS->eof())
      {
        tvshowIDs.emplace_back(m_pDS->fv(0).get_asInt());
        tvshowsToDelete += m_pDS->fv(0).get_asString() + ",";
        m_pDS->next();
      }
      m_pDS->close();
      if (!tvshowsToDelete.empty())
      {
        sql = "DELETE FROM tvshow WHERE idShow IN (" +
              StringUtils::TrimRight(tvshowsToDelete, ",") + ")";
        m_pDS->exec(sql);
      }

      if (!musicVideoIDs.empty())
      {
        std::string musicVideosToDelete;
        for (const auto& i : musicVideoIDs)
          musicVideosToDelete += StringUtils::Format("{},", i);
        musicVideosToDelete = "(" + StringUtils::TrimRight(musicVideosToDelete, ",") + ")";

        CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning musicvideo table");
        sql = "DELETE FROM musicvideo WHERE idMVideo IN " + musicVideosToDelete;
        m_pDS->exec(sql);
      }

      // Clean hashes of all paths that files are deleted from
      // Otherwise there is a mismatch between the path contents and the hash in the
      // database, leading to potentially missed items on re-scan (if deleted files are
      // later re-added to a source)
      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning path hashes");
      for (const auto& path : pathsToInvalidate)
        InvalidatePathHash(path);
      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaned {} path hashes", pathsToInvalidate.size());

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning path table");
      sql = StringUtils::Format(
          "DELETE FROM path "
          "WHERE (strContent IS NULL OR strContent = '') "
          "AND (strSettings IS NULL OR strSettings = '') "
          "AND (strHash IS NULL OR strHash = '') "
          "AND (exclude IS NULL OR exclude != 1) "
          "AND ((idParentPath IS NULL OR NOT EXISTS (SELECT 1 FROM "
          "(SELECT DISTINCT idPath FROM path) as "
          "parentPath WHERE parentPath.idPath = path.idParentPath)) " // MySQL only fix (#5007)
          "OR NOT EXISTS (SELECT 1 FROM (SELECT DISTINCT idParentPath FROM path) as childPath "
          "WHERE childPath.idParentPath = path.idPath)) "
          "AND NOT EXISTS (SELECT 1 FROM files WHERE files.idPath = path.idPath) "
          "AND NOT EXISTS (SELECT 1 FROM tvshowlinkpath WHERE tvshowlinkpath.idPath = path.idPath) "
          "AND NOT EXISTS (SELECT 1 FROM movie WHERE movie.c{:02} = path.idPath) "
          "AND NOT EXISTS (SELECT 1 FROM episode WHERE episode.c{:02} = path.idPath) "
          "AND NOT EXISTS (SELECT 1 FROM musicvideo WHERE musicvideo.c{:02} = path.idPath)",
          VIDEODB_ID_PARENTPATHID, VIDEODB_ID_EPISODE_PARENTPATHID,
          VIDEODB_ID_MUSICVIDEO_PARENTPATHID);
      // Removing an entry can leave its parent with nothing hanging off it
      int pathCount = GetSingleValueInt("SELECT COUNT(*) FROM path");
      int previousCount;
      do
      {
        previousCount = pathCount;
        m_pDS->exec(sql);
        pathCount = GetSingleValueInt("SELECT COUNT(*) FROM path");
      } while (pathCount > 0 && pathCount < previousCount);

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning genre table");
      sql =
          "DELETE FROM genre "
          "WHERE NOT EXISTS (SELECT 1 FROM genre_link WHERE genre_link.genre_id = genre.genre_id)";
      m_pDS->exec(sql);

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning country table");
      sql = "DELETE FROM country WHERE NOT EXISTS (SELECT 1 FROM country_link WHERE "
            "country_link.country_id = country.country_id)";
      m_pDS->exec(sql);

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning actor table of actors, directors and writers");
      sql =
          "DELETE FROM actor "
          "WHERE NOT EXISTS (SELECT 1 FROM actor_link WHERE actor_link.actor_id = actor.actor_id) "
          "AND NOT EXISTS (SELECT 1 FROM director_link WHERE director_link.actor_id = "
          "actor.actor_id) "
          "AND NOT EXISTS (SELECT 1 FROM writer_link WHERE writer_link.actor_id = actor.actor_id)";
      m_pDS->exec(sql);

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning studio table");
      sql = "DELETE FROM studio "
            "WHERE NOT EXISTS (SELECT 1 FROM studio_link WHERE studio_link.studio_id = "
            "studio.studio_id)";
      m_pDS->exec(sql);

      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning set table");
      sql = "DELETE FROM `sets` "
            "WHERE NOT EXISTS (SELECT 1 FROM movie WHERE movie.idSet = `sets`.idSet)";
      m_pDS->exec(sql);

      // Removing an extra removes its type, but one made and never used is left
      CLog::LogFC(LOGDEBUG, LOGDATABASE, "Cleaning video extra types");
      m_pDS->exec(PrepareSQL("DELETE FROM videoversiontype WHERE itemType = %i AND owner <> %i "
                             "AND id NOT IN (SELECT idType FROM videoversion)",
                             VideoAssetType::EXTRA, VideoAssetTypeOwner::SYSTEM));

      CommitTransaction();

      if (handle)
        handle->SetTitle(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(331));

      Compress(false);

      CUtil::DeleteVideoDatabaseDirectoryCache();

      auto end = std::chrono::steady_clock::now();
      auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

      CLog::Log(LOGINFO, "Cleaning videodatabase done. Operation took {} ms", duration.count());

      for (const auto& i : movieIDs)
        AnnounceRemove(MEDIA::TYPE::MOVIE, i, true);

      for (const auto& i : episodeIDs)
        AnnounceRemove(MEDIA::TYPE::EPISODE, i, true);

      for (const auto& i : tvshowIDs)
        AnnounceRemove(MEDIA::TYPE::TV_SHOW, i, true);

      for (const auto& i : musicVideoIDs)
        AnnounceRemove(MEDIA::TYPE::MUSIC_VIDEO, i, true);

      // videoVersionIDs holds the movies that lost a version or extra. Those still in the
      // library have changed.
      std::set<int> changedMovies(videoVersionIDs.begin(), videoVersionIDs.end());
      for (const auto& i : movieIDs)
        changedMovies.erase(i);

      for (const auto& i : changedMovies)
        AnnounceUpdate(MEDIA::TYPE::MOVIE, i);
    }
    else
      RollbackTransaction(); // No files to check, so nothing has been changed
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    RollbackTransaction();
  }
  if (progress)
    progress->Close();

  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::CleanFinished{}});
}

std::vector<int> CVideoDatabase::CleanMediaType(MEDIA::TYPE mediaType,
                                                const std::string &cleanableFileIDs,
                                                std::map<int, bool> &pathsDeleteDecisions, std::string &deletedFileIDs, bool silent)
{
  std::vector<int> cleanedIDs;
  if (mediaType == MEDIA::TYPE::NONE || cleanableFileIDs.empty())
    return cleanedIDs;

  const std::string& table = NameOf(mediaType);
  std::string idField;
  std::string parentPathIdField;
  bool isEpisode = false;
  if (mediaType == MEDIA::TYPE::MOVIE)
  {
    idField = "idMovie";
    parentPathIdField = StringUtils::Format("{}.c{:02}", table, VIDEODB_ID_PARENTPATHID);
  }
  else if (mediaType == MEDIA::TYPE::EPISODE)
  {
    idField = "idEpisode";
    parentPathIdField = "showPath.idParentPath";
    isEpisode = true;
  }
  else if (mediaType == MEDIA::TYPE::MUSIC_VIDEO)
  {
    idField = "idMVideo";
    parentPathIdField = StringUtils::Format("{}.c{:02}", table, VIDEODB_ID_MUSICVIDEO_PARENTPATHID);
  }
  else if (mediaType == MEDIA::TYPE::VIDEO_VERSION)
  {
    idField = "idMedia";
    parentPathIdField = "path.idPath";
  }
  else
    return cleanedIDs;

  // now grab them media items. An item whose parent path has gone is checked against the
  // source of its own folder.
  std::string sql = PrepareSQL("SELECT %s.%s, %s.idFile, path.idPath, "
                               "COALESCE(parentPath.strPath, path.strPath), path.strPath, "
                               "files.strFilename%s FROM %s "
                               "JOIN files ON files.idFile = %s.idFile "
                               "JOIN path ON path.idPath = files.idPath ",
                               table.c_str(), idField.c_str(), table.c_str(),
                               isEpisode ? ", showPath.strPath" : "", table.c_str(), table.c_str());

  if (isEpisode)
    sql += "JOIN tvshowlinkpath ON tvshowlinkpath.idShow = episode.idShow JOIN path AS showPath ON showPath.idPath=tvshowlinkpath.idPath ";

  sql += PrepareSQL("LEFT JOIN path as parentPath ON parentPath.idPath = %s "
                    "WHERE %s.idFile IN (%s)",
                    parentPathIdField.c_str(),
                    table.c_str(), cleanableFileIDs.c_str());

  // episode and musicvideo version rows are handled through their own media type sweeps
  if (mediaType == MEDIA::TYPE::VIDEO_VERSION)
    sql += PrepareSQL(" AND videoversion.media_type = '%s'", NameOf(MEDIA::TYPE::MOVIE).c_str());

  std::vector<CMediaSource> videoSources(
      CMediaSourceSettings::GetInstance().GetSources(MediaSection::VIDEO));
  CServiceBroker::GetMediaManager().GetRemovableDrives(videoSources);

  // map of parent path ID to boolean pair (if not exists and user choice)
  std::map<int, std::pair<bool, bool> > sourcePathsDeleteDecisions;
  // Each source path is checked once, as loose assets don't share their decisions
  std::map<int, bool> sourcePathsExist;
  // An episode is listed once for each folder of its show
  std::set<int> cleaned;
  const auto showFolderHoldsFile = [this]
  {
    std::string file;
    ConstructPath(file, m_pDS2->fv(4).get_asString(), m_pDS2->fv(5).get_asString());
    return URIUtils::PathHasParent(GetFileToCheck(file), m_pDS2->fv(6).get_asString());
  };
  m_pDS2->query(sql);

  // Only the folder of its show that holds the file of an episode decides about it, so that
  // another folder's source doesn't remove it. An episode in none of them goes by them all.
  std::set<int> heldByAFolder;
  if (isEpisode)
  {
    for (; !m_pDS2->eof(); m_pDS2->next())
    {
      if (showFolderHoldsFile())
        heldByAFolder.insert(m_pDS2->fv(0).get_asInt());
    }
    m_pDS2->first();
  }

  while (!m_pDS2->eof())
  {
    if (isEpisode && heldByAFolder.contains(m_pDS2->fv(0).get_asInt()) && !showFolderHoldsFile())
    {
      m_pDS2->next();
      continue;
    }

    bool del = true;
    if (m_pDS2->fv(3).get_isNull() == false)
    {
      std::string parentPath = m_pDS2->fv(3).get_asString();

      // try to find the source path the parent path belongs to
      SScanSettings scanSettings;
      std::string sourcePath;
      GetSourcePath(parentPath, sourcePath, scanSettings);

      bool bIsSourceName;
      bool sourceNotFound = (CUtil::GetMatchingSource(parentPath, videoSources, bIsSourceName) < 0);

      // A non-default version or extra added from outside the sources and the library has its
      // own folder for a source
      const bool looseAsset{mediaType == MEDIA::TYPE::VIDEO_VERSION && sourceNotFound &&
                            sourcePath.empty() &&
                            !IsDefaultVideoVersion(GetVideoVersionId(
                                m_pDS2->fv(1).get_asInt(), m_pDS2->fv(0).get_asInt(),
                                MEDIA::TYPE::MOVIE))};

      // Without a source path with content set, the parent path is checked and named instead
      if (sourcePath.empty())
        sourcePath = parentPath;

      int sourcePathID = GetPathId(sourcePath);
      // A disc's own folders (BDMV, a drive's playlists) go with it, so a loose one's is the folder
      // holding the disc
      if (looseAsset)
      {
        std::string file;
        ConstructPath(file, m_pDS2->fv(4).get_asString(), m_pDS2->fv(5).get_asString());
        if (URIUtils::IsBDFile(file) || URIUtils::IsBlurayPath(file))
          sourcePath = URIUtils::GetDiscBasePath(file);
      }
      auto sourcePathsDeleteDecision = sourcePathsDeleteDecisions.find(sourcePathID);
      // A loose asset's decision is its own, not one for a default version in the same folder
      if (looseAsset || sourcePathsDeleteDecision == sourcePathsDeleteDecisions.end())
      {
        bool sourcePathNotExists{sourceNotFound && !looseAsset};
        if (!sourcePathNotExists)
        {
          auto exists{sourcePathsExist.find(sourcePathID)};
          if (exists == sourcePathsExist.end())
            exists =
                sourcePathsExist.emplace(sourcePathID, CDirectory::Exists(sourcePath, false)).first;
          sourcePathNotExists = !exists->second;
        }
        // if the parent path exists, the file will be deleted without asking
        // if the parent path doesn't exist or does not belong to a valid media source,
        // ask the user whether to remove all items it contained
        if (sourcePathNotExists)
        {
          // An earlier media type may already have asked about this source
          if (const auto asked = pathsDeleteDecisions.find(sourcePathID);
              asked != pathsDeleteDecisions.end())
            del = asked->second;
          // in silent mode assume that the files are just temporarily missing
          else if (silent)
            del = false;
          else
          {
            CGUIDialogYesNo* pDialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO);
            if (pDialog)
            {
              CURL sourceUrl(sourcePath);
              pDialog->SetHeading(CVariant{15012});
              pDialog->SetText(CVariant{StringUtils::Format(
                  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(15013),
                  sourceUrl.GetWithoutUserDetails())});
              pDialog->SetChoice(0, CVariant{15015});
              pDialog->SetChoice(1, CVariant{15014});
              pDialog->Open();

              del = !pDialog->IsConfirmed();
            }
          }
        }

        if (!looseAsset)
          sourcePathsDeleteDecisions.insert(
              std::make_pair(sourcePathID, std::make_pair(sourcePathNotExists, del)));

        // Only a source that has gone carries a decision about its contents
        if (sourcePathNotExists)
          pathsDeleteDecisions.insert(std::make_pair(sourcePathID, del));
      }
      // the only reason not to delete the file is if the parent path doesn't
      // exist and the user decided to delete all the items it contained
      else if (sourcePathsDeleteDecision->second.first &&
               !sourcePathsDeleteDecision->second.second)
        del = false;

      if (scanSettings.parent_name)
        pathsDeleteDecisions.insert(std::make_pair(m_pDS2->fv(2).get_asInt(), del));
    }

    if (del && (!isEpisode || cleaned.insert(m_pDS2->fv(0).get_asInt()).second))
    {
      deletedFileIDs += m_pDS2->fv(1).get_asString() + ",";
      cleanedIDs.emplace_back(m_pDS2->fv(0).get_asInt());
    }

    m_pDS2->next();
  }
  m_pDS2->close();

  return cleanedIDs;
}

void CVideoDatabase::DumpToDummyFiles(const std::string &path)
{
  // get all tvshows
  CFileItemList items;
  GetTvShowsByWhere(VIDEO::DB_PATH::TVSHOW_TITLES, CDatabase::Filter(), items);
  std::string showPath = URIUtils::AddFileToFolder(path, "shows");
  CDirectory::Create(showPath);
  for (int i = 0; i < items.Size(); i++)
  {
    // create a folder in this directory
    std::string showName = CUtil::MakeLegalFileName(items[i]->GetVideoInfoTag()->m_strShowTitle);
    std::string TVFolder = URIUtils::AddFileToFolder(showPath, showName);
    if (CDirectory::Create(TVFolder))
    { // right - grab the episodes and dump them as well
      CFileItemList episodes;
      Filter filter(PrepareSQL("idShow=%i", items[i]->GetVideoInfoTag()->m_iDbId));
      GetEpisodesByWhere(VIDEO::DB_PATH::TVSHOW_TITLES, filter, episodes);
      for (int j = 0; j < episodes.Size(); ++j)
      {
        const CVideoInfoTag* tag = episodes[j]->GetVideoInfoTag();
        std::string episode =
            StringUtils::Format("{}.s{:02}e{:02}.avi", showName, tag->m_iSeason, tag->m_iEpisode);
        // and make a file
        std::string episodePath = URIUtils::AddFileToFolder(TVFolder, episode);
        CFile file;
        if (file.OpenForWrite(episodePath))
          file.Close();
      }
    }
  }
  // get all movies
  items.Clear();
  GetMoviesByWhere(VIDEO::DB_PATH::MOVIE_TITLES, CDatabase::Filter(), items);
  std::string moviePath = URIUtils::AddFileToFolder(path, "movies");
  CDirectory::Create(moviePath);
  for (int i = 0; i < items.Size(); i++)
  {
    CVideoInfoTag *tag = items[i]->GetVideoInfoTag();
    std::string movie = StringUtils::Format("{}.avi", tag->m_strTitle);
    CFile file;
    if (file.OpenForWrite(URIUtils::AddFileToFolder(moviePath, movie)))
      file.Close();
  }
}

void CVideoDatabase::ExportToXML(const std::string &path, bool singleFile /* = true */, bool images /* = false */, bool actorThumbs /* false */, bool overwrite /*=false*/)
{
  int iFailCount = 0;
  CGUIDialogProgress* progress = nullptr;
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;
    if (nullptr == m_pDS2)
      return;

    // create a 3rd dataset as well as GetEpisodeDetails() etc. uses m_pDS2, and we need to do 3 nested queries on tv shows
    std::unique_ptr<Dataset> pDS;
    pDS.reset(m_pDB->CreateDataset());
    if (nullptr == pDS)
      return;

    std::unique_ptr<Dataset> pDS2;
    pDS2.reset(m_pDB->CreateDataset());
    if (nullptr == pDS2)
      return;

    // clear directory cache (to prevent case sensitive file name matching 'errors' on case insensitive file systems)
    g_directoryCache.Clear();

    // if we're exporting to a single folder, we export thumbs as well
    std::string exportRoot = URIUtils::AddFileToFolder(path, "kodi_videodb_" + CDateTime::GetCurrentDateTime().GetAsDBDate());
    std::string xmlFile = URIUtils::AddFileToFolder(exportRoot, "videodb.xml");
    std::string actorsDir = URIUtils::AddFileToFolder(exportRoot, "actors");
    std::string moviesDir = URIUtils::AddFileToFolder(exportRoot, "movies");
    std::string movieSetsDir = URIUtils::AddFileToFolder(exportRoot, "moviesets");
    std::string musicvideosDir = URIUtils::AddFileToFolder(exportRoot, "musicvideos");
    std::string tvshowsDir = URIUtils::AddFileToFolder(exportRoot, "tvshows");
    if (singleFile)
    {
      images = true;
      overwrite = false;
      actorThumbs = true;
      CDirectory::Remove(exportRoot);
      CDirectory::Create(exportRoot);
      CDirectory::Create(actorsDir);
      CDirectory::Create(moviesDir);
      CDirectory::Create(movieSetsDir);
      CDirectory::Create(musicvideosDir);
      CDirectory::Create(tvshowsDir);
    }

    // Need this due to query clashes in GetFile/GetPath
    std::unique_ptr<Dataset> pDS3;
    pDS3.reset(m_pDB->CreateDataset());
    if (nullptr == pDS3)
      return;

    if (CGUIComponent* gui = CServiceBroker::GetGUI())
      progress = gui->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);

    // Sort by idFile
    // Always get the default version first (needed for XML import)
    // But group by strPath (needed for export to nfo files - one per directory/file)
    std::string sql = "SELECT * "
                      "FROM movie_view mv "
                      "LEFT JOIN ( "
                      "SELECT idFile, strPath AS defaultPath "
                      "FROM movie_view "
                      "WHERE isDefaultVersion = TRUE "
                      "GROUP BY idFile "
                      ") dv ON mv.idFile = dv.idFile "
                      "ORDER BY "
                      "mv.idFile, "
                      "CASE "
                      "WHEN mv.isDefaultVersion = TRUE THEN 0 "
                      "WHEN mv.strPath = dv.defaultPath THEN 1 "
                      "ELSE 2 "
                      "END, "
                      "mv.strPath";
    pDS3->query(sql);

    if (progress)
    {
      progress->SetHeading(CVariant{647});
      progress->SetLine(0, CVariant{650});
      progress->SetLine(1, CVariant{""});
      progress->SetLine(2, CVariant{""});
      progress->SetPercentage(0);
      progress->Open();
      progress->ShowProgressBar(true);
    }

    int total = pDS3->num_rows();
    int current = 0;

    // create our xml document
    CXBMCTinyXML xmlDoc;
    TiXmlDeclaration decl("1.0", "UTF-8", "yes");
    xmlDoc.InsertEndChild(decl);
    TiXmlNode* pMain = nullptr;
    if (!singleFile)
      pMain = &xmlDoc;
    else
    {
      TiXmlElement xmlMainElement("videodb");
      pMain = xmlDoc.InsertEndChild(xmlMainElement);
      XMLUtils::SetInt(pMain,"version", GetExportVersion());
    }

    // Save information for each version
    // Also count number of versions per physical file: versions of one container share
    // one files row, so the constructed path is already physical
    std::vector<FileInformation> versions;
    std::map<std::string, unsigned int, std::less<>> fileHashMap;
    if (!singleFile)
    {
      while (!pDS3->eof())
      {
        const int fileId{pDS3->fv("idFile").get_asInt()};
        const int vvId{pDS3->fv("videoVersionId").get_asInt()};
        const std::string fileName{pDS3->fv("strFileName").get_asString()};
        const std::string filePath{pDS3->fv("strPath").get_asString()};
        std::string fullPath;
        ConstructPath(fullPath, filePath, fileName);
        // non-const for move
        std::string hash{fmt::format("{}{}", fileId, fullPath)};

        fileHashMap[hash]++;
        versions.emplace_back(std::move(fullPath), fileId, vvId, std::move(hash));

        pDS3->next();
      }
    }

    // The rows of a file go into its one nfo together, but need not come one after the other (eg. a
    // raw disc's default and its playlists, with a file extra sorting between them), so are gathered
    std::vector<int> order;
    order.reserve(total);
    if (singleFile)
    {
      for (int row = 0; row < total; ++row)
        order.emplace_back(row);
    }
    else
    {
      std::map<std::string, std::vector<int>, std::less<>> rowsOfFile;
      std::vector<std::string> files;
      for (int row = 0; row < total; ++row)
      {
        std::vector<int>& rows{rowsOfFile[versions[row].hash]};
        if (rows.empty())
          files.emplace_back(versions[row].hash);
        rows.emplace_back(row);
      }
      for (const std::string& file : files)
        std::ranges::copy(rowsOfFile[file], std::back_inserter(order));
    }

    CLog::LogF(LOGDEBUG, "Starting...");
    while (current < total)
    {
      // reset old skip state
      bool bSkip = false;

      std::string nfoFile;
      std::string singlePath;

      // To be XML compliant multiple <movie> tags need to be enclosed in a <movies> tag
      bool multiMovie{false};
      if (!singleFile && fileHashMap[versions[order[current]].hash] > 1)
      {
        TiXmlElement xmlMainElement("movies");
        pMain = xmlDoc.InsertEndChild(xmlMainElement);
        multiMovie = true;
        CLog::Log(LOGDEBUG, "Exporting multiple movies for file {}", versions[order[current]].path);
      }

      do
      {
        pDS3->seek(order[current]);
        CVideoInfoTag movie = GetDetailsForMovie(*pDS3, VideoDbDetailsAll);
        // GetStreamDetails() replaces the runtime with the stream duration, so take the stored one
        movie.SetDuration(GetDetailsForMovie(*pDS3).GetStaticDuration());
        // strip paths to make them relative
        if (StringUtils::StartsWith(movie.m_strTrailer, movie.m_strPath))
          movie.m_strTrailer = movie.m_strTrailer.substr(movie.m_strPath.size());
        // Separate files hold the art of a version or an extra beside it, where a scan finds it as
        // that asset's own, so only its own is written there. The movie's is written with the movie,
        // which in a single file is also where the files for its art are, so they are written once.
        const bool isDefault{movie.IsDefaultVideoVersion()};
        ART::Artwork artwork;
        if (GetArtForAsset(pDS3->fv("videoVersionId").get_asInt(),
                           singleFile || isDefault ? ArtFallbackOptions::PARENT
                                                   : ArtFallbackOptions::NONE,
                           artwork) &&
            !artwork.empty() && singleFile)
        {
          TiXmlElement additionalNode("art");
          for (const auto& [type, url] : artwork)
            XMLUtils::SetString(&additionalNode, type.c_str(), url);
          movie.Save(pMain, VIDEO::NFO_ROOT::MOVIE, true, &additionalNode);
        }
        else if (!singleFile && URIUtils::IsStack(movie.m_strFileNameAndPath))
        {
          // Separate nfos have no paths and <playlist> holds one, so record each part's playlist
          TiXmlElement stackNode("stack");
          const std::vector<XFILE::StackPartPlaylist> parts{
              XFILE::CStackDirectory::GetRelativePartPlaylists(movie.m_strFileNameAndPath)};
          for (const auto& [file, playlist] : parts)
          {
            TiXmlElement part("part");
            XMLUtils::SetString(&part, "file", file);
            XMLUtils::SetInt(&part, "playlist", playlist);
            stackNode.InsertEndChild(part);
          }
          movie.Save(pMain, VIDEO::NFO_ROOT::MOVIE, singleFile,
                     parts.empty() ? nullptr : &stackNode);
        }
        else
          movie.Save(pMain, VIDEO::NFO_ROOT::MOVIE, singleFile);

        // A resolved bluray:// playlist cannot be demuxed for its duration
        if (std::vector<std::chrono::milliseconds> times;
            singleFile && URIUtils::IsStack(movie.m_strFileNameAndPath) &&
            GetStackTimes(movie.m_strFileNameAndPath, times))
        {
          std::vector<std::string> ends;
          for (const auto time : times)
            ends.emplace_back(std::to_string(time.count()));
          XMLUtils::SetString(pMain->LastChild("movie"), "stacktimes",
                              StringUtils::Join(ends, ","));
        }

        if (progress)
        {
          progress->SetLine(1, CVariant{movie.m_strTitle});
          progress->SetPercentage(current * 100 / total);
          progress->Progress();
          if (progress->IsCanceled())
          {
            progress->Close();
            pDS3->close();
            return;
          }
        }

        CFileItem item(movie.m_strFileNameAndPath, false);
        if (singlePath.empty())
          singlePath = movie.m_strPath;
        if (!singleFile && CUtil::SupportsWriteFileOperations(movie.m_strFileNameAndPath))
        {
          if (!item.Exists(false))
          {
            CLog::Log(LOGINFO, "Not exporting item {} as it does not exist",
                      movie.m_strFileNameAndPath);
            bSkip = true;
          }
          else if (nfoFile.empty())
          {
            std::string file{item.GetDynPath()};
            if (URIUtils::IsBlurayPath(file))
              file = URIUtils::GetDiscFile(item.GetDynPath());

            CFileItem fileItem(file, false);
            nfoFile = URIUtils::ReplaceExtension(ART::GetTBNFile(fileItem), ".nfo");

            if (URIUtils::IsOpticalMediaFile(file))
            {
              nfoFile = URIUtils::AddFileToFolder(URIUtils::GetParentPath(nfoFile),
                                                  URIUtils::GetFileName(nfoFile));
              singlePath = URIUtils::GetDiscBasePath(nfoFile);
            }
            else
              singlePath = URIUtils::GetDirectory(nfoFile);
          }
        }

        if (images && !bSkip && (isDefault || !singleFile))
        {
          ART::AdditionalIdentifiers identifiers{ART::AdditionalIdentifiers::NONE};
          if (singleFile)
          {
            std::string strFileName(movie.m_strTitle);
            if (movie.HasYear())
              strFileName += StringUtils::Format("_{}", movie.GetYear());
            item.SetPath(GetSafeFile(moviesDir, strFileName) + ".avi");
          }
          else if (multiMovie && URIUtils::IsBlurayPath(item.GetDynPath()) &&
                   (!isDefault || movie.HasVideoVersions()))
          {
            // If multi-movie file then art files are specific to version (ie. playlist for blurays).
            // A movie whose disc holds extras but no other version has the plain art, as a scan
            // reads it.
            item.SetProperty(ITEM::PROPERTY::BLURAY_PLAYLIST,
                             URIUtils::GetBlurayPlaylistFromPath(item.GetPath()));
            // Identifiers are only applied to items with a tag
            *item.GetVideoInfoTag() = movie;
            identifiers = ART::AdditionalIdentifiers::PLAYLIST;
          }
          for (const auto& [type, url] : artwork)
          {
            std::string savedThumb = ART::GetLocalArt(item, type, false, identifiers);
            if (CServiceBroker::GetTextureCache()->Export(
                    url, savedThumb, overwrite,
                    UncachedArt(IsCachedByScan(MEDIA::TYPE::MOVIE, type))))
              CLog::Log(LOGDEBUG, "Exported artwork '{}' to '{}' - overwrite {}", type, savedThumb,
                        overwrite);
          }
          // The cast is the movie's, so is written once, with the movie
          if (actorThumbs && isDefault)
            ExportActorThumbs(actorsDir, singlePath, movie, !singleFile, overwrite);
        }

        current++;
      } while (!singleFile && current < total &&
               versions[order[current - 1]].hash == versions[order[current]].hash);

      if (!singleFile)
      {
        if (CUtil::SupportsWriteFileOperations(nfoFile) &&
            (overwrite || !CFile::Exists(nfoFile, false)))
        {
          if (xmlDoc.SaveFile(nfoFile))
          {
            CLog::Log(LOGDEBUG, "Movie nfo exported ('{}')", nfoFile);
          }
          else
          {
            CLog::Log(LOGERROR, "Movie nfo export failed! ('{}')", nfoFile);
            CGUIDialogKaiToast::QueueNotification(
                CGUIDialogKaiToast::Error,
                CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20302),
                CURL::GetRedacted(nfoFile));
            iFailCount++;
          }
        }
        xmlDoc.Clear();
        TiXmlDeclaration decl1("1.0", "UTF-8", "yes");
        xmlDoc.InsertEndChild(decl1);
        pMain = &xmlDoc;
      }
    }
    pDS3->close();

    if (!singleFile)
      movieSetsDir = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_VIDEOLIBRARY_MOVIESETSFOLDER);
    if (!movieSetsDir.empty())
    {
      // find all movie sets
      sql = "select * from `sets`";
      m_pDS->query(sql);
      total = m_pDS->num_rows();

      current = 0;
      while (!m_pDS->eof())
      {
        std::string title = m_pDS->fv("strOriginalSet").get_asString();

        if (progress)
        {
          progress->SetLine(1, CVariant{title});
          progress->SetPercentage(current * 100 / total);
          progress->Progress();
          if (progress->IsCanceled())
          {
            progress->Close();
            m_pDS->close();
            return;
          }
        }

        const std::string itemPath = URIUtils::AddFileToFolderMatchingEncoding(
            movieSetsDir, CUtil::MakeLegalFileName(title, LegalPath::WIN32_COMPAT));
        if (CDirectory::Exists(itemPath) || CDirectory::Create(itemPath))
        {
          // get set information and generate .nfo
          CSetInfoTag set{GetDetailsForSet(*m_pDS)};
          KODI::ART::Artwork artwork;
          if (GetArtForItem(set.GetID(), MEDIA::TYPE::VIDEO_COLLECTION, artwork) &&
              !artwork.empty())
          {
            // Remove local urls as files saved in the set folder
            std::erase_if(artwork, [](const auto& art) { return !URIUtils::IsRemote(art.second); });
            set.SetArt(artwork);
          }
          set.Save(pMain, "set");

          // write set.nfo
          if (!singleFile && CUtil::SupportsWriteFileOperations(itemPath))
          {
            const std::string nfoFile{URIUtils::AddFileToFolder(itemPath, "set.nfo")};
            if (overwrite || !CFile::Exists(nfoFile, false))
            {
              if (xmlDoc.SaveFile(nfoFile))
              {
                CLog::Log(LOGDEBUG, "Set nfo exported ('{}')", nfoFile);
              }
              else
              {
                CLog::Log(LOGERROR, "Set nfo export failed! ('{}')", nfoFile);
                CGUIDialogKaiToast::QueueNotification(
                    CGUIDialogKaiToast::Error,
                    CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20302),
                    CURL::GetRedacted(nfoFile));
                iFailCount++;
              }
            }
          }
          if (!singleFile)
          {
            xmlDoc.Clear();
            TiXmlDeclaration decl1("1.0", "UTF-8", "yes");
            xmlDoc.InsertEndChild(decl1);
          }

          // Write images to MSIF
          if (images)
          {
            KODI::ART::Artwork aw;
            GetArtForItem(m_pDS->fv("idSet").get_asInt(), MEDIA::TYPE::VIDEO_COLLECTION, aw);
            for (const auto& [arttype, arturl] : aw)
            {
              const std::string savedThumb = URIUtils::AddFileToFolder(itemPath, arttype);
              if (CServiceBroker::GetTextureCache()->Export(
                      arturl, savedThumb, overwrite,
                      UncachedArt(IsCachedByScan(MEDIA::TYPE::VIDEO_COLLECTION, arttype))))
                CLog::Log(LOGDEBUG, "Exported artwork '{}' to '{}' - overwrite {}", arturl,
                          savedThumb, overwrite);
            }
          }
        }
        else
          CLog::Log(LOGDEBUG, "Not exporting movie set '{}' as could not create folder '{}'", title,
                    itemPath);
        m_pDS->next();
        current++;
      }
      m_pDS->close();
    }

    // find all musicvideos
    sql = "select * from musicvideo_view";

    m_pDS->query(sql);

    total = m_pDS->num_rows();
    current = 0;

    while (!m_pDS->eof())
    {
      CVideoInfoTag movie = GetDetailsForMusicVideo(*m_pDS, VideoDbDetailsAll);
      movie.SetDuration(GetDetailsForMusicVideo(*m_pDS).GetStaticDuration());
      KODI::ART::Artwork artwork;
      if (GetArtForItem(movie.m_iDbId, movie.m_type, artwork) && !artwork.empty() && singleFile)
      {
        TiXmlElement additionalNode("art");
        for (const auto& [type, url] : artwork)
          XMLUtils::SetString(&additionalNode, type.c_str(), url);
        movie.Save(pMain, VIDEO::NFO_ROOT::MUSIC_VIDEO, true, &additionalNode);
      }
      else
        movie.Save(pMain, VIDEO::NFO_ROOT::MUSIC_VIDEO, singleFile);

      // reset old skip state
      bool bSkip = false;

      if (progress)
      {
        progress->SetLine(1, CVariant{movie.m_strTitle});
        progress->SetPercentage(current * 100 / total);
        progress->Progress();
        if (progress->IsCanceled())
        {
          progress->Close();
          m_pDS->close();
          return;
        }
      }

      CFileItem item(movie.m_strFileNameAndPath,false);
      if (!singleFile && CUtil::SupportsWriteFileOperations(movie.m_strFileNameAndPath))
      {
        if (!item.Exists(false))
        {
          CLog::Log(LOGINFO, "Not exporting item {} as it does not exist",
                    movie.m_strFileNameAndPath);
          bSkip = true;
        }
        else
        {
          std::string nfoFile(URIUtils::ReplaceExtension(ART::GetTBNFile(item), ".nfo"));
          if (overwrite || !CFile::Exists(nfoFile, false))
          {
            if (xmlDoc.SaveFile(nfoFile))
            {
              CLog::Log(LOGDEBUG, "Musicvideo nfo exported ('{}')", nfoFile);
            }
            else
            {
              CLog::Log(LOGERROR, "Musicvideo nfo export failed! ('{}')", nfoFile);
              CGUIDialogKaiToast::QueueNotification(
                  CGUIDialogKaiToast::Error,
                  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20302),
                  CURL::GetRedacted(nfoFile));
              iFailCount++;
            }
          }
        }
      }
      if (!singleFile)
      {
        xmlDoc.Clear();
        TiXmlDeclaration decl2("1.0", "UTF-8", "yes");
        xmlDoc.InsertEndChild(decl2);
      }
      if (images && !bSkip)
      {
        if (singleFile)
        {
          std::string strFileName(StringUtils::Join(movie.m_artist, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator) + "." + movie.m_strTitle);
          if (movie.HasYear())
            strFileName += StringUtils::Format("_{}", movie.GetYear());
          item.SetPath(GetSafeFile(musicvideosDir, strFileName) + ".avi");
        }
        for (const auto& [type, url] : artwork)
        {
          const std::string savedThumb = ART::GetLocalArt(item, type, false);
          if (CServiceBroker::GetTextureCache()->Export(
                  url, savedThumb, overwrite,
                  UncachedArt(IsCachedByScan(MEDIA::TYPE::MUSIC_VIDEO, type))))
            CLog::Log(LOGDEBUG, "Exported artwork '{}' to '{}' - overwrite {}", url, savedThumb,
                      overwrite);
        }
      }
      m_pDS->next();
      current++;
    }
    m_pDS->close();

    // repeat for all tvshows
    sql = "SELECT * FROM tvshow_view";
    pDS2->query(sql);

    total = pDS2->num_rows();
    current = 0;

    while (!pDS2->eof())
    {
      CVideoInfoTag tvshow = GetDetailsForTvShow(*pDS2, VideoDbDetailsAll);
      GetTvShowSeasons(tvshow.m_iDbId, tvshow.m_seasons);

      KODI::ART::SeasonsArtwork seasonArt;
      GetTvShowSeasonArt(tvshow.m_iDbId, seasonArt);

      KODI::ART::Artwork artwork;
      if (GetArtForItem(tvshow.m_iDbId, tvshow.m_type, artwork) && !artwork.empty() && singleFile)
      {
        TiXmlElement additionalNode("art");
        for (const auto& [type, url] : artwork)
          XMLUtils::SetString(&additionalNode, type.c_str(), url);
        for (const auto& [seasonNumber, art] : seasonArt)
        {
          TiXmlElement seasonNode("season");
          seasonNode.SetAttribute("num", seasonNumber);
          for (const auto& [type, url] : art)
            XMLUtils::SetString(&seasonNode, type.c_str(), url);
          additionalNode.InsertEndChild(seasonNode);
        }
        tvshow.Save(pMain, "tvshow", true, &additionalNode);
      }
      else
        tvshow.Save(pMain, "tvshow", singleFile);

      // reset old skip state
      bool bSkip = false;

      if (progress)
      {
        progress->SetLine(1, CVariant{tvshow.m_strTitle});
        progress->SetPercentage(current * 100 / total);
        progress->Progress();
        if (progress->IsCanceled())
        {
          progress->Close();
          pDS2->close();
          return;
        }
      }

      CFileItem item(tvshow.m_strPath, true);
      std::string singlePath{tvshow.m_strPath};
      if (!singleFile && CUtil::SupportsWriteFileOperations(tvshow.m_strPath))
      {
        if (!item.Exists(false))
        {
          CLog::Log(LOGINFO, "Not exporting item {} as it does not exist", tvshow.m_strPath);
          bSkip = true;
        }
        else
        {
          std::string nfoFile = URIUtils::AddFileToFolder(tvshow.m_strPath, "tvshow.nfo");

          if (overwrite || !CFile::Exists(nfoFile, false))
          {
            if (xmlDoc.SaveFile(nfoFile))
            {
              CLog::Log(LOGDEBUG, "TVShow nfo exported ('{}')", nfoFile);
            }
            else
            {
              CLog::Log(LOGERROR, "TVShow nfo export failed! ('{}')", nfoFile);
              CGUIDialogKaiToast::QueueNotification(
                  CGUIDialogKaiToast::Error,
                  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20302),
                  CURL::GetRedacted(nfoFile));
              iFailCount++;
            }
          }
          singlePath = URIUtils::GetDirectory(nfoFile);
        }
      }
      if (!singleFile)
      {
        xmlDoc.Clear();
        TiXmlDeclaration decl2("1.0", "UTF-8", "yes");
        xmlDoc.InsertEndChild(decl2);
      }
      std::string tvshowDir;
      if (images && !bSkip)
      {
        if (singleFile)
          item.SetPath(GetSafeFile(tvshowsDir, tvshow.m_strTitle));

        for (const auto& [type, url] : artwork)
        {
          const std::string savedThumb = ART::GetLocalArt(item, type, true);
          CServiceBroker::GetTextureCache()->Export(
              url, savedThumb, overwrite, UncachedArt(IsCachedByScan(MEDIA::TYPE::TV_SHOW, type)));
        }

        tvshowDir = tvshow.m_strPath;
        if (actorThumbs)
          ExportActorThumbs(actorsDir, singlePath, tvshow, !singleFile, overwrite);

        // export season thumbs, all of which a scan caches
        for (const auto& [seasonNumber, art] : seasonArt)
        {
          std::string seasonThumb;
          if (seasonNumber == -1)
            seasonThumb = "season-all";
          else if (seasonNumber == 0)
            seasonThumb = "season-specials";
          else
            seasonThumb = StringUtils::Format("season{:02}", seasonNumber);
          for (const auto& [type, url] : art)
          {
            const std::string savedThumb(ART::GetLocalArt(item, seasonThumb + "-" + type, true));
            if (!art.empty() && CServiceBroker::GetTextureCache()->Export(
                                    url, savedThumb, overwrite, UncachedArt(true)))
              CLog::Log(LOGDEBUG, "Exported artwork '{}' to '{}' - overwrite {}", url, savedThumb,
                        overwrite);
          }
        }
      }

      // Now save the episodes from this show
      std::string showDir(item.GetPath());

      // Generate map of episodes in each file (finding base file for bluray://)
      EpisodeFileMap fileMap;
      if (!GetEpisodeMap(tvshow.m_iDbId, fileMap, *pDS))
      {
        CLog::Log(LOGERROR, "Failed to generate episode map for TV show ID {}", tvshow.m_iDbId);
        continue; // Skip processing for this TV show
      }

      // Episodes in the same archive share its name, so are told apart as in a multi-episode file
      std::map<std::string, int, std::less<>> archiveEpisodes;
      for (const auto& entry : fileMap)
      {
        if (URIUtils::IsInArchive(entry.first))
          ++archiveEpisodes[CURL(entry.first).GetHostName()];
      }

      for (const auto& [file, episodeInformation] : fileMap)
      {
        pDS->goto_rec(episodeInformation.index);
        CFileItem fileItem(file, false);

        if (!singleFile && (!CUtil::SupportsWriteFileOperations(file) || !fileItem.Exists(false)))
          break;

        CVideoInfoTag episode{GetDetailsForEpisode(*pDS, VideoDbDetailsAll)};
        episode.SetDuration(GetDetailsForEpisode(*pDS).GetStaticDuration());
        // The details include the show's cast, which is exported with the show
        episode.m_cast.clear();
        GetCast(episode.m_iDbId, MEDIA::TYPE::EPISODE, episode.m_cast);
        ART::Artwork episodeArtwork;
        GetArtForItem(episode.m_iDbId, MEDIA::TYPE::EPISODE, episodeArtwork);

        if (!singleFile)
        {
          // Separate files
          // Save details in XML
          episode.Save(pMain, VIDEO::NFO_ROOT::EPISODE, singleFile);

          std::string nfoFile;
          if (const bool multipleEpisodes{
                  fileMap.count(file) > 1 ||
                  (URIUtils::IsInArchive(file) && archiveEpisodes[CURL(file).GetHostName()] > 1)};
              multipleEpisodes)
          {
            // If multiple episode file then nfo and art will have SxxEyy appended
            nfoFile = URIUtils::ReplaceExtension(
                ART::GetTBNFile(fileItem, episode.m_iSeason, episode.m_iEpisode), ".nfo");
            fileItem.SetDynPath(nfoFile);

            // Art name is derived in GetLocalArt() which in turn calls GetTBNFile()
            // Need to set season/episode in VideoInfoTag
            fileItem.SetProperty(MULTIPLE_EPISODES, true);
            CVideoInfoTag* tag{fileItem.GetVideoInfoTag()};
            tag->m_iSeason = episode.m_iSeason;
            tag->m_iEpisode = episode.m_iEpisode;
          }
          else
            nfoFile = URIUtils::ReplaceExtension(ART::GetTBNFile(fileItem), ".nfo");

          if (overwrite || !CFile::Exists(nfoFile, false))
          {
            // Save NFO file
            if (xmlDoc.SaveFile(nfoFile))
            {
              CLog::Log(LOGDEBUG, "Episode nfo exported ('{}')", nfoFile);
            }
            else
            {
              CLog::Log(LOGERROR, "Episode nfo export failed! ('{}')", nfoFile);
              CGUIDialogKaiToast::QueueNotification(
                  CGUIDialogKaiToast::Error,
                  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20302),
                  CURL::GetRedacted(nfoFile));
              iFailCount++;
            }
          }
          singlePath = URIUtils::GetDirectory(nfoFile);

          // Reset XML for next episode
          xmlDoc.Clear();
          TiXmlDeclaration decl2("1.0", "UTF-8", "yes");
          xmlDoc.InsertEndChild(decl2);
        }
        else
        {
          // Single XML
          // Include art (if present) in XML and save
          if (!episodeArtwork.empty())
          {
            TiXmlElement additionalNode("art");
            for (const auto& [artType, artPath] : episodeArtwork)
              XMLUtils::SetString(&additionalNode, artType.c_str(), artPath);
            episode.Save(pMain->LastChild(), VIDEO::NFO_ROOT::EPISODE, true, &additionalNode);
          }
          else
            episode.Save(pMain->LastChild(), VIDEO::NFO_ROOT::EPISODE, singleFile);

          // Arbitrary name for art
          const std::string epName{
              StringUtils::Format("s{:02}e{:02}.avi", episode.m_iSeason, episode.m_iEpisode)};
          fileItem.SetPath(URIUtils::AddFileToFolder(showDir, epName));
        }

        // Write art/actor images
        if (images)
        {
          ExportArt(fileItem, episodeArtwork, MEDIA::TYPE::EPISODE, overwrite);
          if (actorThumbs)
            ExportActorThumbs(actorsDir, singlePath, episode, !singleFile, overwrite, tvshowDir);
        }
      }

      pDS->close();
      pDS2->next();
      current++;
    }
    pDS2->close();

    if (!singleFile && progress)
    {
      progress->SetPercentage(100);
      progress->Progress();
    }

    if (singleFile)
    {
      // now dump path info
      std::set<std::string, std::less<>> paths;
      GetPaths(paths);
      TiXmlElement xmlPathElement("paths");
      TiXmlNode *pPaths = pMain->InsertEndChild(xmlPathElement);
      for (const auto &i : paths)
      {
        bool foundDirectly = false;
        SScanSettings settings;
        ScraperPtr info = GetScraperForPath(i, settings, foundDirectly);
        if (info && foundDirectly)
        {
          TiXmlElement xmlPathElement2("path");
          TiXmlNode *pPath = pPaths->InsertEndChild(xmlPathElement2);
          XMLUtils::SetString(pPath,"url", i);
          XMLUtils::SetInt(pPath,"scanrecursive", settings.recurse);
          XMLUtils::SetBoolean(pPath,"usefoldernames", settings.parent_name);
          XMLUtils::SetString(pPath,"content", TranslateContent(info->Content()));
          XMLUtils::SetString(pPath,"scraperpath", info->ID());
        }
      }
      xmlDoc.SaveFile(xmlFile);
    }
    ANNOUNCEMENT::EVENT::LIBRARY::Export exported;

    CLog::LogF(LOGDEBUG, "... Finished");

    if (singleFile)
    {
      exported.root = exportRoot;
      exported.file = xmlFile;
      if (iFailCount > 0)
        exported.failCount = iFailCount;
    }
    CServiceBroker::GetAnnouncementManager()->Announce(
        ANNOUNCEMENT::VideoLibraryEvent{std::move(exported)});
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    iFailCount++;
  }

  if (progress)
    progress->Close();

  if (iFailCount > 0)
    HELPERS::ShowOKDialogText(
        CVariant{647},
        CVariant{StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(15011), iFailCount)});
}

void CVideoDatabase::ExportArt(const CFileItem& item,
                               const ART::Artwork& artwork,
                               MEDIA::TYPE mediaType,
                               bool overwrite) const
{
  for (const auto& [artType, artPath] : artwork)
  {
    const std::string savedThumb{
        ART::GetLocalArt(item, artType, false,
                         item.GetProperty(MULTIPLE_EPISODES).asBoolean(false)
                             ? ART::AdditionalIdentifiers::SEASON_AND_EPISODE
                             : ART::AdditionalIdentifiers::NONE)};
    if (CServiceBroker::GetTextureCache()->Export(artPath, savedThumb, overwrite,
                                                  UncachedArt(IsCachedByScan(mediaType, artType))))
      CLog::Log(LOGDEBUG, "Exported artwork '{}' to '{}' - overwrite {}", artPath, savedThumb,
                overwrite);
  }
}

void CVideoDatabase::ExportActorThumbs(const std::string& path,
                                       const std::string& singlePath,
                                       const CVideoInfoTag& tag,
                                       bool singleFiles,
                                       bool overwrite /* =false */,
                                       const std::string& tvshowDir /* ="" */) const
{
  std::string strPath{path};
  if (singleFiles)
  {

    strPath = URIUtils::AddFileToFolder(
        tag.GetMediaType() == MEDIA::TYPE::EPISODE && !tvshowDir.empty() ? tvshowDir : singlePath,
        ".actors");
    if (!CDirectory::Exists(strPath))
    {
      CDirectory::Create(strPath);
      CFile::SetHidden(strPath, true);
    }
  }

  // A scan caches the cast thumbs it fetches
  const bool cachedByScan{CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
      CSettings::SETTING_VIDEOLIBRARY_ACTORTHUMBS)};
  for (const auto& i : tag.m_cast)
  {
    CFileItem item;
    item.SetLabel(i.strName);
    if (!i.thumb.empty())
    {
      std::string thumbFile(GetSafeFile(strPath, i.strName));
      if (CServiceBroker::GetTextureCache()->Export(i.thumb, thumbFile, overwrite,
                                                    UncachedArt(cachedByScan)))
        CLog::Log(LOGDEBUG, "Exported actor thumb '{}' to '{}' - overwrite {}", i.thumb, thumbFile,
                  overwrite);
    }
  }
}

namespace
{
/*!
 \brief Copy the art resolved by GetArtwork() onto the item that will be saved.
 Remove the default icon created with the temporary item.
 \param artItem the temporary item GetArtwork() was called on.
 \param item the item that will be saved to the database.
 */
void CopyArt(const CFileItem& artItem, CFileItem& item)
{
  KODI::ART::Artwork art{artItem.GetArt()};
  art.erase(ART::TYPE::ICON);
  item.SetArt(art);
}

/*!
 \brief Copy the actor thumbs resolved by GetArtwork() onto the item that will be saved.
 \param artItem the temporary item GetArtwork() was called on.
 \param item the item that will be saved to the database.
 */
void CopyActorThumbs(const CFileItem& artItem, CFileItem& item)
{
  const std::vector<SActorInfo>& cast{artItem.GetVideoInfoTag()->m_cast};
  if (cast.empty())
    return;

  item.GetVideoInfoTag()->m_cast = cast;

  // Nothing carries a thumb into an import (only <thumb> urls are exported), so any local thumb
  // here was picked up from the export's actors folder
  unsigned int local{0};
  unsigned int remote{0};
  for (const auto& actor : cast)
  {
    if (actor.thumb.empty())
      continue;
    if (URIUtils::IsRemote(actor.thumb))
      ++remote;
    else
      ++local;
  }
  CLog::Log(LOGDEBUG, "Imported actor thumbs for '{}' - {} local, {} remote, {} without a thumb",
            item.GetVideoInfoTag()->m_strTitle, local, remote, cast.size() - local - remote);
}
} // unnamed namespace

void CVideoDatabase::ImportFromXML(const std::string &path)
{
  CGUIDialogProgress* progress = nullptr;
  try
  {
    if (nullptr == m_pDB)
      return;
    if (nullptr == m_pDS)
      return;

    CXBMCTinyXML xmlDoc;
    if (!xmlDoc.LoadFile(URIUtils::AddFileToFolder(path, "videodb.xml")))
      return;

    TiXmlElement *root = xmlDoc.RootElement();
    if (!root) return;

    progress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);
    if (progress)
    {
      progress->SetHeading(CVariant{648});
      progress->SetLine(0, CVariant{649});
      progress->SetLine(1, CVariant{330});
      progress->SetLine(2, CVariant{""});
      progress->SetPercentage(0);
      progress->Open();
      progress->ShowProgressBar(true);
    }

    int iVersion = 0;
    XMLUtils::GetInt(root, "version", iVersion);

    CLog::Log(LOGINFO, "Starting import (export version = {})", iVersion);

    TiXmlElement *movie = root->FirstChildElement();
    int current = 0;
    int total = 0;
    // first count the number of items...
    while (movie)
    {
      if (StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::MOVIE)) ||
          StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::TV_SHOW)) ||
          StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::MUSIC_VIDEO)))
        total++;
      movie = movie->NextSiblingElement();
    }

    std::string actorsDir(URIUtils::AddFileToFolder(path, "actors"));

    // An import takes all of its information from local files, so honour the same setting as a
    // local scraper does and do not retrieve remote art when it is set
    using UseRemoteArt = CVideoInfoScannerArt::UseRemoteArtWithLocalScraper;
    const UseRemoteArt useRemoteArt{CServiceBroker::GetSettingsComponent()
                                            ->GetAdvancedSettings()
                                            ->m_bNoRemoteArtWithLocalScraper
                                        ? UseRemoteArt::NO
                                        : UseRemoteArt::YES};

    std::string moviesDir(URIUtils::AddFileToFolder(path, "movies"));
    std::string movieSetsDir(URIUtils::AddFileToFolder(path, "moviesets"));
    std::string musicvideosDir(URIUtils::AddFileToFolder(path, "musicvideos"));
    std::string tvshowsDir(URIUtils::AddFileToFolder(path, "tvshows"));
    CVideoInfoScanner scanner;
    // add paths first (so we have scraper settings available)
    TiXmlElement* pathElem = root->FirstChildElement("paths");
    pathElem = pathElem->FirstChildElement();
    while (pathElem)
    {
      std::string strPath;
      if (XMLUtils::GetString(pathElem, "url", strPath) && !strPath.empty())
        AddPath(strPath);

      std::string content;
      if (XMLUtils::GetString(pathElem, "content", content) && !content.empty())
      { // check the scraper exists, if so store the path
        AddonPtr addon;
        std::string id;
        XMLUtils::GetString(pathElem, "scraperpath", id);
        ScraperPtr scraper;
        if (CServiceBroker::GetAddonMgr().GetAddon(id, addon, ADDON::OnlyEnabled::CHOICE_YES))
          scraper = std::dynamic_pointer_cast<CScraper>(addon);
        if (scraper)
        {
          SScanSettings settings;
          // FIXME: scraper settings are not exported?
          scraper->SetPathSettings(TranslateContent(content), "");
          XMLUtils::GetInt(pathElem, "scanrecursive", settings.recurse);
          XMLUtils::GetBoolean(pathElem, "usefoldernames", settings.parent_name);
          SetScraperForPath(strPath,scraper,settings);
        }
      }
      pathElem = pathElem->NextSiblingElement();
    }
    movie = root->FirstChildElement();
    std::string lastTitle;
    int lastMovieId{-1};
    KODI::ART::Artwork lastMovieArt;
    KODI::REGEXP::RegExpCache regexpCache;
    const int artworkLevel{CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
        CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL)};
    while (movie)
    {
      std::string currentTitle{};
      if (StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::MOVIE)))
      {
        CVideoInfoTag info;
        info.Load(movie);
        CFileItem item(info);
        bool useFolders = info.m_basePath.empty() ? LookupByFolders(item.GetPath()) : false;
        currentTitle = info.m_strTitle;

        std::string filename = info.m_strTitle;
        if (info.HasYear())
          filename += StringUtils::Format("_{}", info.GetYear());
        CFileItem artItem(item);
        artItem.SetPath(GetSafeFile(moviesDir, filename) + ".avi");
        scanner.GetArtwork(&artItem, ContentType::MOVIES, useFolders, true, actorsDir, useRemoteArt,
                           &item);
        CopyArt(artItem, item);
        CopyActorThumbs(artItem, item);
        if (item.GetVideoInfoTag()->m_set.HasTitle())
        {
          std::string setPath = URIUtils::AddFileToFolderMatchingEncoding(
              movieSetsDir, CUtil::MakeLegalFileName(item.GetVideoInfoTag()->m_set.GetTitle(),
                                                     LegalPath::WIN32_COMPAT));
          if (CDirectory::Exists(setPath))
          {
            // As a scan finds it in the movie set information folder
            URIUtils::AddSlashAtEnd(setPath);
            KODI::ART::Artwork setArt;
            ART::AddLocalItemArtwork(
                setArt, CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::VIDEO_COLLECTION), setPath,
                artworkLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_ALL,
                artworkLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_BASIC, true);
            item.AppendArt(setArt, "set");
          }
        }
        // The export writes a movie's versions and extras straight after it. A movie's own entry is
        // marked as its default, so another movie of the same title after it is not taken as one.
        const bool isExtra{info.GetAssetInfo().GetType() == VideoAssetType::EXTRA};
        const bool isAsset{lastTitle == currentTitle && !info.IsDefaultVideoVersion() &&
                           (item.HasVideoVersions() || isExtra)};

        // The export writes the art of a version or an extra over its movie's. A version takes what
        // is not the movie's, keeping the movie's art found above for the rest. An extra shows only
        // its own, so takes what is not the movie's, or failing that what a scan would give it: art
        // of its file's own, and none for a disc's playlist.
        KODI::ART::Artwork exportedArt;
        ImportArtFromXML(movie->FirstChildElement("art"), exportedArt);
        if (!isAsset)
          lastMovieArt = exportedArt;
        else if (!isExtra)
        {
          for (const auto& [artType, url] : exportedArt)
          {
            const auto movieArt{lastMovieArt.find(artType)};
            if (movieArt == lastMovieArt.end() || movieArt->second != url)
              item.SetArt(artType, url);
          }
        }
        else
        {
          std::erase_if(exportedArt,
                        [&lastMovieArt](const auto& art)
                        {
                          const auto movieArt{lastMovieArt.find(art.first)};
                          return movieArt != lastMovieArt.end() && movieArt->second == art.second;
                        });
          item.ClearArt();
          if (!exportedArt.empty())
            item.SetArt(exportedArt);
          else if (!URIUtils::IsBlurayPath(item.GetPath()))
          {
            CFileItem fileItem(item.GetPath(), false);
            scanner.GetArtwork(&fileItem, ContentType::MOVIES, true, true, "", useRemoteArt);
            item.SetArt(fileItem.GetArt());
          }
        }
        if (isAsset)
        {
          item.GetVideoInfoTag()->m_iDbId = lastMovieId;
          scanner.AddVideo(&item, nullptr, useFolders, true, nullptr, true,
                           ContentType::MOVIE_VERSIONS);
        }
        else
        {
          lastMovieId = static_cast<int>(scanner.AddVideo(&item, nullptr, useFolders, true, nullptr,
                                                          true, ContentType::MOVIES));
          lastTitle = currentTitle;
        }
        if (std::string stackTimes; URIUtils::IsStack(info.m_strFileNameAndPath) &&
                                    XMLUtils::GetString(movie, "stacktimes", stackTimes))
        {
          std::vector<std::string> paths;
          CStackDirectory::GetPaths(info.m_strFileNameAndPath, paths);
          std::vector<std::chrono::milliseconds> times;
          for (std::string end : StringUtils::Split(stackTimes, ","))
          {
            const std::chrono::milliseconds time{
                static_cast<int64_t>(StringUtils::ToUint64(StringUtils::Trim(end)))};
            if (time <= (times.empty() ? 0ms : times.back()))
              break;
            times.emplace_back(time);
          }
          // Playback indexes the parts by these times
          if (!times.empty() && times.size() == paths.size())
            SetStackTimes(info.m_strFileNameAndPath, times);
        }
        if (item.HasVideoVersions() && !isExtra)
        {
          // Set default version
          const CVideoInfoTag* tag{item.GetVideoInfoTag()};
          if (tag->IsDefaultVideoVersion())
          {
            int idVersion{tag->GetAssetInfo().GetVersionId()};
            if (idVersion < 0)
              idVersion = GetVideoVersionIdByPath(tag->GetPath());
            if (idVersion < 0)
              idVersion = GetVideoVersionId(tag->m_iFileId, lastMovieId, MEDIA::TYPE::MOVIE);
            SetDefaultVideoVersion(VideoDbContentType::MOVIES, lastMovieId,
                                   idVersion);
          }
        }
        current++;
      }
      else if (StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::MUSIC_VIDEO)))
      {
        CVideoInfoTag info;
        info.Load(movie);
        CFileItem item(info);
        bool useFolders = info.m_basePath.empty() ? LookupByFolders(item.GetPath()) : false;
        currentTitle = info.m_strTitle;

        std::string filename = StringUtils::Join(info.m_artist, CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoItemSeparator) + "." + info.m_strTitle;
        if (info.HasYear())
          filename += StringUtils::Format("_{}", info.GetYear());
        CFileItem artItem(item);
        artItem.SetPath(GetSafeFile(musicvideosDir, filename) + ".avi");
        scanner.GetArtwork(&artItem, ContentType::MUSICVIDEOS, useFolders, true, actorsDir,
                           useRemoteArt, &item);
        CopyArt(artItem, item);
        CopyActorThumbs(artItem, item);
        scanner.AddVideo(&item, nullptr, useFolders, true, nullptr, true, ContentType::MUSICVIDEOS);
        current++;
      }
      else if (StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::TV_SHOW)))
      {
        // load the TV show in.  NOTE: This deletes all episodes under the TV Show, which may not be
        // what we desire.  It may make better sense to only delete (or even better, update) the show information
        CVideoInfoTag info;
        info.Load(movie);
        currentTitle = info.m_strTitle;

        URIUtils::AddSlashAtEnd(info.m_strPath);
        DeleteTvShow(info.m_strPath);
        CFileItem showItem(info);
        bool useFolders = info.m_basePath.empty() ? LookupByFolders(showItem.GetPath(), true) : false;
        CFileItem artItem(showItem);
        std::string artPath(GetSafeFile(tvshowsDir, info.m_strTitle));
        URIUtils::AddSlashAtEnd(artPath);
        artItem.SetPath(artPath);
        scanner.GetArtwork(&artItem, ContentType::TVSHOWS, useFolders, true, actorsDir,
                           useRemoteArt, &showItem);
        CopyArt(artItem, showItem);
        // Before AddVideo(), as that is what saves the show's cast
        CopyActorThumbs(artItem, showItem);
        const int showID{static_cast<int>(scanner.AddVideo(&showItem, nullptr, useFolders, true,
                                                           nullptr, true, ContentType::TVSHOWS))};
        // season artwork
        KODI::ART::SeasonsArtwork seasonArt;
        artItem.GetVideoInfoTag()->m_strPath = artPath;
        CVideoInfoScannerArt::GetSeasonThumbs(*artItem.GetVideoInfoTag(), seasonArt,
                                              CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::SEASON),
                                              true,
                                              useRemoteArt, &regexpCache);
        for (const auto& [seasonNumber, art] : seasonArt)
        {
          const int seasonID = AddSeason(showID, seasonNumber);
          SetArtForItem(seasonID, MEDIA::TYPE::SEASON, art);
        }
        current++;
        // now load the episodes
        TiXmlElement* episode = movie->FirstChildElement(VIDEO::NFO_ROOT::EPISODE);
        while (episode)
        {
          // no need to delete the episode info, due to the above deletion
          CVideoInfoTag info2;
          info2.Load(episode);
          CFileItem item(info2);
          const std::string filename =
              StringUtils::Format("s{:02}e{:02}.avi", info2.m_iSeason, info2.m_iEpisode);
          CFileItem artItem2(item);
          artItem2.SetPath(GetSafeFile(artPath, filename));
          scanner.GetArtwork(&artItem2, ContentType::TVSHOWS, useFolders, true, actorsDir,
                             useRemoteArt, &item);
          CopyArt(artItem2, item);
          CopyActorThumbs(artItem2, item);
          scanner.AddVideo(&item, nullptr, false, false, showItem.GetVideoInfoTag(), true,
                           ContentType::TVSHOWS);
          episode = episode->NextSiblingElement(VIDEO::NFO_ROOT::EPISODE);
        }
      }
      else if (StringUtils::StartsWithNoCase(movie->Value(), NameOf(MEDIA::TYPE::VIDEO_COLLECTION)))
      {
        CSetInfoTag info;
        info.Load(movie);
        scanner.AddSet(info);
        currentTitle = info.GetTitle();
        current++;
      }
      movie = movie->NextSiblingElement();
      if (progress && total)
      {
        progress->SetPercentage(current * 100 / total);
        progress->SetLine(2, CVariant{currentTitle});
        progress->Progress();
        if (progress->IsCanceled())
        {
          progress->Close();
          return;
        }
      }
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  if (progress)
    progress->Close();
}

bool CVideoDatabase::ImportArtFromXML(const TiXmlNode* node, KODI::ART::Artwork& artwork) const
{
  if (!node) return false;
  const TiXmlNode *art = node->FirstChild();
  while (art && art->FirstChild())
  {
    artwork.try_emplace(art->ValueStr(), art->FirstChild()->ValueStr());
    art = art->NextSibling();
  }
  return !artwork.empty();
}

void CVideoDatabase::ConstructPath(std::string& strDest,
                                   const std::string& strPath,
                                   const std::string& strFileName) const
{
  if (URIUtils::IsStack(strFileName) || URIUtils::IsPlugin(strPath))
    strDest = strFileName;
  else
    strDest = URIUtils::AddFileToFolder(strPath, strFileName);
}

void CVideoDatabase::SplitPath(const std::string& strFileNameAndPath,
                               std::string& strPath,
                               std::string& strFileName) const
{
  if (URIUtils::IsStack(strFileNameAndPath))
  {
    URIUtils::GetParentPath(strFileNameAndPath,strPath);
    strFileName = strFileNameAndPath;
  }
  else if (URIUtils::IsPlugin(strFileNameAndPath))
  {
    CURL url(strFileNameAndPath);
    strPath = url.GetOptions().empty() ? url.GetWithoutFilename() : url.GetWithoutOptions();
    strFileName = strFileNameAndPath;
  }
  else
  {
    URIUtils::Split(strFileNameAndPath, strPath, strFileName);
    // Keep protocol options as part of the path
    if (URIUtils::IsURL(strFileNameAndPath))
    {
      CURL url(strFileNameAndPath);
      if (!url.GetProtocolOptions().empty())
        strPath += "|" + url.GetProtocolOptions();
    }
  }
}

void CVideoDatabase::InvalidatePathHash(const std::string& strPath)
{
  SScanSettings settings;
  bool foundDirectly;

  // A disc rip is anchored in files/path on its disc structure (a bluray:// playlist row,
  // or a BDMV/ or VIDEO_TS/ row), but the scanner hashes the movie folder that contains
  // that structure.
  const std::string path{URIUtils::IsBlurayPath(strPath) || URIUtils::IsDiscPath(strPath)
                             ? URIUtils::GetDiscBasePath(strPath)
                             : strPath};

  ScraperPtr info = GetScraperForPath(path, settings, foundDirectly);

  ClearPathHash(strPath);
  if (path != strPath)
    ClearPathHash(path);
  if (!info)
    return;
  if (info->Content() == ContentType::TVSHOWS ||
      (info->Content() == ContentType::MOVIES &&
       !foundDirectly)) // if we scan by folder name we need to invalidate parent as well
  {
    if (info->Content() == ContentType::TVSHOWS || settings.parent_name_root)
    {
      std::string strParent;
      if (URIUtils::GetParentPath(path, strParent) &&
          (!URIUtils::IsPlugin(path) || !CURL(strParent).GetHostName().empty()))
        ClearPathHash(strParent);
    }
  }
}

bool CVideoDatabase::CommitTransaction()
{
  if (!CDatabase::CommitTransaction())
    return false;

  // number of items in the db has likely changed, so recalculate
  if (CGUIComponent* gui = CServiceBroker::GetGUI())
  {
    GUIINFO::CLibraryGUIInfo& guiInfo =
        gui->GetInfoManager().GetInfoProviders().GetLibraryInfoProvider();
    guiInfo.SetLibraryBool(LIBRARY_HAS_MOVIES, HasContent(VideoDbContentType::MOVIES));
    guiInfo.SetLibraryBool(LIBRARY_HAS_TVSHOWS, HasContent(VideoDbContentType::TVSHOWS));
    guiInfo.SetLibraryBool(LIBRARY_HAS_MUSICVIDEOS, HasContent(VideoDbContentType::MUSICVIDEOS));
  }
  return true;
}

bool CVideoDatabase::SetSingleValue(VideoDbContentType type,
                                    int dbId,
                                    int dbField,
                                    const std::string& strValue)
{
  std::string strSQL;
  try
  {
    if (nullptr == m_pDB || nullptr == m_pDS)
      return false;

    const MEDIA::TYPE mediaType{DatabaseUtils::MediaTypeFromVideoContentType(type)};
    const std::string strField{IdColumnOf(mediaType)};
    if (strField.empty())
      return false;

    return SetSingleValue(NameOf(mediaType), StringUtils::Format("c{:02}", dbField), strValue,
                          strField,
                          dbId);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", strSQL);
  }
  return false;
}

bool CVideoDatabase::SetSingleValue(VideoDbContentType type,
                                    int dbId,
                                    Field dbField,
                                    const std::string& strValue)
{
  MEDIA::TYPE mediaType = DatabaseUtils::MediaTypeFromVideoContentType(type);
  if (mediaType == MEDIA::TYPE::NONE)
    return false;

  int dbFieldIndex = DatabaseUtils::GetField(dbField, mediaType);
  if (dbFieldIndex < 0)
    return false;

  return SetSingleValue(type, dbId, dbFieldIndex, strValue);
}

bool CVideoDatabase::SetSingleValue(const std::string &table, const std::string &fieldName, const std::string &strValue,
                                    const std::string &conditionName /* = "" */, int conditionValue /* = -1 */)
{
  if (table.empty() || fieldName.empty())
    return false;

  std::string sql;
  try
  {
    if (nullptr == m_pDB || nullptr == m_pDS)
      return false;

    sql = PrepareSQL("UPDATE %s SET %s='%s'", table.c_str(), fieldName.c_str(), strValue.c_str());
    if (!conditionName.empty())
      sql += PrepareSQL(" WHERE %s=%u", conditionName.c_str(), conditionValue);
    if (m_pDS->exec(sql) == 0)
      return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", sql);
  }
  return false;
}

std::string CVideoDatabase::GetSafeFile(const std::string &dir, const std::string &name) const
{
  std::string safeThumb(name);
  StringUtils::Replace(safeThumb, ' ', '_');
  return URIUtils::AddFileToFolder(dir, CUtil::MakeLegalFileName(std::move(safeThumb)));
}

void CVideoDatabase::AnnounceRemove(MEDIA::TYPE content, int id, bool scanning /* = false */)
{
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::Remove{content, id, scanning}});
}

void CVideoDatabase::AnnounceUpdate(MEDIA::TYPE content, int id)
{
  AnnounceUpdate(NameOf(content), id);
}

void CVideoDatabase::AnnounceUpdate(const std::string& mediaType, int id)
{
  const MEDIA::TYPE type{MEDIA::MediaTypeOf(mediaType)};
  CServiceBroker::GetAnnouncementManager()->Announce(
      ANNOUNCEMENT::VideoLibraryEvent{ANNOUNCEMENT::EVENT::LIBRARY::Update{
          .type = type,
          .otherType = type == MEDIA::TYPE::NONE ? mediaType : std::string{},
          .id = id}});
}

void CVideoDatabase::AnnounceItemChanged(MEDIA::TYPE type, int id)
{
  if (!m_announceUpdates)
    return;

  // Widgets reload on the announcement
  CUtil::DeleteVideoDatabaseDirectoryCache();
  AnnounceUpdate(type, id);
}

bool CVideoDatabase::GetItemsForPath(const std::string& content,
                                     const std::string& strPath,
                                     CFileItemList& items,
                                     int getDetails)
{
  const std::string& path(strPath);

  if(URIUtils::IsMultiPath(path))
  {
    std::vector<std::string> paths;
    CMultiPathDirectory::GetPaths(path, paths);

    for (const auto& p : paths)
      GetItemsForPath(content, p, items, getDetails);

    return !items.IsEmpty();
  }

  if (URIUtils::IsArchive(CURL(path)))
  {
    std::string parent = URIUtils::GetParentPath(path);
    if (!parent.empty() && parent != path)
      return GetItemsForPath(content, parent, items, getDetails);
    return false;
  }

  int pathID = GetPathId(path);
  if (pathID < 0)
    return false;

  if (content == MEDIA::CONTENT::MOVIES)
  {
    Filter filter(PrepareSQL("c%02d=%d", VIDEODB_ID_PARENTPATHID, pathID));
    GetMoviesByWhere(VIDEO::DB_PATH::MOVIE_TITLES, filter, items, SortDescription(), getDetails);
  }
  else if (content == MEDIA::CONTENT::EPISODES)
  {
    Filter filter(PrepareSQL("c%02d=%d", VIDEODB_ID_EPISODE_PARENTPATHID, pathID));
    GetEpisodesByWhere(VIDEO::DB_PATH::TVSHOW_TITLES, filter, items, SortDescription(), getDetails);
  }
  else if (content == MEDIA::CONTENT::TVSHOWS)
  {
    Filter filter(PrepareSQL("idParentPath=%d", pathID));
    GetTvShowsByWhere(VIDEO::DB_PATH::TVSHOW_TITLES, filter, items, SortDescription(), getDetails);
  }
  else if (content == MEDIA::CONTENT::MUSICVIDEOS)
  {
    Filter filter(PrepareSQL("c%02d=%d", VIDEODB_ID_MUSICVIDEO_PARENTPATHID, pathID));
    GetMusicVideosByWhere(VIDEO::DB_PATH::MUSICVIDEO_TITLES, filter, items, SortDescription(),
                          getDetails);
  }
  for (const auto& item : items)
    item->SetPath(item->GetVideoInfoTag()->m_basePath);
  return !items.IsEmpty();
}

void CVideoDatabase::AppendIdLinkFilter(const char* field,
                                        const char* table,
                                        MEDIA::TYPE mediaType,
                                        const char* view,
                                        const char* viewKey,
                                        const CUrlOptions::UrlOptions& options,
                                        Filter& filter) const
{
  auto option = options.find((std::string)field + "id");
  if (option == options.end())
    return;

  filter.AppendJoin(
      PrepareSQL("JOIN %s_link ON %s_link.media_id=%s_view.%s AND %s_link.media_type='%s'",
                 field, field, view, viewKey, field, NameOf(mediaType).c_str()));
  filter.AppendWhere(
      PrepareSQL("%s_link.%s_id = %i", field, table, static_cast<int>(option->second.asInteger())));
}

void CVideoDatabase::AppendLinkFilter(const char* field,
                                      const char* table,
                                      MEDIA::TYPE mediaType,
                                      const char* view,
                                      const char* viewKey,
                                      const CUrlOptions::UrlOptions& options,
                                      Filter& filter) const
{
  auto option = options.find(field);
  if (option == options.end())
    return;

  filter.AppendJoin(
      PrepareSQL("JOIN %s_link ON %s_link.media_id=%s_view.%s AND %s_link.media_type='%s'",
                 field, field, view, viewKey, field, NameOf(mediaType).c_str()));
  filter.AppendJoin(
      PrepareSQL("JOIN %s ON %s.%s_id=%s_link.%s_id", table, table, table, field, table));
  filter.AppendWhere(PrepareSQL("%s.name like '%s'", table, option->second.asString().c_str()));
}

bool CVideoDatabase::GetFilter(CDbUrl &videoUrl, Filter &filter, SortDescription &sorting)
{
  if (!videoUrl.IsValid())
    return false;

  std::string type = videoUrl.GetType();
  std::string itemType = ((const CVideoDbUrl &)videoUrl).GetItemType();
  const CUrlOptions::UrlOptions& options = videoUrl.GetOptions();

  if (type == MEDIA::CONTENT::MOVIES)
  {
    AppendIdLinkFilter("genre", "genre", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);
    AppendLinkFilter("genre", "genre", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);

    AppendIdLinkFilter("country", "country", MEDIA::TYPE::MOVIE, "movie", "idMovie", options,
                       filter);
    AppendLinkFilter("country", "country", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);

    AppendIdLinkFilter("studio", "studio", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);
    AppendLinkFilter("studio", "studio", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);

    AppendIdLinkFilter("director", "actor", MEDIA::TYPE::MOVIE, "movie", "idMovie", options,
                       filter);
    AppendLinkFilter("director", "actor", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);

    auto option = options.find("year");
    if (option != options.end())
      filter.AppendWhere(PrepareSQL("movie_view.premiered like '%i%%'",
                                    static_cast<int>(option->second.asInteger())));

    AppendIdLinkFilter("actor", "actor", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);
    AppendLinkFilter("actor", "actor", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);

    option = options.find("setid");
    if (option != options.end())
      filter.AppendWhere(
          PrepareSQL("movie_view.idSet = %i", static_cast<int>(option->second.asInteger())));

    option = options.find("set");
    if (option != options.end())
      filter.AppendWhere(PrepareSQL("movie_view.strSet LIKE '%s'", option->second.asString().c_str()));

    bool assetAware{false};

    option = options.find("videoversionid");
    if (option != options.end())
    {
      assetAware = true;

      const int idVideoVersion{static_cast<int>(option->second.asInteger())};
      if (idVideoVersion > 0)
        filter.AppendWhere(PrepareSQL("videoVersionTypeId = %i", idVideoVersion));
      else
      {
        option = options.find("mediaid");
        if (option != options.end())
        {
          const int mediaId{static_cast<int>(option->second.asInteger())};
          if (mediaId > 0)
            filter.AppendWhere(PrepareSQL("idMovie = %i", mediaId));
        }
      }
      filter.AppendWhere(
          PrepareSQL("videoVersionTypeItemType = %i", static_cast<int>(VideoAssetType::VERSION)));
    }

    option = options.find("movieid");
    if (option != options.end())
      filter.AppendWhere(PrepareSQL("idMovie = %i", static_cast<int>(option->second.asInteger())));

    option = options.find("assetType");
    if (option != options.end())
    {
      assetAware = true;

      const auto itemType2{static_cast<int>(option->second.asInteger())};
      if (itemType2 == -2)
        filter.AppendWhere(
            PrepareSQL("videoVersionTypeItemType = %i", static_cast<int>(VideoAssetType::VERSION)));
      else if (itemType2 > 0)
        filter.AppendWhere(PrepareSQL("videoVersionTypeItemType = %i", itemType2));
    }

    if (!assetAware)
    {
      const bool flattenVersions = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_VIDEOLIBRARY_FLATTENVERSIONS);

      if (flattenVersions)
        filter.AppendWhere(
            PrepareSQL("videoVersionTypeItemType = %i", static_cast<int>(VideoAssetType::VERSION)));
      else
        filter.AppendWhere("isDefaultVersion = 1");
    }

    AppendIdLinkFilter("tag", "tag", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);
    AppendLinkFilter("tag", "tag", MEDIA::TYPE::MOVIE, "movie", "idMovie", options, filter);
  }
  else if (type == MEDIA::CONTENT::TVSHOWS)
  {
    if (itemType == MEDIA::CONTENT::TVSHOWS)
    {
      AppendIdLinkFilter("genre", "genre", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options,
                         filter);
      AppendLinkFilter("genre", "genre", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options, filter);

      AppendIdLinkFilter("studio", "studio", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options,
                         filter);
      AppendLinkFilter("studio", "studio", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options,
                       filter);

      AppendIdLinkFilter("director", "actor", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options,
                         filter);

      auto option = options.find("year");
      if (option != options.end())
        filter.AppendWhere(PrepareSQL("tvshow_view.c%02d like '%%%i%%'", VIDEODB_ID_TV_PREMIERED,
                                      static_cast<int>(option->second.asInteger())));

      AppendIdLinkFilter("actor", "actor", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options,
                         filter);
      AppendLinkFilter("actor", "actor", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options, filter);

      AppendIdLinkFilter("tag", "tag", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options, filter);
      AppendLinkFilter("tag", "tag", MEDIA::TYPE::TV_SHOW, "tvshow", "idShow", options, filter);
    }
    else if (itemType == MEDIA::CONTENT::SEASONS)
    {
      auto option = options.find("tvshowid");
      if (option != options.end())
        filter.AppendWhere(
            PrepareSQL("season_view.idShow = %i", static_cast<int>(option->second.asInteger())));

      AppendIdLinkFilter("genre", "genre", MEDIA::TYPE::TV_SHOW, "season", "idShow", options,
                         filter);

      AppendIdLinkFilter("director", "actor", MEDIA::TYPE::TV_SHOW, "season", "idShow", options,
                         filter);

      option = options.find("year");
      if (option != options.end())
        filter.AppendWhere(PrepareSQL("season_view.premiered like '%%%i%%'",
                                      static_cast<int>(option->second.asInteger())));

      AppendIdLinkFilter("actor", "actor", MEDIA::TYPE::TV_SHOW, "season", "idShow", options,
                         filter);
    }
    else if (itemType == MEDIA::CONTENT::EPISODES)
    {
      int idShow = -1;
      auto option = options.find("tvshowid");
      if (option != options.end())
        idShow = static_cast<int>(option->second.asInteger());

      int season = -1;
      option = options.find("season");
      if (option != options.end())
        season = static_cast<int>(option->second.asInteger());

      if (idShow > -1)
      {
        bool condition = false;

        AppendIdLinkFilter("genre", "genre", MEDIA::TYPE::TV_SHOW, "episode", "idShow", options,
                           filter);
        AppendLinkFilter("genre", "genre", MEDIA::TYPE::TV_SHOW, "episode", "idShow", options,
                         filter);

        AppendIdLinkFilter("director", "actor", MEDIA::TYPE::TV_SHOW, "episode", "idShow", options,
                           filter);
        AppendLinkFilter("director", "actor", MEDIA::TYPE::TV_SHOW, "episode", "idShow", options,
                         filter);

        option = options.find("year");
        if (option != options.end())
        {
          condition = true;
          filter.AppendWhere(
              PrepareSQL("episode_view.idShow = %i and episode_view.premiered like '%%%i%%'",
                         idShow, static_cast<int>(option->second.asInteger())));
        }

        AppendIdLinkFilter("actor", "actor", MEDIA::TYPE::TV_SHOW, "episode", "idShow", options,
                           filter);
        AppendLinkFilter("actor", "actor", MEDIA::TYPE::TV_SHOW, "episode", "idShow", options,
                         filter);

        if (!condition)
          filter.AppendWhere(PrepareSQL("episode_view.idShow = %i", idShow));

        if (season > -1)
        {
          if (season == 0) // season = 0 indicates a special - we grab all specials here (see below)
            filter.AppendWhere(PrepareSQL("episode_view.c%02d = %i", VIDEODB_ID_EPISODE_SEASON, season));
          else
            filter.AppendWhere(PrepareSQL("(episode_view.c%02d = %i or (episode_view.c%02d = 0 and (episode_view.c%02d = 0 or episode_view.c%02d = %i)))",
              VIDEODB_ID_EPISODE_SEASON, season, VIDEODB_ID_EPISODE_SEASON, VIDEODB_ID_EPISODE_SORTSEASON, VIDEODB_ID_EPISODE_SORTSEASON, season));
        }
      }
      else
      {
        option = options.find("year");
        if (option != options.end())
          filter.AppendWhere(PrepareSQL("episode_view.premiered like '%%%i%%'",
                                        static_cast<int>(option->second.asInteger())));

        AppendIdLinkFilter("director", "actor", MEDIA::TYPE::EPISODE, "episode", "idEpisode",
                           options, filter);
        AppendLinkFilter("director", "actor", MEDIA::TYPE::EPISODE, "episode", "idEpisode", options,
                         filter);
      }
    }
  }
  else if (type == MEDIA::CONTENT::MUSICVIDEOS)
  {
    AppendIdLinkFilter("genre", "genre", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo",
                       options, filter);
    AppendLinkFilter("genre", "genre", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo", options,
                     filter);

    AppendIdLinkFilter("studio", "studio", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo",
                       options, filter);
    AppendLinkFilter("studio", "studio", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo",
                     options, filter);

    AppendIdLinkFilter("director", "actor", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo",
                       options, filter);
    AppendLinkFilter("director", "actor", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo",
                     options, filter);

    auto option = options.find("year");
    if (option != options.end())
      filter.AppendWhere(PrepareSQL("musicvideo_view.premiered like '%i%%'",
                                    static_cast<int>(option->second.asInteger())));

    option = options.find("artistid");
    if (option != options.end())
    {
      if (itemType != MEDIA::CONTENT::ALBUMS)
        filter.AppendJoin(PrepareSQL("JOIN actor_link ON actor_link.media_id=musicvideo_view.idMVideo AND actor_link.media_type='musicvideo'"));
      filter.AppendWhere(
          PrepareSQL("actor_link.actor_id = %i", static_cast<int>(option->second.asInteger())));
    }

    option = options.find("artist");
    if (option != options.end())
    {
      if (itemType != MEDIA::CONTENT::ALBUMS)
      {
        filter.AppendJoin(PrepareSQL("JOIN actor_link ON actor_link.media_id=musicvideo_view.idMVideo AND actor_link.media_type='musicvideo'"));
        filter.AppendJoin(PrepareSQL("JOIN actor ON actor.actor_id=actor_link.actor_id"));
      }
      filter.AppendWhere(PrepareSQL("actor.name LIKE '%s'", option->second.asString().c_str()));
    }

    option = options.find("albumid");
    if (option != options.end())
      filter.AppendWhere(
          PrepareSQL("musicvideo_view.c%02d = (select c%02d from musicvideo where idMVideo = %i)",
                     VIDEODB_ID_MUSICVIDEO_ALBUM, VIDEODB_ID_MUSICVIDEO_ALBUM,
                     static_cast<int>(option->second.asInteger())));

    AppendIdLinkFilter("tag", "tag", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo", options,
                       filter);
    AppendLinkFilter("tag", "tag", MEDIA::TYPE::MUSIC_VIDEO, "musicvideo", "idMVideo", options,
                     filter);
  }
  else
    return false;

  auto option = options.find("xsp");
  if (option != options.end())
  {
    MEDIA::CLibraryQuery xsp;
    if (!xsp.LoadFromJson(option->second.asString()))
      return false;

    // check if the filter playlist matches the item type
    const std::optional<MEDIA::TYPE> xspItemType{
        MEDIA::LIBRARY_QUERY::ItemTypeIn(xsp.GetType(), MEDIA::MediaSection::VIDEO)};
    if (xspItemType && xsp.AppliesTo(MEDIA::MediaSection::VIDEO, itemType, false))
    {
      const std::optional<std::string> where = xsp.GetWhereClause(*this, *xspItemType, false);
      if (!where)
      {
        return false;
      }
      filter.AppendWhere(*where);
      xsp.ApplyOrder(sorting, CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                                  CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING));
    }
  }

  option = options.find("filter");
  if (option != options.end())
  {
    MEDIA::CLibraryQuery xspFilter;
    if (!xspFilter.LoadFromJson(option->second.asString()))
      return false;

    // check if the filter playlist matches the item type
    const std::optional<MEDIA::TYPE> filterItemType{
        MEDIA::LIBRARY_QUERY::ItemTypeIn(xspFilter.GetType(), MEDIA::MediaSection::VIDEO)};
    if (filterItemType && xspFilter.AppliesTo(MEDIA::MediaSection::VIDEO, itemType, true))
    {
      const std::optional<std::string> where =
          xspFilter.GetWhereClause(*this, *filterItemType, false);
      if (!where)
      {
        return false;
      }
      filter.AppendWhere(*where);
    }
    // remove the filter if it doesn't match the item type
    else
      videoUrl.RemoveOption("filter");
  }

  return true;
}

bool CVideoDatabase::SetVideoUserRating(int dbId, int rating, MEDIA::TYPE mediaType)
{
  try
  {
    if (nullptr == m_pDB)
      return false;
    if (nullptr == m_pDS)
      return false;

    if (!MEDIA::IsMedia(mediaType))
      return false;

    std::string sql;
    if (mediaType == MEDIA::TYPE::MOVIE)
      sql = PrepareSQL("UPDATE movie SET userrating=%i WHERE idMovie = %i", rating, dbId);
    else if (mediaType == MEDIA::TYPE::EPISODE)
      sql = PrepareSQL("UPDATE episode SET userrating=%i WHERE idEpisode = %i", rating, dbId);
    else if (mediaType == MEDIA::TYPE::MUSIC_VIDEO)
      sql = PrepareSQL("UPDATE musicvideo SET userrating=%i WHERE idMVideo = %i", rating, dbId);
    else if (mediaType == MEDIA::TYPE::TV_SHOW)
      sql = PrepareSQL("UPDATE tvshow SET userrating=%i WHERE idShow = %i", rating, dbId);
    else if (mediaType == MEDIA::TYPE::SEASON)
      sql = PrepareSQL("UPDATE seasons SET userrating=%i WHERE idSeason = %i", rating, dbId);

    m_pDS->exec(sql);
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}, {}) failed", dbId, mediaType, rating);
  }
  return false;
}

void CVideoDatabase::PrepareDateAdded(const std::string& fileAndPath)
{
  // A library item's file row is its physical container, whose date it is given
  const std::string physicalPath{GetPhysicalPath(fileAndPath)};
  m_preparedDatesAdded.insert_or_assign(physicalPath, GetDateAdded(physicalPath));
}

void CVideoDatabase::ForgetPreparedDatesAdded()
{
  m_preparedDatesAdded.clear();
}

CDateTime CVideoDatabase::DateAddedOf(const std::string& path, const CDateTime& dateAdded) const
{
  if (const auto prepared{m_preparedDatesAdded.find(path)};
      !dateAdded.IsValid() && prepared != m_preparedDatesAdded.end())
    return prepared->second;
  return GetDateAdded(path, dateAdded);
}

CDateTime CVideoDatabase::GetDateAdded(const std::string& filename,
                                       CDateTime dateAdded /* = CDateTime() */)
{
  if (!dateAdded.IsValid())
  {
    // suppress warnings if we have plugin source
    if (!URIUtils::IsPlugin(filename))
    {
      const auto dateAddedSetting =
          CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iVideoLibraryDateAdded;

      // 1 prefer using the files mtime (if it's valid) and
      //   only use the file's ctime if mtime isn't valid
      if (dateAddedSetting == 1)
        dateAdded = CFileUtils::GetModificationDate(filename, false);
      // 2 use the newer datetime of the file's mtime and ctime
      else if (dateAddedSetting == 2)
        dateAdded = CFileUtils::GetModificationDate(filename, true);
    }

    // 0 use the current datetime if none of the above match or one returns an invalid datetime
    if (!dateAdded.IsValid())
      dateAdded = CDateTime::GetCurrentDateTime();
    }

  return dateAdded;
}

void CVideoDatabase::EraseAllForPath(const std::string& path)
{
  try
  {
    std::string itemsToDelete;
    std::string sql =
        PrepareSQL("SELECT files.idFile FROM files WHERE idFile IN (SELECT idFile FROM files INNER "
                   "JOIN path ON path.idPath = files.idPath AND path.strPath LIKE \"%s%%\")",
                   path.c_str());

    m_pDS->query(sql);
    while (!m_pDS->eof())
    {
      std::string file = m_pDS->fv("files.idFile").get_asString() + ",";
      itemsToDelete += file;
      m_pDS->next();
    }
    m_pDS->close();

    sql = PrepareSQL("DELETE FROM path WHERE strPath LIKE \"%s%%\"", path.c_str());
    m_pDS->exec(sql);

    if (!itemsToDelete.empty())
    {
      itemsToDelete = "(" + StringUtils::TrimRight(itemsToDelete, ",") + ")";

      sql = "DELETE FROM files WHERE idFile IN " + itemsToDelete;
      m_pDS->exec(sql);
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
}

bool CVideoDatabase::EraseAllForFile(const std::string& fileNameAndPath)
{
  if (!m_pDB || !m_pDS)
    return false;

  assert(m_pDB->in_transaction());

  try
  {
    const int fileId{GetFileId(fileNameAndPath)};
    if (fileId == -1)
      return false;

    // Note: Associated bookmarks, streamdetails, ... are deleted by trigger delete_file.
    std::string sql{PrepareSQL("DELETE FROM files WHERE idFile = %i", fileId)};
    m_pDS->exec(sql);

    std::string path;
    std::string fileName;
    SplitPath(GetStoragePath(fileNameAndPath), path, fileName);
    const int pathId{GetPathId(path)};
    if (pathId == -1)
      return false;

    sql = PrepareSQL("DELETE FROM path WHERE idPath = %i "
                     "AND NOT EXISTS (SELECT 1 FROM files WHERE files.idPath = %i)",
                     pathId, pathId);
    m_pDS->exec(sql);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    return false;
  }
  return true;
}

void CVideoDatabase::UpdateVideoVersionTypeTable()
{
  try
  {
    BeginTransaction();

    for (int id = VIDEO_VERSION_ID_BEGIN; id <= VIDEO_VERSION_ID_END; ++id)
    {
      if (id >= VIDEO_EXTRA_NAME_ID_BEGIN && id <= VIDEO_EXTRA_NAME_ID_END)
        continue;

      const std::string& type =
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
      m_pDS->exec(PrepareSQL("UPDATE videoversiontype SET name = '%s', owner = %i WHERE id = '%i'",
                             type.c_str(), VideoAssetTypeOwner::SYSTEM, id));
    }

    CommitTransaction();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
    RollbackTransaction();
  }
}

int CVideoDatabase::AddOrValidateVideoVersionType(const std::string& typeVideoVersion,
                                                  VideoAssetType itemType)
{
  int assetId{-1};
  if (!typeVideoVersion.empty())
  {
    assetId = GetVideoVersionByTitle(typeVideoVersion, itemType);

    // Needs adding - eg. importing from nfo. An extra's name is most often one the scanner made up,
    // so it is not offered as a type to choose, as when the scanner adds it.
    if (assetId < 0)
      assetId = AddVideoVersionType(typeVideoVersion,
                                    itemType == VideoAssetType::EXTRA ? VideoAssetTypeOwner::AUTO
                                                                      : VideoAssetTypeOwner::USER,
                                    itemType);
  }

  return assetId;
}

int CVideoDatabase::AddVideoVersionType(const std::string& typeVideoVersion,
                                        VideoAssetTypeOwner owner,
                                        VideoAssetType assetType)
{
  if (typeVideoVersion.empty())
    return -1;

  int id = -1;

  try
  {
    if (!m_pDB || !m_pDS)
      return -1;

    m_pDS->query(PrepareSQL(
        "SELECT id, owner, itemType FROM videoversiontype WHERE name = '%s' AND itemtype = %i",
        typeVideoVersion.c_str(), assetType));
    if (m_pDS->num_rows() == 0)
    {
      m_pDS->exec(PrepareSQL("INSERT INTO videoversiontype (id, name, owner, itemType) "
                             "VALUES(NULL, '%s', %i, %i)",
                             typeVideoVersion.c_str(), owner, assetType));
      id = static_cast<int>(m_pDS->lastinsertid());
    }
    else
    {
      id = m_pDS->fv("id").get_asInt();

      // if user is adding an existing version type, overwrite the existing non-system one
      const auto oldOwner = static_cast<VideoAssetTypeOwner>(m_pDS->fv("owner").get_asInt());
      if (oldOwner != VideoAssetTypeOwner::SYSTEM && owner == VideoAssetTypeOwner::USER)
      {
        m_pDS->exec(PrepareSQL("UPDATE videoversiontype SET owner = %i WHERE id = %i", owner, id));
      }
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed to add video version {}", typeVideoVersion);
  }

  return id;
}

void CVideoDatabase::GetVideoVersions(VideoDbContentType itemType,
                                      int dbId,
                                      CFileItemList& items,
                                      VideoAssetType videoAssetType)
{
  if (!m_pDB || !m_pDS2)
    return;

  MEDIA::TYPE mediaType;

  if (itemType == VideoDbContentType::MOVIES)
    mediaType = MEDIA::TYPE::MOVIE;
  else
    return;

  try
  {
    m_pDS2->query(PrepareSQL("SELECT videoversiontype.name AS name,"
                             "  videoversiontype.id AS id,"
                             "  videoversion.idFile AS idFile,"
                             "  videoversion.idVersion AS idVersion,"
                             "  videoversion.filePath AS filePath "
                             "FROM videoversiontype"
                             "  JOIN videoversion ON"
                             "    videoversion.idType = videoversiontype.id "
                             "WHERE videoversion.idMedia = %i AND videoversion.media_type = '%s' "
                             "AND videoversion.itemType = %i",
                             dbId, NameOf(mediaType).c_str(), videoAssetType));

    std::vector<std::tuple<std::string, int, int, int, std::string>> versions;

    while (!m_pDS2->eof())
    {
      versions.emplace_back(m_pDS2->fv("name").get_asString(), m_pDS2->fv("id").get_asInt(),
                            m_pDS2->fv("idFile").get_asInt(), m_pDS2->fv("idVersion").get_asInt(),
                            m_pDS2->fv("filePath").get_asString());
      m_pDS2->next();
    }
    m_pDS2->close();

    CFileItem videoItem;
    GetDetailsByTypeAndId(videoItem, itemType, dbId);

    for (const auto& [name, id, idFile, idVersion, filePath] : versions)
    {
      CVideoInfoTag infoTag;
      if (GetVideoAssetInfo(idFile, idVersion, filePath, id, name, videoAssetType,
                            *videoItem.GetVideoInfoTag(), infoTag))
      {
        auto item(std::make_shared<CFileItem>(infoTag));
        item->SetTitle(name);
        item->SetLabel(name);

        CVideoDbUrl itemUrl;
        if (itemUrl.FromString(StringUtils::Format("{}{}",
                                                   VIDEO::DB_PATH::MOVIE_VIDEO_VERSIONS, id)))
        {
          itemUrl.AddOption("mediaid", dbId);
          item->SetPath(itemUrl.ToString());
        }

        item->SetDynPath(std::move(infoTag.m_strFileNameAndPath));

        item->SetOverlayImage(GetPlayCount(idFile, idVersion) > 0
                                  ? CGUIListItem::ICON_OVERLAY_WATCHED
                                  : CGUIListItem::ICON_OVERLAY_UNWATCHED);

        items.Add(item);
      }
    }
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for ({}, {})", mediaType, dbId);
  }
}

bool CVideoDatabase::GetVideoAssetInfo(int idFile,
                                       int idVersion,
                                       const std::string& filePath,
                                       int idType,
                                       const std::string& name,
                                       VideoAssetType type,
                                       const CVideoInfoTag& owner,
                                       CVideoInfoTag& details)
{
  if (!GetFileInfo("", details, idFile, idVersion))
    return false;

  details.SetMediaType(MEDIA::TYPE::VIDEO_VERSION);
  details.m_iDbId = idVersion;
  details.GetAssetInfo().SetId(idType);
  details.GetAssetInfo().SetTitle(name);
  details.GetAssetInfo().SetType(type);
  details.GetAssetInfo().SetVersionId(idVersion);
  details.m_strTitle = name;
  if (!filePath.empty())
    details.m_strFileNameAndPath = filePath;

  details.m_strPictureURL = owner.m_strPictureURL;
  details.m_fanart = owner.m_fanart;
  return true;
}

void CVideoDatabase::GetDefaultVideoVersion(VideoDbContentType itemType, int dbId, CFileItem& item)
{
  if (!m_pDB || !m_pDS)
    return;

  MEDIA::TYPE mediaType;
  std::string strSQL;

  if (itemType == VideoDbContentType::MOVIES)
  {
    mediaType = MEDIA::TYPE::MOVIE;
    strSQL = PrepareSQL("SELECT videoversiontype.name AS name,"
                        "  videoversiontype.id AS id,"
                        "  videoversion.idFile AS idFile,"
                        "  videoversion.idVersion AS idVersion,"
                        "  videoversion.filePath AS filePath,"
                        "  videoversion.itemType AS itemType "
                        "FROM videoversiontype"
                        "  JOIN videoversion ON"
                        "    videoversion.idType = videoversiontype.id "
                        "WHERE videoversion.idMedia = %i AND videoversion.media_type = '%s' AND "
                        "videoversion.isDefault = 1",
                        dbId, NameOf(MEDIA::TYPE::MOVIE).c_str());
  }
  else
    return;

  try
  {
    m_pDS->query(strSQL);

    if (!m_pDS->eof())
    {
      std::string name = m_pDS->fv("name").get_asString();
      int id = m_pDS->fv("id").get_asInt();
      int idFile = m_pDS->fv("idFile").get_asInt();
      const int idVersion{m_pDS->fv("idVersion").get_asInt()};
      const std::string filePath{m_pDS->fv("filePath").get_asString()};
      const auto videoAssetType{static_cast<VideoAssetType>(m_pDS->fv("itemType").get_asInt())};
      CVideoInfoTag infoTag;
      if (GetFileInfo("", infoTag, idFile, idVersion))
      {
        infoTag.SetMediaType(MEDIA::TYPE::VIDEO_VERSION);
        infoTag.m_iDbId = idVersion;
        infoTag.GetAssetInfo().SetId(id);
        infoTag.GetAssetInfo().SetTitle(name);
        infoTag.GetAssetInfo().SetType(videoAssetType);
        infoTag.GetAssetInfo().SetVersionId(idVersion);
        infoTag.m_strTitle = name;
        if (!filePath.empty())
          infoTag.m_strFileNameAndPath = filePath;

        item.SetFromVideoInfoTag(infoTag);
        item.SetTitle(name);
        item.SetLabel(name);
      }
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for ({}, {})", mediaType, dbId);
  }
}

bool CVideoDatabase::UpdateAssetsOwner(MEDIA::TYPE mediaType, int dbIdSource, int dbIdTarget)
{
  if (dbIdSource != dbIdTarget)
  {
    return ExecuteQuery(
        PrepareSQL("UPDATE videoversion SET idMedia = %i WHERE idMedia = %i AND media_type = '%s'",
                   dbIdTarget, dbIdSource, NameOf(mediaType).c_str()));
  }
  return true;
}

bool CVideoDatabase::ConvertVideoToVersion(VideoDbContentType itemType,
                                           int dbIdSource,
                                           int dbIdTarget,
                                           int idVideoVersion,
                                           VideoAssetType assetType)
{
  const MEDIA::TYPE mediaType = DatabaseUtils::MediaTypeFromVideoContentType(itemType);

  if (itemType != VideoDbContentType::MOVIES)
    return false;

  // the source's default version, resolved before its owner changes below
  const int idVersion{GetDbId(PrepareSQL(
      "SELECT idVersion FROM videoversion WHERE idMedia=%i AND media_type='%s' AND isDefault=1",
      dbIdSource, NameOf(mediaType).c_str()))};
  if (idVersion < 0 || !m_pDB)
    return false;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();
  const auto fail{[this, inTransaction]
                  {
                    if (!inTransaction)
                      RollbackTransaction();
                    return false;
                  }};

  if (dbIdSource != dbIdTarget)
  {
    // Transfer all assets (versions, extras,...) to the new movie.
    if (!UpdateAssetsOwner(mediaType, dbIdSource, dbIdTarget))
      return fail();

    // version-level art doesn't need any change.
    // 'movie' art is converted to 'videoversion' art.
    if (!SetVideoVersionDefaultArt(idVersion, dbIdSource, mediaType))
      return fail();

    if (itemType == VideoDbContentType::MOVIES)
    {
      // The file is kept as the new asset, and so are its streamdetails
      if (!DeleteMovie(dbIdSource, DeleteMovieCascadeAction::ALL_ASSETS_NOT_STREAMDETAILS,
                       DeleteMovieHashAction::HASH_PRESERVE))
        return fail();
    }
  }

  // Rename the default version when provided
  // A video converted into a version of another one is no longer anyone's default
  const char* defaultClause{dbIdSource != dbIdTarget ? ", isDefault = 0" : ""};

  std::string query;
  if (idVideoVersion < 0)
    query = PrepareSQL("UPDATE videoversion SET itemType = %i%s WHERE idVersion = %i", assetType,
                       defaultClause, idVersion);
  else
    query = PrepareSQL("UPDATE videoversion SET idType = %i, itemType = %i%s WHERE idVersion = %i",
                       idVideoVersion, assetType, defaultClause, idVersion);

  if (!ExecuteQuery(query))
    return fail();

  if (!inTransaction)
    CommitTransaction();

  return true;
}

bool CVideoDatabase::LinkVideoAsset(VideoDbContentType itemType,
                                    int dbIdSource,
                                    int idFile,
                                    int idVideoVersion,
                                    VideoAssetType assetType,
                                    const std::string& filePath /* = "" */)
{
  if (!m_pDB || !m_pDS)
    return false;

  std::string sql;
  try
  {
    const std::string& mediaType{NameOf(DatabaseUtils::MediaTypeFromVideoContentType(itemType))};

    // vfs media paths identify the exact version within a shared physical file;
    // tolerate plain paths from callers, only vfs paths belong on the version row.
    // media_type is part of the row's identity here, so a row cannot be retyped
    // across media types
    const std::string versionPath{GetVersionFilePath(filePath)};

    // a version is named by its vfs path when it has one, and by its file otherwise
    const std::string named{versionPath.empty()
                                ? StringUtils::Format("file id {}", idFile)
                                : StringUtils::Format("'{}'", CURL::GetRedacted(versionPath))};

    if (!versionPath.empty())
      sql = PrepareSQL("SELECT 1 FROM videoversion WHERE filePath='%s' AND media_type='%s'",
                       versionPath.c_str(), mediaType.c_str());
    else
      sql = PrepareSQL("SELECT 1 FROM videoversion WHERE idFile=%i AND media_type='%s' AND "
                       "filePath=''",
                       idFile, mediaType.c_str());
    m_pDS->query(sql);
    if (m_pDS->num_rows() > 0)
    {
      m_pDS->close();

      // isDefault first: MySQL evaluates SET clauses left to right with updated values,
      // and the old idMedia is needed to detect a reassignment to another media item
      sql = PrepareSQL("UPDATE videoversion "
                       "SET isDefault = (CASE WHEN idMedia = %i THEN isDefault ELSE 0 END), "
                       "idMedia = %i, itemType = %i, idType = %i, idFile = %i",
                       dbIdSource, dbIdSource, assetType, idVideoVersion, idFile);
      if (!versionPath.empty())
        sql += PrepareSQL(" WHERE filePath='%s' AND media_type='%s'", versionPath.c_str(),
                          mediaType.c_str());
      else
        sql += PrepareSQL(" WHERE idFile=%i AND media_type='%s' AND filePath=''", idFile,
                          mediaType.c_str());

      m_pDS->exec(sql);

      CLog::LogF(LOGDEBUG, "The {} version at {} now belongs to id {}", mediaType, named,
                 dbIdSource);

      return true;
    }

    m_pDS->close();

    const int idVersion{AddVideoVersion(idFile, dbIdSource,
                                        DatabaseUtils::MediaTypeFromVideoContentType(itemType),
                                        assetType, idVideoVersion, false, versionPath)};

    CLog::LogF(LOGDEBUG, "Added version id {} of {} id {} at {}", idVersion, mediaType,
               dbIdSource, named);

    return true;
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "Unable to add/update version ({}) - error {}", sql, e.what());
  }
  return false;
}

bool CVideoDatabase::SetDefaultVideoVersion(VideoDbContentType itemType, int dbId, int idVersion)
{
  if (!m_pDB || !m_pDS)
    return false;

  const int idFile{
      GetDbId(PrepareSQL("SELECT idFile FROM videoversion WHERE idVersion=%i", idVersion))};
  std::string path = GetFileBasePathById(idFile);
  if (path.empty())
    return false;

  int idOldVersion{-1};
  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    if (itemType == VideoDbContentType::MOVIES)
    {
      idOldVersion = GetDbId(PrepareSQL("SELECT idVersion FROM videoversion WHERE idMedia=%i AND "
                                        "media_type='%s' AND isDefault=1",
                                        dbId, NameOf(MEDIA::TYPE::MOVIE).c_str()));

      if (idOldVersion != idVersion)
      {
        std::string sourcePath;
        GetSourcePath(path, sourcePath);
        const int idParentPath{AddPath(
            URIUtils::PathEquals(path, sourcePath, true) ? path : URIUtils::GetParentPath(path))};
        m_pDS->exec(PrepareSQL(
            "UPDATE movie SET idFile = %i, c%02d = '%s', c%02d = %i WHERE idMovie = %i", idFile,
            VIDEODB_ID_BASEPATH, path.c_str(), VIDEODB_ID_PARENTPATHID, idParentPath, dbId));

        // The selected version falls back to the movie art for any type it has none of, or has
        // an empty url for, so give it that art before it becomes the movie art. Images taken
        // from a video file are left out, for those of the new default to be taken below
        m_pDS->exec(PrepareSQL("DELETE FROM art WHERE media_id = %i AND media_type = '%s' "
                               "AND url = ''",
                               idVersion, NameOf(MEDIA::TYPE::VIDEO_VERSION).c_str()));
        m_pDS->exec(PrepareSQL("INSERT INTO art (media_id, media_type, type, url) "
                               "SELECT %i, '%s', movieart.type, movieart.url FROM art movieart "
                               "  LEFT JOIN art versionart ON versionart.media_id = %i "
                               "    AND versionart.media_type = '%s' "
                               "    AND versionart.type = movieart.type "
                               "WHERE movieart.media_id = %i AND movieart.media_type = '%s' "
                               "AND versionart.art_id IS NULL "
                               "AND movieart.url NOT LIKE 'image://video%%'",
                               idVersion, NameOf(MEDIA::TYPE::VIDEO_VERSION).c_str(), idVersion,
                               NameOf(MEDIA::TYPE::VIDEO_VERSION).c_str(), dbId,
                               NameOf(MEDIA::TYPE::MOVIE).c_str()));

        m_pDS->exec(
            PrepareSQL("UPDATE videoversion SET isDefault=0 WHERE idVersion=%i", idOldVersion));
        m_pDS->exec(
            PrepareSQL("UPDATE videoversion SET isDefault=1 WHERE idVersion=%i", idVersion));

        // Swap art
        // media_id is idMovie for movies and idVersion for videoversions
        // Convert current movie art to videoversion art
        m_pDS->exec(PrepareSQL("UPDATE art SET media_type = '%s', media_id = %i "
                               "WHERE media_id = %i AND media_type = '%s'",
                               NameOf(MEDIA::TYPE::VIDEO_VERSION).c_str(), idOldVersion, dbId,
                               NameOf(MEDIA::TYPE::MOVIE).c_str()));
        // Convert selected version art to movie art
        m_pDS->exec(PrepareSQL("UPDATE art SET media_type = '%s', media_id = %i "
                               "WHERE media_id = %i AND media_type = '%s'",
                               NameOf(MEDIA::TYPE::MOVIE).c_str(), dbId, idVersion,
                               NameOf(MEDIA::TYPE::VIDEO_VERSION).c_str()));

        // Keep the movie's art of a type the new default version has none of. A frame of the
        // old default's file is swapped for one of the new default's, where one can be taken,
        // as none is taken for a movie listed as a folder of its versions. Other images taken
        // from the old file are left out.
        KODI::ART::Artwork art;
        KODI::ART::Artwork oldArt;
        if (GetArtForItem(dbId, MEDIA::TYPE::MOVIE, art) &&
            GetArtForItem(idOldVersion, MEDIA::TYPE::VIDEO_VERSION, oldArt))
        {
          CVideoInfoTag newDefault;
          GetFileInfo({}, newDefault, idFile);
          std::string newDefaultFile;
          if (CDVDFileInfo::CanExtract(CFileItem{newDefault.m_strFileNameAndPath, false}))
          {
            newDefaultFile = newDefault.m_strFileNameAndPath;
            if (URIUtils::IsStack(newDefaultFile))
              newDefaultFile = CStackDirectory::GetFirstStackedFile(newDefaultFile);
          }
          KODI::ART::Artwork missing;
          for (const auto& [type, url] : oldArt)
          {
            if (art.contains(type))
              continue;
            const std::string special{IMAGE_FILES::CImageFileURL(url).GetSpecialType()};
            if (special == "video" && !newDefaultFile.empty())
              missing.try_emplace(type, IMAGE_FILES::URLFromFile(newDefaultFile, special));
            else if (!special.starts_with("video"))
              missing.try_emplace(type, url);
          }
          SetArtForItem(dbId, MEDIA::TYPE::MOVIE, missing);
        }
      }
    }

    if (!inTransaction)
      CommitTransaction();

    if (itemType == VideoDbContentType::MOVIES)
    {
      if (idOldVersion == idVersion)
        CLog::LogF(LOGDEBUG, "Default version of movie id {} unchanged (version id {})", dbId,
                   idVersion);
      else
      {
        CLog::LogF(LOGDEBUG,
                   "Default version of movie id {} changed from version id {} to version id {}",
                   dbId, idOldVersion, idVersion);
        if (!inTransaction)
          AnnounceItemChanged(MEDIA::TYPE::MOVIE, dbId);
      }
    }

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for video {}", dbId);
    if (!inTransaction)
      RollbackTransaction();
  }
  return false;
}

bool CVideoDatabase::IsDefaultVideoVersion(int idVersion)
{
  if (!m_pDB || !m_pDS)
    return false;

  try
  {
    m_pDS->query(
        PrepareSQL("SELECT isDefault FROM videoversion WHERE idVersion = %i", idVersion));
    if (m_pDS->num_rows() > 0)
    {
      const bool isDefault{m_pDS->fv("isDefault").get_asBool()};
      m_pDS->close();
      return isDefault;
    }
    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for {}", idVersion);
  }

  return false;
}

bool CVideoDatabase::UnlinkVideoAsset(int idVersion,
                                      DeleteMovieHashAction hashAction /* = HASH_DELETE */)
{
  if (!m_pDB || !m_pDS)
    return false;

  if (IsDefaultVideoVersion(idVersion))
  {
    CLog::LogF(LOGDEBUG, "Version id {} is the default version of its media item - not removed",
               idVersion);
    return false;
  }

  const bool inTransaction{m_pDB->in_transaction()};

  try
  {
    if (!inTransaction)
      BeginTransaction();

    // the version's owner and file, for the path hash and the log
    m_pDS->query(PrepareSQL("SELECT vv.idFile, vv.idMedia, vv.media_type, path.strPath "
                            "FROM videoversion vv "
                            "JOIN files ON files.idFile=vv.idFile "
                            "JOIN path ON path.idPath=files.idPath "
                            "WHERE vv.idVersion=%i",
                            idVersion));
    int idFile{-1};
    int idMedia{-1};
    std::string mediaType;
    std::string path;
    if (!m_pDS->eof())
    {
      idFile = m_pDS->fv(0).get_asInt();
      idMedia = m_pDS->fv(1).get_asInt();
      mediaType = m_pDS->fv(2).get_asString();
      path = m_pDS->fv(3).get_asString();
    }
    m_pDS->close();

    if (hashAction == DeleteMovieHashAction::HASH_DELETE && !path.empty())
      InvalidatePathHash(path);

    // the file is kept, for the item made of it again (a video of its own, a refresh)
    ReleaseVersionState(idFile, idVersion);

    m_pDS->exec(PrepareSQL("DELETE FROM videoversion WHERE idVersion=%i", idVersion));

    CLog::LogF(LOGDEBUG, "Removed version id {} of {} id {} (file id {})", idVersion, mediaType,
               idMedia, idFile);

    if (!inTransaction)
      CommitTransaction();

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for {}", idVersion);
    if (!inTransaction)
      RollbackTransaction();
    return false;
  }
}

bool CVideoDatabase::RemoveVideoAsset(int idVersion)
{
  if (!m_pDB || !m_pDS)
    return false;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();

  const int idFile{
      GetDbId(PrepareSQL("SELECT idFile FROM videoversion WHERE idVersion = %i", idVersion))};
  const int idMovie{GetSingleValueInt(
      PrepareSQL("SELECT idMedia FROM videoversion WHERE idVersion = %i AND media_type = '%s'",
                 idVersion, NameOf(MEDIA::TYPE::MOVIE).c_str()))};
  const std::string filePath{GetSingleValue(
      PrepareSQL("SELECT filePath FROM videoversion WHERE idVersion = %i", idVersion))};
  // the file goes too once nothing else references it, as does the row of the path within it that
  // unlinking hands the version's state to
  bool removed{UnlinkVideoAsset(idVersion) && DeleteFile(idFile)};
  if (const int idPathFile{removed && !filePath.empty() ? GetFileId(filePath) : -1};
      idPathFile >= 0)
    removed = DeleteFile(idPathFile);
  if (!removed)
  {
    if (!inTransaction)
      RollbackTransaction();
    return false;
  }
  if (inTransaction)
    return true;
  if (!CommitTransaction())
    return false;

  if (idMovie > 0)
    AnnounceItemChanged(MEDIA::TYPE::MOVIE, idMovie);
  return true;
}

bool CVideoDatabase::CanAddVideoAsset(int idVersion)
{
  if (!IsDefaultVideoVersion(idVersion))
    return true;

  CFileItemList versions;
  GetVideoVersions(
      VideoDbContentType::MOVIES,
      GetSingleValueInt(
          PrepareSQL("SELECT idMedia FROM videoversion WHERE idVersion = %i AND media_type = '%s'",
                     idVersion, NameOf(MEDIA::TYPE::MOVIE).c_str())),
      versions, VideoAssetType::VERSION);
  return versions.Size() <= 1;
}

int CVideoDatabase::ConvertVersionToVideo(const CVideoInfoTag& movie, const CVideoInfoTag& version)
{
  if (!m_pDB || !m_pDS)
    return -1;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();

  // The version-level information (art, name, file, stream details) is captured and the version
  // recreated as a movie after it is unlinked, rather than its stored data being built up into one
  int idNewMovie{-1};
  ART::Artwork artwork;
  if (GetArtForAsset(version.m_iDbId, ArtFallbackOptions::PARENT, artwork) &&
      UnlinkVideoAsset(version.m_iDbId))
  {
    // All versions of a movie share its fields
    CVideoInfoTag details{movie};
    // Force a movie record creation - the parent movie is found otherwise.
    details.m_iDbId = -1;
    details.m_iFileId = version.m_iFileId;
    details.m_strFileNameAndPath = version.m_strFileNameAndPath;
    details.m_basePath = version.m_basePath;
    details.m_parentPathID = version.m_parentPathID;
    details.m_dateAdded = version.m_dateAdded;
    details.m_streamDetails = version.m_streamDetails;
    // Preserve the version name
    details.GetAssetInfo().Clear();
    details.GetAssetInfo().SetTitle(version.GetAssetInfo().GetTitle());

    std::vector<int> showIds;
    if (const int idMovie{SetDetailsForMovie(details, artwork)};
        idMovie >= 0 && idMovie != movie.m_iDbId && GetLinksToTvShow(movie.m_iDbId, showIds) &&
        (showIds.empty() || LinkMovieToTvshows(idMovie, showIds, false)))
      idNewMovie = idMovie;
  }

  if (idNewMovie < 0)
  {
    if (!inTransaction)
      RollbackTransaction();
    return -1;
  }
  if (!inTransaction)
    CommitTransaction();
  return idNewMovie;
}

CVideoDatabase::PlaylistRevertResult CVideoDatabase::RevertPlaylistsToDisc(
    const std::string& disc,
    const std::vector<DiscPlaylist>& playlists,
    std::vector<PlaylistRevert>& reverted)
{
  if (!m_pDB || !m_pDS)
    return PlaylistRevertResult::FAILED;

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();
  const auto fail{[this, inTransaction](PlaylistRevertResult result)
                  {
                    if (!inTransaction)
                      RollbackTransaction();
                    return result;
                  }};

  std::vector<int> moviesLosingExtras;
  for (const auto& it : playlists)
  {
    // An extra is the playlist, so it goes rather than falling back to the whole disc
    if (it.mediaType == VideoDbContentType::MOVIES && it.itemType == VideoAssetType::EXTRA)
    {
      if (!RemoveVideoAsset(it.idVersion >= 0
                                ? it.idVersion
                                : GetVideoVersionId(it.idFile, it.idMedia, MEDIA::TYPE::MOVIE)))
      {
        CLog::LogF(LOGERROR, "Failed to remove the extra of movie {} on playlist {}", it.idMedia,
                   it.playlist);
        return fail(PlaylistRevertResult::FAILED);
      }
      moviesLosingExtras.emplace_back(it.idMedia);
      continue;
    }

    const MEDIA::TYPE mediaType{it.mediaType == VideoDbContentType::EPISODES ? MEDIA::TYPE::EPISODE
                                                                             : MEDIA::TYPE::MOVIE};

    // The version holding the playlist, as a disc's versions share its file
    const std::string playlistPath{URIUtils::GetBlurayPlaylistPath(disc, it.playlist)};
    const int idVersion{it.idVersion >= 0 ? it.idVersion : GetVideoVersionIdByPath(playlistPath)};

    // The resume point belongs to the playlist, so it is not carried over.
    // An item already at the disc keeps its own, as SetFileForMedia() rewrites the row
    CVideoInfoTag discFile;
    const bool discInUse{GetFileInfo(disc, discFile)};
    const int newIdFile{SetFileForMedia(
        disc, it.mediaType, it.idMedia,
        FileRecord{.m_idFile = it.idFile,
                   .m_playCount = discInUse ? discFile.GetPlayCount() : -1,
                   .m_lastPlayed = discInUse ? discFile.m_lastPlayed : CDateTime{},
                   .m_dateAdded = discInUse ? discFile.m_dateAdded : it.dateAdded},
        idVersion)};
    if (newIdFile <= 0)
    {
      CLog::LogF(LOGERROR, "Failed to move {} {} off playlist {}", mediaType, it.idMedia,
                 it.playlist);
      return fail(PlaylistRevertResult::FAILED);
    }
    if (idVersion >= 0 && !ClearBookMarksOfFile(newIdFile, CBookmark::RESUME, idVersion))
      return fail(PlaylistRevertResult::FAILED);
    // Versions on one disc share its file, so it is the version that must have left the playlist
    if (it.mediaType == VideoDbContentType::MOVIES && idVersion >= 0 &&
        GetVideoVersionInfo(playlistPath).m_idVersion == idVersion)
    {
      CLog::LogF(LOGERROR, "Version {} is still on playlist {} after moving {} {} to file {}",
                 idVersion, it.playlist, mediaType, it.idMedia, newIdFile);
      return fail(PlaylistRevertResult::IN_USE);
    }

    CVideoInfoTag details;
    if (it.mediaType == VideoDbContentType::MOVIES)
    {
      if (!GetMovieInfo("", details, it.idMedia, -1, idVersion))
      {
        CLog::LogF(LOGERROR, "Failed to read version {} of movie {}", idVersion, it.idMedia);
        return fail(PlaylistRevertResult::FAILED);
      }
    }
    else
    {
      details = GetDetailsByTypeAndId(it.mediaType, it.idMedia);
      if (details.m_iDbId < 0)
      {
        CLog::LogF(LOGERROR, "Failed to read {} {}", mediaType, it.idMedia);
        return fail(PlaylistRevertResult::FAILED);
      }
    }

    CLog::LogF(LOGDEBUG, "{} {} moved from playlist {} to file {}", mediaType, it.idMedia,
               it.playlist, newIdFile);
    reverted.emplace_back(PlaylistRevert{.details = details,
                                         .oldIdFile = it.idFile,
                                         .playlist = it.playlist,
                                         .idVersion = idVersion});
  }

  if (inTransaction)
    return PlaylistRevertResult::DONE;
  if (!CommitTransaction())
  {
    CLog::LogF(LOGERROR, "Failed to commit the playlist reassignment");
    RollbackTransaction();
    return PlaylistRevertResult::FAILED;
  }

  for (const auto& r : reverted)
    AnnounceItemChanged(r.details.GetMediaType(), r.details.m_iDbId);
  for (const int idMovie : moviesLosingExtras)
    AnnounceItemChanged(MEDIA::TYPE::MOVIE, idMovie);
  return PlaylistRevertResult::DONE;
}

bool CVideoDatabase::PlayedItemMovesFile(const CFileItem& item)
{
  const CVideoInfoTag* tag{item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr};
  if (!tag || tag->m_iFileId < 0)
    return false; // No tag or file to update
  if (tag->m_iDbId < 0 && item.GetVideoContentType() != VideoDbContentType::UNKNOWN)
    return false; // No video db item to update
  return (URIUtils::IsBlurayPath(item.GetDynPath()) &&
          !URIUtils::IsStack(tag->m_strFileNameAndPath) &&
          tag->m_strFileNameAndPath != item.GetDynPath()) || // Bluray path to update
         // Playlist chosen by the user, or main title of a disc
         item.GetProperty(ITEM::PROPERTY::NEW_PLAYLIST_PATH).asBoolean(false) ||
         item.GetProperty(ITEM::PROPERTY::NEW_STACK_PATH).asBoolean(false); // Stack path to update
}

std::optional<CVideoDatabase::PlayedFileMove> CVideoDatabase::MoveFileOfPlayedItem(
    const CFileItem& item, const std::string& file)
{
  if (!m_pDB || !m_pDS)
    return {};

  if (!PlayedItemMovesFile(item))
    return {};

  const CVideoInfoTag* tag{item.GetVideoInfoTag()};

  // An asset played from its own row (eg. an extra) is identified by its version
  PlayedFileMove move{.mediaType = tag->GetMediaType(), .idMedia = tag->m_iDbId};
  if (move.mediaType == MEDIA::TYPE::VIDEO_VERSION)
  {
    move.mediaType = MEDIA::TYPE::MOVIE;
    move.idMedia = GetSingleValueInt(
        PrepareSQL("SELECT idMedia FROM videoversion WHERE idVersion = %i AND media_type = '%s'",
                   tag->m_iDbId, NameOf(MEDIA::TYPE::MOVIE).c_str()));
    if (move.idMedia <= 0)
      move.idMedia = -1;
  }

  const bool inTransaction{m_pDB->in_transaction()};
  if (!inTransaction)
    BeginTransaction();
  // tag->m_iFileId is the file originally played, which is not the movie's own file when it was a
  // version other than the default one
  // The version played is the one retargeted, as a disc's versions share its file
  const int newIdFile{SetFileForMedia(file, item.GetVideoContentType(), move.idMedia,
                                      FileRecord{.m_idFile = tag->m_iFileId,
                                                 .m_playCount = tag->GetPlayCount(),
                                                 .m_lastPlayed = tag->m_lastPlayed,
                                                 .m_dateAdded = tag->m_dateAdded},
                                      tag->GetAssetInfo().GetVersionId())};
  if (newIdFile <= 0)
  {
    if (!inTransaction)
      RollbackTransaction();
    return {};
  }
  if (!inTransaction)
    CommitTransaction();

  move.idFile = newIdFile;
  if (newIdFile != tag->m_iFileId)
    move.replacedIdFile = tag->m_iFileId;
  return move;
}

void CVideoDatabase::SetVideoVersion(int idVersion, int idVideoVersion)
{
  if (!m_pDB || !m_pDS)
    return;

  try
  {
    m_pDS->exec(PrepareSQL("UPDATE videoversion SET idType = %i WHERE idVersion = %i",
                           idVideoVersion, idVersion));
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for video {}", idVersion);
  }
}

bool CVideoDatabase::AddVideoAsset(VideoDbContentType itemType,
                                   int dbId,
                                   int idVideoAsset,
                                   VideoAssetType videoAssetType,
                                   CFileItem& item)
{
  if (!m_pDB || !m_pDS)
    return false;

  if (itemType != VideoDbContentType::MOVIES)
    return false;

  // The file may be the default version of another movie. A vfs path (disc playlist, archive
  // member) is that movie's only where its version has the path: the container is shared.
  if (const int idExisting{GetFileId(item.GetDynPath())}; idExisting >= 0)
  {
    const int idDefault{GetDbId(PrepareSQL(
        "SELECT idVersion FROM videoversion WHERE idFile = %i AND media_type = '%s' AND "
        "isDefault = 1 AND filePath = '%s'",
        idExisting, NameOf(MEDIA::TYPE::MOVIE).c_str(),
        GetVersionFilePath(item.GetDynPath()).c_str()))};
    const int idMovie{
        idDefault >= 0
            ? GetSingleValueInt(PrepareSQL("SELECT idMedia FROM videoversion WHERE idVersion = %i",
                                           idDefault))
            : -1};
    if (idMovie > 0 && idMovie != dbId)
      return CanAddVideoAsset(idDefault) &&
             ConvertVideoToVersion(itemType, idMovie, dbId, idVideoAsset, videoAssetType);
  }

  const bool inTransaction{m_pDB->in_transaction()};

  int idFile;
  if (item.HasVideoInfoTag())
  {
    // DynPath may contain a disc (eg. bluray://) path
    CVideoInfoTag* tag{item.GetVideoInfoTag()};
    idFile = AddOrUpdateFile(item.GetDynPath(), "",
                             FileRecord{
                                 .m_playCount = tag->GetPlayCount(),
                                 .m_lastPlayed = tag->m_lastPlayed,
                                 .m_dateAdded = tag->m_dateAdded,
                             },
                             FileExistsAction::ACTION_NONE, true);
    tag->m_iFileId = idFile;
  }
  else
    idFile = AddOrUpdateFile(item.GetPath(), "", {}, FileExistsAction::ACTION_NONE, true);
  if (idFile < 0)
    return false;

  try
  {
    if (!inTransaction)
      BeginTransaction();

    const std::string filePath{
        GetVersionFilePath(item.HasVideoInfoTag() ? item.GetDynPath() : item.GetPath())};

    if (!LinkVideoAsset(itemType, dbId, idFile, idVideoAsset, videoAssetType, filePath))
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }

    const int idVersion{GetDbId(PrepareSQL(
        "SELECT idVersion FROM videoversion WHERE idFile=%i AND idMedia=%i AND media_type='%s' "
        "AND filePath='%s'",
        idFile, dbId, NameOf(DatabaseUtils::MediaTypeFromVideoContentType(itemType)).c_str(),
        filePath.c_str()))};
    if (item.HasVideoInfoTag())
      item.GetVideoInfoTag()->GetAssetInfo().SetVersionId(idVersion);

    if (item.HasVideoInfoTag() && item.GetVideoInfoTag()->HasStreamDetails() &&
        !SetStreamDetailsForFileId(item.GetVideoInfoTag()->m_streamDetails, idFile, idVersion))
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }

    if (item.HasVideoInfoTag() && item.GetVideoInfoTag()->HasContentGeometry())
      SetContentGeometry(idFile, item.GetVideoInfoTag()->m_contentGeometry.Get());

    if (!SetArtForItem(idVersion, MEDIA::TYPE::VIDEO_VERSION, item.GetArt()))
    {
      if (!inTransaction)
        RollbackTransaction();
      return false;
    }

    if (!inTransaction)
      CommitTransaction();

    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for video {}", dbId);
    if (!inTransaction)
      RollbackTransaction();
    return false;
  }
}

VideoAssetInfo CVideoDatabase::GetVideoVersionInfo(const std::string& filenameAndPath)
{
  VideoAssetInfo info;

  info.m_idFile = GetFileId(filenameAndPath);
  if (info.m_idFile < 0)
    return info;

  if (!m_pDB || !m_pDS)
    return info;

  try
  {
    // the consumers manage movie assets; a vfs media path identifies the exact
    // version within a shared physical file
    std::string sql{PrepareSQL("SELECT videoversiontype.name,"
                               "  videoversiontype.id,"
                               "  videoversion.idMedia,"
                               "  videoversion.media_type,"
                               "  videoversion.itemType,"
                               "  videoversion.idVersion "
                               "FROM videoversion"
                               "  JOIN videoversiontype ON "
                               "    videoversiontype.id = videoversion.idType ")};
    if (IsVfsMediaPath(filenameAndPath))
      sql += PrepareSQL("WHERE videoversion.filePath = '%s' AND videoversion.media_type = '%s'",
                        filenameAndPath.c_str(), NameOf(MEDIA::TYPE::MOVIE).c_str());
    else
      sql += PrepareSQL("WHERE videoversion.idFile = %i AND videoversion.filePath = '' "
                        "AND videoversion.media_type = '%s'",
                        info.m_idFile, NameOf(MEDIA::TYPE::MOVIE).c_str());
    m_pDS->query(sql);

    if (m_pDS->num_rows() > 0)
    {
      info.m_assetTypeId = m_pDS->fv("id").get_asInt();
      info.m_assetTypeName = m_pDS->fv("name").get_asString();
      info.m_idMedia = m_pDS->fv("idMedia").get_asInt();
      info.m_mediaType = MediaTypeFromName(m_pDS->fv("media_type").get_asString());
      info.m_assetType = static_cast<VideoAssetType>(m_pDS->fv("itemType").get_asInt());
      info.m_idVersion = m_pDS->fv("idVersion").get_asInt();
    }

    m_pDS->close();
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed for {}", filenameAndPath);
  }

  return info;
}

int CVideoDatabase::GetVideoVersionId(int idFile, int idMedia, MEDIA::TYPE mediaType) const
{
  if (idFile < 0 || idMedia < 0 || mediaType == MEDIA::TYPE::NONE || !m_pDB)
    return -1;

  try
  {
    // local dataset: often called while m_pDS/m_pDS2 hold results being iterated
    const std::unique_ptr<Dataset> pDS{m_pDB->CreateDataset()};
    pDS->query(PrepareSQL("SELECT idVersion FROM videoversion WHERE idFile=%i AND idMedia=%i AND "
                          "media_type='%s'",
                          idFile, idMedia, NameOf(mediaType).c_str()));
    const int idVersion{pDS->eof() ? -1 : pDS->fv(0).get_asInt()};
    pDS->close();
    return idVersion;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}, {}, {}) failed", idFile, idMedia, NameOf(mediaType));
  }
  return -1;
}

int CVideoDatabase::GetVideoVersionIdByPath(const std::string& fileNameAndPath) const
{
  if (!m_pDB || !IsVfsMediaPath(fileNameAndPath))
    return -1;

  try
  {
    // local dataset: often called while m_pDS/m_pDS2 hold results being iterated
    // Shared playlists need the caller's media identity to resolve their version.
    const std::unique_ptr<Dataset> pDS{m_pDB->CreateDataset()};
    pDS->query(PrepareSQL("SELECT idVersion FROM videoversion WHERE filePath='%s'",
                          fileNameAndPath.c_str()));
    const int idVersion{pDS->num_rows() == 1 ? pDS->fv(0).get_asInt() : -1};
    pDS->close();
    return idVersion;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", CURL::GetRedacted(fileNameAndPath));
  }
  return -1;
}

int CVideoDatabase::GetVideoVersionIdOfItem(const CFileItem& item)
{
  const std::string& path{item.GetDynPath()};
  int idVersion{GetVideoVersionIdByPath(path)};
  const CVideoInfoTag* tag{item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr};
  if (idVersion < 0 && tag)
    idVersion = tag->GetAssetInfo().GetVersionId();
  if (idVersion < 0 && tag && tag->m_iDbId >= 0)
    idVersion = GetVideoVersionId(tag->m_iFileId >= 0 ? tag->m_iFileId : GetFileId(item),
                                  tag->m_iDbId, tag->GetMediaType());
  if (idVersion < 0 && !IsVfsMediaPath(path))
    idVersion = GetVideoVersionIdByFile(GetFileId(item));
  return idVersion;
}

int CVideoDatabase::GetVideoVersionIdByFile(int idFile) const
{
  if (idFile < 0 || !m_pDB)
    return -1;

  try
  {
    // local dataset: often called while m_pDS/m_pDS2 hold results being iterated
    // A version played by a path within the file (a disc playlist, an archive member) is not the
    // file, whose state stays its own
    const std::unique_ptr<Dataset> pDS{m_pDB->CreateDataset()};
    pDS->query(PrepareSQL("SELECT idVersion, filePath FROM videoversion WHERE idFile=%i", idFile));
    const int idVersion{
        pDS->num_rows() == 1 && pDS->fv(1).get_asString().empty() ? pDS->fv(0).get_asInt() : -1};
    pDS->close();
    return idVersion;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", idFile);
  }
  return -1;
}

int CVideoDatabase::AddVideoVersion(int idFile,
                                    int idMedia,
                                    MEDIA::TYPE mediaType,
                                    VideoAssetType assetType,
                                    int idType,
                                    bool isDefault,
                                    const std::string& filePath)
{
  m_pDS->exec(PrepareSQL(
      "INSERT INTO videoversion (idFile, idMedia, media_type, itemType, idType, filePath, "
      "isDefault) VALUES(%i, %i, '%s', %i, %i, '%s', %i)",
      idFile, idMedia, NameOf(mediaType).c_str(), assetType, idType, filePath.c_str(),
      isDefault ? 1 : 0));
  const int idVersion{static_cast<int>(m_pDS->lastinsertid())};

  // The only item on a file, played as the file itself, takes the state the file had before any
  // item was on it, as it did before versions owned it. An item sharing the file, or played by a
  // path within it, takes none of it, as that may be another's.
  if (filePath.empty() && GetSingleValueInt(PrepareSQL(
                              "SELECT COUNT(1) FROM videoversion WHERE idFile=%i", idFile)) == 1)
  {
    for (const char* table : {"bookmark", "streamdetails", "settings"})
      m_pDS->exec(PrepareSQL("UPDATE %s SET idVersion=%i WHERE idFile=%i AND idVersion IS NULL",
                             table, idVersion, idFile));
    m_pDS->exec(PrepareSQL("UPDATE videoversion SET "
                           "playCount=(SELECT playCount FROM files WHERE idFile=%i), "
                           "lastPlayed=(SELECT lastPlayed FROM files WHERE idFile=%i) "
                           "WHERE idVersion=%i",
                           idFile, idFile, idVersion));
  }

  // a disc playlist or archive member played before it entered the library has a files row of
  // its own, whose state becomes the version's
  if (!filePath.empty())
    AdoptPathState(filePath, idFile, idVersion);

  return idVersion;
}

std::string CVideoDatabase::GetStoragePath(const std::string& fileNameAndPath) const
{
  if (IsVfsMediaPath(fileNameAndPath))
  {
    if (!m_pDB)
      return fileNameAndPath;

    const std::unique_ptr<Dataset> pDS{m_pDB->CreateDataset()};
    pDS->query(PrepareSQL("SELECT 1 FROM videoversion WHERE filePath='%s' LIMIT 1",
                         fileNameAndPath.c_str()));
    const bool hasVersion{!pDS->eof()};
    pDS->close();
    if (!hasVersion)
      return fileNameAndPath;
  }
  return GetPhysicalPath(fileNameAndPath);
}

int CVideoDatabase::GetPlayedFileId(const std::string& fileAndPath,
                                    int idVersion,
                                    int idItemFile,
                                    bool add)
{
  if (IsVfsMediaPath(fileAndPath) && (idVersion >= 0 || idItemFile >= 0) &&
      GetStoragePath(fileAndPath) == fileAndPath)
  {
    if (idItemFile < 0)
      idItemFile =
          GetDbId(PrepareSQL("SELECT idFile FROM videoversion WHERE idVersion=%i", idVersion));
    if (idItemFile >= 0 && GetFileId(GetPhysicalPath(fileAndPath)) == idItemFile)
      return idItemFile;
  }
  return add ? AddFile(fileAndPath) : GetFileId(fileAndPath);
}

void CVideoDatabase::AdoptPathState(const std::string& filePath, int idFile, int idVersion)
{
  std::string path;
  std::string name;
  SplitPath(filePath, path, name);
  const int idPath{GetArchiveOrAliasPathId(path)};
  const int idPathFile{idPath < 0 ? -1
                                  : GetDbId(PrepareSQL("SELECT idFile FROM files WHERE idPath=%i "
                                                       "AND strFilename='%s'",
                                                       idPath, name.c_str()))};
  if (idPathFile < 0 || idPathFile == idFile)
    return;

  // what the version has of its own stays, the path's own state fills in the rest
  const auto hasNone{[this, idVersion, idPathFile](const char* table, const std::string& condition)
                     {
                       return GetSingleValueInt(PrepareSQL("SELECT COUNT(1) FROM %s WHERE "
                                                           "idVersion=%i AND idFile<>%i",
                                                           table, idVersion, idPathFile) +
                                                condition) == 0;
                     }};
  const auto take{
      [this, idFile, idVersion, idPathFile](const char* table, const std::string& condition)
      {
        m_pDS->exec(PrepareSQL("UPDATE %s SET idFile=%i, idVersion=%i WHERE idFile=%i", table,
                               idFile, idVersion, idPathFile) +
                    condition);
      }};
  const std::string resume{PrepareSQL(" AND type=%i", CBookmark::RESUME)};
  if (hasNone("bookmark", resume))
    take("bookmark", resume);
  take("bookmark", PrepareSQL(" AND type=%i", CBookmark::STANDARD));
  for (const char* table : {"streamdetails", "settings"})
  {
    if (hasNone(table, ""))
      take(table, "");
  }
  m_pDS->exec(PrepareSQL("UPDATE videoversion SET "
                         "playCount=(SELECT playCount FROM files WHERE idFile=%i), "
                         "lastPlayed=(SELECT lastPlayed FROM files WHERE idFile=%i) "
                         "WHERE idVersion=%i AND playCount IS NULL AND lastPlayed IS NULL",
                         idPathFile, idPathFile, idVersion));

  // what is left on the row goes with it
  DeleteFile(idPathFile);
}

void CVideoDatabase::ReleaseVersionState(int idFile, int idVersion)
{
  if (idVersion < 0)
    return;

  // A version played by a path within the file (a disc playlist, an archive member) hands its
  // state to a row of that path's own, as a path no version has keeps one, which AdoptPathState()
  // takes back for the item made of it again. The file's own state is the file's.
  if (const std::string filePath{GetSingleValue(
          PrepareSQL("SELECT filePath FROM videoversion WHERE idVersion=%i", idVersion))};
      !filePath.empty())
  {
    if (GetSingleValueInt(PrepareSQL("SELECT (SELECT COUNT(1) FROM bookmark WHERE idVersion=%i) + "
                                     "(SELECT COUNT(1) FROM settings WHERE idVersion=%i) + "
                                     "(SELECT COUNT(1) FROM videoversion WHERE idVersion=%i AND "
                                     "(playCount IS NOT NULL OR lastPlayed IS NOT NULL))",
                                     idVersion, idVersion, idVersion)) == 0)
      return;

    std::string path;
    std::string name;
    SplitPath(filePath, path, name);
    const int idPath{AddPath(path)};
    if (idPath < 0)
      return;
    int idPathFile{GetDbId(PrepareSQL("SELECT idFile FROM files WHERE idPath=%i AND "
                                      "strFilename='%s'",
                                      idPath, name.c_str()))};
    if (idPathFile < 0)
    {
      m_pDS->exec(PrepareSQL("INSERT INTO files (idFile, idPath, strFilename, playCount, "
                             "lastPlayed, dateAdded) "
                             "SELECT NULL, %i, '%s', vv.playCount, vv.lastPlayed, files.dateAdded "
                             "FROM videoversion vv JOIN files ON files.idFile = vv.idFile "
                             "WHERE vv.idVersion=%i",
                             idPath, name.c_str(), idVersion));
      idPathFile = static_cast<int>(m_pDS->lastinsertid());
    }
    for (const char* table : {"bookmark", "settings"})
      m_pDS->exec(PrepareSQL("UPDATE %s SET idFile=%i, idVersion=NULL WHERE idVersion=%i", table,
                             idPathFile, idVersion));
    return;
  }

  if (GetSingleValueInt(
          PrepareSQL("SELECT COUNT(1) FROM videoversion WHERE idFile = %i", idFile)) != 1)
    return;

  // one unowned row each, so the replacing version adopts this version's
  m_pDS->exec(PrepareSQL("DELETE FROM bookmark WHERE idFile=%i AND idVersion IS NULL AND type=%i",
                         idFile, CBookmark::RESUME));
  m_pDS->exec(PrepareSQL("UPDATE bookmark SET idVersion=NULL WHERE idVersion=%i", idVersion));
  m_pDS->exec(PrepareSQL("DELETE FROM settings WHERE idFile=%i AND idVersion IS NULL", idFile));
  m_pDS->exec(PrepareSQL("UPDATE settings SET idVersion=NULL WHERE idVersion=%i", idVersion));
}

bool CVideoDatabase::GetVideoVersionsNav(const std::string& strBaseDir,
                                         CFileItemList& items,
                                         VideoDbContentType idContent /* = UNKNOWN */,
                                         const Filter& /* filter = Filter() */)
{
  if (!m_pDB || !m_pDS)
    return false;

  if (idContent != VideoDbContentType::MOVIES)
    return false;

  CVideoDbUrl videoUrl;
  if (!videoUrl.FromString(strBaseDir))
    return false;

  try
  {
    m_pDS->query(PrepareSQL(
        "SELECT DISTINCT videoversiontype.name AS name,"
        "  videoversiontype.id AS id "
        "FROM videoversiontype"
        "  JOIN videoversion ON"
        "    videoversion.idType = videoversiontype.id "
        "WHERE name != '' AND owner IN (%i, %i) AND videoversiontype.itemType = %i",
        VideoAssetTypeOwner::SYSTEM, VideoAssetTypeOwner::USER, VideoAssetType::VERSION));

    while (!m_pDS->eof())
    {
      const int id{m_pDS->fv("id").get_asInt()};

      CVideoDbUrl itemUrl{videoUrl};
      itemUrl.AppendPath(StringUtils::Format("{}/", id));

      const auto item{std::make_shared<CFileItem>(itemUrl.ToString(), true)};
      item->SetLabel(m_pDS->fv("name").get_asString());
      auto tag{item->GetVideoInfoTag()};
      tag->SetMediaType(MEDIA::TYPE::VIDEO_VERSION);
      tag->m_iDbId = id;

      items.Add(item);
      m_pDS->next();
    }
    m_pDS->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::GetVideoVersionTypes(VideoDbContentType idContent,
                                          VideoAssetType assetType,
                                          CFileItemList& items)
{
  if (!m_pDB || !m_pDS)
    return false;

  if (idContent != VideoDbContentType::MOVIES)
    return false;

  try
  {
    // A name given to a version may suit another movie's, but one given to an extra is most
    // often that of the one extra, so only the built-in kinds of extra are offered
    m_pDS->query(
        PrepareSQL("SELECT name, id FROM videoversiontype WHERE name != '' AND itemType = %i "
                   "AND (owner = %i OR (owner = %i AND itemType = %i))",
                   assetType, VideoAssetTypeOwner::SYSTEM, VideoAssetTypeOwner::USER,
                   VideoAssetType::VERSION));

    while (!m_pDS->eof())
    {
      std::string name = m_pDS->fv("name").get_asString();
      int id = m_pDS->fv("id").get_asInt();

      const auto item{std::make_shared<CFileItem>(name)};
      item->GetVideoInfoTag()->SetMediaType(MEDIA::TYPE::VIDEO_VERSION);
      item->GetVideoInfoTag()->m_iDbId = id;
      item->GetVideoInfoTag()->GetAssetInfo().SetId(id);
      item->GetVideoInfoTag()->GetAssetInfo().SetTitle(name);
      item->GetVideoInfoTag()->m_strTitle = name;

      item->SetTitle(name);
      item->SetLabel(name);

      items.Add(item);
      m_pDS->next();
    }
    m_pDS->close();
    return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return false;
}

bool CVideoDatabase::IsValidVideoAssetType(int typeId,
                                           VideoDbContentType idContent,
                                           VideoAssetType assetType)
{
  if (!m_pDB)
    return false;

  if (idContent != VideoDbContentType::MOVIES)
    return false;

  const std::string query =
      PrepareSQL("SELECT 1 FROM videoversiontype "
                 "WHERE id = %i "
                 "AND name != '' "
                 "AND itemType = %i "
                 "AND owner IN (%i, %i)",
                 typeId, assetType, VideoAssetTypeOwner::SYSTEM, VideoAssetTypeOwner::USER);
  return GetSingleValueInt(query) == 1;
}

std::string CVideoDatabase::GetVideoVersionById(int id)
{
  if (!m_pDS2)
    return {};

  return GetSingleValue(PrepareSQL("SELECT name FROM videoversiontype WHERE id=%i", id), *m_pDS2);
}

int CVideoDatabase::GetVideoVersionByTitle(const std::string& title, VideoAssetType itemType) const
{
  if (!m_pDS2)
    return {};

  const std::string id{
      GetSingleValue(PrepareSQL("SELECT id FROM videoversiontype WHERE name='%s' AND itemType=%i",
                                title.c_str(), itemType),
                     *m_pDS2)};

  return id.empty() ? -1 : std::stoi(id);
}

bool CVideoDatabase::SetVideoVersionDefaultArt(int dbId, int idFrom, MEDIA::TYPE mediaType)
{
  KODI::ART::Artwork art;
  if (GetArtForItem(idFrom, mediaType, art))
  {
    return std::ranges::all_of(art,
                               [this, dbId](const auto& artdetails)
                               {
                                 const auto& [arttype, arturl] = artdetails;
                                 return SetArtForItem(dbId, MEDIA::TYPE::VIDEO_VERSION, arttype,
                                                      arturl);
                               });
  }
  return false;
}

std::vector<std::string> CVideoDatabase::GetUsedImages(
    const std::vector<std::string>& imagesToCheck)
{
  try
  {
    if (!m_pDB || !m_pDS)
      return imagesToCheck;

    if (imagesToCheck.empty())
      return {};

    int artworkLevel = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
        CSettings::SETTING_VIDEOLIBRARY_ARTWORK_LEVEL);
    if (artworkLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_NONE)
    {
      return {};
    }

    // first check the art table

    std::string sql = "SELECT DISTINCT url FROM art WHERE url IN (";
    for (const auto& image : imagesToCheck)
    {
      sql += PrepareSQL("'%s',", image.c_str());
    }
    sql.pop_back(); // remove last ','
    sql += ")";

    // add arttype filters if not set to "Maximum"
    if (artworkLevel != CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_ALL)
    {
      static std::array<std::string, 7> mediatypes = {
          NameOf(MEDIA::TYPE::EPISODE),          NameOf(MEDIA::TYPE::TV_SHOW),
          NameOf(MEDIA::TYPE::SEASON),           NameOf(MEDIA::TYPE::MOVIE),
          NameOf(MEDIA::TYPE::VIDEO_COLLECTION), NameOf(MEDIA::TYPE::MUSIC_VIDEO),
          NameOf(MEDIA::TYPE::VIDEO_VERSION)};

      std::string arttypeSQL;
      for (const auto& mediatype : mediatypes)
      {
        const auto& arttypes = CVideoThumbLoader::GetArtTypes(mediatype);
        if (arttypes.empty())
          continue;

        if (!arttypeSQL.empty())
          arttypeSQL += ") OR ";
        arttypeSQL += PrepareSQL("media_type = '%s' AND (", mediatype.c_str());
        bool workingNext = false;
        for (const auto& arttype : arttypes)
        {
          if (workingNext)
            arttypeSQL += " OR ";
          workingNext = true;
          if (artworkLevel == CSettings::VIDEOLIBRARY_ARTWORK_LEVEL_BASIC)
          {
            // for basic match exact artwork type
            arttypeSQL += PrepareSQL("type = '%s'", arttype.c_str());
          }
          else
          {
            // otherwise check for arttype 'families', like fanart, fanart1, fanart13;
            // still avoid most "happens to start with" like fanartstuff
            arttypeSQL +=
                PrepareSQL("type BETWEEN '%s' AND '%s999'", arttype.c_str(), arttype.c_str());
          }
        }
      }

      if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_VIDEOLIBRARY_ACTORTHUMBS))
      {
        if (!arttypeSQL.empty())
          arttypeSQL += ") OR ";
        arttypeSQL += "media_type = 'actor'";
      }

      if (!arttypeSQL.empty())
        sql += " AND (" + arttypeSQL + ")";
    }

    std::vector<std::string> result;
    if (m_pDS->query(sql))
    {
      while (!m_pDS->eof())
      {
        result.emplace_back(m_pDS->fv(0).get_asString());
        m_pDS->next();
      }
      m_pDS->close();
    }

    // then check any chapter thumbnails against path and file tables

    if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
            CSettings::SETTING_MYVIDEOS_EXTRACTCHAPTERTHUMBS))
    {
      std::vector<std::string> foundVideoFiles;
      for (const auto& image : imagesToCheck)
      {
        auto imageFile = IMAGE_FILES::CImageFileURL(image);
        if (imageFile.GetSpecialType() == "video" && !imageFile.GetOption("chapter").empty())
        {
          const auto& target = imageFile.GetTargetFile();
          const auto quickFind = std::ranges::find(foundVideoFiles, target);
          if (quickFind != foundVideoFiles.end())
          {
            result.emplace_back(image);
          }
          else
          {
            int fileId = GetFileId(target);
            if (fileId != -1)
            {
              result.emplace_back(image);
              foundVideoFiles.emplace_back(target);
            }
          }
        }
      }
    }

    return result;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "failed");
  }
  return {};
}

void CVideoDatabase::SetTrailerForMovie(int idMovie, const std::string& trailer)
{
  if (SetSingleValue(VideoDbContentType::MOVIES, idMovie, VIDEODB_ID_TRAILER, trailer))
    AnnounceItemChanged(MEDIA::TYPE::MOVIE, idMovie);
}
