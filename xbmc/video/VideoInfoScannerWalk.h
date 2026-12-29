/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "video/VideoDatabase.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class CFileItem;
class CFileItemList;

namespace KODI::VIDEO
{
typedef struct SScanSettings
{
  SScanSettings()
  {
    parent_name = false;
    parent_name_root = false;
    noupdate = false;
    exclude = false;
    m_allExtAudio = false;
    recurse = 1;
  }
  bool parent_name; /* use the parent dirname as name of lookup */
  bool
      parent_name_root; /* use the name of directory where scan started as name for files in that dir */
  int recurse; /* recurse into sub folders (indicate levels) */
  bool noupdate; /* exclude from update library function */
  bool exclude; /* exclude this path from scraping */
  bool m_allExtAudio; /* treat all audio files in video directory as external tracks */

  bool operator==(const SScanSettings&) const = default;
} SScanSettings;

/*!
 \brief What a scan stores in the path table for a folder it has visited, so that the next scan can
 tell whether anything in it has changed.

 Stored as 2|cfg|mtime|digest|flags. cfg stands for the settings the folder was scanned with, mtime
 is the folder's modified time, read before its listing (? where unknown), digest is that of the
 folder's own listing, followed, for a movie or music video folder, by that of each folder-stack part
 it holds (eg. Film CD1), and the flags are S (it has subfolders a scan visits) and N (it holds a
 .nomedia file).
 */
struct FolderRecord
{
  //! The content changes counted (CVideoDatabase::ContentChanges()) before it was made or read,
  //! which isn't stored with it. One made before the last is out of date: see CScanPathTable::Store().
  std::optional<unsigned int> contentChanges{};
  std::string cfg{};
  std::optional<int64_t> mtime{};
  std::string digest{};
  bool hasSubfolders{false};
  bool noMedia{false};

  /*!
   \param stored the value of the path's hash
   \return nullopt for anything but a record, such as a hash stored before records
   */
  static std::optional<FolderRecord> Parse(std::string_view stored);
  std::string Format() const;

  /*!
   \param fastHash whether the modified time may stand for the folder's content
   */
  bool UnchangedUnlisted(const std::string& cfg, std::optional<int64_t> mtime, bool fastHash) const;

  bool UnchangedListing(const std::string& cfg, const std::string& listingDigest) const;

private:
  static constexpr std::string_view VERSION{"2"};
  static constexpr char UNKNOWN_TIME{'?'};
  static constexpr char HAS_SUBFOLDERS{'S'};
  static constexpr char NO_MEDIA{'N'};
};

//! The records of folders, by path
using FolderRecords = std::vector<std::pair<std::string, FolderRecord>>;

struct DirectoryEntry
{
  std::string name;
  //! As the listing gave it: a multipath's folder isn't the multipath's path and its name
  std::string path;
  //! As the listing gave it, which Stack() tells folder-stack parts by: a UPnP listing names a
  //! folder by its object id
  std::string label;
  bool isFolder{false};
  bool hidden{false};
  int64_t size{0};
  std::optional<int64_t> mtime;
};

/*!
 \brief Whether a file is a volume of a RAR set after the first ("name.part2.rar"). The RAR add-on lists
 a set from its first volume, and leaves the later ones out of a listing as it would an archive it
 couldn't read.
 */
bool IsLaterRarVolume(const std::string& path);

/*!
 \brief A directory as one listing of it found it: every entry, hidden ones included, and archives as
 the files they are. Whatever a scan needs to know about the directory is read from here, rather
 than by listing or probing it again.
 */
class CDirectorySnapshot
{
public:
  /*!
   \param path the directory, with a slash at its end
   \param showHidden whether GetItems() gives hidden entries
   \return nullptr if it couldn't be listed
   */
  static std::shared_ptr<const CDirectorySnapshot> Take(const std::string& path, bool showHidden);

  const std::string& Path() const { return m_path; }
  //! \brief The entries, ordered by name
  const std::vector<DirectoryEntry>& Entries() const { return m_entries; }
  //! \brief A file, or a folder, of the name in any case, the one of the name's own case first,
  //! as the file system may hold both
  const DirectoryEntry* Find(std::string_view name, bool folder) const;
  //! \brief Whether it holds .nomedia as CInfoScanner::HasNoMedia() finds it
  bool HasNoMedia() const { return HasFile(".nomedia"); }

  /*!
   \brief The disc structure file the folder holds, as UTILS::GetOpticalMediaPath() finds it: its
   own entries are looked at, and a BDMV or VIDEO_TS folder looked into only where there is one
   \return the file, or empty where the folder holds no disc
   */
  std::string GetDiscPath() const;
  const std::string& Digest() const { return m_digest; }

  /*!
   \brief The listing as CDirectory::GetDirectory() gives it for a mask: files of other types and
   hidden entries left out, and archives made folders where expandArchives.
   \param items [out] copies of the listed items, which the caller may change
   \param stop whether to look inside no more archives, as the scan has stopped
   \return false where an archive was left out as it couldn't be listed
   */
  bool GetItems(CFileItemList& items,
                const std::string& mask,
                bool expandArchives,
                const std::atomic<bool>* stop = nullptr) const;

private:
  //! \brief Whether it holds a file, not a folder, of the name as the file system matches names
  bool HasFile(std::string_view name) const;

  std::string m_path;
  bool m_showHidden{false};
  std::vector<DirectoryEntry> m_entries;
  std::vector<std::shared_ptr<CFileItem>> m_items;
  std::string m_digest;
};

/*!
 \brief The progress of a whole scan, by folder: those finished, out of those known when it started
 and those found since. A folder is found when the folder holding it is listed, before it is
 scanned, so that a bar runs once from start to end rather than once per folder.
 */
class CScanProgress
{
public:
  /*!
   \brief Starts the bar again, on a folder the scan was asked to scan that isn't inside another,
   such as a source. The folders below it the scan was asked to scan are known.
   \param toScan the folders the scan was asked to scan still to scan, \p folder among them
   */
  void Start(const std::set<std::string, std::less<>>& toScan, std::string_view folder);
  void Found(size_t folders = 1) { m_folders += folders; }
  //! \brief Takes back folders found, which are found again as the folder holding them is planned again
  void NotFound(size_t folders) { m_folders -= std::min(folders, m_folders); }
  void Finished(size_t folders = 1) { m_finished += folders; }

  /*!
   \brief Leaves out a folder holding nothing but folders to scan, whose time is theirs, so that it
   takes no share of the bar. It isn't then counted as finished.
   */
  void LeaveOut()
  {
    if (m_folders > 1)
      --m_folders;
  }

  /*!
   \brief The percentage to show, which never goes back as folders are found
   \param share how much of the folder in hand is done, from 0 to 1
   */
  float Percentage(float share = 0.f);

private:
  //! The folders of the one started on known and finished, itself among them unless left out
  size_t m_folders{1};
  size_t m_finished{0};
  float m_shown{0.f};
};

/*!
 \brief The rows of the path table below the folders a scan was asked to scan, read once, and the
 scraper and settings each path is scanned with.
 */
class CScanPathTable
{
public:
  explicit CScanPathTable(CVideoDatabase& database) : m_database(database) {}

  //! \brief Read the rows of a folder and of those below it, unless already read
  void Load(const std::string& root);
  //! \brief Read the rows again where content was set on a path, or removed, since they were read
  //! \return whether it was
  bool Refresh();

  /*!
   \brief The row of a path, with a slash at its end, or nullopt where it has none
   \throw as CVideoDatabase::GetPathScanRow(), where the row couldn't be read
   */
  std::optional<CVideoDatabase::PathScanRow> Find(const std::string& path);

  //! \brief The content changes counted when the rows were read
  unsigned int ContentChanges() const { return m_contentChanges; }

  std::optional<FolderRecord> Record(const std::string& folder);

  //! \brief As CVideoDatabase::GetScraperForPath()
  ADDON::ScraperPtr Resolve(const std::string& path,
                            SScanSettings& settings,
                            bool& foundDirectly,
                            CVideoDatabase::ScraperCache* scraperCache);

  int PathId(const std::string& path);

  /*!
   \brief Store a folder's record, but not one made before content was last set on a path, or
   removed, nor while it is. The change may have made it out of date, and cleared the one it would
   replace, so the next scan is left to list the folder again.
   */
  void Store(const std::string& folder, const FolderRecord& record);
  void Store(const FolderRecords& records);

  //! \brief Store no record for a folder, so that the next scan looks at it again
  void Clear(const std::string& folder);

  /*!
   \brief The rows read and stored for as long as it lives, as in a transaction, are kept only
   where Keep() is called. Otherwise, as where the transaction was rolled back, the table has them
   as it had them before.
   */
  class CStoring
  {
  public:
    explicit CStoring(CScanPathTable& table);
    ~CStoring();
    CStoring(const CStoring&) = delete;
    CStoring& operator=(const CStoring&) = delete;

    void Keep() { m_kept = true; }

  private:
    CScanPathTable& m_table;
    bool m_kept{false};
  };

private:
  bool IsLoaded(const std::string& path) const;
  //! \brief Find(), but nullopt where the row couldn't be read
  std::optional<CVideoDatabase::PathScanRow> FindOrNone(const std::string& path);
  //! \brief Add the folders holding a folder, down from the first that has a row
  void AddParents(const std::string& folder);
  //! \brief Note how the table has a path's row, before it is changed while storing
  void Remember(const std::string& path);

  struct Resolved
  {
    ADDON::ScraperPtr scraper;
    SScanSettings settings;
    bool foundDirectly{false};
  };

  CVideoDatabase& m_database;
  unsigned int m_contentChanges{CVideoDatabase::ContentChanges()};
  std::vector<std::string> m_roots;
  std::unordered_map<std::string, std::optional<CVideoDatabase::PathScanRow>> m_rows;
  std::unordered_map<std::string, Resolved> m_resolved;
  //! While storing, the paths changed and how the table had them, nullopt for one it hadn't
  std::optional<std::vector<
      std::pair<std::string, std::optional<std::optional<CVideoDatabase::PathScanRow>>>>>
      m_before;
};
} // namespace KODI::VIDEO
