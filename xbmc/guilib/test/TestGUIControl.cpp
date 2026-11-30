/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/GUIControl.h"

#include <gtest/gtest.h>

namespace
{
class CTestControl : public CGUIControl
{
public:
  CTestControl() { m_isCulled = false; }
  CGUIControl* Clone() const override { return new CTestControl(*this); }
  void ClearDirty() { m_controlDirtyState = 0; }
};
} // namespace

TEST(TestGUIControl, SetEnabledMarksDirtyOnlyWhenTheStateChanges)
{
  CTestControl parent;
  CTestControl control;
  control.SetParentControl(&parent);
  parent.ClearDirty();
  control.ClearDirty();

  control.SetEnabled(true);
  EXPECT_FALSE(control.IsControlDirty());
  EXPECT_FALSE(parent.IsControlDirty());

  control.SetEnabled(false);
  EXPECT_TRUE(control.IsControlDirty());
  EXPECT_TRUE(parent.IsControlDirty());

  parent.ClearDirty();
  control.ClearDirty();
  control.SetEnabled(false);
  EXPECT_FALSE(control.IsControlDirty());
  EXPECT_FALSE(parent.IsControlDirty());

  control.SetEnabled(true);
  EXPECT_TRUE(control.IsControlDirty());
  EXPECT_TRUE(parent.IsControlDirty());
}
