/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "guilib/test/TestGUIStubs.h"
#include "messaging/ApplicationMessenger.h"
#include "pictures/SlideShowDelegator.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::MESSAGING;
using namespace std::chrono_literals;

namespace
{
class CSlides : public ISlideShowDelegate
{
public:
  void Add(const CFileItem* picture) override
  {
    CheckThread();
    m_paths.emplace_back(picture->GetPath());
  }
  void GetSlideShowContents(CFileItemList& list) override
  {
    CheckThread();
    for (const auto& path : m_paths)
      list.Add(std::make_shared<CFileItem>(path, false));
  }
  void Reset() override
  {
    CheckThread();
    m_paths.clear();
  }
  void Shuffle() override
  {
    CheckThread();
    m_shuffled = true;
  }
  int NumSlides() const override { return static_cast<int>(m_paths.size()); }
  bool IsShuffled() const override { return m_shuffled; }

  bool IsPlaying() const override { return false; }
  void Select(const std::string& picture) override {}
  std::shared_ptr<const CFileItem> GetCurrentSlide() override { return nullptr; }
  void StartSlideShow() override {}
  void PlayPicture() override {}
  bool InSlideShow() const override { return false; }
  int CurrentSlide() const override { return 0; }
  bool IsPaused() const override { return false; }
  int GetDirection() const override { return 1; }
  void RunSlideShow(const std::string& strPath,
                    bool bRecursive,
                    bool bRandom,
                    bool bNotRandom,
                    const std::string& beginSlidePath,
                    bool startSlideShow,
                    SortBy method,
                    SortOrder order,
                    SortAttribute sortAttributes,
                    const std::string& strExtensions) override
  {
  }
  void AddFromPath(const std::string& strPath,
                   bool bRecursive,
                   SortBy method,
                   SortOrder order,
                   SortAttribute sortAttributes,
                   const std::string& strExtensions) override
  {
  }

private:
  void CheckThread() const { EXPECT_EQ(std::this_thread::get_id(), m_guiThread); }

  const std::thread::id m_guiThread{std::this_thread::get_id()};
  std::vector<std::string> m_paths;
  bool m_shuffled{false};
};

class TestSlideShowDelegator : public testing::Test
{
protected:
  TestSlideShowDelegator()
    : m_previousMessenger(CServiceBroker::GetAppMessenger()),
      m_previousWinSystem(CServiceBroker::GetWinSystem())
  {
    // SendMsg() only waits with a window system
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_messenger->SetGUIThread(CThread::GetCurrentThreadId());
    m_messenger->SetProcessThread(CThread::GetCurrentThreadId());
    CServiceBroker::RegisterAppMessenger(m_messenger);
    m_delegator.SetDelegate(&m_slides);
    m_pictures.Add(std::make_shared<CFileItem>("/a.jpg", false));
    m_pictures.Add(std::make_shared<CFileItem>("/b.jpg", false));
  }

  ~TestSlideShowDelegator() override
  {
    if (m_previousMessenger)
      CServiceBroker::RegisterAppMessenger(m_previousMessenger);
    else
      CServiceBroker::UnregisterAppMessenger();
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  std::shared_ptr<CApplicationMessenger> m_previousMessenger;
  CWinSystemBase* m_previousWinSystem;
  KODI::GUILIB::TEST::CTestWinSystem m_winSystem;
  std::shared_ptr<CApplicationMessenger> m_messenger{std::make_shared<CApplicationMessenger>()};
  CSlides m_slides;
  CSlideShowDelegator m_delegator;
  CFileItemList m_pictures;
};
} // unnamed namespace

TEST_F(TestSlideShowDelegator, OtherThreadsUseTheSlidesOnTheGuiThread)
{
  CFileItemList contents;
  std::atomic<bool> done{false};
  std::thread client(
      [&]
      {
        const CFileItem old("/old.jpg", false);
        m_delegator.Add(&old);
        m_delegator.Reset();
        m_delegator.Add(m_pictures);
        m_delegator.GetSlideShowContents(contents);
        m_delegator.Shuffle();
        done = true;
      });
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while (!done && std::chrono::steady_clock::now() < deadline)
  {
    m_messenger->ProcessMessages();
    std::this_thread::sleep_for(1ms);
  }
  const bool finished = done;
  m_messenger->Stop(); // releases a client that still waits
  m_messenger->Cleanup();
  client.join();

  ASSERT_TRUE(finished);
  ASSERT_EQ(contents.Size(), 2);
  EXPECT_EQ(contents[0]->GetPath(), "/a.jpg");
  EXPECT_EQ(contents[1]->GetPath(), "/b.jpg");
  EXPECT_TRUE(m_delegator.IsShuffled());
}

TEST_F(TestSlideShowDelegator, GuiThreadDoesNotWaitForItself)
{
  m_delegator.Add(m_pictures);
  EXPECT_EQ(m_delegator.NumSlides(), 2);
  m_delegator.Reset();
  EXPECT_EQ(m_delegator.NumSlides(), 0);
}
