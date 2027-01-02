/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "application/Application.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/legacy/Control.h"
#include "interfaces/legacy/Window.h"
#include "interfaces/legacy/WindowException.h"
#include "messaging/ApplicationMessenger.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

namespace
{

constexpr int WINDOW_ID = 5000;
constexpr int CONTROL_ID = 5001;

using KODI::GUILIB::TEST::CTestGUIComponent;
using KODI::GUILIB::TEST::CTestWinSystem;

class TestWindowExistingProxy : public ::testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponent>(CTestGUIComponent::InfoManager::WITH);
    AddWindow();

    m_previousMessenger = CServiceBroker::GetAppMessenger();
    m_messenger = std::make_shared<KODI::MESSAGING::CApplicationMessenger>();
    m_messenger->RegisterReceiver(&CServiceBroker::GetGUI()->GetWindowManager());
    m_messenger->SetGUIThread(std::this_thread::get_id());
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }

  void TearDown() override
  {
    CServiceBroker::RegisterAppMessenger(m_previousMessenger);
    // CGUIWindowManager::DeInitialize locks the gfx context, so the window system outlives the GUI
    m_gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

  static void AddWindow()
  {
    auto* window = new CGUIWindow(WINDOW_ID, "");
    AddControl(*window);
    CServiceBroker::GetGUI()->GetWindowManager().Add(window);
  }

  static void AddControl(CGUIWindow& window)
  {
    window.AddControl(new CGUIControlGroup(WINDOW_ID, CONTROL_ID, 0, 0, 10, 10));
  }

  // Removing the window manager's reference deletes the window
  static void RemoveWindow() { CServiceBroker::GetGUI()->GetWindowManager().Remove(WINDOW_ID); }

  void ProcessWindowMessages() { m_messenger->ProcessWindowMessages(); }

private:
  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestGUIComponent> m_gui;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previousMessenger;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_messenger;
};

class CClearingOnAddWindow : public CGUIWindow
{
public:
  enum class ClearTiming
  {
    BEFORE_INSERT,
    AFTER_INSERT,
  };

  CClearingOnAddWindow(int id, ClearTiming timing) : CGUIWindow(id, ""), m_timing(timing) {}

  void AddControl(CGUIControl* control, int position = -1) override
  {
    if (!m_cleared)
    {
      m_cleared = true;
      if (m_timing == ClearTiming::BEFORE_INSERT)
      {
        ClearAll();
        CGUIWindow::AddControl(control, position);
        return;
      }
      CGUIWindow::AddControl(control, position);
      ClearAll();
      return;
    }
    CGUIWindow::AddControl(control, position);
  }

private:
  ClearTiming m_timing;
  bool m_cleared{false};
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

TEST_F(TestWindowExistingProxy, GetControlThrowsAfterWindowIsDeleted)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  ASSERT_NE(window.getControl(CONTROL_ID), nullptr);

  RemoveWindow();

  EXPECT_THROW(window.getControl(CONTROL_ID), XBMCAddon::xbmcgui::WindowException);
}

TEST_F(TestWindowExistingProxy, GetControlForgetsControlsOfDeletedWindow)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  const XBMCAddon::xbmcgui::Control* control = window.getControl(CONTROL_ID);

  RemoveWindow();
  AddWindow();

  EXPECT_NE(window.getControl(CONTROL_ID), control);
}

TEST_F(TestWindowExistingProxy, GetControlForgetsClearedControls)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  const XBMCAddon::xbmcgui::Control* control = window.getControl(CONTROL_ID);

  CGUIWindow* guiWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_ID);
  guiWindow->ClearAll();
  AddControl(*guiWindow);

  EXPECT_NE(window.getControl(CONTROL_ID), control);
}

TEST_F(TestWindowExistingProxy, GetControlThrowsAfterControlIsDeleted)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  ASSERT_NE(window.getControl(CONTROL_ID), nullptr);

  CGUIWindow* guiWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_ID);
  const CGUIControl* guiControl = guiWindow->GetControl(CONTROL_ID);
  guiWindow->RemoveControl(guiControl);
  delete guiControl;

  EXPECT_THROW(window.getControl(CONTROL_ID), XBMCAddon::xbmcgui::WindowException);
}

TEST_F(TestWindowExistingProxy, GetControlForgetsReplacedControl)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  const XBMCAddon::xbmcgui::Control* control = window.getControl(CONTROL_ID);

  CGUIWindow* guiWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_ID);
  // kept until the new control exists, so that the two cannot share an address
  const std::unique_ptr<const CGUIControl> removed(guiWindow->GetControl(CONTROL_ID));
  guiWindow->RemoveControl(removed.get());
  AddControl(*guiWindow);

  EXPECT_NE(window.getControl(CONTROL_ID), control);
}

TEST_F(TestWindowExistingProxy, RemoveControlRefusesControlOfDeletedWindow)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::xbmcgui::Control* control = window.getControl(CONTROL_ID);

  RemoveWindow();
  AddWindow();

  EXPECT_THROW(window.removeControl(control), XBMCAddon::xbmcgui::WindowException);
}

TEST_F(TestWindowExistingProxy, RemoveControlRefusesReplacedControl)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::xbmcgui::Control* control = window.getControl(CONTROL_ID);

  CGUIWindow* guiWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_ID);
  // kept until the new control exists, so that the two cannot share an address
  const std::unique_ptr<const CGUIControl> removed(guiWindow->GetControl(CONTROL_ID));
  guiWindow->RemoveControl(removed.get());
  AddControl(*guiWindow);
  const CGUIControl* replacement = guiWindow->GetControl(CONTROL_ID);

  EXPECT_THROW(window.removeControl(control), XBMCAddon::xbmcgui::WindowException);
  EXPECT_EQ(guiWindow->GetControl(CONTROL_ID), replacement);
}

TEST_F(TestWindowExistingProxy, GetControlWaitsForFrameMoveGuard)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  std::unique_lock frameLock(g_application.GetFrameMoveGuard());

  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  const XBMCAddon::xbmcgui::Control* control{nullptr};

  std::thread worker(
      [&]()
      {
        started = true;
        control = window.getControl(CONTROL_ID);
        finished = true;
      });

  while (!started.load())
    std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_FALSE(finished.load());

  frameLock.unlock();
  worker.join();

  EXPECT_TRUE(finished.load());
  EXPECT_NE(control, nullptr);
}

TEST_F(TestWindowExistingProxy, GetFocusWaitsForFrameMoveGuard)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  std::unique_lock frameLock(g_application.GetFrameMoveGuard());

  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  bool threwWindowException{false};

  std::thread worker(
      [&]()
      {
        started = true;
        try
        {
          window.getFocus();
        }
        catch (const XBMCAddon::xbmcgui::WindowException&)
        {
          threwWindowException = true;
        }
        finished = true;
      });

  while (!started.load())
    std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_FALSE(finished.load());

  frameLock.unlock();
  worker.join();

  EXPECT_TRUE(finished.load());
  EXPECT_TRUE(threwWindowException);
}

TEST_F(TestWindowExistingProxy, AddControlCanBeRemovedAfterWindowClearsBeforeInsert)
{
  RemoveWindow();
  auto* guiWindow =
      new CClearingOnAddWindow(WINDOW_ID, CClearingOnAddWindow::ClearTiming::BEFORE_INSERT);
  CServiceBroker::GetGUI()->GetWindowManager().Add(guiWindow);

  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::ControlGroup> control(
      new XBMCAddon::xbmcgui::ControlGroup(0, 0, 10, 10));

  window.addControl(control.get());

  EXPECT_TRUE(guiWindow->ContainsControl(control->iControlId, control->pGUIControl));
  const int addedId = control->iControlId;
  EXPECT_NO_THROW(window.removeControl(control.get()));
  EXPECT_EQ(guiWindow->GetControl(addedId), nullptr);
}

TEST_F(TestWindowExistingProxy, AddControlsCanBeRemovedAfterWindowClearsBeforeInsert)
{
  RemoveWindow();
  auto* guiWindow =
      new CClearingOnAddWindow(WINDOW_ID, CClearingOnAddWindow::ClearTiming::BEFORE_INSERT);
  CServiceBroker::GetGUI()->GetWindowManager().Add(guiWindow);

  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::ControlGroup> control(
      new XBMCAddon::xbmcgui::ControlGroup(0, 0, 10, 10));

  window.addControls({control.get()});

  EXPECT_TRUE(guiWindow->ContainsControl(control->iControlId, control->pGUIControl));
  const int addedId = control->iControlId;
  EXPECT_NO_THROW(window.removeControl(control.get()));
  EXPECT_EQ(guiWindow->GetControl(addedId), nullptr);
}

TEST_F(TestWindowExistingProxy, AddControlStaysStaleWhenWindowClearsAfterInsert)
{
  RemoveWindow();
  auto* guiWindow =
      new CClearingOnAddWindow(WINDOW_ID, CClearingOnAddWindow::ClearTiming::AFTER_INSERT);
  CServiceBroker::GetGUI()->GetWindowManager().Add(guiWindow);

  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::ControlGroup> control(
      new XBMCAddon::xbmcgui::ControlGroup(0, 0, 10, 10));

  window.addControl(control.get());
  const int addedId = control->iControlId;
  guiWindow->AddControl(new CGUIControlGroup(WINDOW_ID, addedId, 0, 0, 10, 10));

  EXPECT_THROW(window.removeControl(control.get()), XBMCAddon::xbmcgui::WindowException);
  EXPECT_NE(guiWindow->GetControl(addedId), nullptr);
}

TEST_F(TestWindowExistingProxy, AddControlsRefreshesQueuedControlWhenLaterControlFails)
{
  RemoveWindow();
  auto* guiWindow =
      new CClearingOnAddWindow(WINDOW_ID, CClearingOnAddWindow::ClearTiming::BEFORE_INSERT);
  CServiceBroker::GetGUI()->GetWindowManager().Add(guiWindow);

  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::ControlGroup> control(
      new XBMCAddon::xbmcgui::ControlGroup(0, 0, 10, 10));

  std::atomic<bool> done{false};
  bool threw{false};
  std::thread worker(
      [&]()
      {
        try
        {
          window.addControls({control.get(), control.get()});
        }
        catch (const XBMCAddon::xbmcgui::WindowException&)
        {
          threw = true;
        }
        done = true;
      });

  while (!done.load())
  {
    {
      std::unique_lock frameLock(g_application.GetFrameMoveGuard());
      ProcessWindowMessages();
    }
    std::this_thread::yield();
  }
  worker.join();

  EXPECT_TRUE(threw);
  EXPECT_TRUE(guiWindow->ContainsControl(control->iControlId, control->pGUIControl));
  const int addedId = control->iControlId;
  EXPECT_NO_THROW(window.removeControl(control.get()));
  EXPECT_EQ(guiWindow->GetControl(addedId), nullptr);
}

TEST_F(TestWindowExistingProxy, RemoveControlWaitsForFrameMoveGuard)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::ControlGroup> control(
      new XBMCAddon::xbmcgui::ControlGroup(0, 0, 10, 10));
  std::unique_lock frameLock(g_application.GetFrameMoveGuard());

  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  bool threwWindowException{false};

  std::thread worker(
      [&]()
      {
        started = true;
        try
        {
          window.removeControl(control.get());
        }
        catch (const XBMCAddon::xbmcgui::WindowException&)
        {
          threwWindowException = true;
        }
        finished = true;
      });

  while (!started.load())
    std::this_thread::yield();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_FALSE(finished.load());

  frameLock.unlock();
  worker.join();

  EXPECT_TRUE(finished.load());
  EXPECT_TRUE(threwWindowException);
}

TEST_F(TestWindowExistingProxy, OwnWindowRemoveControlDoesNotWaitForFrameMoveGuard)
{
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::Window> window(new XBMCAddon::xbmcgui::Window(-1));
  XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::ControlGroup> control(
      new XBMCAddon::xbmcgui::ControlGroup(0, 0, 10, 10));
  std::unique_lock frameLock(g_application.GetFrameMoveGuard());

  std::promise<bool> threwPromise;
  auto threwFuture = threwPromise.get_future();

  std::thread worker(
      [&]()
      {
        bool threw{false};
        try
        {
          window->removeControl(control.get());
        }
        catch (const XBMCAddon::xbmcgui::WindowException&)
        {
          threw = true;
        }
        threwPromise.set_value(threw);
      });

  const auto status = threwFuture.wait_for(std::chrono::seconds(2));
  frameLock.unlock();
  worker.join();
  window->dispose();

  ASSERT_EQ(status, std::future_status::ready);
  EXPECT_TRUE(threwFuture.get());
}
