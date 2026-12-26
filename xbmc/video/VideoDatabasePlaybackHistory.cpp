/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "URL.h"
#include "VideoDatabase.h"
#include "dbwrappers/dataset.h"
#include "filesystem/SpecialProtocol.h"
#include "playlists/PlayListFileItemClassify.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef TARGET_WINDOWS
#include "platform/win32/CharsetConverter.h"
#include "platform/win32/WIN32Util.h"
#endif

#ifdef TARGET_DARWIN_EMBEDDED
#include <cerrno>

#include <dirent.h>
#include <sys/stat.h>
#else
#include <filesystem>
#endif

namespace
{
constexpr const char* HAS_HISTORY =
    "(f.playCount > 0 OR LENGTH(f.lastPlayed) > 0 OR b.idBookmark IS NOT NULL)";
constexpr const char* FILES = "FROM path p JOIN files f ON p.idPath=f.idPath "
                              "LEFT JOIN bookmark b ON b.idFile=f.idFile AND b.type=1 ";

std::string InLibrary(std::string_view fileIds = "f.idFile", std::string_view lock = "")
{
  // MySQL's FOR UPDATE applies only to the query block that contains it.
  return StringUtils::Format("(EXISTS (SELECT 1 FROM movie WHERE idFile IN ({0}){1}) OR "
                             "EXISTS (SELECT 1 FROM episode WHERE idFile IN ({0}){1}) OR "
                             "EXISTS (SELECT 1 FROM musicvideo WHERE idFile IN ({0}){1}) OR "
                             "EXISTS (SELECT 1 FROM videoversion WHERE idFile IN ({0}){1}))",
                             fileIds, lock);
}

bool SeparateFolders(const std::string& source, const std::string& destination)
{
  return CVideoDatabase::IsPlaybackHistoryFolder(source) &&
         CVideoDatabase::IsPlaybackHistoryFolder(destination) && URIUtils::HasSlashAtEnd(source) &&
         URIUtils::HasSlashAtEnd(destination) && !source.starts_with(destination) &&
         !destination.starts_with(source);
}

// Only list folders needed by recorded names. A successful stat alone need not mean
// that the spelling matches, e.g. on a case-insensitive USB drive.
class CDestinationFiles
{
public:
  explicit CDestinationFiles(const std::string& root) : m_root(root) {}

  bool ContainsVideo(std::string_view relative, const std::function<bool()>& cancelled = {})
  {
    std::string folder{m_root};
    const std::string_view separators{URIUtils::IsDOSPath(m_root) ? "/\\" : "/"};
    while (!relative.empty())
    {
      const auto end{relative.find_first_of(separators)};
      const auto name{relative.substr(0, end)};
      if (name.empty() || name == "." || name == "..")
        return false;

      auto [it, inserted] = m_directories.try_emplace(folder);
      auto& directory{it->second};
      if (inserted && !Load(folder, directory, cancelled))
        return false;

      const auto found{directory.entries.find(name)};
      if (found == directory.entries.end())
        return false;

      // Files reverses each item separately. A file-specific alias can win over its folder.
      for (const auto& [shown, opened] : directory.substitutions)
      {
        const std::string item{found->second ? found->first + "/" : found->first};
        if (URIUtils::SubstitutePath(URIUtils::AddFileToFolder(opened, item), true) !=
            URIUtils::AddFileToFolder(shown, item))
          return false;
      }

      if (end == std::string_view::npos)
      {
        if (found->second)
          return false;
        const CFileItem item{folder + found->first, false};
        // Kodi treats .001 as RAR even when no add-on expands the split video.
        const auto types{item.IsType(".001") ? FileFolderType::ONCLICK
                                             : FileFolderType::MASK_ONCLICK};
        return KODI::VIDEO::IsVideo(item) &&
               (KODI::PLAYLIST::IsPlayList(item) || !item.IsFileFolder(types));
      }
      if (!found->second)
        return false;
      folder += relative.substr(0, end + 1);
      relative.remove_prefix(end + 1);
    }
    return false;
  }

private:
  using Entries = std::map<std::string, bool, std::less<>>;

  struct Directory
  {
    Entries entries;
    std::vector<std::pair<std::string, std::string>> substitutions;
  };

  static bool Load(std::string folder, Directory& directory, const std::function<bool()>& cancelled)
  {
    // A special:// listing opens the translated folder through CDirectory again.
    // Bound the chain because substitutions can lead back to the same special path.
    constexpr int MAX_SUBSTITUTIONS{8};
    for (int i = 0; i < MAX_SUBSTITUTIONS; ++i)
    {
      const std::string substituted{URIUtils::SubstitutePath(folder)};
      if (substituted == folder)
        return List(folder, directory.entries, cancelled);

      const std::string opened{CURL{substituted}.Get()};
      if (opened != folder)
      {
        if (URIUtils::AppendSlash(URIUtils::SubstitutePath(opened, true)) != folder)
          return false;
        directory.substitutions.emplace_back(folder, opened);
      }

      const bool special{URIUtils::IsSpecial(opened)};
      folder = special ? CSpecialProtocol::TranslatePath(opened) : opened;
      if (!CVideoDatabase::IsPlaybackHistoryFolder(folder))
        return false;
      URIUtils::AddSlashAtEnd(folder);
      if (!special)
        return List(folder, directory.entries, cancelled);
    }
    return false;
  }

  // Skip symbolic links and Windows junctions because they can lead outside the selected folder.
  // A missing name is a skip. An incomplete listing must abort the whole operation.
  static bool List(const std::string& folder,
                   Entries& entries,
                   const std::function<bool()>& cancelled)
  {
#ifdef TARGET_DARWIN_EMBEDDED
    // std::filesystem requires iOS and tvOS 13. Kodi also supports version 12.
    const std::unique_ptr<DIR, int (*)(DIR*)> dir{opendir(folder.c_str()), closedir};
    if (!dir)
      throw std::system_error(errno, std::generic_category());
    while (true)
    {
      errno = 0;
      const auto* entry = readdir(dir.get());
      if (!entry)
      {
        if (errno)
          throw std::system_error(errno, std::generic_category());
        return true;
      }
      if (cancelled && cancelled())
        return false;

      const std::string name{entry->d_name};
      if (name == "." || name == "..")
        continue;
      struct stat status{};
      if (lstat((folder + name).c_str(), &status) != 0)
        throw std::system_error(errno, std::generic_category());
      if (S_ISDIR(status.st_mode) || S_ISREG(status.st_mode))
        entries.emplace(name, S_ISDIR(status.st_mode));
    }
#else
    namespace fs = std::filesystem;
#ifdef TARGET_WINDOWS
    const std::wstring path{CWIN32Util::ConvertPathToWin32Form(folder)};
#else
    const std::u8string path{reinterpret_cast<const char8_t*>(folder.data()), folder.size()};
#endif
    for (const auto& entry : fs::directory_iterator{path})
    {
      if (cancelled && cancelled())
        return false;
      const auto status{entry.symlink_status()};
      if (fs::is_directory(status) || fs::is_regular_file(status))
      {
#ifdef TARGET_WINDOWS
        // Like the Files view, skip names that cannot be converted to UTF-8.
        auto name{KODI::PLATFORM::WINDOWS::FromW(entry.path().filename().native())};
#else
        auto name{entry.path().filename().string()};
#endif
        if (!name.empty())
          entries.emplace(std::move(name), fs::is_directory(status));
      }
    }
    return true;
#endif
  }

  const std::string m_root;
  std::map<std::string, Directory> m_directories;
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
    if (!ResultQuery(PrepareSQL("SELECT DISTINCT p.strPath %sWHERE %s "
                                "AND LENGTH(f.strFilename) > 0 AND NOT %s",
                                FILES, HAS_HISTORY, InLibrary().c_str())))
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
    const std::string& source,
    const std::string& destination,
    const std::function<bool()>& cancelled)
{
  try
  {
    CDestinationFiles files{destination};
    return MatchPlaybackHistory(
        source, destination, [&](const std::string& relative)
        { return files.ContainsVideo(relative, cancelled); }, cancelled);
  }
  catch (const std::system_error& error)
  {
    CLog::LogF(LOGERROR, "Cannot read playback history destination: {}", error.code().message());
    return {};
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed to match playback history");
    return {};
  }
}

std::optional<CVideoDatabase::PlaybackHistoryPlan> CVideoDatabase::MatchPlaybackHistory(
    const std::string& source,
    const std::string& destination,
    const std::function<bool(const std::string&)>& hasFile,
    const std::function<bool()>& cancelled)
{
  if (!SeparateFolders(source, destination) || !m_pDB || (cancelled && cancelled()))
    return {};

  PlaybackHistoryPlan plan;
  plan.source = source;
  plan.destination = destination;
  const std::string inLibrary{InLibrary()};
  const std::unique_ptr<dbiplus::Dataset> rows{m_pDB->CreateDataset()};
  if (!rows->query(PrepareSQL("SELECT p.strPath, f.strFilename, f.idFile, %s, %s %s"
                              "WHERE SUBSTR(p.strPath,1,%i)='%s'",
                              HAS_HISTORY, inLibrary.c_str(), FILES,
                              static_cast<int>(StringUtils::utf8_strlen(source)), source.c_str())))
    return {};

  // Neither the path/name pair nor the resume bookmark is unique in the schema.
  std::map<std::string, int> candidates;
  std::set<std::string> unsupported;
  const bool sourceDOS{URIUtils::IsDOSPath(source)};
  const bool destinationDOS{URIUtils::IsDOSPath(destination)};
  for (; !rows->eof(); rows->next())
  {
    if (cancelled && cancelled())
      return {};
    const std::string path{rows->fv(0).get_asString()};
    const std::string name{rows->fv(1).get_asString()};
    // Marking a folder watched stores a row without a file name.
    if (name.empty() || !path.starts_with(source))
      continue;

    // Zero means no history. A negative id counts history we cannot copy as skipped.
    const int id{!rows->fv(3).get_asInt()  ? 0
                 : rows->fv(4).get_asInt() ? -1
                                           : rows->fv(2).get_asInt()};
    // Stacks store whole URLs. A literal POSIX backslash cannot be part of a Windows folder name.
    if (name.find_first_of("/\\") != std::string::npos ||
        (destinationDOS && !sourceDOS && path.find('\\', source.size()) != std::string::npos))
    {
      if (id)
        unsupported.insert(path + name);
      continue;
    }

    // Use the destination's separators before checking for duplicate paths and existing history.
    std::string relative{path.substr(source.size()) + name};
    if (destinationDOS)
      StringUtils::Replace(relative, '/', '\\');
    else if (sourceDOS)
      StringUtils::Replace(relative, '\\', '/');

    auto [it, inserted] = candidates.emplace(std::move(relative), id);
    if (!inserted && (it->second || id))
      it->second = -1;
  }
  rows->close();
  plan.skipped = unsupported.size();

  for (const auto& [relative, id] : candidates)
  {
    if (cancelled && cancelled())
      return {};
    if (!id)
      continue;
    const std::string target{destination + relative};
    if (id < 0 || !hasFile(relative))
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
            HAS_HISTORY, inLibrary.c_str(), filename.c_str(), folder.c_str())))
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
  if (cancelled && cancelled())
    return {};
  return plan;
}

struct CVideoDatabase::PlaybackHistoryCopy
{
  const std::string& target;
  int sourceId;
  CDateTime dateAdded;
  int playCount{0};
  std::unique_ptr<CBookmark> resume{};
};

bool CVideoDatabase::CopyPlaybackHistory(PlaybackHistoryCopy& copy)
{
  const int id{AddFile(copy.target, {}, copy.dateAdded)};
  if (id < 0 || id == copy.sourceId)
    return false;

  // SQLite already holds the write lock. On MySQL, read the current destination by name
  // in case another client created, played or scanned it after the transaction's snapshot.
  std::string folder;
  std::string filename;
  SplitPath(copy.target, folder, filename);
  const char* lock = m_sqlite ? "" : " FOR UPDATE";
  // A concurrent scan can add either file to the library after the rematch.
  const std::string inLibrary{InLibrary(PrepareSQL("%i,%i", copy.sourceId, id), lock)};
  const std::string query{
      PrepareSQL("SELECT src.playCount, src.lastPlayed, resume.idBookmark, f.idFile, %s, %s, "
                 "resume.timeInSeconds, resume.totalTimeInSeconds %s"
                 "JOIN files src ON src.idFile=%i "
                 "LEFT JOIN bookmark resume ON resume.idFile=src.idFile AND resume.type=1 "
                 "WHERE p.strPath='%s' AND f.strFilename='%s'%s",
                 HAS_HISTORY, inLibrary.c_str(), FILES, copy.sourceId, folder.c_str(),
                 filename.c_str(), lock)};
  if (!m_pDS->query(query) || m_pDS->num_rows() != 1 || m_pDS->fv(3).get_asInt() != id ||
      m_pDS->fv(4).get_asInt() || m_pDS->fv(5).get_asInt())
    return false;

  // MySQL reports zero changed rows for a resume-only file with no count or date to copy.
  copy.playCount = m_pDS->fv(0).get_asInt();
  const bool hasPlayback{copy.playCount > 0 || !m_pDS->fv(1).get_asString().empty()};
  const bool hasResume{!m_pDS->fv(2).get_isNull()};
  if (hasResume && m_announceFileChanges)
  {
    copy.resume = std::make_unique<CBookmark>();
    copy.resume->timeInSeconds = m_pDS->fv(6).get_asDouble();
    copy.resume->totalTimeInSeconds = m_pDS->fv(7).get_asDouble();
  }

  // SetPlayCount supplies today's date if none was recorded and announces before commit.
  const std::string count{m_pDS->fv(0).get_isNull() ? "NULL" : std::to_string(copy.playCount)};
  const std::string date{
      m_pDS->fv(1).get_isNull() ? "NULL" : PrepareSQL("'%s'", m_pDS->fv(1).get_asString().c_str())};
  m_pDS->close();

  const auto writeOne = [this](const std::string& sql)
  {
    return ExecuteQuery(sql) &&
           GetSingleValueInt(m_sqlite ? "SELECT changes()" : "SELECT ROW_COUNT()") == 1;
  };

  // READ COMMITTED allows a scan to insert a library row even after the locking read.
  if (hasPlayback &&
      !writeOne("UPDATE files SET playCount=" + count + ", lastPlayed=" + date +
                PrepareSQL(" WHERE idFile=%i AND COALESCE(playCount,0)<=0 "
                           "AND COALESCE(LENGTH(lastPlayed),0)=0 "
                           "AND NOT EXISTS (SELECT 1 FROM bookmark WHERE idFile=%i AND type=1) "
                           "AND NOT %s",
                           id, id, inLibrary.c_str())))
    return false;

  if (!hasResume)
    return hasPlayback;

  // MySQL disallows a subquery on the INSERT target. An anti-join excludes existing resumes.
  return writeOne(PrepareSQL(
      "INSERT INTO bookmark (idFile,timeInSeconds,totalTimeInSeconds,player,playerState,type) "
      "SELECT %i,src.timeInSeconds,src.totalTimeInSeconds,src.player,src.playerState,src.type "
      "FROM bookmark src LEFT JOIN bookmark dst ON dst.idFile=%i AND dst.type=1 "
      "WHERE src.idFile=%i AND src.type=1 AND dst.idBookmark IS NULL AND NOT %s",
      id, id, copy.sourceId, inLibrary.c_str()));
}

bool CVideoDatabase::RestorePlaybackHistory(const PlaybackHistoryPlan& plan)
{
  if (plan.matches.empty() || InTransaction() || !SeparateFolders(plan.source, plan.destination))
    return false;

  bool committed{false};
  std::vector<PlaybackHistoryCopy> copies;
  try
  {
    // Directory enumeration and file timestamps can block on removable media. Finish both
    // before taking the database write lock, then recheck the confirmed rows under the lock.
    CDestinationFiles files{plan.destination};
    copies.reserve(plan.matches.size());
    for (const auto& [target, id] : plan.matches)
    {
      if (!target.starts_with(plan.destination) ||
          !files.ContainsVideo(target.substr(plan.destination.size())))
        return false;
      copies.push_back({target, id, GetDateAdded(target)});
    }

    if (BeginTransaction())
    {
      const auto current{
          MatchPlaybackHistory(plan.source, plan.destination, [&](const std::string& relative)
                               { return plan.matches.contains(plan.destination + relative); }, {})};
      bool success{current && current->matches == plan.matches};
      for (auto& copy : copies)
      {
        if (!success)
          break;
        success = CopyPlaybackHistory(copy);
      }
      committed = success && CommitTransaction();
    }
  }
  catch (const std::system_error& error)
  {
    CLog::LogF(LOGERROR, "Cannot read playback history destination: {}", error.code().message());
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "Failed to restore playback history");
  }
  if (!committed && InTransaction())
    RollbackTransaction();
  if (committed && m_announceFileChanges)
  {
    for (const auto& copy : copies)
    {
      if (copy.playCount > 0)
        AnnouncePlayCountChanged(copy.target, copy.playCount);
      if (copy.resume)
        AnnounceResumePointChanged(copy.target, *copy.resume);
    }
  }
  return committed;
}
