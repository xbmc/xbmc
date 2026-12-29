/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "video/jobs/VideoLibraryProgressJob.h"

#include <memory>
#include <string>

class CFileItem;

/*!
 \brief Video library job implementation for refreshing a single item.
*/
class CVideoLibraryRefreshingJob : public CVideoLibraryProgressJob
{
public:
  /*!
   \brief Creates a new video library cleaning job for the given paths.

   \param[inout] item Video item to be refreshed
   \param[in] forceRefresh Whether to force a complete refresh (including NFO or internet lookup)
   \param[in] refreshAll Whether to refresh all sub-items (in case of a tvshow)
   \param[in] ignoreNfo Whether or not to ignore local NFO files
   \param[in] searchTitle Title to use for the search (instead of determining it from the item's filename/path)
  */
  CVideoLibraryRefreshingJob(std::shared_ptr<CFileItem> item,
                             bool forceRefresh,
                             bool refreshAll,
                             bool ignoreNfo = false,
                             const std::string& searchTitle = "");

  ~CVideoLibraryRefreshingJob() override;

  // specialization of CJob
  const char *GetType() const override { return "VideoLibraryRefreshingJob"; }
  bool Equals(const CJob* job) const override;

  //! Whether the refresh failed after the item was taken out of the library to be added again, or
  //! may have been changed there
  bool RemovedItem() const { return m_removedItem; }

protected:
  // implementation of CVideoLibraryJob
  bool Work(CVideoDatabase &db) override;

private:
  /*!
   \brief Refresh a movie by its default version, which it's removed with and added again on.
   Another one may have been made that since the item was read.
   \return Whether that is another file than the one looked up so far
   */
  bool UseDefaultVersion(CVideoDatabase& db);

  std::shared_ptr<CFileItem> m_item;
  //! The item looked up and scanned, which receives the results in m_item
  std::shared_ptr<CFileItem> m_scanItem;
  //! The path asked for, as the other two change while the job runs and others compare it
  const std::string m_path;
  bool m_forceRefresh;
  bool m_refreshAll;
  bool m_ignoreNfo;
  std::string m_searchTitle;
  bool m_removedItem{false};
};
