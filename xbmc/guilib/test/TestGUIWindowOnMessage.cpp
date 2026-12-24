/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "guilib/GUIControl.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindow.h"
#include "guilib/test/TestGUIStubs.h"
#include "utils/TransformMatrix.h"
#include "windowing/GraphicContext.h"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

namespace
{

constexpr int WINDOW_ID = 5000;
constexpr int CONTROL_ID = 5001;

using KODI::GUILIB::TEST::CTestWinSystem;

class CScopedWinSystemRegistration
{
public:
  explicit CScopedWinSystemRegistration(CWinSystemBase& winSystem)
    : m_previousWinSystem(CServiceBroker::GetWinSystem())
  {
    CServiceBroker::RegisterWinSystem(&winSystem);
  }

  ~CScopedWinSystemRegistration()
  {
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

private:
  CWinSystemBase* m_previousWinSystem;
};

//! \brief A control that records the GUI scale it is handed a message with
class CScaleRecordingControl : public CGUIControl
{
public:
  CScaleRecordingControl(int parentId, int id, float& scaleX)
    : CGUIControl(parentId, id, 0.0f, 0.0f, 10.0f, 10.0f),
      m_scaleX(scaleX)
  {
  }

  CScaleRecordingControl* Clone() const override { return new CScaleRecordingControl(*this); }

  bool OnMessage(CGUIMessage& message) override
  {
    m_scaleX = CServiceBroker::GetWinSystem()->GetGfxContext().GetGUIScaleX();
    return CGUIControl::OnMessage(message);
  }

private:
  float& m_scaleX;
};

//! \brief A control that records allocation, resource release, destruction, and gfx lock state
class CLifecycleTestControl : public CGUIControl
{
public:
  struct State
  {
    std::atomic<bool> allocated{false};
    std::atomic<bool> freed{false};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> lockedDuringAlloc{false};
    std::atomic<bool> lockedDuringFree{false};
    std::atomic<bool> lockedDuringDestroy{false};
  };

  CLifecycleTestControl(int parentId, int id, State& state)
    : CGUIControl(parentId, id, 0.0f, 0.0f, 10.0f, 10.0f),
      m_state(state)
  {
  }

  ~CLifecycleTestControl() override
  {
    if (const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      m_state.lockedDuringDestroy.store(winSystem->GetGfxContext().IsLocked());
    m_state.destroyed.store(true);
  }

  CLifecycleTestControl* Clone() const override { return new CLifecycleTestControl(*this); }

  void AllocResources() override
  {
    if (const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      m_state.lockedDuringAlloc.store(winSystem->GetGfxContext().IsLocked());
    CGUIControl::AllocResources();
    m_state.allocated.store(true);
  }

  void FreeResources(bool immediately) override
  {
    if (const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      m_state.lockedDuringFree.store(winSystem->GetGfxContext().IsLocked());
    m_state.freed.store(true);
    CGUIControl::FreeResources(immediately);
  }

private:
  State& m_state;
};

//! \brief A window that records whether the graphics context lock is held during add/remove
class CLockRecordingWindow : public CGUIWindow
{
public:
  explicit CLockRecordingWindow(int id) : CGUIWindow(id, "") {}

  void AddControl(CGUIControl* control, int position = -1) override
  {
    if (const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      m_lockedDuringAdd.store(winSystem->GetGfxContext().IsLocked());
    CGUIWindow::AddControl(control, position);
  }

  bool RemoveControl(const CGUIControl* control) override
  {
    if (const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      m_lockedDuringRemove.store(winSystem->GetGfxContext().IsLocked());
    return CGUIWindow::RemoveControl(control);
  }

  std::atomic<bool> m_lockedDuringAdd{false};
  std::atomic<bool> m_lockedDuringRemove{false};
};

//! \brief A control that records that it was deleted
class CDeletionRecordingControl : public CGUIControl
{
public:
  CDeletionRecordingControl(int parentId, int id, bool& deleted)
    : CGUIControl(parentId, id, 0.0f, 0.0f, 10.0f, 10.0f),
      m_deleted(deleted)
  {
  }

  ~CDeletionRecordingControl() override { m_deleted = true; }

  CDeletionRecordingControl* Clone() const override { return new CDeletionRecordingControl(*this); }

private:
  bool& m_deleted;
};

} // namespace

TEST(TestGUIWindowOnMessage, RefreshTimerReplacesTheScaleLeftByAnotherWindow)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);

  float scaleX = 0.0f;
  CGUIWindow window(WINDOW_ID, "");
  window.AddControl(new CScaleRecordingControl(WINDOW_ID, CONTROL_ID, scaleX));

  // the scale of whatever was drawn last
  winSystem.GetGfxContext().SetTransform(TransformMatrix(), 2.0f, 2.0f);

  CGUIMessage message(GUI_MSG_REFRESH_TIMER, 0, 0);
  window.OnMessage(message);

  EXPECT_FLOAT_EQ(1.0f, scaleX);
}

TEST(TestGUIWindowOnMessage, AddControlHoldsGraphicsLock)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CLifecycleTestControl::State state;
  CLockRecordingWindow window(WINDOW_ID);

  CGUIControl* control = new CLifecycleTestControl(WINDOW_ID, CONTROL_ID, state);
  ASSERT_FALSE(winSystem.GetGfxContext().IsLocked());

  CGUIMessage message(GUI_MSG_ADD_CONTROL, 0, 0);
  message.SetPointer(control);
  EXPECT_TRUE(window.OnMessage(message));

  EXPECT_TRUE(state.allocated.load());
  EXPECT_TRUE(state.lockedDuringAlloc.load());
  EXPECT_TRUE(window.m_lockedDuringAdd.load());
  EXPECT_EQ(control, window.GetControl(CONTROL_ID));
  EXPECT_FALSE(winSystem.GetGfxContext().IsLocked());
}

TEST(TestGUIWindowOnMessage, RemoveControlHoldsGraphicsLock)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CLifecycleTestControl::State state;
  CLockRecordingWindow window(WINDOW_ID);

  CGUIControl* control = new CLifecycleTestControl(WINDOW_ID, CONTROL_ID, state);
  window.AddControl(control);
  ASSERT_EQ(control, window.GetControl(CONTROL_ID));
  ASSERT_FALSE(winSystem.GetGfxContext().IsLocked());

  CGUIMessage message(GUI_MSG_REMOVE_CONTROL, 0, 0);
  message.SetPointer(control);
  EXPECT_TRUE(window.OnMessage(message));

  EXPECT_EQ(nullptr, window.GetControl(CONTROL_ID));
  EXPECT_TRUE(state.freed.load());
  EXPECT_TRUE(state.destroyed.load());
  EXPECT_TRUE(state.lockedDuringFree.load());
  EXPECT_TRUE(state.lockedDuringDestroy.load());
  EXPECT_TRUE(window.m_lockedDuringRemove.load());
  EXPECT_FALSE(winSystem.GetGfxContext().IsLocked());
}

TEST(TestGUIWindowOnMessage, AddControlWaitsForGraphicsLock)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CLifecycleTestControl::State state;
  CLockRecordingWindow window(WINDOW_ID);

  CGUIControl* control = new CLifecycleTestControl(WINDOW_ID, CONTROL_ID, state);

  std::unique_lock gfxLock(winSystem.GetGfxContext());

  std::promise<void> started;
  std::promise<void> done;
  auto startedFuture = started.get_future();
  auto doneFuture = done.get_future();
  bool handled = false;

  std::thread worker(
      [&]()
      {
        CGUIMessage message(GUI_MSG_ADD_CONTROL, 0, 0);
        message.SetPointer(control);
        started.set_value();
        handled = window.OnMessage(message);
        done.set_value();
      });

  startedFuture.wait();
  EXPECT_EQ(std::future_status::timeout, doneFuture.wait_for(std::chrono::milliseconds(50)));
  EXPECT_FALSE(state.allocated.load());
  EXPECT_EQ(nullptr, window.GetControl(CONTROL_ID));

  gfxLock.unlock();
  worker.join();

  EXPECT_TRUE(handled);
  EXPECT_TRUE(state.allocated.load());
  EXPECT_TRUE(state.lockedDuringAlloc.load());
  EXPECT_TRUE(window.m_lockedDuringAdd.load());
  EXPECT_EQ(control, window.GetControl(CONTROL_ID));
  EXPECT_FALSE(winSystem.GetGfxContext().IsLocked());
}

TEST(TestGUIWindowOnMessage, RemoveControlWaitsForGraphicsLock)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CLifecycleTestControl::State state;
  CLockRecordingWindow window(WINDOW_ID);

  CGUIControl* control = new CLifecycleTestControl(WINDOW_ID, CONTROL_ID, state);
  window.AddControl(control);
  ASSERT_EQ(control, window.GetControl(CONTROL_ID));

  std::unique_lock gfxLock(winSystem.GetGfxContext());

  std::promise<void> started;
  std::promise<void> done;
  auto startedFuture = started.get_future();
  auto doneFuture = done.get_future();
  bool handled = false;

  std::thread worker(
      [&]()
      {
        CGUIMessage message(GUI_MSG_REMOVE_CONTROL, 0, 0);
        message.SetPointer(control);
        started.set_value();
        handled = window.OnMessage(message);
        done.set_value();
      });

  startedFuture.wait();
  EXPECT_EQ(std::future_status::timeout, doneFuture.wait_for(std::chrono::milliseconds(50)));
  EXPECT_EQ(control, window.GetControl(CONTROL_ID));
  EXPECT_FALSE(state.freed.load());
  EXPECT_FALSE(state.destroyed.load());

  gfxLock.unlock();
  worker.join();

  EXPECT_TRUE(handled);
  EXPECT_EQ(nullptr, window.GetControl(CONTROL_ID));
  EXPECT_TRUE(state.freed.load());
  EXPECT_TRUE(state.destroyed.load());
  EXPECT_TRUE(state.lockedDuringFree.load());
  EXPECT_TRUE(state.lockedDuringDestroy.load());
  EXPECT_TRUE(window.m_lockedDuringRemove.load());
  EXPECT_FALSE(winSystem.GetGfxContext().IsLocked());
}

TEST(TestGUIWindowOnMessage, RemoveControlKeepsControlThatIsNotInTheWindow)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);

  bool deleted = false;
  auto* control = new CDeletionRecordingControl(WINDOW_ID, CONTROL_ID, deleted);
  CGUIWindow window(WINDOW_ID, "");

  CGUIMessage message(GUI_MSG_REMOVE_CONTROL, 0, 0);
  message.SetPointer(control);
  window.OnMessage(message);

  EXPECT_FALSE(deleted);
  if (!deleted)
    delete control;
}
