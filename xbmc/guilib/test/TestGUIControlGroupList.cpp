/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroupList.h"
#include "guilib/VisibleEffect.h"
#include "input/actions/ActionIDs.h"
#include "input/mouse/MouseEvent.h"

#include <memory>

#include <gtest/gtest.h>

using namespace KODI;

namespace
{
constexpr float ITEM_HEIGHT = 50.0f;
constexpr int ITEM_COUNT = 10;

class CGUITestComponent : public CGUIComponent
{
public:
  CGUITestComponent() : CGUIComponent(false)
  {
    m_guiInfoManager = std::make_unique<CGUIInfoManager>();
  }
};

// Registers a GUI component for the scope, as adding controls needs the info manager
class CScopedTestGUI
{
public:
  CScopedTestGUI() : m_previousGUI(CServiceBroker::GetGUI())
  {
    CServiceBroker::RegisterGUI(m_gui.get());
  }

  ~CScopedTestGUI()
  {
    m_gui.reset();
    if (m_previousGUI)
      CServiceBroker::RegisterGUI(m_previousGUI);
  }

private:
  CGUIComponent* m_previousGUI;
  std::unique_ptr<CGUITestComponent> m_gui{std::make_unique<CGUITestComponent>()};
};

// A vertical grouplist showing two of ten 50px items, with a 200 ms scroll
class CTestGroupList : public CGUIControlGroupList
{
public:
  CTestGroupList()
    : CGUIControlGroupList(
          0, 1, 0, 0, 100, 2 * ITEM_HEIGHT, 0, 0, VERTICAL, false, 0, CScroller(200))
  {
    for (int i = 0; i < ITEM_COUNT; ++i)
      AddControl(new CGUIControlGroup(0, 100 + i, 0, 0, 100, ITEM_HEIGHT));
    ValidateOffset();
  }

  using CGUIControlGroupList::ValidateOffset;

  float GetScrollTarget() const { return m_scroller.GetTarget(); }
  bool IsScrolling() const { return m_scroller.IsScrolling(); }

  void Wheel(int actionId) { OnMouseEvent(CPoint(), MOUSE::CMouseEvent(actionId)); }
  void Pan(float offsetY)
  {
    OnMouseEvent(CPoint(), MOUSE::CMouseEvent(ACTION_GESTURE_PAN, 0, 0, offsetY));
  }
};
} // namespace

TEST(TestGUIControlGroupList, ScrollerTargetIsWhereScrollEnds)
{
  CScroller scroller(200);
  scroller.SetValue(10);
  EXPECT_FLOAT_EQ(scroller.GetTarget(), 10);

  scroller.ScrollTo(60);
  EXPECT_FLOAT_EQ(scroller.GetValue(), 10);
  EXPECT_FLOAT_EQ(scroller.GetTarget(), 60);

  scroller.Stop();
  EXPECT_FLOAT_EQ(scroller.GetTarget(), 10);

  // exactly the requested end, which start + delta can miss by a rounding error
  scroller.SetValue(400.1f);
  scroller.ScrollTo(50.1f);
  EXPECT_EQ(scroller.GetTarget(), 50.1f);
}

TEST(TestGUIControlGroupList, WheelEventsDuringScrollAccumulate)
{
  CScopedTestGUI gui;
  CTestGroupList list;

  // the scroller isn't updated between events, as when they arrive within the scroll time
  list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  ASSERT_TRUE(list.IsScrolling());
  EXPECT_FLOAT_EQ(list.GetScrollTarget(), 3 * ITEM_HEIGHT);

  list.Wheel(ACTION_MOUSE_WHEEL_UP);
  list.Wheel(ACTION_MOUSE_WHEEL_UP);
  EXPECT_FLOAT_EQ(list.GetScrollTarget(), ITEM_HEIGHT);
}

TEST(TestGUIControlGroupList, WheelBurstStopsAtTheEnd)
{
  CScopedTestGUI gui;
  CTestGroupList list;

  for (int i = 0; i < 2 * ITEM_COUNT; ++i)
    list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  EXPECT_FLOAT_EQ(list.GetScrollTarget(), (ITEM_COUNT - 2) * ITEM_HEIGHT);

  for (int i = 0; i < 2 * ITEM_COUNT; ++i)
    list.Wheel(ACTION_MOUSE_WHEEL_UP);
  EXPECT_FLOAT_EQ(list.GetScrollTarget(), 0);
}

TEST(TestGUIControlGroupList, WheelUpAfterListShrinksDuringScroll)
{
  CScopedTestGUI gui;
  CTestGroupList list;

  for (int i = 0; i < 2 * ITEM_COUNT; ++i)
    list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  ASSERT_FLOAT_EQ(list.GetScrollTarget(), (ITEM_COUNT - 2) * ITEM_HEIGHT);

  // hide the last half of the items while the scroll is running
  for (int i = ITEM_COUNT / 2; i < ITEM_COUNT; ++i)
    list.GetControl(100 + i)->SetVisible(false);
  list.ValidateOffset();

  list.Wheel(ACTION_MOUSE_WHEEL_UP);
  EXPECT_FLOAT_EQ(list.GetScrollTarget(), (ITEM_COUNT / 2 - 3) * ITEM_HEIGHT);
}

TEST(TestGUIControlGroupList, WheelAfterPanDuringScroll)
{
  CScopedTestGUI gui;
  CTestGroupList list;

  list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  ASSERT_TRUE(list.IsScrolling());

  list.Pan(-3 * ITEM_HEIGHT);
  EXPECT_FALSE(list.IsScrolling());

  list.Wheel(ACTION_MOUSE_WHEEL_DOWN);
  EXPECT_FLOAT_EQ(list.GetScrollTarget(), 4 * ITEM_HEIGHT);
}
