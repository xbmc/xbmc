/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "dialogs/GUIDialogExtendedProgressBar.h"
#include "guilib/DirtyRegion.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControl.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/test/TestGUIStubs.h"
#include "interfaces/legacy/Dialog.h"
#include "interfaces/legacy/WindowException.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/IMessageTarget.h"
#include "messaging/ThreadMessage.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"

#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::MESSAGING;

namespace
{
using KODI::GUILIB::TEST::CTestGUIComponent;
using KODI::GUILIB::TEST::CTestWinSystem;
using XBMCAddon::AddonClass;
using XBMCAddon::xbmcgui::DialogProgressBG;
using XBMCAddon::xbmcgui::WindowException;

//! \brief Records the messages the window manager would receive on the GUI thread
class CRecordingTarget : public IMessageTarget
{
public:
  int GetMessageMask() override { return TMSG_MASK_WINDOWMANAGER; }
  void OnApplicationMessage(ThreadMessage* msg) override { m_messages.push_back(*msg); }

  std::vector<ThreadMessage> m_messages;
};

//! \brief Lets the test call the hook a skin load runs and see the dialog's state
class CLoadableProgressBar : public CGUIDialogExtendedProgressBar
{
public:
  using CGUIDialogExtendedProgressBar::m_active;
  using CGUIDialogExtendedProgressBar::m_handles;
  using CGUIDialogExtendedProgressBar::OnWindowLoaded;
  using CGUIDialogExtendedProgressBar::UpdateState;
};

//! \brief Counts how often the window processes it
class CCountingControl : public CGUIControl
{
public:
  CCountingControl() : CGUIControl(0, 1, 0, 0, 10, 10) {}
  CCountingControl* Clone() const override { return new CCountingControl(*this); }
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyregions) override { ++m_processed; }

  int m_processed{0};
};

class TestDialogProgressBG : public ::testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponent>();
    // the window manager owns the dialog
    m_dialog = new CLoadableProgressBar();
    CServiceBroker::GetGUI()->GetWindowManager().Add(m_dialog);

    m_previousMessenger = CServiceBroker::GetAppMessenger();
    m_messenger = std::make_shared<CApplicationMessenger>();
    m_messenger->RegisterReceiver(&m_target);
    // CGUIWindow::Close() then closes inline instead of waiting for the GUI thread
    m_messenger->SetProcessThread(std::this_thread::get_id());
    CServiceBroker::RegisterAppMessenger(m_messenger);

    m_previousSmartRedraw = AdvancedSettings().m_guiSmartRedraw;
  }

  void TearDown() override
  {
    AdvancedSettings().m_guiSmartRedraw = m_previousSmartRedraw;
    if (m_previousMessenger)
      CServiceBroker::RegisterAppMessenger(m_previousMessenger);
    else
      CServiceBroker::UnregisterAppMessenger();
    m_gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

  //! \brief Whether a skin load would open the dialog again
  bool SkinLoadOpensTheDialog()
  {
    m_messenger->ProcessMessages();
    m_target.m_messages.clear();
    m_dialog->OnWindowLoaded();
    m_messenger->ProcessMessages();
    return !m_target.m_messages.empty() &&
           m_target.m_messages.front().dwMessage == static_cast<uint32_t>(TMSG_GUI_DIALOG_OPEN);
  }

  //! \brief Frees the finished handles, as the GUI thread does
  void FreeFinishedHandles() { m_dialog->UpdateState(0); }

  static CAdvancedSettings& AdvancedSettings()
  {
    return *CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  }

  CLoadableProgressBar* m_dialog{nullptr};

private:
  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestGUIComponent> m_gui;
  CRecordingTarget m_target;
  std::shared_ptr<CApplicationMessenger> m_previousMessenger;
  std::shared_ptr<CApplicationMessenger> m_messenger;
  bool m_previousSmartRedraw{false};
};
} // unnamed namespace

TEST_F(TestDialogProgressBG, DroppedDialogIsNotShownAgain)
{
  AddonClass::Ref<DialogProgressBG> progress(new DialogProgressBG());
  progress->create("title", "text");
  ASSERT_TRUE(SkinLoadOpensTheDialog());

  // as when the script ends without close()
  progress = AddonClass::Ref<DialogProgressBG>();
  EXPECT_FALSE(SkinLoadOpensTheDialog());
}

TEST_F(TestDialogProgressBG, ReplacedDialogIsNotShownAgain)
{
  AddonClass::Ref<DialogProgressBG> progress(new DialogProgressBG());
  progress->create("first", "text");
  progress->create("second", "text");

  progress = AddonClass::Ref<DialogProgressBG>();
  EXPECT_FALSE(SkinLoadOpensTheDialog());
}

TEST_F(TestDialogProgressBG, ClosedDialogIsLeftAlone)
{
  AddonClass::Ref<DialogProgressBG> progress(new DialogProgressBG());
  EXPECT_THROW(progress->update(50, "title", "text"), WindowException);
  EXPECT_THROW(progress->isFinished(), WindowException);

  progress->create("title", "text");
  EXPECT_FALSE(progress->isFinished());
  progress->close();

  // the dialog still holds the finished handle, so a write to it would show
  progress->update(50, "title", "text");
  ASSERT_EQ(1u, m_dialog->m_handles.size());
  EXPECT_EQ(0.0f, m_dialog->m_handles.front()->Percentage());

  FreeFinishedHandles();

  EXPECT_NO_THROW(progress->update(50, "title", "text"));
  EXPECT_TRUE(progress->isFinished());
  EXPECT_NO_THROW(progress->close());

  progress->create("again", "text");
  EXPECT_FALSE(progress->isFinished());
}

TEST_F(TestDialogProgressBG, SmartRedrawClosesTheDialogOnceFinished)
{
  AdvancedSettings().m_guiSmartRedraw = true;

  AddonClass::Ref<DialogProgressBG> progress(new DialogProgressBG());
  progress->create("title", "text");
  m_dialog->m_active = true;

  // once clean, the window skips Process()
  CDirtyRegionList regions;
  m_dialog->DoProcess(0, regions);
  m_dialog->DoProcess(0, regions);
  EXPECT_FALSE(m_dialog->IsControlDirty());
  EXPECT_TRUE(m_dialog->IsDialogRunning());

  progress->close();
  m_dialog->DoProcess(0, regions);
  EXPECT_FALSE(m_dialog->IsDialogRunning());
}

TEST_F(TestDialogProgressBG, SmartRedrawProcessesTheControlsEveryFrame)
{
  AdvancedSettings().m_guiSmartRedraw = true;

  AddonClass::Ref<DialogProgressBG> progress(new DialogProgressBG());
  progress->create("title", "text");
  // the dialog owns the control
  auto* control = new CCountingControl();
  m_dialog->AddControl(control);
  m_dialog->m_active = true;

  CDirtyRegionList regions;
  for (int frame = 1; frame <= 3; ++frame)
  {
    m_dialog->DoProcess(0, regions);
    EXPECT_EQ(frame, control->m_processed);
  }
}
