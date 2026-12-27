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
#include "guilib/GUILabel.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/legacy/Control.h"
#include "interfaces/legacy/Window.h"
#include "interfaces/legacy/WindowException.h"
#include "messaging/ApplicationMessenger.h"

#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <gtest/gtest.h>

namespace
{

constexpr int WINDOW_A = 5000;
constexpr int WINDOW_B = 5100;

using KODI::GUILIB::TEST::CTestGUIComponent;
using KODI::GUILIB::TEST::CTestWinSystem;
using XBMCAddon::AddonClass;
using XBMCAddon::xbmcgui::ControlGroup;
using XBMCAddon::xbmcgui::ControlLabel;
using XBMCAddon::xbmcgui::Window;

class CTrackedControl : public ControlGroup
{
public:
  explicit CTrackedControl(bool& deleted) : ControlGroup(0, 0, 10, 10), m_deleted(deleted) {}
  ~CTrackedControl() override { m_deleted = true; }

private:
  bool& m_deleted;
};

class CSilentWindow : public CGUIWindow
{
public:
  using CGUIWindow::CGUIWindow;
  bool IsSoundEnabled() const override { return false; }
};

//! \brief Two windows, with GUI messages delivered on the test thread
class TestWindowControls : public ::testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponent>(CTestGUIComponent::InfoManager::WITH);
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CSilentWindow(WINDOW_A, ""));
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CSilentWindow(WINDOW_B, ""));

    m_previousMessenger = CServiceBroker::GetAppMessenger();
    m_messenger = std::make_shared<KODI::MESSAGING::CApplicationMessenger>();
    m_messenger->RegisterReceiver(&CServiceBroker::GetGUI()->GetWindowManager());
    m_messenger->SetGUIThread(std::this_thread::get_id());
    m_messenger->SetProcessThread(std::this_thread::get_id());
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }

  void TearDown() override
  {
    // DeInitialize closes active windows (checking IsProcessThread) and locks the gfx context,
    // so both the test messenger and window system outlive the GUI
    m_gui.reset();
    CServiceBroker::RegisterAppMessenger(m_previousMessenger);
    CServiceBroker::UnregisterWinSystem();
  }

  static CGUIWindow* GUIWindow(int id)
  {
    return CServiceBroker::GetGUI()->GetWindowManager().GetWindow(id);
  }

  static AddonClass::Ref<ControlGroup> NewControl()
  {
    return AddonClass::Ref<ControlGroup>(new ControlGroup(0, 0, 10, 10));
  }

  static CGUILabelControl* AddLabelControl(CGUIWindow* window,
                                           int controlId,
                                           const std::string& text)
  {
    auto* label =
        new CGUILabelControl(window->GetID(), controlId, 0, 0, 10, 10, CLabelInfo{}, false, false);
    label->SetLabel(text);
    window->AddControl(label);
    return label;
  }

  static AddonClass::Ref<ControlLabel> NewLabel(const std::string& text)
  {
    return AddonClass::Ref<ControlLabel>(new ControlLabel(0, 0, 10, 10, text));
  }

private:
  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestGUIComponent> m_gui;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previousMessenger;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_messenger;
};

} // namespace

TEST_F(TestWindowControls, UnloadedWindowForgetsItsControls)
{
  Window windowA(WINDOW_A);
  Window windowB(WINDOW_B);
  auto moved = NewControl();
  windowA.addControl(moved.get()); // 3001 in A

  // as a skin unload does: the Python window resets its controls, then the window deletes them
  windowA.OnWindowUnload();
  GUIWindow(WINDOW_A)->FreeResources(true);

  auto ownA = NewControl();
  windowA.addControl(ownA.get()); // 3002 in A
  auto firstB = NewControl();
  windowB.addControl(firstB.get()); // 3001 in B
  windowB.addControl(moved.get()); // 3002 in B
  ASSERT_EQ(ownA->iControlId, moved->iControlId);

  EXPECT_EQ(windowA.getControl(ownA->iControlId), ownA.get());
}

TEST_F(TestWindowControls, UnloadedControlsLiveUntilDispose)
{
  bool deleted = false;
  Window windowA(WINDOW_A);
  // the window's list holds the only reference, as for a control getControl() just returned
  windowA.addControl(AddonClass::Ref<ControlGroup>(new CTrackedControl(deleted)).get());

  windowA.OnWindowUnload();
  GUIWindow(WINDOW_A)->FreeResources(true);

  EXPECT_FALSE(deleted);
}

TEST_F(TestWindowControls, ControlOfAnotherWindowIsNotRemoved)
{
  Window windowA(WINDOW_A);
  Window windowB(WINDOW_B);
  auto ownA = NewControl();
  windowA.addControl(ownA.get()); // 3001 in A
  auto ownB = NewControl();
  windowB.addControl(ownB.get()); // 3001 in B
  ASSERT_EQ(ownA->iControlId, ownB->iControlId);

  EXPECT_THROW(windowA.removeControl(ownB.get()), XBMCAddon::xbmcgui::WindowException);
  EXPECT_EQ(GUIWindow(WINDOW_B)->GetControl(ownB->iControlId), ownB->pGUIControl);
  EXPECT_EQ(windowA.getControl(ownA->iControlId), ownA.get());
}

TEST_F(TestWindowControls, DetachedControlLabelSetLabelUpdatesStoredTextOnly)
{
  CGUILabelControl* unidentified = AddLabelControl(GUIWindow(WINDOW_A), 0, "Clock");
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);

  auto label = NewLabel("Initial");
  label->setLabel("Updated");
  wm.DispatchThreadMessages();

  EXPECT_EQ(label->getLabel(), "Updated");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");

  Window windowA(WINDOW_A);
  windowA.addControl(label.get());
  ASSERT_NE(label->pGUIControl, nullptr);
  EXPECT_EQ(label->pGUIControl->GetDescription(), "Updated");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");
}

TEST_F(TestWindowControls, DisposedWindowControlLabelSetLabelDoesNotOverwriteActiveWindow)
{
  CGUILabelControl* unidentified = AddLabelControl(GUIWindow(WINDOW_A), 0, "Clock");
  CGUILabelControl* skinLabel = AddLabelControl(GUIWindow(WINDOW_A), 2, "Original");
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);

  AddonClass::Ref<ControlLabel> detached;
  {
    Window tempWindow(WINDOW_A);
    detached = dynamic_cast<ControlLabel*>(tempWindow.getControl(2));
    ASSERT_NE(detached.get(), nullptr);
  }
  ASSERT_EQ(detached->pGUIControl, nullptr);

  detached->setLabel("HELLO");
  wm.DispatchThreadMessages();

  EXPECT_EQ(detached->getLabel(), "HELLO");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");
  EXPECT_EQ(skinLabel->GetDescription(), "Original");
}

TEST_F(TestWindowControls, RemovedControlLabelSetLabelDoesNotOverwriteActiveWindow)
{
  CGUILabelControl* unidentified = AddLabelControl(GUIWindow(WINDOW_A), 0, "Clock");
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);

  Window windowA(WINDOW_A);
  auto label = NewLabel("Initial");
  windowA.addControl(label.get());
  windowA.removeControl(label.get());
  ASSERT_EQ(label->pGUIControl, nullptr);

  label->setLabel("HELLO");
  wm.DispatchThreadMessages();

  EXPECT_EQ(label->getLabel(), "HELLO");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");
}

TEST_F(TestWindowControls, UnloadedControlLabelSetLabelDoesNotOverwriteActiveWindow)
{
  CGUILabelControl* unidentified = AddLabelControl(GUIWindow(WINDOW_A), 0, "Clock");
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);

  Window windowB(WINDOW_B);
  auto label = NewLabel("Initial");
  windowB.addControl(label.get());
  windowB.OnWindowUnload();
  GUIWindow(WINDOW_B)->FreeResources(true);
  ASSERT_EQ(label->pGUIControl, nullptr);

  label->setLabel("HELLO");
  wm.DispatchThreadMessages();

  EXPECT_EQ(label->getLabel(), "HELLO");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");
}

TEST_F(TestWindowControls, AttachedControlLabelSetLabelUpdatesOnlyItsControl)
{
  CGUILabelControl* unidentified = AddLabelControl(GUIWindow(WINDOW_A), 0, "Clock");
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);

  Window windowA(WINDOW_A);
  auto label = NewLabel("Initial");
  windowA.addControl(label.get());
  ASSERT_NE(label->pGUIControl, nullptr);
  ASSERT_EQ(label->pGUIControl->GetDescription(), "Initial");

  label->setLabel("Updated");
  wm.DispatchThreadMessages();

  EXPECT_EQ(label->getLabel(), "Updated");
  EXPECT_EQ(label->pGUIControl->GetDescription(), "Updated");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");
}

TEST_F(TestWindowControls, ControlLabelSetLabelDoesNotWaitForFrameMoveGuard)
{
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);

  Window windowA(WINDOW_A);
  auto label = NewLabel("Initial");
  windowA.addControl(label.get());
  ASSERT_NE(label->pGUIControl, nullptr);

  std::unique_lock frameGuard(g_application.GetFrameMoveGuard());

  std::promise<void> done;
  auto future = done.get_future();
  std::thread worker(
      [&]
      {
        label->setLabel("Updated");
        done.set_value();
      });

  const auto status = future.wait_for(std::chrono::seconds(5));
  frameGuard.unlock();
  worker.join();

  ASSERT_EQ(status, std::future_status::ready);
  wm.DispatchThreadMessages();
  EXPECT_EQ(label->getLabel(), "Updated");
  EXPECT_EQ(label->pGUIControl->GetDescription(), "Updated");
}

TEST_F(TestWindowControls, ControlLabelSetLabelDoesNotWaitForGfxContext)
{
  auto& wm = CServiceBroker::GetGUI()->GetWindowManager();
  wm.ActivateWindow(WINDOW_A);
  ASSERT_EQ(wm.GetActiveWindow(), WINDOW_A);
  auto* unidentified = AddLabelControl(GUIWindow(WINDOW_A), 0, "Clock");

  auto neverAdded = NewLabel("Initial");

  Window windowA(WINDOW_A);
  auto attached = NewLabel("Initial");
  windowA.addControl(attached.get());
  ASSERT_NE(attached->pGUIControl, nullptr);

  auto removed = NewLabel("Initial");
  windowA.addControl(removed.get());
  windowA.removeControl(removed.get());
  ASSERT_EQ(removed->pGUIControl, nullptr);

  std::unique_lock gfxLock(CServiceBroker::GetWinSystem()->GetGfxContext());

  std::promise<void> done;
  auto future = done.get_future();
  std::thread worker(
      [&]
      {
        neverAdded->setLabel("UpdatedNeverAdded");
        removed->setLabel("UpdatedRemoved");
        attached->setLabel("UpdatedAttached");
        done.set_value();
      });

  const auto status = future.wait_for(std::chrono::seconds(5));
  gfxLock.unlock();
  worker.join();

  ASSERT_EQ(status, std::future_status::ready);
  wm.DispatchThreadMessages();
  EXPECT_EQ(neverAdded->getLabel(), "UpdatedNeverAdded");
  EXPECT_EQ(removed->getLabel(), "UpdatedRemoved");
  EXPECT_EQ(attached->getLabel(), "UpdatedAttached");
  EXPECT_EQ(attached->pGUIControl->GetDescription(), "UpdatedAttached");
  EXPECT_EQ(unidentified->GetDescription(), "Clock");
}
