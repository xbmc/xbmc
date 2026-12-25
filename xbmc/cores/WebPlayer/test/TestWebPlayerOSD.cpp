/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "cores/WebPlayer/GUIDialogWebOSD.h"
#include "guilib/GUIComponent.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfoLabel.h"
#include "guilib/test/TestGUIStubs.h"
#include "test/TestUtils.h"
#include "utils/Variant.h"
#include "windowing/WinSystem.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
std::string Label(const std::string& label, int window)
{
  KODI::GUILIB::GUIINFO::CGUIInfoLabel infoLabel{label};
  return infoLabel.GetLabel(window);
}

class TestWebPlayerOSD : public ::testing::Test
{
protected:
  void SetUp() override
  {
    ASSERT_TRUE(m_strings.IsLoaded());
    m_previousWinSystem = CServiceBroker::GetWinSystem();
    m_previousGUI = CServiceBroker::GetGUI();
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>(
        KODI::GUILIB::TEST::CTestGUIComponent::InfoManager::WITH);
  }

  void TearDown() override
  {
    CServiceBroker::RegisterGUI(m_previousGUI);
    CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    m_gui.reset();
  }

  CScopedLanguageStrings m_strings;
  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  CWinSystemBase* m_previousWinSystem{nullptr};
  CGUIComponent* m_previousGUI{nullptr};
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> m_gui;
};

// The OSD shows the page's title and URL through window properties, so the labels cannot
// parse page text as info labels
TEST_F(TestWebPlayerOSD, ShowsThePageTitleAndUrlAsTheyAre)
{
  CGUIDialogWebOSD* dialog = new CGUIDialogWebOSD();
  ASSERT_TRUE(m_gui->GetWindowManager().Add(dialog));

  dialog->SetProperty("WebTitle", "$INFO[System.BuildVersion]");
  dialog->SetProperty("WebUrl", "$INFO[System.BuildVersion]");

  EXPECT_EQ(Label("$INFO[Window.Property(WebTitle)]", WINDOW_DIALOG_WEB_OSD),
            "$INFO[System.BuildVersion]");
  EXPECT_EQ(Label("$INFO[Window.Property(WebUrl)]", WINDOW_DIALOG_WEB_OSD),
            "$INFO[System.BuildVersion]");
}

} // namespace
