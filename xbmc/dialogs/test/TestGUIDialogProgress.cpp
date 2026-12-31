/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "application/Application.h"
#include "dialogs/GUIDialogProgress.h"
#include "guilib/IWindowManagerCallback.h"
#include "guilib/test/TestGUIStubs.h"
#include "messaging/ApplicationMessenger.h"

#include <memory>
#include <thread>

#include <gtest/gtest.h>

namespace
{
//! A progress dialog that is shown, and never closed
class CShownProgressDialog : public CGUIDialogProgress
{
public:
  CShownProgressDialog() { m_active = true; }

  void Hide() { m_active = false; }
};

//! Kodi quits as the dialog is first rendered
class CQuittingApplication : public IWindowManagerCallback
{
public:
  explicit CQuittingApplication(CShownProgressDialog& dialog) : m_dialog(dialog) {}

  void FrameMove(bool processEvents, bool processGUI) override {}
  void Render() override {}
  void Process() override
  {
    g_application.m_bStop = true;
    if (++m_rendered == 10)
      m_dialog.Hide(); // lets a test that fails end
  }

  int m_rendered{0};

private:
  CShownProgressDialog& m_dialog;
};
} // namespace

class TestGUIDialogProgress : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    CServiceBroker::GetAppMessenger()->SetProcessThread(std::this_thread::get_id());
    m_gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>();
    m_gui->GetWindowManager().SetCallback(m_application);
  }

  void TearDown() override
  {
    g_application.m_bStop = false;
    m_gui.reset();
    CServiceBroker::GetAppMessenger()->SetProcessThread({});
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  CShownProgressDialog m_dialog;
  CQuittingApplication m_application{m_dialog};

private:
  CWinSystemBase* m_previousWinSystem{nullptr};
  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> m_gui;
};

TEST_F(TestGUIDialogProgress, WaitEndsWhenKodiQuits)
{
  EXPECT_TRUE(m_dialog.Wait(1));
  EXPECT_EQ(1, m_application.m_rendered);
}
