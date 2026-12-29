/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 \file FileItemList.h
 \brief
 */

#include "FileItem.h"
#include "threads/CriticalSection.h"

#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

//! item property set by the video library scanner on subfolders whose record shows them
//! unchanged; Stack() skips the disc structure probes for such folders
static constexpr const char* PROPERTY_UNCHANGED{"scanner:unchanged"};

//! item property set by the video library scanner on a folder whose listing it has, or which it
//! excludes: the disc structure file the folder holds, or empty if it holds none or is excluded,
//! which leaves it a folder. Stack() takes it rather than probing the folder.
static constexpr const char* PROPERTY_DISC_PATH{"scanner:discpath"};

//! item property set by Stack() on a stack: a digest of what each of its parts is,
//! to allow the scraper to detect changes to any part
static constexpr const char* PROPERTY_STACK_DIGEST{"scanner:stackdigest"};

/*!
  \brief Represents a list of files
  \sa CFileItemList, CFileItem
  */
class CFileItemList : public CFileItem
{
public:
  enum class CacheType
  {
    NEVER = 0,
    IF_SLOW,
    ALWAYS
  };

  enum class StackCandidateType : uint8_t
  {
    FOLDER_CANDIDATE,
    FILE_CANDIDATE
  };

  struct StackCandidate
  {
    StackCandidateType type;
    std::string title;
    std::string volume;
    std::string remainder; // the part of the name after the volume, excluding the extension
    int64_t size;
    int index; // index in m_items
    std::string playPath; // for a folder candidate: the file inside the folder
    std::string pattern; // the stack expression that matched, for logging

    auto operator<=>(const StackCandidate&) const = default;
  };

  struct CountedStackCandidate
  {
    StackCandidateType type;
    std::string title;
    std::string remainder;

    auto operator<=>(const CountedStackCandidate& other) const = default;
  };

  CFileItemList();
  explicit CFileItemList(const std::string& strPath);
  ~CFileItemList() override;
  using CFileItem::SetPath;
  void SetURL(const CURL& url);
  void Archive(CArchive& ar) override;
  CFileItemPtr operator[](int iItem) const;
  CFileItemPtr operator[](const std::string& strPath) const;
  void Clear();
  void ClearItems();
  void Add(CFileItemPtr item);
  void Add(CFileItem&& item);
  void AddFront(const CFileItemPtr& pItem, int itemPosition);
  void AddItems(const std::vector<CFileItemPtr>& items);
  void AddItems(std::vector<CFileItemPtr>&& items);
  void Remove(const CFileItem* pItem);
  void Remove(int iItem);
  CFileItemPtr Get(int iItem) const;
  const auto& GetList() const { return m_items; }
  CFileItemPtr Get(const std::string& strPath) const;
  int Size() const;
  bool IsEmpty() const;
  void Append(const CFileItemList& itemlist);
  void Assign(const CFileItemList& itemlist, bool append = false);
  bool Copy(const CFileItemList& item, bool copyItems = true);
  void Reserve(size_t iCount);
  void Sort(SortBy sortBy, SortOrder sortOrder, SortAttribute sortAttributes = SortAttributeNone);
  /* \brief Sorts the items based on the given sorting options

  In contrast to Sort (see above) this does not change the internal
  state by storing the sorting method and order used and therefore
  will always execute the sorting even if the list of items has
  already been sorted with the same options before.
  */
  void Sort(SortDescription sortDescription);
  void Randomize();
  void FillInDefaultIcons();
  int GetFolderCount() const;
  int GetFileCount() const;
  int GetSelectedCount() const;
  int GetObjectCount() const;
  void FilterCueItems();
  void RemoveExtensions();
  void SetIgnoreURLOptions(bool ignoreURLOptions);
  void SetFastLookup(bool fastLookup);
  bool Contains(const std::string& fileName) const;
  bool GetFastLookup() const { return m_fastLookup; }

  /*! \brief stack a CFileItemList
   We stack all items (files and folders) in a CFileItemList
   */
  void Stack();

  SortOrder GetSortOrder() const { return m_sortDescription.sortOrder; }
  SortBy GetSortMethod() const { return m_sortDescription.sortBy; }
  void SetSortOrder(SortOrder sortOrder) { m_sortDescription.sortOrder = sortOrder; }
  void SetSortMethod(SortBy sortBy) { m_sortDescription.sortBy = sortBy; }

  /*! \brief load a CFileItemList out of the cache

   The file list may be cached based on which window we're viewing in, as different
   windows will be listing different portions of the same URL (eg viewing music files
   versus viewing video files)

   \param windowID id of the window that's loading this list (defaults to 0)
   \return true if we loaded from the cache, false otherwise.
   \sa Save,RemoveDiscCache
   */
  bool Load(int windowID = 0);

  /*! \brief save a CFileItemList to the cache

   The file list may be cached based on which window we're viewing in, as different
   windows will be listing different portions of the same URL (eg viewing music files
   versus viewing video files)

   \param windowID id of the window that's saving this list (defaults to 0)
   \return true if successful, false otherwise.
   \sa Load,RemoveDiscCache
   */
  bool Save(int windowID = 0);
  void SetCacheToDisc(CacheType cacheToDisc) { m_cacheToDisc = cacheToDisc; }
  bool CacheToDiscAlways() const { return m_cacheToDisc == CacheType::ALWAYS; }
  bool CacheToDiscIfSlow() const { return m_cacheToDisc == CacheType::IF_SLOW; }
  /*! \brief remove a previously cached CFileItemList from the cache

   The file list may be cached based on which window we're viewing in, as different
   windows will be listing different portions of the same URL (eg viewing music files
   versus viewing video files)

   \param windowID id of the window whose cache we which to remove (defaults to 0)
   \sa Save,Load
   */
  void RemoveDiscCache(int windowID = 0) const;
  void RemoveDiscCache(const std::string& cachefile) const;
  void RemoveDiscCacheCRC(const std::string& crc) const;
  bool AlwaysCache() const;

  void Swap(unsigned int item1, unsigned int item2);

  /*! \brief Update an item in the item list
   \param item the new item, which we match based on path to an existing item in the list
   \param replaceLabels whether to replace labels (defaults to true)
   \return true if the item exists in the list (and was thus updated), false otherwise.
   */
  bool UpdateItem(const CFileItem* item, bool replaceLabels = true);

  void AddSortMethod(SortBy sortBy,
                     int buttonLabel,
                     const LABEL_MASKS& labelMasks,
                     SortAttribute sortAttributes = SortAttributeNone);
  void AddSortMethod(SortBy sortBy,
                     SortAttribute sortAttributes,
                     int buttonLabel,
                     const LABEL_MASKS& labelMasks);
  void AddSortMethod(const SortDescription& sortDescription,
                     int buttonLabel,
                     const LABEL_MASKS& labelMasks);
  bool HasSortDetails() const { return !m_sortDetails.empty(); }
  const std::vector<GUIViewSortDetails>& GetSortDetails() const { return m_sortDetails; }

  /*! \brief Specify whether this list should be sorted with folders separate from files
   By default we sort with folders listed (and sorted separately) except for those sort modes
   which should be explicitly sorted with folders interleaved with files (eg SORT_METHOD_FILES).
   With this set the folder state will be ignored, allowing folders and files to sort interleaved.
   \param sort whether to ignore the folder state.
   */
  void SetSortIgnoreFolders(bool sort) { m_sortIgnoreFolders = sort; }
  bool GetReplaceListing() const { return m_replaceListing; }
  void SetReplaceListing(bool replace);
  void SetContent(std::string_view content) { m_content = content; }
  const std::string& GetContent() const { return m_content; }

  void ClearSortState();

  auto begin() { return m_items.begin(); }
  auto end() { return m_items.end(); }

  auto begin() const { return m_items.begin(); }
  auto end() const { return m_items.end(); }

  template<class Pred>
  friend size_t erase_if(CFileItemList& list, Pred pred)
  {
    std::unique_lock lock(list.m_lock);
    auto& items = list.m_items;
    auto out = items.begin();
    size_t count = 0;
    for (auto it = items.begin(); it != items.end(); ++it)
    {
      if (pred(*it))
        ++count;
      else if (out != it)
        *out++ = std::move(*it);
      else
        ++out;
    }
    items.erase(out, items.end());
    if (count > 0 && list.m_fastLookup)
    {
      list.m_map.clear();
      list.AddFastLookupItems(items);
    }
    return count;
  }

  auto cbegin() const { return m_items.cbegin(); }
  auto cend() const { return m_items.cend(); }

  auto rbegin() const { return m_items.rbegin(); }
  auto rend() const { return m_items.rend(); }

private:
  std::string GetDiscFileCache(int windowID) const;

  void AddFastLookupItem(const CFileItemPtr& item);
  void AddFastLookupItems(const std::vector<CFileItemPtr>& items);

  std::vector<std::shared_ptr<CFileItem>> m_items;
  std::map<std::string, std::shared_ptr<CFileItem>, std::less<>> m_map;
  bool m_ignoreURLOptions = false;
  bool m_fastLookup = false;
  SortDescription m_sortDescription;
  bool m_sortIgnoreFolders = false;
  CacheType m_cacheToDisc = CacheType::IF_SLOW;
  bool m_replaceListing = false;
  std::string m_content;

  std::vector<GUIViewSortDetails> m_sortDetails;

  mutable CCriticalSection m_lock;
};
