/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "jobs/JobQueue.h"
#include "test/MtTestUtils.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <thread>

#include <gtest/gtest.h>

using namespace ConditionPoll;
using namespace std::chrono_literals;

namespace
{
//! \brief Holds until released, so that a test can decide when the queue drains
class BlockingJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<int> started{0};
    std::atomic<int> finished{0};
    std::atomic<bool> release{false};
  };

  explicit BlockingJob(Shared& shared) : m_shared(shared) {}

  const char* GetType() const override { return "BlockingJob"; }

  bool DoWork() override
  {
    ++m_shared.started;
    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));

    ++m_shared.finished;
    return true;
  }

private:
  Shared& m_shared;
};

//! \brief Jobs comparing equal when they share a tag, so the job manager merges duplicates
class EqualJob : public CJob
{
public:
  EqualJob(int tag, BlockingJob::Shared& shared) : m_tag(tag), m_shared(shared) {}

  const char* GetType() const override { return "EqualJob"; }

  bool Equals(const CJob* job) const override
  {
    const auto* other = dynamic_cast<const EqualJob*>(job);
    return other != nullptr && other->m_tag == m_tag;
  }

  bool DoWork() override
  {
    ++m_shared.started;
    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));

    ++m_shared.finished;
    return true;
  }

private:
  int m_tag;
  BlockingJob::Shared& m_shared;
};

/*! \brief Lets the jobs holding this finish, and waits until they have

 A failed assertion returns from the test at once, so without this the jobs would be left waiting
 to be released - which the queue's destructor then waits on forever - and what they are waiting
 on would go out of scope underneath them.
 */
class Releaser
{
public:
  explicit Releaser(BlockingJob::Shared& shared) : m_shared(shared) {}

  ~Releaser()
  {
    m_shared.release = true;
    poll([this]() { return m_shared.finished == m_shared.started; });
  }

  Releaser(const Releaser&) = delete;
  Releaser& operator=(const Releaser&) = delete;

private:
  BlockingJob::Shared& m_shared;
};

//! \brief Holds the worker inside the queue's completion callback, until released
class HeldInCallbackJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<bool> held{false};
    std::atomic<bool> release{false};
    std::atomic<bool> destroyed{false};
  };

  explicit HeldInCallbackJob(Shared& shared) : m_shared(shared) {}
  ~HeldInCallbackJob() override { m_shared.destroyed = true; }

  const char* GetType() const override { return "HeldInCallbackJob"; }
  bool DoWork() override { return true; }

  void Hold()
  {
    m_shared.held = true;
    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

private:
  Shared& m_shared;
};

/*! \brief Holds the worker inside its completion callback until released

 Safe to destroy while the worker is held: it goes on only into CJobQueue, whose destructor waits
 for it before the object is gone.
 */
class HoldingQueue : public CJobQueue
{
public:
  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    static_cast<HeldInCallbackJob*>(job)->Hold();
    CJobQueue::OnJobComplete(jobID, success, job);
  }
};

//! \brief As Releaser, for a job held in the queue's completion callback
class HeldReleaser
{
public:
  explicit HeldReleaser(HeldInCallbackJob::Shared& shared) : m_shared(shared) {}

  ~HeldReleaser()
  {
    m_shared.release = true;
    poll([this]() { return m_shared.destroyed.load(); });
  }

  HeldReleaser(const HeldReleaser&) = delete;
  HeldReleaser& operator=(const HeldReleaser&) = delete;

private:
  HeldInCallbackJob::Shared& m_shared;
};

//! \brief How long a drained queue should take to report itself idle
constexpr auto SETTLE{2000ms};

//! \brief Long enough to show a queue is not reporting itself idle, short enough not to drag
constexpr auto NOT_IDLE{300ms};
} // namespace

class TestJobQueue : public testing::Test
{
protected:
  TestJobQueue() { CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>()); }

  ~TestJobQueue() override
  {
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestJobQueue, WaitForCompletionReturnsWhenNothingWasEverQueued)
{
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};

  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
}

TEST_F(TestJobQueue, WaitForCompletionReturnsOnceJobsFinish)
{
  BlockingJob::Shared shared;
  CJobQueue queue{false, 2, CJob::PRIORITY_LOW};
  const Releaser releaser{shared};
  ASSERT_TRUE(queue.AddJob(new BlockingJob(shared)));
  ASSERT_TRUE(queue.AddJob(new BlockingJob(shared)));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 2; }));

  EXPECT_FALSE(queue.WaitForCompletion(NOT_IDLE));

  shared.release = true;
  EXPECT_TRUE(queue.WaitForCompletion(SETTLE));
  EXPECT_EQ(2, shared.finished);
}

TEST_F(TestJobQueue, WaitForCompletionReturnsOnceCancellingLeavesNothingQueued)
{
  BlockingJob::Shared shared;
  CJobQueue queue{false, 1, CJob::PRIORITY_LOW};
  const Releaser releaser{shared};
  auto* running = new BlockingJob(shared);
  auto* waiting = new BlockingJob(shared);

  ASSERT_TRUE(queue.AddJob(running));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));

  // One at a time, so this one is still held by the queue rather than handed to the manager
  ASSERT_TRUE(queue.AddJob(waiting));

  queue.CancelJob(waiting);
  EXPECT_FALSE(queue.WaitForCompletion(NOT_IDLE));

  // Nothing is left for the queue to report on, even though what it handed over is still going
  queue.CancelJob(running);
  EXPECT_TRUE(queue.WaitForCompletion(NOT_IDLE));
}

TEST_F(TestJobQueue, DestructionWaitsForACallbackInProgress)
{
  HeldInCallbackJob::Shared shared;
  std::optional<HoldingQueue> queue{std::in_place};
  const HeldReleaser releaser{shared};
  ASSERT_TRUE(queue->AddJob(new HeldInCallbackJob(shared)));
  ASSERT_TRUE(poll([&shared]() { return shared.held.load(); }));

  std::atomic<bool> destroyed{false};
  std::thread destroyer{[&queue, &destroyed]()
                        {
                          queue.reset();
                          destroyed = true;
                        }};

  EXPECT_FALSE(poll(NOT_IDLE.count(), [&destroyed]() { return destroyed.load(); }));

  shared.release = true;
  EXPECT_TRUE(poll([&destroyed]() { return destroyed.load(); }));
  destroyer.join();
  EXPECT_TRUE(poll([&shared]() { return shared.destroyed.load(); }));
}

TEST_F(TestJobQueue, WaitForCompletionReturnsWhenJobMergesIntoAnotherQueuesJob)
{
  BlockingJob::Shared shared;
  CJobQueue queueA{false, 1, CJob::PRIORITY_LOW};
  CJobQueue queueB{false, 1, CJob::PRIORITY_LOW};
  const Releaser releaser{shared};

  ASSERT_TRUE(queueA.AddJob(new EqualJob(1, shared)));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));

  // An equal job from another queue is merged into the running one by the job manager
  ASSERT_TRUE(queueB.AddJob(new EqualJob(1, shared)));

  shared.release = true;
  EXPECT_TRUE(queueA.WaitForCompletion(SETTLE));
  EXPECT_TRUE(queueB.WaitForCompletion(SETTLE));
  EXPECT_EQ(shared.started.load(), 1);
}

TEST_F(TestJobQueue, CancellingMergedJobInOneQueueStillCompletesOtherQueue)
{
  BlockingJob::Shared shared;
  CJobQueue queueA{false, 1, CJob::PRIORITY_LOW};
  CJobQueue queueB{false, 1, CJob::PRIORITY_LOW};
  const Releaser releaser{shared};

  ASSERT_TRUE(queueA.AddJob(new EqualJob(1, shared)));
  ASSERT_TRUE(poll([&shared]() { return shared.started == 1; }));

  ASSERT_TRUE(queueB.AddJob(new EqualJob(1, shared)));

  queueA.CancelJobs();
  EXPECT_TRUE(queueA.WaitForCompletion(NOT_IDLE));
  EXPECT_FALSE(queueB.WaitForCompletion(NOT_IDLE));

  shared.release = true;
  EXPECT_TRUE(queueB.WaitForCompletion(SETTLE));
  EXPECT_EQ(shared.started.load(), 1);
}
