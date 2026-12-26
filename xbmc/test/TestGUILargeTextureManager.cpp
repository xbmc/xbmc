/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUILargeTextureManager.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "filesystem/PipesManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/TextureManager.h"
#include "imagefiles/ImageFileURL.h"
#include "jobs/JobManager.h"
#include "threads/Event.h"
#include "windowing/WinSystem.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <string>
#include <thread>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
//! \brief Freeing a texture takes the lock of the graphics context, which a window system has
class CTestWinSystem : public CWinSystemBase
{
public:
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override
  {
    return true;
  }
  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override { return true; }
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override
  {
    return true;
  }
  void Register(IDispResource* resource) override {}
  void Unregister(IDispResource* resource) override {}
};

class CTestGUI : public CGUIComponent
{
public:
  CTestGUI() : CGUIComponent(false)
  {
    m_pTextureManager = std::make_unique<CGUITextureManager>();
    m_pLargeTextureManager = std::make_unique<CGUILargeTextureManager>();
    CServiceBroker::RegisterGUI(this);
  }
};

//! \brief A video whose decode blocks in its first read until End(), and then fails
class CBlockingVideo : public XFILE::IPipeListener
{
public:
  CBlockingVideo()
  {
    auto& pipes{XFILE::PipesManager::GetInstance()};
    m_pipe = pipes.CreatePipe(pipes.GetUniquePipeName() + "video.mkv");
    m_pipe->AddListener(this);
  }
  ~CBlockingVideo() override
  {
    m_pipe->RemoveListener(this);
    XFILE::PipesManager::GetInstance().ClosePipe(m_pipe);
  }

  void OnPipeOverFlow() override {}
  void OnPipeUnderFlow() override
  {
    m_decoding.Set();
    if (m_end)
      m_pipe->SetEof();
  }

  std::string GetImage() const { return IMAGE_FILES::URLFromFile(m_pipe->GetName(), "video"); }
  bool WaitForDecode(std::chrono::milliseconds timeout) { return m_decoding.Wait(timeout); }
  void End() { m_end = true; }

private:
  XFILE::Pipe* m_pipe{nullptr};
  CEvent m_decoding{true};
  std::atomic<bool> m_end{false}; // the pipe takes its end from the thread that reads it
};
} // namespace

class TestGUILargeTextureManager : public testing::Test
{
protected:
  TestGUILargeTextureManager()
  {
    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUI>();
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
    CServiceBroker::RegisterTextureCache(std::make_shared<CTextureCache>());
  }

  ~TestGUILargeTextureManager() override
  {
    m_freeWorkers->Set();
    for (auto& video : m_videos)
      video.End();
    CServiceBroker::GetJobManager()->CancelJobs();
    for (const auto& video : m_videos)
      ReleaseVideo(video);
    CServiceBroker::UnregisterTextureCache();
    CServiceBroker::UnregisterJobManager();
    m_gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

  CBlockingVideo& RequestVideo(bool useCache = true)
  {
    CBlockingVideo& video{m_videos.emplace_back()};
    CTextureArray texture;
    m_gui->GetLargeTextureManager().GetImage(video.GetImage(), texture, 100, 100,
                                             CAspectRatio::KEEP, true, useCache);
    return video;
  }

  void ReleaseVideo(const CBlockingVideo& video)
  {
    m_gui->GetLargeTextureManager().ReleaseImage(video.GetImage(), 100, 100, CAspectRatio::KEEP,
                                                 true);
  }

  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestGUI> m_gui;
  //! \brief Queue a job that keeps its worker until m_freeWorkers is set
  //! \return set once the job has started
  std::shared_ptr<CEvent> TakeWorker()
  {
    auto started{std::make_shared<CEvent>()};
    CServiceBroker::GetJobManager()->Submit(
        [started, freeWorkers = m_freeWorkers]
        {
          started->Set();
          freeWorkers->Wait();
        },
        CJob::PRIORITY_NORMAL);
    return started;
  }

  //! \brief Take the three workers that a running decode leaves, which are free once the images
  //! asked for before have been looked up
  void TakeOtherWorkers()
  {
    for (const auto& started : {TakeWorker(), TakeWorker(), TakeWorker()})
      ASSERT_TRUE(started->Wait(30s));
  }

  // Shared, as jobs may still wait for it after a test has failed
  std::shared_ptr<CEvent> m_freeWorkers{std::make_shared<CEvent>(true)};
  std::deque<CBlockingVideo> m_videos; // outlive the jobs that read them
};

TEST_F(TestGUILargeTextureManager, DecodesOneVideoAtATime)
{
  CBlockingVideo& first{RequestVideo()};
  ASSERT_TRUE(first.WaitForDecode(30s));

  CBlockingVideo& second{RequestVideo()};
  EXPECT_FALSE(second.WaitForDecode(500ms));

  first.End();
  EXPECT_TRUE(second.WaitForDecode(30s));
}

TEST_F(TestGUILargeTextureManager, DecodesOneVideoAtATimeWithoutTheCache)
{
  CBlockingVideo& first{RequestVideo(false)};
  ASSERT_TRUE(first.WaitForDecode(30s));

  CBlockingVideo& second{RequestVideo(false)};
  EXPECT_FALSE(second.WaitForDecode(500ms));

  first.End();
  EXPECT_TRUE(second.WaitForDecode(30s));
}

TEST_F(TestGUILargeTextureManager, DecodesTheNextVideoOnceAReleasedOneHasEnded)
{
  CBlockingVideo& released{RequestVideo()};
  ASSERT_TRUE(released.WaitForDecode(30s));
  CBlockingVideo& skipped{RequestVideo()};
  ASSERT_NO_FATAL_FAILURE(TakeOtherWorkers());
  m_freeWorkers->Set();

  // As when a window closes and opens again: the decode that runs can't be stopped
  ReleaseVideo(released);
  ReleaseVideo(skipped);
  CBlockingVideo& next{RequestVideo()};
  EXPECT_FALSE(next.WaitForDecode(500ms));

  released.End();
  EXPECT_TRUE(next.WaitForDecode(30s));
  EXPECT_FALSE(skipped.WaitForDecode(0ms));
}

TEST_F(TestGUILargeTextureManager, DecodesAWaitingVideoOnceAReleasedOneHasEnded)
{
  CBlockingVideo& released{RequestVideo()};
  ASSERT_TRUE(released.WaitForDecode(30s));
  CBlockingVideo& waiting{RequestVideo()};
  ASSERT_NO_FATAL_FAILURE(TakeOtherWorkers());
  m_freeWorkers->Set();

  ReleaseVideo(released);
  released.End();
  EXPECT_TRUE(waiting.WaitForDecode(30s));
}

TEST_F(TestGUILargeTextureManager, DropsAReleasedVideoThatIsQueuedForAWorker)
{
  CBlockingVideo& running{RequestVideo()};
  ASSERT_TRUE(running.WaitForDecode(30s));
  CBlockingVideo& released{RequestVideo()};
  ASSERT_NO_FATAL_FAILURE(TakeOtherWorkers());

  // Takes the last worker before the decode that is queued as the running one ends
  const auto last{TakeWorker()};
  running.End();
  ASSERT_TRUE(last->Wait(30s));

  ReleaseVideo(released);
  CBlockingVideo& next{RequestVideo()};
  m_freeWorkers->Set();
  EXPECT_TRUE(next.WaitForDecode(30s));
  EXPECT_FALSE(released.WaitForDecode(0ms));
}

TEST_F(TestGUILargeTextureManager, LeavesWorkersFreeWhileVideosWait)
{
  // More than there are workers for jobs of this priority
  for (int i = 0; i < 5; ++i)
    RequestVideo();

  // Shared, as the job may still run after the test has failed
  const auto ran{std::make_shared<CEvent>()};
  CServiceBroker::GetJobManager()->Submit([ran] { ran->Set(); }, CJob::PRIORITY_NORMAL);
  EXPECT_TRUE(ran->Wait(30s));
}

TEST_F(TestGUILargeTextureManager, LeavesWorkersFreeWhileReleasedVideosWait)
{
  CBlockingVideo& running{RequestVideo()};
  ASSERT_TRUE(running.WaitForDecode(30s));
  ReleaseVideo(running);

  // As when scrolling past videos while one is decoded
  for (int i = 0; i < 4; ++i)
  {
    const CBlockingVideo& video{RequestVideo()};
    std::this_thread::sleep_for(100ms);
    ReleaseVideo(video);
  }
  EXPECT_TRUE(TakeWorker()->Wait(30s));
}
