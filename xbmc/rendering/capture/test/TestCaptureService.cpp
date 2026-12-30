/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "jobs/JobManager.h"
#include "rendering/capture/CaptureHandle.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureService.h"
#include "rendering/capture/CaptureTypes.h"
#include "test/MtTestUtils.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::CAPTURE;
using namespace std::chrono_literals;

namespace
{

CaptureResult MakeResult(CaptureContent content = CaptureContent::COMPOSITE)
{
  CaptureResult result;
  result.width = 4;
  result.height = 2;
  result.stride = 16;
  result.format = AV_PIX_FMT_BGRA;
  result.content = content;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::make_unique<uint8_t[]>(32));
  return result;
}

class TestCaptureService : public ::testing::Test
{
protected:
  TestCaptureService() { CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>()); }

  ~TestCaptureService() override
  {
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
  }

  CCaptureService m_service;
};

} // namespace

TEST_F(TestCaptureService, OneShotCompleteWait)
{
  auto handle = m_service.Submit({});
  EXPECT_TRUE(m_service.LatchFrame());

  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(handle->Wait(1000ms));
  EXPECT_EQ(handle->GetResult().width, 4u);

  // a finished one-shot leaves the active list
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());
}

TEST_F(TestCaptureService, CompletedOneShotIsNotLatchedAgain)
{
  constexpr int iterations = 128;
  for (int i = 0; i < iterations; ++i)
  {
    CaptureSpec spec;
    spec.content = CaptureContent::VIDEO;
    auto handle = m_service.Submit(spec);
    ASSERT_TRUE(m_service.LatchFrame());

    auto active = m_service.TakeActive(CaptureContent::VIDEO);
    ASSERT_EQ(active.size(), 1u);
    m_service.Defer(active.front());

    std::atomic<bool> completeReturned{false};
    std::atomic<bool> eventReceived{false};
    std::atomic<bool> relatched{false};
    std::thread renderThread(
        [&]
        {
          if (!active.front()->event.Wait(1000ms))
            return;
          eventReceived.store(true, std::memory_order_release);

          while (!completeReturned.load(std::memory_order_acquire))
          {
            if (m_service.LatchFrame())
            {
              relatched.store(true, std::memory_order_release);
              return;
            }
            std::this_thread::yield();
          }
        });

    m_service.Complete(active.front(), MakeResult(CaptureContent::VIDEO));
    completeReturned.store(true, std::memory_order_release);
    renderThread.join();

    EXPECT_EQ(handle->GetState(), CaptureState::DONE);
    EXPECT_EQ(m_service.GetDeliveries(*active.front()), 1u);
    EXPECT_TRUE(eventReceived.load(std::memory_order_acquire));
    EXPECT_FALSE(relatched.load(std::memory_order_acquire));
  }
}

TEST_F(TestCaptureService, HandleDestructionCancels)
{
  m_service.Submit({});

  // the discarded handle cancelled the request before any latch
  EXPECT_FALSE(m_service.LatchFrame());
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());
}

TEST_F(TestCaptureService, ContentFilter)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  auto handle = m_service.Submit(spec);

  EXPECT_TRUE(m_service.LatchFrame());
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());
  EXPECT_EQ(m_service.TakeActive(CaptureContent::VIDEO).size(), 1u);
}

TEST_F(TestCaptureService, FailWakesWaiter)
{
  auto handle = m_service.Submit({});
  m_service.LatchFrame();

  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Fail(active[0]);
  EXPECT_FALSE(handle->Wait(1000ms));
}

TEST_F(TestCaptureService, FailDispatchesEmptyResult)
{
  std::atomic<int> calls{0};
  std::atomic<bool> empty{false};
  auto handle = m_service.Submit({},
                                 [&](const CaptureResult& result)
                                 {
                                   empty = !result.pixels;
                                   calls++;
                                 });

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  // a failed capture reports through the callback with an empty result
  m_service.Fail(active[0]);
  EXPECT_TRUE(ConditionPoll::poll(10000, [&calls] { return calls.load() == 1; }));
  EXPECT_TRUE(empty.load());
}

TEST_F(TestCaptureService, CallbackRunsOnWorker)
{
  std::atomic<bool> ran{false};
  auto handle =
      m_service.Submit({}, [&ran](const CaptureResult& result) { ran = result.width == 4; });

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(ConditionPoll::poll(10000, [&ran] { return ran.load(); }));
}

TEST_F(TestCaptureService, ContinuousStaysActive)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());

  // a continuous request stays latched for the next frame
  EXPECT_EQ(m_service.TakeActive(CaptureContent::COMPOSITE).size(), 1u);
}

TEST_F(TestCaptureService, DetachedRequestCompletes)
{
  std::atomic<bool> ran{false};
  auto handle = m_service.Submit({}, [&ran](const CaptureResult&) { ran = true; });
  handle->Detach();

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(ConditionPoll::poll(10000, [&ran] { return ran.load(); }));
}

TEST_F(TestCaptureService, CancelledRequestPrunedAtLatch)
{
  auto keep = m_service.Submit({});
  {
    auto dropped = m_service.Submit({});
  }

  EXPECT_TRUE(m_service.LatchFrame());
  EXPECT_EQ(m_service.TakeActive(CaptureContent::COMPOSITE).size(), 1u);
}

TEST_F(TestCaptureService, ContinuousWaitNextSeesEachComplete)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(handle->WaitNext(1000ms));

  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(handle->WaitNext(1000ms));

  // no third delivery: WaitNext times out
  EXPECT_FALSE(handle->WaitNext(10ms));
}

TEST_F(TestCaptureService, ContinuousFailIsTerminal)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  // whether a tap can serve is fixed by the configuration, so a failure ends
  // the stream rather than retrying it frame after frame
  m_service.Fail(active[0]);
  EXPECT_FALSE(handle->WaitNext(10ms));
  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());
}

TEST_F(TestCaptureService, ConcurrentCompleteAndFailDispatchInOrder)
{
  constexpr std::size_t requestCount = 64;
  auto resultsMutex = std::make_shared<std::mutex>();
  auto results = std::make_shared<std::vector<std::vector<bool>>>(requestCount);
  auto callbackCount = std::make_shared<std::atomic<std::size_t>>(0);
  std::vector<uint64_t> deliveries(requestCount);
  std::size_t expectedCallbackCount{0};

  for (std::size_t i = 0; i < requestCount; ++i)
  {
    CaptureSpec spec;
    spec.cadence = CaptureCadence::CONTINUOUS;
    auto handle =
        m_service.Submit(spec,
                         [resultsMutex, results, callbackCount, i](const CaptureResult& result)
                         {
                           std::lock_guard lock(*resultsMutex);
                           (*results)[i].push_back(static_cast<bool>(result.pixels));
                           ++(*callbackCount);
                         });

    m_service.LatchFrame();
    auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
    ASSERT_EQ(active.size(), 1u);
    m_service.Defer(active[0]);

    std::atomic<bool> start{false};
    std::thread complete(
        [&]
        {
          while (!start.load(std::memory_order_acquire))
            std::this_thread::yield();
          m_service.Complete(active[0], MakeResult());
        });
    std::thread fail(
        [&]
        {
          while (!start.load(std::memory_order_acquire))
            std::this_thread::yield();
          m_service.Fail(active[0]);
        });
    start.store(true, std::memory_order_release);
    complete.join();
    fail.join();

    deliveries[i] = m_service.GetDeliveries(*active[0]);
    expectedCallbackCount += static_cast<std::size_t>(deliveries[i]) + 1;
    ASSERT_TRUE(ConditionPoll::poll(10000, [callbackCount, expectedCallbackCount]
                                    { return callbackCount->load() == expectedCallbackCount; }));
  }

  std::lock_guard lock(*resultsMutex);
  for (std::size_t i = 0; i < requestCount; ++i)
  {
    const auto& requestResults = (*results)[i];
    ASSERT_FALSE(requestResults.empty());
    EXPECT_EQ(requestResults.size(), deliveries[i] + 1);
    if (deliveries[i] == 1)
      EXPECT_TRUE(requestResults.front());
    EXPECT_FALSE(requestResults.back());
  }
}

TEST_F(TestCaptureService, OneShotFailIsTerminal)
{
  auto handle = m_service.Submit({});

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Fail(active[0]);
  EXPECT_FALSE(handle->WaitNext(1000ms));
  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());
}

TEST_F(TestCaptureService, BothServedByBothTapsSameFrame)
{
  CaptureSpec spec;
  spec.content = CaptureContent::BOTH;
  int videoFiles = 0;
  int compositeFiles = 0;
  auto handle = m_service.Submit(spec,
                                 [&](const CaptureResult& r)
                                 {
                                   if (r.content == CaptureContent::VIDEO)
                                     videoFiles++;
                                   else if (r.content == CaptureContent::COMPOSITE)
                                     compositeFiles++;
                                 });

  m_service.LatchFrame();
  // a BOTH request is handed to both taps in the one frame
  ASSERT_EQ(m_service.TakeActive(CaptureContent::VIDEO).size(), 1u);
  auto both = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(both.size(), 1u);

  // video-only first: does not finish the request
  m_service.Complete(both[0], MakeResult(CaptureContent::VIDEO));
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).size() == 1u);

  // composite half finishes it
  m_service.Complete(both[0], MakeResult(CaptureContent::COMPOSITE));
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());

  EXPECT_TRUE(ConditionPoll::poll(10000, [&] { return videoFiles == 1 && compositeFiles == 1; }));
}

TEST_F(TestCaptureService, BothWithoutCallbackRefused)
{
  CaptureSpec spec;
  spec.content = CaptureContent::BOTH;
  auto handle = m_service.Submit(spec); // no callback to consume the two captures

  // refused up front: BOTH is callback-only, a synchronous consumer would get
  // an ambiguous single half
  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_FALSE(handle->Wait(10ms));
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::VIDEO).empty());
}

TEST_F(TestCaptureService, MostRecentRequestWins)
{
  // pure LIFO: the newest request is the serviced consumer whatever its
  // cadence, so a continuous submitted after a one-shot buries it (accepted).
  auto oneshot = m_service.Submit({});
  CaptureSpec cont;
  cont.cadence = CaptureCadence::CONTINUOUS;
  auto continuous = m_service.Submit(cont); // most recent, sits on top

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);
  EXPECT_EQ(active[0]->spec.cadence, CaptureCadence::CONTINUOUS);
}

TEST_F(TestCaptureService, WaitNextFalseOnCancel)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Cancel(active[0]);
  EXPECT_FALSE(handle->WaitNext(1000ms));
  EXPECT_EQ(handle->GetState(), CaptureState::CANCELLED);
}

TEST_F(TestCaptureService, CopyResultLatestWins)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());
  CaptureResult second = MakeResult();
  second.width = 8;
  m_service.Complete(active[0], std::move(second));

  // two deliveries between waits collapse to a single wake with the latest result
  EXPECT_TRUE(handle->WaitNext(1000ms));
  EXPECT_EQ(handle->CopyResult().width, 8u);
  EXPECT_FALSE(handle->WaitNext(10ms));
}

TEST_F(TestCaptureService, OneShotWaitNextSeesDelivery)
{
  auto handle = m_service.Submit({});

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(handle->WaitNext(1000ms));
  EXPECT_EQ(handle->CopyResult().width, 4u);

  // a finished one-shot delivers exactly once
  EXPECT_FALSE(handle->WaitNext(10ms));
  EXPECT_EQ(handle->GetState(), CaptureState::DONE);
}

TEST_F(TestCaptureService, OneShotPreemptsContinuous)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto continuous = m_service.Submit(spec);

  m_service.LatchFrame();
  ASSERT_EQ(m_service.TakeActive(CaptureContent::COMPOSITE).size(), 1u);

  auto oneshot = m_service.Submit({});
  m_service.LatchFrame();

  // the one-shot pushed onto the stack top; only it is serviced this loop
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);
  EXPECT_EQ(active[0]->spec.cadence, CaptureCadence::ONESHOT);
  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(oneshot->Wait(1000ms));

  // the continuous request resumes as stack top on the next loop
  m_service.LatchFrame();
  active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);
  EXPECT_EQ(active[0]->spec.cadence, CaptureCadence::CONTINUOUS);
  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(continuous->WaitNext(1000ms));
}

TEST_F(TestCaptureService, StackedOneShotsServeNewestFirst)
{
  auto lower = m_service.Submit({});
  auto upper = m_service.Submit({});

  // newest first: the top one-shot serves, then the one under it becomes the
  // top on the next loop and serves (each forces a frame while it is chosen)
  EXPECT_TRUE(m_service.LatchFrame());
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);
  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(upper->Wait(1000ms));

  EXPECT_TRUE(m_service.LatchFrame());
  active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);
  m_service.Complete(active[0], MakeResult());
  EXPECT_TRUE(lower->Wait(1000ms));

  EXPECT_FALSE(m_service.LatchFrame());
}

TEST_F(TestCaptureService, LoneContinuousDoesNotForceFrames)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  // arrival forces exactly one frame; steady state never does (unchanged
  // frames are still skipped during a continuous capture)
  EXPECT_TRUE(m_service.LatchFrame());
  EXPECT_FALSE(m_service.LatchFrame());
}

TEST_F(TestCaptureService, StarvedRequestTimesOutClean)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();

  // no tap ever serves it (no video layer drawn): waits time out, nothing
  // crashes, and handle destruction reclaims the request
  EXPECT_FALSE(handle->Wait(10ms));
  EXPECT_FALSE(handle->WaitNext(10ms));
  handle.reset();

  EXPECT_FALSE(m_service.LatchFrame());
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::VIDEO).empty());
}

TEST_F(TestCaptureService, UnservedOneShotFailsAtFrameEnd)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  auto handle = m_service.Submit(spec);

  // latched and granted a forced render, but no tap serves it (no video drawn)
  EXPECT_TRUE(m_service.LatchFrame());
  EXPECT_NE(handle->GetState(), CaptureState::FAILED);

  // the frame was drawn and every tap ran without serving it, so it cannot be
  // served in this configuration
  m_service.FrameComplete();
  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::VIDEO).empty());
  EXPECT_FALSE(m_service.LatchFrame()); // and it no longer forces frames
}

TEST_F(TestCaptureService, UnservedContinuousFailsAtFrameEnd)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  // a CONTINUOUS request gets the same judgement as a one-shot: without it the
  // request would be re-latched every frame forever, starving everything below
  m_service.LatchFrame();
  m_service.FrameComplete();

  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::VIDEO).empty());
}

TEST_F(TestCaptureService, ServedContinuousSurvivesFrameEnd)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);
  m_service.Complete(active[0], MakeResult());
  m_service.FrameComplete();

  EXPECT_NE(handle->GetState(), CaptureState::FAILED);
  EXPECT_TRUE(handle->WaitNext(1000ms));
}

TEST_F(TestCaptureService, DeferredCaptureCompletesAsynchronously)
{
  CaptureSpec spec;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Defer(active.front());
  m_service.FrameComplete();
  EXPECT_EQ(handle->GetState(), CaptureState::ASYNC);
  EXPECT_FALSE(m_service.LatchFrame());
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::COMPOSITE).empty());

  m_service.Complete(active.front(), MakeResult());
  EXPECT_EQ(handle->GetState(), CaptureState::PENDING);
  EXPECT_TRUE(handle->WaitNext(1000ms));

  m_service.LatchFrame();
  EXPECT_EQ(m_service.TakeActive(CaptureContent::COMPOSITE).size(), 1u);
}

TEST_F(TestCaptureService, AsyncRequestCanFailOffRenderThread)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  auto handle = m_service.Submit(spec);

  ASSERT_TRUE(m_service.LatchFrame());
  auto active = m_service.TakeActive(CaptureContent::VIDEO);
  ASSERT_EQ(active.size(), 1u);
  m_service.Defer(active.front());
  m_service.FrameComplete();

  std::thread timeoutThread([this, request = active.front()] { m_service.Fail(request); });
  timeoutThread.join();

  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_FALSE(handle->Wait(100ms));
  EXPECT_FALSE(m_service.LatchFrame());
}

TEST_F(TestCaptureService, RetriedContinuousIsLatchedAgain)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  spec.cadence = CaptureCadence::CONTINUOUS;
  auto handle = m_service.Submit(spec);

  m_service.LatchFrame();
  auto active = m_service.TakeActive(CaptureContent::VIDEO);
  ASSERT_EQ(active.size(), 1u);
  m_service.Defer(active.front());
  m_service.FrameComplete();

  m_service.Retry(active.front());
  EXPECT_EQ(handle->GetState(), CaptureState::PENDING);
  EXPECT_FALSE(handle->WaitNext(8ms));

  m_service.LatchFrame();
  active = m_service.TakeActive(CaptureContent::VIDEO);
  ASSERT_EQ(active.size(), 1u);
  m_service.Defer(active.front());
  m_service.Complete(active.front(), MakeResult(CaptureContent::VIDEO));
  EXPECT_TRUE(handle->WaitNext(100ms));
}

TEST_F(TestCaptureService, LateAsyncCompletionAfterFailAllIsIgnored)
{
  CaptureSpec spec;
  spec.content = CaptureContent::VIDEO;
  std::atomic<int> callbackCount{0};
  auto handle = m_service.Submit(spec, [&callbackCount](const CaptureResult&) { ++callbackCount; });

  ASSERT_TRUE(m_service.LatchFrame());
  auto active = m_service.TakeActive(CaptureContent::VIDEO);
  ASSERT_EQ(active.size(), 1u);
  m_service.Defer(active.front());
  m_service.FrameComplete();

  m_service.FailAll();
  m_service.Complete(active.front(), MakeResult(CaptureContent::VIDEO));

  EXPECT_EQ(handle->GetState(), CaptureState::FAILED);
  EXPECT_EQ(callbackCount.load(), 0);
}

TEST_F(TestCaptureService, AsyncVideoCaptureBlocksSecondVideoRequest)
{
  CaptureSpec videoSpec;
  videoSpec.content = CaptureContent::VIDEO;
  auto first = m_service.Submit(videoSpec);

  ASSERT_TRUE(m_service.LatchFrame());
  auto active = m_service.TakeActive(CaptureContent::VIDEO);
  ASSERT_EQ(active.size(), 1u);
  m_service.Defer(active.front());
  m_service.FrameComplete();
  EXPECT_EQ(first->GetState(), CaptureState::ASYNC);

  auto second = m_service.Submit(videoSpec);
  EXPECT_TRUE(m_service.LatchFrame());
  EXPECT_TRUE(m_service.TakeActive(CaptureContent::VIDEO).empty());
  EXPECT_EQ(second->GetState(), CaptureState::PENDING);

  m_service.Complete(active.front(), MakeResult(CaptureContent::VIDEO));
  EXPECT_EQ(first->GetState(), CaptureState::DONE);

  ASSERT_TRUE(m_service.LatchFrame());
  active = m_service.TakeActive(CaptureContent::VIDEO);
  ASSERT_EQ(active.size(), 1u);
  EXPECT_EQ(second->GetState(), CaptureState::LATCHED);
  m_service.Complete(active.front(), MakeResult(CaptureContent::VIDEO));
  EXPECT_EQ(second->GetState(), CaptureState::DONE);
}

TEST_F(TestCaptureService, DeferredOneShotKeepsFramesMoving)
{
  auto handle = m_service.Submit(CaptureSpec{});

  EXPECT_TRUE(m_service.LatchFrame());
  auto active = m_service.TakeActive(CaptureContent::COMPOSITE);
  ASSERT_EQ(active.size(), 1u);

  m_service.Defer(active.front());
  m_service.FrameComplete();
  EXPECT_TRUE(m_service.LatchFrame());

  m_service.Complete(active.front(), MakeResult());
  EXPECT_EQ(handle->GetState(), CaptureState::DONE);
  EXPECT_FALSE(m_service.LatchFrame());
}
