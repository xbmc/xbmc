/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "application/Application.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/test/TestGUIStubs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "utils/Variant.h"

#include <future>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

namespace
{
//! A dialog that can be answered without being opened
class CAnswerableDialog : public CGUIDialogYesNo
{
public:
  void Confirm() { m_bConfirmed = true; }
};
} // namespace

class TestGUIDialogYesNo : public testing::Test
{
protected:
  void SetUp() override
  {
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>();
    m_dialog = new CAnswerableDialog;
    ASSERT_TRUE(m_gui->GetWindowManager().Add(m_dialog));

    // Kodi is quitting, so a dialog another thread asks for is not opened any more
    m_previousMessenger = CServiceBroker::GetAppMessenger();
    const auto messenger{std::make_shared<KODI::MESSAGING::CApplicationMessenger>()};
    messenger->SetProcessThread(std::this_thread::get_id());
    messenger->Stop();
    CServiceBroker::RegisterAppMessenger(messenger);
    g_application.m_bStop = true;
  }

  void TearDown() override
  {
    g_application.m_bStop = false;
    CServiceBroker::RegisterAppMessenger(m_previousMessenger);
    m_gui.reset();
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  CAnswerableDialog* m_dialog{nullptr};

private:
  CWinSystemBase* m_previousWinSystem{nullptr};
  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> m_gui;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previousMessenger;
};

// Whichever way it is asked
TEST_F(TestGUIDialogYesNo, AQuestionThatCannotBeAskedIsNotAnsweredWithTheLastAnswer)
{
  m_dialog->Confirm();

  const auto ask{[](auto&& question) { return std::async(std::launch::async, question).get(); }};
  const CVariant heading{"Heading"};
  const CVariant text{"Question?"};

  EXPECT_FALSE(ask([&] { return CGUIDialogYesNo::ShowAndGetInput(heading, text); }));
  EXPECT_EQ(CGUIDialogYesNo::DIALOG_RESULT_NO,
            ask([&] { return CGUIDialogYesNo::ShowAndGetInput(heading, text, "", "", "", 0u); }));

  KODI::MESSAGING::HELPERS::DialogYesNoMessage options;
  options.heading = heading;
  options.text = text;
  EXPECT_EQ(CGUIDialogYesNo::DIALOG_RESULT_NO,
            ask([&] { return m_dialog->ShowAndGetInput(options); }));

  // As an add-on's status asks whether to open its settings
  EXPECT_FALSE(ask(
      [&]
      {
        m_dialog->Open();
        return m_dialog->IsConfirmed();
      }));
}

// The thread that opens dialogs can still ask, such as whether a library clean keeps the videos of
// a source, and Kodi can quit just as that is answered
TEST_F(TestGUIDialogYesNo, AnAnswerOnTheApplicationThreadCountsWhileKodiQuits)
{
  m_dialog->Confirm();
  EXPECT_TRUE(m_dialog->IsConfirmed());
}
