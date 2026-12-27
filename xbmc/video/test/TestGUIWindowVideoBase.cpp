/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "IProgressCallback.h"
#include "ServiceBroker.h"
#include "guilib/GUIMessage.h"
#include "guilib/WindowIDs.h"
#include "guilib/test/TestGUIStubs.h"
#include "messaging/ApplicationMessenger.h"
#include "test/MtTestUtils.h"
#include "threads/Event.h"
#include "video/windows/GUIWindowVideoBase.h"

#include <atomic>
#include <chrono>
#include <memory>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
// The video library windows' own view states need a GUI, so this takes the general one
class CTestGUIWindowVideoBase : public CGUIWindowVideoBase
{
public:
  CTestGUIWindowVideoBase() : CGUIWindowVideoBase(WINDOW_INVALID, "") {}

  using CGUIWindowVideoBase::CanContainFilter;
  using CGUIWindowVideoBase::m_restartThumbLoader;
  using CGUIWindowVideoBase::m_startingPlayback;
  using CGUIWindowVideoBase::m_thumbLoader;
  using CGUIWindowVideoBase::m_vecItems;
};

//! \brief Keeps the loader thread busy until it is released, and counts the loads
class CBusyLoad : public IProgressCallback
{
public:
  void SetProgressMax(int max) override {}
  void SetProgressAdvance(int steps) override {}
  bool Abort() override
  {
    ++m_loads;
    m_started.Set();
    m_release.Wait(5s);
    m_finished = true;
    return true;
  }

  std::atomic<int> m_loads{0};
  std::atomic<bool> m_finished{false};
  CEvent m_started;
  CEvent m_release{true};
};

class TestGUIWindowVideoBaseThumbLoader : public testing::TestWithParam<int>
{
protected:
  TestGUIWindowVideoBaseThumbLoader()
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<KODI::GUILIB::TEST::CTestGUIComponent>();
    m_window = std::make_unique<CTestGUIWindowVideoBase>();
    m_window->m_vecItems->Add(std::make_shared<CFileItem>("a", false));
    m_window->m_thumbLoader.SetProgressCallback(&m_load);
  }

  ~TestGUIWindowVideoBaseThumbLoader() override
  {
    m_load.m_release.Set();
    m_window->m_thumbLoader.StopThread();
    CServiceBroker::GetAppMessenger()->ProcessMessages(); // its callbacks point to the window
    m_window.reset();
    m_gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

  // Leaves the loader stopped for a playback, with its thread still busy
  void StopBusyLoader()
  {
    m_window->m_thumbLoader.Load(*m_window->m_vecItems);
    ASSERT_TRUE(m_load.m_started.Wait(5s));
    m_window->m_thumbLoader.StopAsync();
    m_window->m_restartThumbLoader = true;
  }

  void Send(int id)
  {
    CGUIMessage message(id, 0, 0);
    m_window->OnMessage(message);
    CServiceBroker::GetAppMessenger()->ProcessMessages();
  }

  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  std::unique_ptr<KODI::GUILIB::TEST::CTestGUIComponent> m_gui;
  CBusyLoad m_load;
  std::unique_ptr<CTestGUIWindowVideoBase> m_window;
};
} // namespace

TEST(TestGUIWindowVideoBase, AVideoLibraryPathCanCarryAFilter)
{
  CTestGUIWindowVideoBase window;
  EXPECT_TRUE(window.CanContainFilter("videodb://movies/titles/"));
  EXPECT_TRUE(window.CanContainFilter("videodb://tvshows/genres/1/"));
  EXPECT_FALSE(window.CanContainFilter("musicdb://albums/"));
  EXPECT_FALSE(window.CanContainFilter("smb://server/films/"));
}

TEST_P(TestGUIWindowVideoBaseThumbLoader, RestartsOnceTheBusyLoaderIsDone)
{
  StopBusyLoader();
  Send(GetParam());
  // the window must not have joined the loader thread
  EXPECT_FALSE(m_load.m_finished);

  m_load.m_release.Set();
  EXPECT_TRUE(ConditionPoll::poll(
      [this]
      {
        CServiceBroker::GetAppMessenger()->ProcessMessages();
        return m_load.m_loads == 2;
      }));
}

INSTANTIATE_TEST_SUITE_P(TestGUIWindowVideoBase,
                         TestGUIWindowVideoBaseThumbLoader,
                         testing::Values(GUI_MSG_PLAYBACK_AVSTARTED, GUI_MSG_PLAYBACK_STOPPED));

TEST_F(TestGUIWindowVideoBaseThumbLoader, DoesNotRestartWhileAPlaybackStarts)
{
  StopBusyLoader();
  m_window->m_startingPlayback = true;
  m_load.m_release.Set();
  ASSERT_TRUE(ConditionPoll::poll([this] { return !m_window->m_thumbLoader.IsLoading(); }));

  m_load.m_release.Reset();
  Send(GUI_MSG_PLAYBACK_STOPPED);
  EXPECT_FALSE(m_window->m_thumbLoader.IsLoading());
  EXPECT_TRUE(m_window->m_restartThumbLoader);
}

TEST_F(TestGUIWindowVideoBaseThumbLoader, DoesNotRestartAfterTheWindowCloses)
{
  StopBusyLoader();
  Send(GUI_MSG_PLAYBACK_STOPPED);
  m_load.m_release.Set();
  ASSERT_TRUE(ConditionPoll::poll([this] { return !m_window->m_thumbLoader.IsLoading(); }));

  m_load.m_release.Reset();
  CGUIMessage message(GUI_MSG_WINDOW_DEINIT, 0, 0);
  m_window->OnMessage(message);
  // closing cleared the list, and an empty one isn't loaded
  m_window->m_vecItems->Add(std::make_shared<CFileItem>("a", false));
  CServiceBroker::GetAppMessenger()->ProcessMessages();
  EXPECT_FALSE(m_window->m_thumbLoader.IsLoading());
}
