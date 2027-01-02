/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DialogGameVideoSelect.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "games/dialogs/osd/VideoFilterList.h"

#include <chrono>
#include <string>
#include <vector>

namespace KODI
{
namespace GAME
{
/*!
 * \ingroup games
 */
class CDialogGameVideoFilter : public CDialogGameVideoSelect
{
public:
  CDialogGameVideoFilter();
  ~CDialogGameVideoFilter() override = default;

  // implementation of CGUIControl via CDialogGameVideoSelect
  bool OnMessage(CGUIMessage& message) override;
  bool OnAction(const CAction& action) override;

  // implementation of CGUIWindow via CDialogGameVideoSelect
  void FrameMove() override;

protected:
  // implementation of CGUIWindow via CDialogGameVideoSelect
  void OnInitWindow() override;

  // implementation of CDialogGameVideoSelect
  std::string GetHeading() override;
  void PreInit() override;
  void GetItems(CFileItemList& items) override;
  void OnItemFocus(unsigned int index) override;
  unsigned int GetFocusedItem() const override;
  void PostExit() override;
  bool OnClickAction() override;
  bool OnMenuAction() override;
  void RefreshList() override;

private:
  void InitScalingMethods();
  void InitVideoFilters();
  void InitGetMoreButton();

  /*!
   * \brief Add the item that adds a filter to the end of each filter category
   */
  void InitAddButtons();

  /*!
   * \brief The categories of the filters, in the order they're shown
   */
  std::vector<std::string> GetFilterCategories() const;
  void InitCategories();
  void BindCategories();
  bool HasCategories();

  /*!
   * \brief Show the filters of the category the category list has selected
   */
  void UpdateCategory();

  /*!
   * \brief Move from the last filter to the next category's first, or from the
   * first filter to the previous category's last
   *
   * \return True if the focused filter was at that end of its row
   */
  bool MoveAcrossCategories(bool forward);

  /*!
   * \brief Tell the skin which way the filters moved to another category, so
   * it can slide the new ones in from that side
   */
  void AnnounceCategoryMove(bool forward);
  void ApplyVideoFilter(const CFileItem& item);
  void OnGetMore();
  void OnGetMoreComplete();

  /*!
   * \brief Open the dialog that adjusts a filter's parameters
   */
  void OnAdjust(const CFileItem& item);

  void OnAddFilter(const std::string& category);
  void OnRename(const CFileItem& item);

  /*!
   * \brief Add a copy of a filter after it, which the game then uses
   */
  void OnDuplicate(const CFileItem& item);

  /*!
   * \brief Move a filter to the end of another category, or a new one
   */
  void OnSetCategory(const CFileItem& item);

  /*!
   * \brief Swap a filter with the one before or after it in its category
   */
  void OnMove(const CFileItem& item, bool forward);
  void OnRemove(const CFileItem& item);

  void OnRenameCategory(const std::string& category);

  /*!
   * \brief Remove a category and all its filters
   */
  void OnRemoveCategory(const std::string& category);

  /*!
   * \brief Delete the saved presets of removed filters that no filter uses now,
   * and take the game off them
   */
  void OnPresetsRemoved(const std::vector<std::string>& presetPaths);

  /*!
   * \brief The filter shown before or after this one in its category, if any
   */
  CFileItemPtr GetNeighbour(const CFileItem& item, bool forward) const;

  /*!
   * \brief Rebuild the list after the filters changed
   */
  void RegenerateList();

  /*!
   * \brief Save the list of filters, telling the player if that failed
   */
  bool SaveVideoFilterList();

  CFileItemList m_items;
  std::vector<CFileItemPtr> m_shownItems;
  std::vector<std::string> m_categories;
  CVideoFilterList m_videoFilterList;

  static std::string GetLocalizedString(uint32_t code);

  // GUI state
  unsigned int m_focusedItemIndex{0};
  unsigned int m_categoryIndex{0};
  bool m_regenerateList{false};
  bool m_refreshingList{false};
  bool m_choosingCategory{false};
  std::string m_categoryMove;
  std::chrono::steady_clock::time_point m_categoryMoveStart;
  // Frames until a move made during the last one's slide is told to the skin
  unsigned int m_categoryMoveDelay{0};
};
} // namespace GAME
} // namespace KODI
