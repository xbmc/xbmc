/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScannerWalk.h"

#include "URL.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{
void CScanPathTable::Load(const std::string& root)
{
  std::string base{root};
  URIUtils::AddSlashAtEnd(base);
  if (IsLoaded(base))
    return;

  std::vector<CVideoDatabase::PathScanRow> rows;
  if (!m_database.GetPathScanRows(base, rows))
    return;

  for (auto& row : rows)
  {
    std::string path{row.path};
    m_rows.insert_or_assign(std::move(path), std::move(row));
  }
  m_roots.emplace_back(std::move(base));
}

bool CScanPathTable::Refresh()
{
  const unsigned int changes{CVideoDatabase::ContentChanges()};
  if (changes == m_contentChanges)
    return false;

  m_contentChanges = changes;
  m_rows.clear();
  m_resolved.clear();
  for (const std::string& root : std::exchange(m_roots, {}))
    Load(root);
  return true;
}

bool CScanPathTable::IsLoaded(const std::string& path) const
{
  return std::ranges::any_of(m_roots,
                             [&path](const std::string& root) { return path.starts_with(root); });
}

std::optional<CVideoDatabase::PathScanRow> CScanPathTable::Find(const std::string& path)
{
  if (const auto row{m_rows.find(path)}; row != m_rows.end())
    return row->second;

  // A path missing from the rows read may still be stored as another case of it, which a
  // case-insensitive database finds. A row that can't be read is read again the next time.
  Remember(path);
  return m_rows.try_emplace(path, m_database.GetPathScanRow(path)).first->second;
}

std::optional<CVideoDatabase::PathScanRow> CScanPathTable::FindOrNone(const std::string& path)
{
  try
  {
    return Find(path);
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "({}) failed", CURL::GetRedacted(path));
  }
  return std::nullopt;
}

std::optional<SCAN::FolderRecord> CScanPathTable::Record(const std::string& folder)
{
  // A folder whose row can't be read has no record, so is listed
  const std::optional<CVideoDatabase::PathScanRow> row{FindOrNone(folder)};
  std::optional<SCAN::FolderRecord> record{row ? SCAN::FolderRecord::Parse(row->hash)
                                               : std::nullopt};
  if (record)
    record->contentChanges = m_contentChanges;
  return record;
}

ADDON::ScraperPtr CScanPathTable::Resolve(const std::string& path,
                                          SScanSettings& settings,
                                          bool& foundDirectly,
                                          CVideoDatabase::ScraperCache* scraperCache)
{
  const auto [entry, inserted] = m_resolved.try_emplace(path);
  Resolved& resolved{entry->second};
  bool readFailed{false};
  if (inserted)
  {
    resolved.scraper = CVideoDatabase::GetScraperForPath(
        path,
        [this, &readFailed](const std::string& folder)
        {
          try
          {
            return Find(folder);
          }
          catch (...)
          {
            readFailed = true;
            throw;
          }
        },
        resolved.settings, resolved.foundDirectly, scraperCache);
  }
  settings = resolved.settings;
  foundDirectly = resolved.foundDirectly;
  ADDON::ScraperPtr scraper{resolved.scraper};
  // Not kept, so that the next lookup reads the rows again, rather than taking the path for one
  // without a scraper
  if (readFailed)
    m_resolved.erase(entry);
  return scraper;
}

int CScanPathTable::PathId(const std::string& path)
{
  std::string folder{path};
  URIUtils::AddSlashAtEnd(folder);
  const std::optional<CVideoDatabase::PathScanRow> row{FindOrNone(folder)};
  return row ? row->idPath : -1;
}

void CScanPathTable::Store(const std::string& folder, const SCAN::FolderRecord& record)
{
  const auto outOfDate{[&record]
                       {
                         return record.contentChanges &&
                                (CVideoDatabase::IsContentChanging() ||
                                 *record.contentChanges != CVideoDatabase::ContentChanges());
                       }};
  if (outOfDate())
    return;

  // A folder is recorded before the folder holding it, which is added first: a path is linked to
  // its parent only where the parent is there as it is added
  if (PathId(folder) < 0)
    AddParents(folder);

  const std::string hash{record.Format()};
  if (!m_database.SetPathHash(folder, hash))
    return;

  Remember(folder);
  if (auto row{m_rows.find(folder)}; row != m_rows.end() && row->second)
    row->second->hash = hash;
  else
  {
    // A path new to the table has just been added to the database, with nothing but its hash
    CVideoDatabase::PathScanRow added;
    added.idPath = m_database.GetPathId(folder);
    added.path = folder;
    added.hash = hash;
    m_rows.insert_or_assign(folder, std::move(added));
  }

  // Content set or removed while it was stored may have cleared the one stored before, not this one
  if (outOfDate())
    Clear(folder);
}

void CScanPathTable::Store(const SCAN::FolderRecords& records)
{
  for (const auto& [folder, record] : records)
    Store(folder, record);
}

void CScanPathTable::AddParents(const std::string& folder)
{
  const std::string parent{URIUtils::GetParentPath(folder)};
  if (parent.empty() || parent == folder || !IsLoaded(parent) || PathId(parent) >= 0)
    return;

  AddParents(parent);
  CVideoDatabase::PathScanRow added;
  added.idPath = m_database.AddPath(parent);
  if (added.idPath < 0)
    return;
  added.path = parent;
  Remember(parent);
  m_rows.insert_or_assign(parent, std::move(added));
}

void CScanPathTable::Remember(const std::string& path)
{
  if (!m_before)
    return;
  const auto row{m_rows.find(path)};
  m_before->emplace_back(path,
                         row != m_rows.end() ? std::make_optional(row->second) : std::nullopt);
}

CScanPathTable::CStoring::CStoring(CScanPathTable& table) : m_table(table)
{
  m_table.m_before.emplace();
}

CScanPathTable::CStoring::~CStoring()
{
  if (!m_kept)
  {
    // Last changed first, so that a path changed twice has its row from before both
    for (auto& [path, row] : std::views::reverse(*m_table.m_before))
    {
      if (row)
        m_table.m_rows.insert_or_assign(path, std::move(*row));
      else
        m_table.m_rows.erase(path);
    }
  }
  m_table.m_before.reset();
}

void CScanPathTable::Clear(const std::string& folder)
{
  if (!m_database.SetPathHash(folder, ""))
    return;
  if (auto row{m_rows.find(folder)}; row != m_rows.end() && row->second)
    row->second->hash.clear();
}
} // namespace KODI::VIDEO
