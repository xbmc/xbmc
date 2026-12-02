/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "MediaSource.h"
#include "media/MediaSection.h"
#include "utils/LabelFormatter.h"
#include "utils/SortUtils.h"

#include <optional>
#include <vector>

class CViewState; // forward
class CFileItemList;

namespace KODI::PLAYLIST
{
enum class Type;
} // namespace KODI::PLAYLIST

class CGUIViewState
{
public:
  virtual ~CGUIViewState();
  static CGUIViewState* GetViewState(int windowId, const CFileItemList& items);

  void SetViewAsControl(int viewAsControl);
  void SaveViewAsControl(int viewAsControl);
  int GetViewAsControl() const;

  bool ChooseSortMethod();
  SortDescription SetNextSortMethod(int direction = 1);
  void SetCurrentSortMethod(int method);
  SortDescription GetSortMethod() const;
  bool HasMultipleSortMethods() const;
  int GetSortMethodLabel() const;
  int GetSortOrderLabel() const;
  void GetSortMethodLabelMasks(LABEL_MASKS& masks) const;

  std::vector<SortDescription> GetSortDescriptions() const;

  SortOrder SetNextSortOrder();
  SortOrder GetSortOrder() const;

  virtual bool HideExtensions();
  virtual bool HideParentDirItems();
  virtual bool DisableAddSourceButtons();

  virtual std::optional<KODI::PLAYLIST::Type> GetPlayListType() const;
  virtual bool AutoPlayNextItem();

  //! The section whose source locks apply in this view, if any
  virtual std::optional<KODI::MEDIA::MediaSection> GetLockType();
  virtual std::string GetExtensions();
  virtual std::vector<CMediaSource>& GetSources();

protected:
  explicit CGUIViewState(const CFileItemList& items);  // no direct object creation, use GetViewState()

  virtual void SaveViewState() = 0;
  virtual void SaveViewToDb(const std::string &path, int windowID, CViewState *viewState = NULL);
  void LoadViewState(const std::string &path, int windowID);

  void AddLiveTVSources();

  /*! \brief Add the sort order defined in a smartplaylist
   Defaults to SORT_METHOD_PLAYLIST_ORDER if no order is defined.
   \param items the list of items for the view state.
   \param label_masks the label masks for formatting items.
   */
  void AddPlaylistOrder(const CFileItemList& items, const LABEL_MASKS& label_masks);

  /*! \brief Get the sort order defined in a smartplaylist
   \param items the list of items for the view state.
   \return the sort order defined in the smartplaylist, SortBy::NONE if there is none.
   */
  static SortBy GetPlaylistSortBy(const CFileItemList& items);

  /*! \brief Add the sort order of a smartplaylist if it is random
   The views of lists that are not specific to playlists, e.g. the groups of a grouped
   smartplaylist, would sort the list by label and so discard a random order.
   \param items the list of items for the view state.
   \param label_masks the label masks for formatting items.
   */
  void AddRandomPlaylistOrder(const CFileItemList& items, const LABEL_MASKS& label_masks);

  void AddSortMethod(SortBy sortBy,
                     int buttonLabel,
                     const LABEL_MASKS& labelMasks,
                     SortAttribute sortAttributes = SortAttributeNone,
                     SortOrder sortOrder = SortOrder::NONE);
  void AddSortMethod(SortBy sortBy,
                     SortAttribute sortAttributes,
                     int buttonLabel,
                     const LABEL_MASKS& labelMasks,
                     SortOrder sortOrder = SortOrder::NONE);
  void AddSortMethod(const SortDescription& sortDescription,
                     int buttonLabel,
                     const LABEL_MASKS& labelMasks);
  void SetSortMethod(SortBy sortBy, SortOrder sortOrder = SortOrder::NONE);
  void SetSortMethod(const SortDescription& sortDescription);
  void SetSortOrder(SortOrder sortOrder);

  bool AutoPlayNextVideoItem() const;

  const CFileItemList& m_items;

  int m_currentViewAsControl;

  std::vector<GUIViewSortDetails> m_sortMethods;
  int m_currentSortMethod;

  static std::vector<CMediaSource> m_sources;
};

class CGUIViewStateGeneral : public CGUIViewState
{
public:
  explicit CGUIViewStateGeneral(const CFileItemList& items);

protected:
  void SaveViewState() override { }
};

class CGUIViewStateFromItems : public CGUIViewState
{
public:
  explicit CGUIViewStateFromItems(const CFileItemList& items);
  bool AutoPlayNextItem() override;

  /*!
   * \return For a plugin that provides only audio or only video, that playlist; for one that
   * provides both, the playlist its items say; otherwise none.
   */
  std::optional<KODI::PLAYLIST::Type> GetPlayListType() const override;

protected:
  void SaveViewState() override;
};

class CGUIViewStateLibrary : public CGUIViewState
{
public:
  explicit CGUIViewStateLibrary(const CFileItemList& items);

protected:
  void SaveViewState() override;
};
