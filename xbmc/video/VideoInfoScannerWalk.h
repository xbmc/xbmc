/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "scan/ScanWalk.h"
#include "video/VideoDatabase.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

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

  std::optional<SCAN::FolderRecord> Record(const std::string& folder);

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
  void Store(const std::string& folder, const SCAN::FolderRecord& record);
  void Store(const SCAN::FolderRecords& records);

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
