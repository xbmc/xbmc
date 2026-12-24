/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/legacy/Control.h"
#include "interfaces/legacy/Window.h"
#include "interfaces/legacy/WindowException.h"

#include <memory>

#include <gtest/gtest.h>

namespace
{

constexpr int WINDOW_ID = 5000;

using KODI::GUILIB::TEST::CTestGUIComponent;
using KODI::GUILIB::TEST::CTestWinSystem;

class TestWindowExistingProxy : public ::testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponent>();
    AddWindow();
  }

  void TearDown() override
  {
    // CGUIWindowManager::DeInitialize locks the gfx context, so the window system outlives the GUI
    m_gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

  static void AddWindow()
  {
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CGUIWindow(WINDOW_ID, ""));
  }

  // Removing the window manager's reference deletes the window
  static void RemoveWindow() { CServiceBroker::GetGUI()->GetWindowManager().Remove(WINDOW_ID); }

private:
  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestGUIComponent> m_gui;
};

} // namespace

TEST_F(TestWindowExistingProxy, ThrowsAfterWindowIsDeleted)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  window.setProperty("key", "value");
  EXPECT_EQ(window.getProperty("key"), "value");

  RemoveWindow();

  EXPECT_THROW(window.getProperty("key"), XBMCAddon::xbmcgui::WindowException);
}

TEST_F(TestWindowExistingProxy, FailedAddControlLeavesControlUnused)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::xbmcgui::ControlLabel label(0, 0, 100, 20, "label");

  RemoveWindow();

  EXPECT_THROW(window.addControl(&label), XBMCAddon::xbmcgui::WindowException);
  EXPECT_EQ(label.getId(), 0);
}

TEST_F(TestWindowExistingProxy, FollowsWindowIdToNewWindow)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  window.setProperty("key", "value");

  RemoveWindow();
  AddWindow();

  EXPECT_EQ(window.getProperty("key"), "");
}
