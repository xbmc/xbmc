/*
 *  Copyright (C) 2012-2019 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"

#include <string>

class CFileItem;
class CFileItemList;

namespace PVR
{

class CPVRGUIDirectory
{
public:
  /*!
   * @brief PVR GUI directory ctor.
   * @param url The directory's URL.
   */
  explicit CPVRGUIDirectory(const CURL& url) : m_url(url) {}

  /*!
   * @brief PVR GUI directory ctor.
   * @param path The directory's path.
   */
  explicit CPVRGUIDirectory(const std::string& path) : m_url(path) {}

  /*!
   * @brief PVR GUI directory dtor.
   */
  virtual ~CPVRGUIDirectory() = default;

  /*!
   * @brief Check existence of this directory.
   * @return True if the directory exists, false otherwise.
   */
  bool Exists() const;

  /*!
   * @brief Obtain the directory listing.
   * @param results The list to fill with the results.
   * @return True on success, false otherwise.
   */
  bool GetDirectory(CFileItemList& results) const;

  /*!
   * @brief Check if this directory supports file write operations.
   * @return True if the directory supports file write operations, false otherwise.
   */
  bool SupportsWriteFileOperations() const;

  /*!
   * @brief Resolves a given item to a playable item
   * @param item The item being manipulated (which the path points to a vfs protocol implementation)
   * @return True if the item was resolved, false if it failed to resolve
  */
  static bool Resolve(CFileItem& item);

  /*!
   * @brief Check if any TV recordings are existing.
   * @return True if TV recordings exists, false otherwise.
   */
  static bool HasTVRecordings();

  /*!
   * @brief Check if any deleted TV recordings are existing.
   * @return True if deleted TV recordings exists, false otherwise.
   */
  static bool HasDeletedTVRecordings();

  /*!
   * @brief Check if any radio recordings are existing.
   * @return True if radio recordings exists, false otherwise.
   */
  static bool HasRadioRecordings();

  /*!
   * @brief Check if any deleted radio recordings are existing.
   * @return True if deleted radio recordings exists, false otherwise.
   */
  static bool HasDeletedRadioRecordings();

  /*!
   * @brief Get the list of channel groups.
   * @param bRadio If true, obtain radio groups, tv groups otherwise.
   * @param bExcludeHidden If true exclude hidden groups, include hidden groups otherwise.
   * @param results The file list to store the results in.
   * @return True on success, false otherwise..
   */
  static bool GetChannelGroupsDirectory(bool bRadio, bool bExcludeHidden, CFileItemList& results);

  /*!
   * @brief Get the list of channels.
   * @param results The file list to store the results in.
   * @return True on success, false otherwise..
   */
  bool GetChannelsDirectory(CFileItemList& results) const;

  /*!
   * @brief Get the list of providers.
   * @param results The file list to store the results in.
   * @return True on success, false otherwise..
   */
  bool GetProvidersDirectory(CFileItemList& results) const;

  /*!
   * @brief Get info for a recording folder.
   * @param item The folder.
   * @param updateResumePoints Whether to obtain the recordings' current resume points from the
   * backend (blocking) for the in-progress count, which decides whether the folder gets resumed.
   * If not, the local resume points are counted, and a job updates the count of the item in the
   * active window with the backend's resume points later.
   * @return True on success, false otherwise..
   */
  static bool GetRecordingsDirectoryInfo(CFileItem& item, bool updateResumePoints);

private:
  bool GetTimersDirectory(CFileItemList& results) const;
  bool GetRecordingsDirectory(CFileItemList& results) const;
  bool GetSavedSearchesDirectory(bool bRadio, CFileItemList& results) const;
  bool GetSavedSearchResults(bool isRadio, int id, CFileItemList& results) const;

  const CURL m_url;
};

} // namespace PVR
