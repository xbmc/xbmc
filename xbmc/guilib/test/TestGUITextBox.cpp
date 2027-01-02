/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/DirtyRegion.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUITextBox.h"
#include "guilib/GUIWindow.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/test/TestGUIStubs.h"

#include <memory>
#include <tuple>

#include <gtest/gtest.h>
#include <tinyxml2.h>

namespace
{
class TestTextBox : public CGUITextBox
{
public:
  explicit TestTextBox(int parentID = 0) : CGUITextBox(parentID, 1, 0, 0, 100, 100, CLabelInfo{}) {}

  using CGUITextBox::IsScrolling;

  void SetLongText(size_t lines = 40)
  {
    const vecText line{'t', 'e', 'x', 't'};
    m_lines.assign(lines, CGUIString(line.begin(), line.end(), true));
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

class TestWindow : public CGUIWindow
{
public:
  TestWindow() : CGUIWindow(5000, "") { DynamicResourceAlloc(false); }
  bool IsSoundEnabled() const override { return false; }
};

class TestGUITextBoxWindow : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    m_previousGUI = CServiceBroker::GetGUI();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>(
        KODI::GUILIB::TEST::CTestGUIComponent::InfoManager::WITH);
  }

  void TearDown() override
  {
    m_gui.reset();
    CServiceBroker::RegisterGUI(m_previousGUI);
    CServiceBroker::RegisterWinSystem(m_previousWinSystem);
  }

private:
  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  CGUIComponent* m_previousGUI{nullptr};
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> m_gui;
};

class TestInterruptedAutoScroll : public TestGUITextBoxWindow
{
protected:
  void SetUp() override
  {
    TestGUITextBoxWindow::SetUp();
    tinyxml2::XMLDocument xml;
    ASSERT_EQ(tinyxml2::XML_SUCCESS, xml.Parse(R"(<autoscroll delay="50" time="100"/>)"));
    m_textbox.SetFont(&m_font);
    m_textbox.SetLongText();
    m_textbox.SetAutoScrolling(&xml);

    CDirtyRegionList dirty;
    m_textbox.DoProcess(1000, dirty);
    m_textbox.DoProcess(1060, dirty);
    m_textbox.DoProcess(1101, dirty);
    ASSERT_TRUE(m_textbox.IsScrolling());
    m_textbox.Render();
  }

  void ExpectOneRedraw()
  {
    CDirtyRegionList dirty;
    m_textbox.DoProcess(1117, dirty);
    EXPECT_FALSE(m_textbox.IsScrolling());
    EXPECT_EQ(1u, dirty.size());

    dirty.clear();
    m_textbox.DoProcess(1133, dirty);
    EXPECT_TRUE(dirty.empty());
  }

  CGUIFont m_font{"test", 0, 0xffffffff, 0, 1.0f, 20.0f, nullptr};
  TestTextBox m_textbox;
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
    group.QueueAnimation(ANIM_TYPE_WINDOW_OPEN);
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
  clone->QueueAnimation(ANIM_TYPE_WINDOW_OPEN);
  EXPECT_EQ(std::get<0>(GetParam()) != ResetOnLoad::Enabled,
            clone->GetCondition(CONTAINER_HAS_PREVIOUS, 0));
}

INSTANTIATE_TEST_SUITE_P(ManualAndAutoScroll,
                         TestGUITextBox,
                         testing::Combine(testing::Values(ResetOnLoad::Default,
                                                          ResetOnLoad::Disabled,
                                                          ResetOnLoad::Enabled),
                                          testing::Bool()));

TEST_F(TestGUITextBoxWindow, AutoScrollStaysActiveBetweenLines)
{
  TestTextBox textbox;
  textbox.SetLongText(12); // Two advances beyond the initial ten lines.
  textbox.SetAutoScrolling(10, 100, 5000);
  CDirtyRegionList dirty;
  textbox.Process(1000, dirty);
  EXPECT_FALSE(textbox.IsScrolling());

  textbox.Process(1050, dirty);
  EXPECT_TRUE(textbox.IsScrolling());
  textbox.Process(1101, dirty);
  EXPECT_TRUE(textbox.IsScrolling());

  textbox.Process(1151, dirty);
  EXPECT_TRUE(textbox.IsScrolling());
  textbox.Process(1202, dirty);
  EXPECT_FALSE(textbox.IsScrolling());
}

TEST_F(TestInterruptedAutoScroll, ConditionTurnsFalse)
{
  m_textbox.SetAutoScrolling(50, 100, 5000, "false");
  ExpectOneRedraw();
}

TEST_F(TestInterruptedAutoScroll, ScrollToCurrentLine)
{
  m_textbox.Scroll(1);
  ExpectOneRedraw();
}

TEST_F(TestInterruptedAutoScroll, LongerDelay)
{
  m_textbox.SetAutoScrolling(1000, 100, 5000);
  ExpectOneRedraw();
}

TEST_F(TestGUITextBoxWindow, VisibilityRefreshPreservesScrollingButReopeningResets)
{
  auto* window = new TestWindow;
  ASSERT_TRUE(CServiceBroker::GetGUI()->GetWindowManager().Add(window));
  auto* textbox = new TestTextBox(5000);
  textbox->SetResetOnLoad(true);
  textbox->SetAutoScrolling(3000, 200, 5000);
  window->AddControl(textbox);
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0);
  ASSERT_TRUE(window->OnMessage(init));
  textbox->SetScrolledState();

  // Plugin refresh repeats visibility initialization without reopening the window.
  window->SetInitialVisibility();
  window->SetInitialVisibility();
  textbox->ExpectScrolledState();

  CGUIMessage deinit(GUI_MSG_WINDOW_DEINIT, 0, 0);
  ASSERT_TRUE(window->OnMessage(deinit));
  ASSERT_TRUE(window->OnMessage(init));
  textbox->ExpectReset();
}
