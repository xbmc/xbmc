/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "VideoDatabase.h"
#include "dbwrappers/dataset.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>

namespace
{
namespace fs = std::filesystem;

constexpr const char* HAS_HISTORY =
    "(f.playCount > 0 OR LENGTH(f.lastPlayed) > 0 OR b.idBookmark IS NOT NULL)";
constexpr const char* IN_LIBRARY = "(EXISTS (SELECT 1 FROM movie WHERE idFile=f.idFile) OR "
                                   "EXISTS (SELECT 1 FROM episode WHERE idFile=f.idFile) OR "
                                   "EXISTS (SELECT 1 FROM musicvideo WHERE idFile=f.idFile) OR "
                                   "EXISTS (SELECT 1 FROM videoversion WHERE idFile=f.idFile))";
constexpr const char* FILES = "FROM path p JOIN files f ON p.idPath=f.idPath "
                              "LEFT JOIN bookmark b ON b.idFile=f.idFile AND b.type=1 ";

bool SeparateFolders(const std::string& source, const std::string& destination)
{
  return CVideoDatabase::IsPlaybackHistoryFolder(source) &&
         CVideoDatabase::IsPlaybackHistoryFolder(destination) && URIUtils::HasSlashAtEnd(source) &&
         URIUtils::HasSlashAtEnd(destination) && !source.starts_with(destination) &&
         !destination.starts_with(source);
}

fs::path NativePath(const std::string& path)
{
  return std::u8string{reinterpret_cast<const char8_t*>(path.data()), path.size()};
}

// Only list folders needed by recorded names. A successful stat alone need not mean
// that the spelling matches, e.g. on a case-insensitive USB drive.
class CDestinationFiles
{
public:
  explicit CDestinationFiles(const std::string& root) : m_root(NativePath(root)) {}

  bool Contains(const std::string& relative)
  {
    fs::path folder{m_root};
    const fs::path path{NativePath(relative)};
    if (path.has_root_path() || path.filename().empty())
      return false;

    for (const auto& component : path)
    {
      auto [it, inserted] = m_entries.try_emplace(folder);
      if (inserted)
      {
        std::error_code ec;
        for (fs::directory_iterator entry{folder, ec}; !ec && entry != fs::directory_iterator{};
             entry.increment(ec))
        {
          std::error_code error;
          const auto status{entry->symlink_status(error)};
          if (fs::is_directory(status) || fs::is_regular_file(status))
            it->second.emplace(entry->path().filename(), fs::is_directory(status));
        }
        if (ec)
          it->second.clear();
      }
      const auto found{it->second.find(component)};
      if (found == it->second.end())
        return false;
      folder /= component;
      if (!found->second)
        return folder == m_root / path;
    }
    return false;
  }

private:
  fs::path m_root;
  std::map<fs::path, std::map<fs::path, bool>> m_entries;
};
} // unnamed namespace

bool CVideoDatabase::IsPlaybackHistoryFolder(const std::string& path)
{
  return (URIUtils::IsAbsolutePOSIXPath(path) && !path.starts_with("//")) ||
         (URIUtils::IsDOSPath(path) && path.size() >= 3 && path[1] == ':' &&
          (path[2] == '\\' || path[2] == '/'));
}

std::optional<std::set<std::string>> CVideoDatabase::GetPlaybackHistoryRoots(
    const std::string& destination)
{
  std::set<std::string> roots;
  try
  {
    if (!ResultQuery(PrepareSQL("SELECT DISTINCT p.strPath %sWHERE %s AND NOT %s", FILES,
                                HAS_HISTORY, IN_LIBRARY)))
      return {};

    while (!m_pDS->eof())
    {
      std::string path{m_pDS->fv(0).get_asString()};
      while (SeparateFolders(path, destination) && roots.insert(path).second)
        path = URIUtils::GetParentPath(path);
      m_pDS->next();
    }
    m_pDS->close();
    return roots;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed to list folders with playback history");
    return {};
  }
}

std::optional<CVideoDatabase::PlaybackHistoryPlan> CVideoDatabase::PreviewPlaybackHistory(
    const std::string& source, const std::string& destination)
{
  if (!SeparateFolders(source, destination) || !m_pDB)
    return {};

  PlaybackHistoryPlan plan;
  plan.source = source;
  plan.destination = destination;
  try
  {
    const std::unique_ptr<dbiplus::Dataset> rows{m_pDB->CreateDataset()};
    if (!rows->query(PrepareSQL("SELECT p.strPath, f.strFilename, f.idFile, %s, %s %s"
                                "WHERE SUBSTR(p.strPath,1,%i)='%s'",
                                HAS_HISTORY, IN_LIBRARY, FILES,
                                static_cast<int>(StringUtils::utf8_strlen(source)),
                                source.c_str())))
      return {};

    // Neither the path/name pair nor the resume bookmark is unique in the schema.
    std::map<std::string, int> candidates;
    for (; !rows->eof(); rows->next())
    {
      const std::string path{rows->fv(0).get_asString()};
      const std::string name{rows->fv(1).get_asString()};
      if (!path.starts_with(source) || name.find_first_of("/\\") != std::string::npos)
        continue;

      const int id{rows->fv(3).get_asInt() && !rows->fv(4).get_asInt() ? rows->fv(2).get_asInt()
                                                                       : 0};
      auto [it, inserted] = candidates.emplace(path.substr(source.size()) + name, id);
      if (!inserted && (it->second || id))
        it->second = -1;
    }
    rows->close();

    CDestinationFiles files{destination};
    for (const auto& [relative, id] : candidates)
    {
      if (!id)
        continue;
      const std::string target{destination + relative};
      if (id < 0 || !files.Contains(relative) || !KODI::VIDEO::IsVideo(CFileItem(target, false)))
      {
        ++plan.skipped;
        continue;
      }

      std::string folder;
      std::string filename;
      SplitPath(target, folder, filename);
      if (!rows->query(PrepareSQL(
              "SELECT p.strPath, f.strFilename, %s, %s FROM path p "
              "LEFT JOIN files f ON p.idPath=f.idPath AND f.strFilename='%s' "
              "LEFT JOIN bookmark b ON b.idFile=f.idFile AND b.type=1 WHERE p.strPath='%s'",
              HAS_HISTORY, IN_LIBRARY, filename.c_str(), folder.c_str())))
        return {};

      if (rows->num_rows() > 1 ||
          (!rows->eof() && (rows->fv(0).get_asString() != folder || rows->fv(3).get_asInt() ||
                            (!rows->fv(1).get_isNull() && rows->fv(1).get_asString() != filename))))
        ++plan.skipped;
      else if (!rows->eof() && rows->fv(2).get_asInt())
        ++plan.conflicts;
      else
        plan.matches.emplace(target, id);
      rows->close();
    }
    return plan;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed to match playback history");
    return {};
  }
}

bool CVideoDatabase::CopyPlaybackHistory(int sourceId, const std::string& target)
{
  const int id{AddFile(target)};
  if (id < 0 || id == sourceId ||
      !ResultQuery(
          PrepareSQL("SELECT playCount, lastPlayed FROM files WHERE idFile=%i", sourceId)) ||
      m_pDS->eof())
    return false;

  // SetPlayCount supplies today's date if none was recorded and announces before commit.
  const std::string count{m_pDS->fv(0).get_isNull() ? "NULL"
                                                    : std::to_string(m_pDS->fv(0).get_asInt())};
  const std::string date{
      m_pDS->fv(1).get_isNull() ? "NULL" : PrepareSQL("'%s'", m_pDS->fv(1).get_asString().c_str())};
  m_pDS->close();

  return ExecuteQuery("UPDATE files SET playCount=" + count + ", lastPlayed=" + date +
                      " WHERE idFile=" + std::to_string(id)) &&
         ExecuteQuery(
             PrepareSQL("INSERT INTO bookmark "
                        "(idFile,timeInSeconds,totalTimeInSeconds,player,playerState,type) "
                        "SELECT %i,timeInSeconds,totalTimeInSeconds,player,playerState,type "
                        "FROM bookmark WHERE idFile=%i AND type=1",
                        id, sourceId));
}

bool CVideoDatabase::RestorePlaybackHistory(const PlaybackHistoryPlan& plan)
{
  if (plan.matches.empty() || InTransaction() || !BeginTransaction())
    return false;

  try
  {
    const auto current{PreviewPlaybackHistory(plan.source, plan.destination)};
    if (current && current->matches == plan.matches &&
        std::ranges::all_of(plan.matches, [this](const auto& match)
                            { return CopyPlaybackHistory(match.second, match.first); }) &&
        CommitTransaction())
      return true;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed to restore playback history");
  }
  RollbackTransaction();
  return false;
}
