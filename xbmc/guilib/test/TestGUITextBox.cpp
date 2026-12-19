/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/GUIControlGroup.h"
#include "guilib/GUITextBox.h"
#include "guilib/guiinfo/GUIInfoLabels.h"

#include <memory>
#include <tuple>

#include <gtest/gtest.h>

namespace
{
class TestTextBox : public CGUITextBox
{
public:
  TestTextBox() : CGUITextBox(0, 1, 0, 0, 100, 100, CLabelInfo{}) {}

  void SetLongText()
  {
    const vecText line{'t', 'e', 'x', 't'};
    m_lines.assign(40, CGUIString(line.begin(), line.end(), true));
  }

  void SetScrolledState()
  {
    m_offset = 5;
    m_scrollOffset = 45;
    m_scrollSpeed = 0.05f;
    m_lastRenderTime = 1000;
    m_autoScrollDelayTime = 4000;
    if (m_autoScrollRepeatAnim)
      m_autoScrollRepeatAnim->QueueAnimation(ANIM_PROCESS_NORMAL);
  }

  void ExpectReset() const
  {
    EXPECT_EQ(0u, m_offset);
    EXPECT_FLOAT_EQ(0, m_scrollOffset);
    EXPECT_FLOAT_EQ(0, m_scrollSpeed);
    EXPECT_EQ(0u, m_lastRenderTime);
    EXPECT_EQ(0u, m_autoScrollDelayTime);
    if (m_autoScrollRepeatAnim)
    {
      EXPECT_EQ(ANIM_PROCESS_NONE, m_autoScrollRepeatAnim->GetProcess());
      EXPECT_EQ(ANIM_PROCESS_NONE, m_autoScrollRepeatAnim->GetQueuedProcess());
    }
  }

  void ExpectScrolledState() const
  {
    EXPECT_EQ(5u, m_offset);
    EXPECT_FLOAT_EQ(45, m_scrollOffset);
    EXPECT_FLOAT_EQ(0.05f, m_scrollSpeed);
    EXPECT_EQ(1000u, m_lastRenderTime);
    EXPECT_EQ(4000u, m_autoScrollDelayTime);
    if (m_autoScrollRepeatAnim)
      EXPECT_EQ(ANIM_PROCESS_NORMAL, m_autoScrollRepeatAnim->GetQueuedProcess());
  }
};

enum class ResetOnLoad
{
  Default,
  Disabled,
  Enabled,
};

class TestGUITextBox : public testing::TestWithParam<std::tuple<ResetOnLoad, bool>>
{
protected:
  void Configure(CGUITextBox& textbox) const
  {
    const auto [resetOnLoad, autoScroll] = GetParam();
    if (resetOnLoad != ResetOnLoad::Default)
      textbox.SetResetOnLoad(resetOnLoad == ResetOnLoad::Enabled);
    if (autoScroll)
      textbox.SetAutoScrolling(3000, 200, 5000);
  }
};
} // namespace

TEST_P(TestGUITextBox, ReopeningCachedWindowResetsScrollingOnlyWhenEnabled)
{
  CGUIControlGroup group;
  auto* textbox = new TestTextBox;
  group.AddControl(textbox);
  Configure(*textbox);

  // Reuse the same control without changing its text or freeing resources.
  for (int open = 0; open < 2; ++open)
  {
    textbox->SetScrolledState();
    group.SetInitialVisibility();
    if (std::get<0>(GetParam()) == ResetOnLoad::Enabled)
      textbox->ExpectReset();
    else
      textbox->ExpectScrolledState();
  }
}

TEST_P(TestGUITextBox, ClonePreservesResetOnLoadSetting)
{
  TestTextBox original;
  Configure(original);
  original.SetLongText();
  std::unique_ptr<CGUITextBox> clone(original.Clone());

  clone->Scroll(20);
  ASSERT_TRUE(clone->GetCondition(CONTAINER_HAS_PREVIOUS, 0));
  clone->SetInitialVisibility();
  EXPECT_EQ(std::get<0>(GetParam()) != ResetOnLoad::Enabled,
            clone->GetCondition(CONTAINER_HAS_PREVIOUS, 0));
}

INSTANTIATE_TEST_SUITE_P(ManualAndAutoScroll,
                         TestGUITextBox,
                         testing::Combine(testing::Values(ResetOnLoad::Default,
                                                          ResetOnLoad::Disabled,
                                                          ResetOnLoad::Enabled),
                                          testing::Bool()));
