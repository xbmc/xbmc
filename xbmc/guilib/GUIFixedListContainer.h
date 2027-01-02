/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file GUIFixedListContainer.h
\brief
*/

#include "GUIBaseContainer.h"

enum class FixedListAlignY
{
  CENTER = 0,
  TOP,
  BOTTOM,
};

/*!
 \ingroup controls
 \brief
 */
class CGUIFixedListContainer : public CGUIBaseContainer
{
public:
  CGUIFixedListContainer(int parentID,
                         int controlID,
                         float posX,
                         float posY,
                         float width,
                         float height,
                         ORIENTATION orientation,
                         const CScroller& scroller,
                         int preloadItems,
                         int fixedPosition,
                         int startCursorRange,
                         int endCursorRange,
                         FixedListAlignY alignY);
  ~CGUIFixedListContainer(void) override;
  CGUIFixedListContainer* Clone() const override { return new CGUIFixedListContainer(*this); }

  bool OnAction(const CAction &action) override;
  bool OnMessage(CGUIMessage& message) override;
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  void FreeResources(bool immediately = false) override;

protected:
  void Scroll(int amount) override;
  bool MoveDown(bool wrapAround) override;
  bool MoveUp(bool wrapAround) override;
  bool GetOffsetRange(int &minOffset, int &maxOffset) const override;
  void ValidateOffset() override;
  bool SelectItemFromPoint(const CPoint &point) override;
  bool SelectItemFromClick(const CPoint& point) override;
  EVENT_RESULT OnMouseEvent(const CPoint& point, const KODI::MOUSE::CMouseEvent& event) override;
  int GetCursorFromPoint(const CPoint &point, CPoint *itemPoint = NULL) const override;
  void SelectItem(int item) override;
  void UpdatePageControl(int offset) override;
  bool HasNextPage() const override;
  bool HasPreviousPage() const override;
  int GetCurrentPage() const override;

  /*!
   \brief Get the speed the list scrolls at while the pointer is at a point.
   \param point The position of the pointer, relative to the container.
   \return The speed in rows per second, negative backward, or 0 if the pointer doesn't scroll.
   */
  float GetHoverScrollSpeed(const CPoint& point) const;

private:
  /*!
   \brief Get the minimal and maximal cursor positions in the list

   As the fixed list cursor position may vary at the ends of the list based
   on the cursor range, this function computes the minimal and maximal positions
   based on the number of items in the list
   \param minCursor the minimal cursor position
   \param maxCursor the maximal cursor position
   \sa m_fixedCursor, m_cursorRange
   */
  void GetCursorRange(int &minCursor, int &maxCursor) const;

  void UpdateHoverScrolling(unsigned int currentTime);

  int m_fixedCursor; ///< default position the skinner wishes to use for the focused item
  int m_startCursorRange; ///< range that the focused item can vary when at the beginning end of the list
  int m_endCursorRange; ///< range that the focused item can vary when at the end of the list
  FixedListAlignY m_alignY; //!< Vertical alignment of the items

  // The pointer scrolls the list while it stays at m_hoverPoint.
  bool m_hoverScrolling = false;
  CPoint m_hoverPoint;
  unsigned int m_hoverScrollTime = 0;
  bool m_hoverPaused = false; ///< a held mouse button stopped the scrolling
  bool m_hoverScrollAnimating = false; ///< the scroller is finishing a hover scroll step
  unsigned int m_mouseRefreshTime = 0;
};

