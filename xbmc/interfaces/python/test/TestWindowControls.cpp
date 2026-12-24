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
#include "messaging/ApplicationMessenger.h"

#include <memory>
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
using XBMCAddon::xbmcgui::Window;

class CTrackedControl : public ControlGroup
{
public:
  explicit CTrackedControl(bool& deleted) : ControlGroup(0, 0, 10, 10), m_deleted(deleted) {}
  ~CTrackedControl() override { m_deleted = true; }

private:
  bool& m_deleted;
};

//! \brief Two windows, with GUI messages delivered on the test thread
class TestWindowControls : public ::testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponent>(CTestGUIComponent::InfoManager::WITH);
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CGUIWindow(WINDOW_A, ""));
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CGUIWindow(WINDOW_B, ""));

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

  static CGUIWindow* GUIWindow(int id)
  {
    return CServiceBroker::GetGUI()->GetWindowManager().GetWindow(id);
  }

  static AddonClass::Ref<ControlGroup> NewControl()
  {
    return AddonClass::Ref<ControlGroup>(new ControlGroup(0, 0, 10, 10));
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
