/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIPanelContainer.h"

#include "GUIListItemLayout.h"
#include "GUIMessage.h"
#include "ServiceBroker.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/mouse/MouseEvent.h"
#include "utils/StringUtils.h"
#include "windowing/WinSystem.h"

#include <cassert>

CGUIPanelContainer::CGUIPanelContainer(int parentID, int controlID, float posX, float posY, float width, float height, ORIENTATION orientation, const CScroller& scroller, int preloadItems)
    : CGUIBaseContainer(parentID, controlID, posX, posY, width, height, orientation, scroller, preloadItems)
{
  ControlType = GUICONTAINER_PANEL;
  m_type = VIEW_TYPE_ICON;
  m_itemsPerRow = 1;
}

CGUIPanelContainer::~CGUIPanelContainer(void) = default;

bool CGUIPanelContainer::HitTest(const CPoint& point) const
{
  if (!CGUIControl::HitTest(point) || !m_layout)
    return false;

  const float layoutWidth = m_layout->Size(HORIZONTAL);
  const float layoutHeight = m_layout->Size(VERTICAL);
  const float hitWidth = m_layout->GetHitWidth() > 0 ? m_layout->GetHitWidth() : layoutWidth;
  const float hitHeight = m_layout->GetHitHeight() > 0 ? m_layout->GetHitHeight() : layoutHeight;
  // Empty space of the control outside of its items doesn't take the mouse.
  return GetItemFromPoint(point - CPoint(m_posX, m_posY) - m_renderOffset, hitWidth, hitHeight,
                          m_layout->GetHitOffset(), m_scroller.GetValue()) >= 0;
}

EVENT_RESULT CGUIPanelContainer::SendMouseEvent(const CPoint& point,
                                                const KODI::MOUSE::CMouseEvent& event)
{
  CPoint childPoint(point);
  m_transform.InverseTransformPosition(childPoint.x, childPoint.y);
  const bool rectangular = event.m_id == ACTION_MOUSE_WHEEL_UP ||
                           event.m_id == ACTION_MOUSE_WHEEL_DOWN ||
                           event.m_id == ACTION_GESTURE_NOTIFY ||
                           event.m_id == ACTION_GESTURE_BEGIN || event.m_id == ACTION_GESTURE_PAN ||
                           event.m_id == ACTION_GESTURE_END || event.m_id == ACTION_GESTURE_ABORT;
  if (!rectangular)
  {
    // A right click in the gap between items of a slot must not reach the window as a back action.
    if (event.m_id == ACTION_MOUSE_RIGHT_CLICK && CanFocus() && !HitTest(childPoint) &&
        IsInItemSlot(childPoint))
      return EVENT_RESULT_HANDLED;
    return CGUIBaseContainer::SendMouseEvent(point, event);
  }

  // The wheel and touch gestures scroll the panel from its gaps as well, not only
  // from an item hit area.
  if (!CanFocus() || !CGUIControl::HitTest(childPoint))
    return EVENT_RESULT_UNHANDLED;
  return OnMouseEvent(childPoint, event);
}

EVENT_RESULT CGUIPanelContainer::OnMouseEvent(const CPoint& point,
                                              const KODI::MOUSE::CMouseEvent& event)
{
  // The base class opens the context menu only for the item that is already selected.
  if (event.m_id == ACTION_MOUSE_RIGHT_CLICK)
    SelectItemFromPoint(point - CPoint(m_posX, m_posY));
  const bool wasFocused = HasFocus();
  const EVENT_RESULT result = CGUIBaseContainer::OnMouseEvent(point, event);
  if (event.m_id == ACTION_GESTURE_END || event.m_id == ACTION_GESTURE_ABORT)
  {
    if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
      SetCursor(m_itemsPerPage * m_itemsPerRow - 1);
    if (!wasFocused && CanFocus())
    {
      // The base class sets focus directly when a gesture ends, so inform the groups and window.
      CGUIMessage msg(GUI_MSG_SETFOCUS, GetParentID(), GetID());
      OnMessage(msg);
    }
  }
  return result;
}

void CGUIPanelContainer::Process(unsigned int currentTime, CDirtyRegionList &dirtyregions)
{
  ValidateOffset();

  if (m_bInvalidated)
    UpdateLayout();

  if (!m_layout || !m_focusedLayout)
    return;

  UpdateScrollOffset(currentTime);

  int offset = (int)(m_scroller.GetValue() / m_layout->Size(m_orientation));

  int cacheBefore, cacheAfter;
  GetCacheOffsets(cacheBefore, cacheAfter);

  // Free memory not used on screen
  if ((int)m_items.size() > m_itemsPerPage + cacheBefore + cacheAfter)
    FreeMemory(CorrectOffset(offset - cacheBefore, 0), CorrectOffset(offset + m_itemsPerPage + 1 + cacheAfter, 0));

  CPoint origin = CPoint(m_posX, m_posY) + m_renderOffset;
  float pos = (m_orientation == VERTICAL) ? origin.y : origin.x;
  float end = (m_orientation == VERTICAL) ? m_posY + m_height : m_posX + m_width;
  pos += (offset - cacheBefore) * m_layout->Size(m_orientation) - m_scroller.GetValue();
  end += cacheAfter * m_layout->Size(m_orientation);

  int current = (offset - cacheBefore) * m_itemsPerRow;
  int col = 0;
  m_activeItems.clear();
  while (pos < end && !m_items.empty())
  {
    if (current >= (int)m_items.size())
      break;
    if (current >= 0)
    {
      std::shared_ptr<CGUIListItem>& item = m_items[current];
      m_activeItems.push_back(current);
      item->SetCurrentItem(current + 1);
      bool focused = (current == GetOffset() * m_itemsPerRow + GetCursor()) && m_bHasFocus;

      if (m_orientation == VERTICAL)
        ProcessItem(origin.x + col * m_layout->Size(HORIZONTAL), pos, item, focused, currentTime, dirtyregions);
      else
        ProcessItem(pos, origin.y + col * m_layout->Size(VERTICAL), item, focused, currentTime, dirtyregions);
    }
    // increment our position
    if (col < m_itemsPerRow - 1)
      col++;
    else
    {
      pos += m_layout->Size(m_orientation);
      col = 0;
    }
    current++;
  }

  // when we are scrolling up, offset will become lower (integer division, see offset calc)
  // to have same behaviour when scrolling down, we need to set page control to offset+1
  UpdatePageControl(offset + (m_scroller.IsScrollingDown() ? 1 : 0));

  CGUIControl::Process(currentTime, dirtyregions);
}


void CGUIPanelContainer::Render()
{
  if (!m_layout || !m_focusedLayout)
    return;

  int offset = (int)(m_scroller.GetValue() / m_layout->Size(m_orientation));

  int cacheBefore, cacheAfter;
  GetCacheOffsets(cacheBefore, cacheAfter);

  if (CServiceBroker::GetWinSystem()->GetGfxContext().SetClipRegion(m_posX, m_posY, m_width, m_height))
  {
    CPoint origin = CPoint(m_posX, m_posY) + m_renderOffset;
    float pos = (m_orientation == VERTICAL) ? origin.y : origin.x;
    float end = (m_orientation == VERTICAL) ? m_posY + m_height : m_posX + m_width;
    pos += (offset - cacheBefore) * m_layout->Size(m_orientation) - m_scroller.GetValue();
    end += cacheAfter * m_layout->Size(m_orientation);

    float focusedPos = 0;
    int focusedCol = 0;
    std::shared_ptr<CGUIListItem> focusedItem;
    int current = (offset - cacheBefore) * m_itemsPerRow;
    int col = 0;
    std::vector<RENDERITEM> renderitems;
    while (pos < end && !m_items.empty())
    {
      if (current >= (int)m_items.size())
        break;
      if (current >= 0)
      {
        std::shared_ptr<CGUIListItem> item = m_items[current];
        bool focused = (current == GetOffset() * m_itemsPerRow + GetCursor()) && m_bHasFocus;
        // render our item
        if (focused)
        {
          focusedPos = pos;
          focusedCol = col;
          focusedItem = item;
        }
        else
        {
          if (m_orientation == VERTICAL)
            renderitems.emplace_back(origin.x + col * m_layout->Size(HORIZONTAL), pos, item, false);
          else
            renderitems.emplace_back(pos, origin.y + col * m_layout->Size(VERTICAL), item, false);
        }
      }
      // increment our position
      if (col < m_itemsPerRow - 1)
        col++;
      else
      {
        pos += m_layout->Size(m_orientation);
        col = 0;
      }
      current++;
    }
    // and render the focused item last (for overlapping purposes)
    if (focusedItem)
    {
      if (m_orientation == VERTICAL)
        renderitems.emplace_back(origin.x + focusedCol * m_layout->Size(HORIZONTAL), focusedPos,
                                 focusedItem, true);
      else
        renderitems.emplace_back(focusedPos, origin.y + focusedCol * m_layout->Size(VERTICAL),
                                 focusedItem, true);
    }

    if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
        RENDER_ORDER_FRONT_TO_BACK)
    {
      for (auto it = std::crbegin(renderitems); it != std::crend(renderitems); it++)
      {
        RenderItem(it->posX, it->posY, it->item.get(), it->focused);
      }
    }
    else
    {
      for (const auto& renderitem : renderitems)
      {
        RenderItem(renderitem.posX, renderitem.posY, renderitem.item.get(), renderitem.focused);
      }
    }

    CServiceBroker::GetWinSystem()->GetGfxContext().RestoreClipRegion();
  }
  CGUIControl::Render();
}

bool CGUIPanelContainer::OnAction(const CAction &action)
{
  switch (action.GetID())
  {
  case ACTION_PAGE_UP:
    {
      if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
        SetCursor(GetCursor() - m_itemsPerRow);
      if (GetOffset() == 0)
      { // already on the first page, so move to the first item
        SetCursor(0);
      }
      else
      { // scroll up to the previous page
        Scroll( -m_itemsPerPage);
      }
      return true;
    }
    break;
  case ACTION_PAGE_DOWN:
    {
      if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
        SetCursor(GetCursor() - m_itemsPerRow);
      if ((GetOffset() + m_itemsPerPage) * m_itemsPerRow >= (int)m_items.size() || (int)m_items.size() < m_itemsPerPage)
      { // already at the last page, so move to the last item.
        SetCursor(static_cast<int>(m_items.size()) - GetOffset() * m_itemsPerRow - 1);
      }
      else
      { // scroll down to the next page
        Scroll(m_itemsPerPage);
      }
      return true;
    }
    break;
    // smooth scrolling (for analog controls)
  case ACTION_SCROLL_UP:
    {
      m_analogScrollCount += action.GetAmount() * action.GetAmount();
      bool handled = false;
      while (m_analogScrollCount > AnalogScrollSpeed())
      {
        handled = true;
        m_analogScrollCount -= AnalogScrollSpeed();
        if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
        { // Normalizing the partly visible row is one scroll step.
          SetCursor(GetCursor() - m_itemsPerRow);
          continue;
        }
        if (GetOffset() > 0)// && GetCursor() <= m_itemsPerPage * m_itemsPerRow / 2)
        {
          Scroll(-1);
        }
        else if (GetCursor() > 0)
        {
          SetCursor(GetCursor() - 1);
        }
      }
      return handled;
    }
    break;
  case ACTION_SCROLL_DOWN:
    {
      m_analogScrollCount += action.GetAmount() * action.GetAmount();
      bool handled = false;
      while (m_analogScrollCount > AnalogScrollSpeed())
      {
        handled = true;
        m_analogScrollCount -= AnalogScrollSpeed();
        if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
          SetCursor(GetCursor() - m_itemsPerRow);
        if ((GetOffset() + m_itemsPerPage) * m_itemsPerRow < (int)m_items.size())// && GetCursor() >= m_itemsPerPage * m_itemsPerRow / 2)
        {
          Scroll(1);
        }
        else if (GetCursor() < m_itemsPerPage * m_itemsPerRow - 1 && GetOffset() * m_itemsPerRow + GetCursor() < (int)m_items.size() - 1)
        {
          SetCursor(GetCursor() + 1);
        }
      }
      return handled;
    }
    break;
  }
  return CGUIBaseContainer::OnAction(action);
}

bool CGUIPanelContainer::OnMessage(CGUIMessage& message)
{
  if (message.GetControlId() == GetID() )
  {
    if (message.GetMessage() == GUI_MSG_SETFOCUS && !m_pointerFocus && !message.GetParam1() &&
        GetCursor() >= m_itemsPerPage * m_itemsPerRow)
    {
      // Keep the selected item when keyboard focus returns and scroll it into a full row.
      SelectItem(GetSelectedItem());
    }
    if (message.GetMessage() == GUI_MSG_LABEL_RESET)
    {
      SetCursor(0);
      // fall through to base class
    }
  }
  return CGUIBaseContainer::OnMessage(message);
}

void CGUIPanelContainer::OnLeft()
{
  CGUIAction action = GetAction(ACTION_MOVE_LEFT);
  bool wrapAround = action.GetNavigation() == GetID() || !action.HasActionsMeetingCondition();
  if (m_orientation == VERTICAL && MoveLeft(wrapAround))
    return;
  if (m_orientation == HORIZONTAL && MoveUp(wrapAround))
    return;
  CGUIControl::OnLeft();
}

void CGUIPanelContainer::OnRight()
{
  CGUIAction action = GetAction(ACTION_MOVE_RIGHT);
  bool wrapAround = action.GetNavigation() == GetID() || !action.HasActionsMeetingCondition();
  if (m_orientation == VERTICAL && MoveRight(wrapAround))
    return;
  if (m_orientation == HORIZONTAL && MoveDown(wrapAround))
    return;
  return CGUIControl::OnRight();
}

void CGUIPanelContainer::OnUp()
{
  CGUIAction action = GetAction(ACTION_MOVE_UP);
  bool wrapAround = action.GetNavigation() == GetID() || !action.HasActionsMeetingCondition();
  if (m_orientation == VERTICAL && MoveUp(wrapAround))
    return;
  if (m_orientation == HORIZONTAL && MoveLeft(wrapAround))
    return;
  CGUIControl::OnUp();
}

void CGUIPanelContainer::OnDown()
{
  CGUIAction action = GetAction(ACTION_MOVE_DOWN);
  bool wrapAround = action.GetNavigation() == GetID() || !action.HasActionsMeetingCondition();
  if (m_orientation == VERTICAL && MoveDown(wrapAround))
    return;
  if (m_orientation == HORIZONTAL && MoveRight(wrapAround))
    return;
  return CGUIControl::OnDown();
}

bool CGUIPanelContainer::MoveDown(bool wrapAround)
{
  if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
    SelectItem(GetSelectedItem());
  if (GetCursor() + m_itemsPerRow < m_itemsPerPage * m_itemsPerRow && (GetOffset() + 1 + GetCursor() / m_itemsPerRow) * m_itemsPerRow < (int)m_items.size())
  { // move to last item if necessary
    if ((GetOffset() + 1)*m_itemsPerRow + GetCursor() >= (int)m_items.size())
      SetCursor((int)m_items.size() - 1 - GetOffset()*m_itemsPerRow);
    else
      SetCursor(GetCursor() + m_itemsPerRow);
  }
  else if ((GetOffset() + 1 + GetCursor() / m_itemsPerRow) * m_itemsPerRow < (int)m_items.size())
  { // we scroll to the next row, and move to last item if necessary
    if ((GetOffset() + 1)*m_itemsPerRow + GetCursor() >= (int)m_items.size())
      SetCursor((int)m_items.size() - 1 - (GetOffset() + 1)*m_itemsPerRow);
    ScrollToOffset(GetOffset() + 1);
  }
  else if (wrapAround)
  { // move first item in list
    SetCursor(GetCursor() % m_itemsPerRow);
    ScrollToOffset(0);
    SetContainerMoving(1);
  }
  else
    return false;
  return true;
}

bool CGUIPanelContainer::MoveUp(bool wrapAround)
{
  if (GetCursor() >= m_itemsPerRow)
    SetCursor(GetCursor() - m_itemsPerRow);
  else if (GetOffset() > 0)
    ScrollToOffset(GetOffset() - 1);
  else if (wrapAround)
  { // move last item in list in this column
    SetCursor((GetCursor() % m_itemsPerRow) + (m_itemsPerPage - 1) * m_itemsPerRow);
    int offset = std::max((int)GetRows() - m_itemsPerPage, 0);
    // should check here whether cursor is actually allowed here, and reduce accordingly
    if (offset * m_itemsPerRow + GetCursor() >= (int)m_items.size())
      SetCursor((int)m_items.size() - offset * m_itemsPerRow - 1);
    ScrollToOffset(offset);
    SetContainerMoving(-1);
  }
  else
    return false;
  return true;
}

bool CGUIPanelContainer::MoveLeft(bool wrapAround)
{
  if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
    SelectItem(GetSelectedItem());
  int col = GetCursor() % m_itemsPerRow;
  if (col > 0)
    SetCursor(GetCursor() - 1);
  else if (wrapAround)
  { // wrap around
    SetCursor(GetCursor() + m_itemsPerRow - 1);
    if (GetOffset() * m_itemsPerRow + GetCursor() >= (int)m_items.size())
      SetCursor((int)m_items.size() - GetOffset() * m_itemsPerRow - 1);
  }
  else
    return false;
  return true;
}

bool CGUIPanelContainer::MoveRight(bool wrapAround)
{
  if (GetCursor() >= m_itemsPerPage * m_itemsPerRow)
    SelectItem(GetSelectedItem());
  int col = GetCursor() % m_itemsPerRow;
  if (col + 1 < m_itemsPerRow && GetOffset() * m_itemsPerRow + GetCursor() + 1 < (int)m_items.size())
    SetCursor(GetCursor() + 1);
  else if (wrapAround) // move first item in row
    SetCursor(GetCursor() - col);
  else
    return false;
  return true;
}

// scrolls the said amount
void CGUIPanelContainer::Scroll(int amount)
{
  // increase or decrease the offset
  int offset = GetOffset() + amount;
  if (offset > ((int)GetRows() - m_itemsPerPage) * m_itemsPerRow)
  {
    offset = ((int)GetRows() - m_itemsPerPage) * m_itemsPerRow;
  }
  if (offset < 0) offset = 0;
  ScrollToOffset(offset);
}

void CGUIPanelContainer::ValidateOffset()
{
  if (!m_layout) return;
  // first thing is we check the range of our offset
  // don't validate offset if we are scrolling in case the tween image exceed <0, 1> range
  if (GetOffset() > (int)GetRows() - m_itemsPerPage || (!m_scroller.IsScrolling() && m_scroller.GetValue() > ((int)GetRows() - m_itemsPerPage) * m_layout->Size(m_orientation)))
  {
    SetOffset(std::max(0, (int)GetRows() - m_itemsPerPage));
    m_scroller.SetValue(GetOffset() * m_layout->Size(m_orientation));
  }
  if (GetOffset() < 0 || (!m_scroller.IsScrolling() && m_scroller.GetValue() < 0))
  {
    SetOffset(0);
    m_scroller.SetValue(0);
  }
}

void CGUIPanelContainer::SetCursor(int cursor)
{
  // Exceeds the number of items the panel can hold. Include the row that
  // can be partly visible below the last full row.
  if (cursor > (m_itemsPerPage + 1) * m_itemsPerRow - 1)
    cursor = (m_itemsPerPage + 1) * m_itemsPerRow - 1;

  // exceeds the number of items being displayed
  const int itemsOn = static_cast<int>(m_items.size()) - 1 - GetOffset() * m_itemsPerRow;
  if (cursor > itemsOn)
    cursor = itemsOn;

  if (cursor < 0)
    cursor = 0;

  if (!m_wasReset)
    SetContainerMoving(cursor - GetCursor());
  CGUIBaseContainer::SetCursor(cursor);
}

void CGUIPanelContainer::CalculateLayout()
{
  GetCurrentLayouts();

  if (!m_layout || !m_focusedLayout) return;

  // The selection is held as a row and a column, so a change in the number of
  // items per row would otherwise land it on a different item
  const int itemsPerRow = m_itemsPerRow;
  const int selected = m_items.empty() ? -1 : GetSelectedItem();

  // calculate the number of items to display
  if (m_orientation == HORIZONTAL)
  {
    m_itemsPerRow = (int)(m_height / m_layout->Size(VERTICAL));
    m_itemsPerPage = (int)(m_width / m_layout->Size(HORIZONTAL));
  }
  else
  {
    m_itemsPerRow = (int)(m_width / m_layout->Size(HORIZONTAL));
    m_itemsPerPage = (int)(m_height / m_layout->Size(VERTICAL));
  }
  if (m_itemsPerRow < 1)
    m_itemsPerRow = 1;
  if (m_itemsPerPage < 1)
    m_itemsPerPage = 1;
  m_pageSize = m_itemsPerPage;

  // ensure that the scroll offset is a multiple of our size
  m_scroller.SetValue(GetOffset() * m_layout->Size(m_orientation));

  if (m_itemsPerRow != itemsPerRow && selected >= 0)
    SelectItem(selected);
}

unsigned int CGUIPanelContainer::GetRows() const
{
  assert(m_itemsPerRow > 0);
  return (m_items.size() + m_itemsPerRow - 1) / m_itemsPerRow;
}

float CGUIPanelContainer::AnalogScrollSpeed() const
{
  return 10.0f / m_itemsPerPage;
}

int CGUIPanelContainer::CorrectOffset(int offset, int cursor) const
{
  return offset * m_itemsPerRow + cursor;
}

int CGUIPanelContainer::GetItemFromPoint(const CPoint& point,
                                         float hitWidth,
                                         float hitHeight,
                                         const CPoint& hitOffset,
                                         float scrollValue) const
{
  const bool vertical = m_orientation == VERTICAL;
  const float layoutWidth = m_layout->Size(HORIZONTAL);
  const float layoutHeight = m_layout->Size(VERTICAL);

  const float hitSizeX = vertical ? hitWidth : hitHeight;
  const float hitSizeY = vertical ? hitHeight : hitWidth;
  const float pitchX = vertical ? layoutWidth : layoutHeight;
  const float pitchY = vertical ? layoutHeight : layoutWidth;
  int firstRow = static_cast<int>(scrollValue / pitchY) - 1;
  if (firstRow < 0)
    firstRow = 0;
  const float scrollShift = scrollValue - firstRow * pitchY;

  float posY = vertical ? point.y + scrollShift - hitOffset.y : point.x + scrollShift - hitOffset.x;
  for (int y = 0; y < m_itemsPerPage + 3; y++)
  {
    float posX = vertical ? point.x - hitOffset.x : point.y - hitOffset.y;
    for (int x = 0; x < m_itemsPerRow; x++)
    {
      const int item = x + (firstRow + y) * m_itemsPerRow;
      if (posX >= 0 && posX < hitSizeX && posY >= 0 && posY < hitSizeY &&
          item < static_cast<int>(m_items.size()))
      { // found
        return item;
      }
      posX -= pitchX;
    }
    posY -= pitchY;
  }
  return -1;
}

bool CGUIPanelContainer::IsInItemSlot(const CPoint& point) const
{
  if (!CGUIControl::HitTest(point) || !m_layout)
    return false;

  const float layoutWidth = m_layout->Size(HORIZONTAL);
  const float layoutHeight = m_layout->Size(VERTICAL);
  const CPoint itemPoint = point - CPoint(m_posX, m_posY) - m_renderOffset;
  // Items can be drawn past the end of their slot, so test the slot at the hit offset as well.
  return GetItemFromPoint(itemPoint, layoutWidth, layoutHeight, CPoint(), m_scroller.GetValue()) >=
             0 ||
         GetItemFromPoint(itemPoint, layoutWidth, layoutHeight, m_layout->GetHitOffset(),
                          m_scroller.GetValue()) >= 0;
}

bool CGUIPanelContainer::SelectItemFromPoint(const CPoint &point)
{
  if (!m_layout)
    return false;

  const float layoutWidth = m_layout->Size(HORIZONTAL);
  const float layoutHeight = m_layout->Size(VERTICAL);
  const float hitWidth = m_layout->GetHitWidth() > 0 ? m_layout->GetHitWidth() : layoutWidth;
  const float hitHeight = m_layout->GetHitHeight() > 0 ? m_layout->GetHitHeight() : layoutHeight;
  const int item = GetItemFromPoint(point - m_renderOffset, hitWidth, hitHeight,
                                    m_layout->GetHitOffset(), m_scroller.GetValue());
  if (item < 0)
    return false;

  const int cursor = item - GetOffset() * m_itemsPerRow;
  if (cursor >= 0 && cursor < (m_itemsPerPage + 1) * m_itemsPerRow)
    SetCursor(cursor);
  else
    SelectItem(item);
  return true;
}

int CGUIPanelContainer::GetCursorFromPoint(const CPoint& point, CPoint*) const
{
  if (!m_layout)
    return -1;

  const float layoutWidth = m_layout->Size(HORIZONTAL);
  const float layoutHeight = m_layout->Size(VERTICAL);
  const float hitWidth = m_layout->GetHitWidth() > 0 ? m_layout->GetHitWidth() : layoutWidth;
  const float hitHeight = m_layout->GetHitHeight() > 0 ? m_layout->GetHitHeight() : layoutHeight;
  // Map against the target page so selecting after a scroll picks the item under
  // the pointer on the page the panel is heading to.
  const float scrollValue =
      GetOffset() * ((m_orientation == VERTICAL) ? layoutHeight : layoutWidth);
  const int item = GetItemFromPoint(point - m_renderOffset, hitWidth, hitHeight,
                                    m_layout->GetHitOffset(), scrollValue);
  if (item < 0)
    return -1;

  const int cursor = item - GetOffset() * m_itemsPerRow;
  if (cursor < 0 || cursor >= (m_itemsPerPage + 1) * m_itemsPerRow)
    return -1;
  return cursor;
}

bool CGUIPanelContainer::OnMouseOver(const CPoint& point)
{
  if (m_layout && !IsWaitingForScrollEnd())
  {
    const float layoutWidth = m_layout->Size(HORIZONTAL);
    const float layoutHeight = m_layout->Size(VERTICAL);
    const float hitWidth = m_layout->GetHitWidth() > 0 ? m_layout->GetHitWidth() : layoutWidth;
    const float hitHeight = m_layout->GetHitHeight() > 0 ? m_layout->GetHitHeight() : layoutHeight;
    const int item = GetItemFromPoint(point - CPoint(m_posX, m_posY) - m_renderOffset, hitWidth,
                                      hitHeight, m_layout->GetHitOffset(), m_scroller.GetValue());
    if (item >= 0)
    {
      const int cursor = item - GetOffset() * m_itemsPerRow;
      // Do not scroll the panel back when the pointer moves over a visible item
      // outside the selectable rows while the panel is scrolling.
      if (cursor >= 0 && cursor < (m_itemsPerPage + 1) * m_itemsPerRow)
        SetCursor(cursor);
    }
  }
  const bool wasPointerFocus = m_pointerFocus;
  m_pointerFocus = true;
  const bool focused = CGUIControl::OnMouseOver(point);
  m_pointerFocus = wasPointerFocus;
  return focused;
}

int CGUIPanelContainer::GetCurrentRow() const
{
  return m_itemsPerRow > 0 ? GetCursor() / m_itemsPerRow : 0;
}

int CGUIPanelContainer::GetCurrentColumn() const
{
  return GetCursor() % m_itemsPerRow;
}

bool CGUIPanelContainer::GetCondition(int condition, int data) const
{
  int row = GetCurrentRow();
  int col = GetCurrentColumn();

  if (m_orientation == HORIZONTAL)
    std::swap(row, col);

  switch (condition)
  {
  case CONTAINER_ROW:
    return (row == data);
  case CONTAINER_COLUMN:
    return (col == data);
  default:
    return CGUIBaseContainer::GetCondition(condition, data);
  }
}

std::string CGUIPanelContainer::GetLabel(int info) const
{
  int row = GetCurrentRow();
  int col = GetCurrentColumn();

  if (m_orientation == HORIZONTAL)
    std::swap(row, col);

  switch (info)
  {
  case CONTAINER_ROW:
    return std::to_string(row);
  case CONTAINER_COLUMN:
    return std::to_string(col);
  default:
    return CGUIBaseContainer::GetLabel(info);
  }
  return StringUtils::Empty;
}

void CGUIPanelContainer::SelectItem(int item)
{
  // Check that our offset is valid
  ValidateOffset();
  // only select an item if it's in a valid range
  if (item >= 0 && item < (int)m_items.size())
  {
    // Select the item requested
    if (item >= GetOffset() * m_itemsPerRow && item < (GetOffset() + m_itemsPerPage) * m_itemsPerRow)
    { // the item is on the current page, so don't change it.
      SetCursor(item - GetOffset() * m_itemsPerRow);
    }
    else if (item < GetOffset() * m_itemsPerRow)
    { // item is on a previous page - make it the first item on the page
      SetCursor(item % m_itemsPerRow);
      ScrollToOffset((item - GetCursor()) / m_itemsPerRow);
    }
    else // (item >= GetOffset()+m_itemsPerPage)
    { // item is on a later page - make it the last row on the page
      SetCursor(item % m_itemsPerRow + m_itemsPerRow * (m_itemsPerPage - 1));
      ScrollToOffset((item - GetCursor()) / m_itemsPerRow);
    }
  }
}

bool CGUIPanelContainer::HasPreviousPage() const
{
  return (GetOffset() > 0);
}

bool CGUIPanelContainer::HasNextPage() const
{
  return (GetOffset() != (int)GetRows() - m_itemsPerPage && (int)GetRows() > m_itemsPerPage);
}

void CGUIPanelContainer::ScrollToOffset(int offset)
{
  CGUIBaseContainer::ScrollToOffset(offset);
  SetCursor(GetCursor());
}
