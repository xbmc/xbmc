/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScanWalk.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryFactory.h"
#include "filesystem/File.h"
#include "filesystem/IDirectory.h"
#include "utils/Digest.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoUtils.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <iterator>
#include <ranges>
#include <utility>

using namespace XFILE;
using KODI::UTILITY::CDigest;

namespace KODI::SCAN
{
std::optional<FolderRecord> FolderRecord::Parse(std::string_view stored)
{
  const std::vector<std::string> fields{StringUtils::Split(stored, '|')};
  if (fields.size() != 5 || fields[0] != VERSION)
    return std::nullopt;

  FolderRecord record{.cfg = fields[1],
                      .digest = fields[3],
                      .hasSubfolders = fields[4].find(HAS_SUBFOLDERS) != std::string::npos,
                      .noMedia = fields[4].find(NO_MEDIA) != std::string::npos};
  if (const std::string_view time{fields[2]}; time != std::string_view{&UNKNOWN_TIME, 1})
  {
    int64_t mtime{0};
    const auto [end, error]{std::from_chars(time.data(), time.data() + time.size(), mtime)};
    if (error != std::errc{} || end != time.data() + time.size())
      return std::nullopt;
    record.mtime = mtime;
  }
  return record;
}

std::string FolderRecord::Format() const
{
  std::string flags;
  if (hasSubfolders)
    flags += HAS_SUBFOLDERS;
  if (noMedia)
    flags += NO_MEDIA;
  return StringUtils::Format("{}|{}|{}|{}|{}", VERSION, cfg,
                             mtime ? std::to_string(*mtime) : std::string(1, UNKNOWN_TIME), digest,
                             flags);
}

bool FolderRecord::UnchangedUnlisted(const std::string& currentCfg,
                                     std::optional<int64_t> currentMtime,
                                     bool fastHash) const
{
  return fastHash && !hasSubfolders && cfg == currentCfg && mtime && currentMtime &&
         *mtime == *currentMtime;
}

bool FolderRecord::UnchangedListing(const std::string& currentCfg,
                                    const std::string& listingDigest) const
{
  return cfg == currentCfg && !digest.empty() && digest == listingDigest;
}

std::shared_ptr<const CDirectorySnapshot> CDirectorySnapshot::Take(const std::string& path,
                                                                   bool showHidden)
{
  CFileItemList items;
  if (!CDirectory::GetDirectory(path, items, "", DIR_FLAG_GET_HIDDEN | DIR_FLAG_NO_FILE_DIRS))
    return nullptr;

  auto snapshot{std::make_shared<CDirectorySnapshot>()};
  snapshot->m_path = path;
  snapshot->m_showHidden = showHidden;
  snapshot->m_items.reserve(items.Size());
  snapshot->m_entries.reserve(items.Size());
  for (const auto& item : items)
  {
    if (item->IsParentFolder())
      continue;
    snapshot->m_items.emplace_back(item);

    std::string name{item->GetPath()};
    URIUtils::RemoveSlashAtEnd(name);
    name = URIUtils::GetFileName(name);

    DirectoryEntry& entry{snapshot->m_entries.emplace_back()};
    entry.name = std::move(name);
    entry.path = item->GetPath();
    entry.label = item->GetLabel();
    entry.isFolder = item->IsFolder();
    entry.hidden = item->GetProperty("file:hidden").asBoolean();
    entry.size = entry.isFolder ? 0 : item->GetSize();
    // Its stat time, else a file's reported time, as some listings give no stat. Not a folder's,
    // whose time decides whether it is listed again, which a reported time may be too coarse for.
    int64_t time{item->GetProperty(DIR_PROPERTY_STAT_MTIME).asInteger(0)};
    if (time == 0)
      time = item->GetProperty(DIR_PROPERTY_STAT_CTIME).asInteger(0);
    if (time != 0)
      entry.mtime = time;
    else if (!entry.isFolder && item->GetDateTime().IsValid())
      entry.mtime = item->GetDateTime().GetAsSecondsSinceEpoch();
  }
  // A multipath can list two entries of one name, which the rest of each entry keeps in the same
  // order on every scan
  std::ranges::sort(snapshot->m_entries,
                    [](const DirectoryEntry& a, const DirectoryEntry& b)
                    {
                      if (a.name != b.name)
                        return a.name < b.name;
                      if (a.isFolder != b.isFolder)
                        return a.isFolder < b.isFolder;
                      return a.path < b.path;
                    });

  // Each field is delimited, and the path, the only free text, is preceded by its length, so that
  // no listing can be taken for another. The path, as a multipath can keep an entry's name while
  // changing its path. Whether an entry is hidden is part of it, as the scan leaves hidden files out
  // unless they are shown.
  CDigest digest{CDigest::Type::MD5};
  for (const DirectoryEntry& entry : snapshot->m_entries)
  {
    digest.Update(StringUtils::Format("{}:{}|{}|{}|{}|{}\n", entry.path.size(), entry.path,
                                      entry.isFolder ? 1 : 0, entry.hidden ? 1 : 0, entry.size,
                                      entry.mtime ? std::to_string(*entry.mtime) : std::string{}));
  }
  snapshot->m_digest = digest.Finalize();
  return snapshot;
}

const DirectoryEntry* CDirectorySnapshot::Find(std::string_view name, bool folder) const
{
  const DirectoryEntry* otherCase{nullptr};
  for (const DirectoryEntry& entry : m_entries)
  {
    if (entry.isFolder != folder || !StringUtils::EqualsNoCase(entry.name, name))
      continue;
    if (entry.name == name)
      return &entry;
    if (!otherCase)
      otherCase = &entry;
  }
  return otherCase;
}

bool CDirectorySnapshot::HasFile(std::string_view name) const
{
  // Only the file system can say whether another case of the name is the same name. Not the
  // directory cache, which holds this listing and matches names by case.
  const DirectoryEntry* const entry{Find(name, false)};
  return entry && (entry->name == name ||
                   CFile::Exists(URIUtils::AddFileToFolder(m_path, std::string{name}), false));
}

std::string CDirectorySnapshot::GetDiscPath() const
{
  for (const std::string_view file : VIDEO::UTILS::GetOpticalMediaFiles())
  {
    const size_t slash{file.find('/')};
    if (slash == std::string_view::npos)
    {
      if (HasFile(file))
        return URIUtils::AddFileToFolder(m_path, std::string{file});
    }
    else if (Find(file.substr(0, slash), true))
    {
      std::string path{URIUtils::AddFileToFolder(m_path, std::string{file})};
      if (CFile::Exists(path))
        return path;
    }
  }
  return {};
}

bool IsLaterRarVolume(const std::string& path)
{
  // The volume's number follows ".part": "name.part2.rar", "name.part02.rar". In lower case, as the
  // RAR add-on has it: "Film.Part2.rar" is opened as an archive of its own.
  const std::string name{URIUtils::GetFileName(path)};
  constexpr std::string_view extension{".rar"};
  constexpr std::string_view part{".part"};
  if (!name.ends_with(extension))
    return false;
  const std::string_view stem{std::string_view{name}.substr(0, name.size() - extension.size())};
  const size_t start{stem.rfind(part)};
  if (start == std::string_view::npos)
    return false;
  const std::string_view number{stem.substr(start + part.size())};
  if (number.empty() || !std::ranges::all_of(number, StringUtils::isasciidigit))
    return false;
  const size_t first{number.find_first_not_of('0')};
  return first != std::string_view::npos && number.substr(first) != "1";
}

bool CDirectorySnapshot::GetItems(CFileItemList& items,
                                  const std::string& mask,
                                  bool expandArchives,
                                  const std::atomic<bool>* stop /* = nullptr */) const
{
  items.SetPath(m_path);

  // As CDirectory::GetDirectory() filters the listing it caches, by the directory of the path a
  // substituted one stands for
  const std::unique_ptr<IDirectory> directory{
      CDirectoryFactory::Create(URIUtils::SubstitutePath(CURL{m_path}))};
  if (directory)
    directory->SetMask(mask);
  const bool allowAll{!directory || directory->AllowAll()};

  for (const auto& item : m_items)
  {
    if (!item->IsFolder() && !allowAll && !directory->IsAllowed(item->GetURL()))
      continue;
    if (!m_showHidden && item->GetProperty("file:hidden").asBoolean())
      continue;
    items.Add(std::make_shared<CFileItem>(*item));
  }

  if (!expandArchives)
    return true;
  const std::vector<std::shared_ptr<CFileItem>> listed(items.begin(), items.end());
  items.ClearItems();
  bool listedAll{true};
  for (const auto& item : listed)
  {
    if (stop && *stop)
      return false;
    // Each on its own, as FilterFileDirectories() puts a new item in the place of an archive it
    // opens, which in a list of several can't be told from an archive it left out
    CFileItemList one;
    one.Add(item);
    CDirectory::FilterFileDirectories(one, mask);
    if (!one.IsEmpty())
    {
      items.Add(one[0]);
      continue;
    }
    // A RAR set's later volumes are left out whatever they hold, as the set is listed from its first
    if (IsLaterRarVolume(item->GetPath()))
      continue;
    // A zip is left out too where nothing in it is of the mask (eg. one of subtitles), as a later
    // scan would leave it out
    CFileItemList inside;
    const bool holdsNothingOfTheMask{
        item->GetURL().IsFileType("zip") &&
        CDirectory::GetDirectory(URIUtils::CreateArchivePath("zip", item->GetURL()), inside, mask,
                                 DIR_FLAG_DEFAULTS) &&
        inside.IsEmpty()};
    if (!holdsNothingOfTheMask)
      listedAll = false;
  }
  return listedAll;
}

void CScanProgress::Start(const std::set<std::string, std::less<>>& toScan, std::string_view folder)
{
  // The folders below it follow it, as its path is the start of theirs
  size_t below{0};
  if (const auto first{toScan.find(folder)}; first != toScan.end())
  {
    for (auto path{std::next(first)}; path != toScan.end() && path->starts_with(folder); ++path)
      ++below;
  }

  m_folders = 1 + below;
  m_finished = 0;
  m_shown = 0.f;
}

float CScanProgress::Percentage(float share /* = 0.f */)
{
  share = std::clamp(share, 0.f, 1.f);
  const size_t inHand{share > 0.f ? m_finished + 1 : m_finished};
  const size_t folders{std::max(m_folders, inHand)};
  const float percentage{100.f * (static_cast<float>(m_finished) + share) /
                         static_cast<float>(folders)};
  m_shown = std::max(m_shown, std::min(percentage, 100.f));
  return m_shown;
}
} // namespace KODI::SCAN
