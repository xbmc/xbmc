/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "jobs/IJobCallback.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "test/MtTestUtils.h"
#include "utils/XTimeUtils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace ConditionPoll;

struct Flags
{
  std::atomic<bool> lingerAtWork{true};
  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  std::atomic<bool> wasCanceled{false};
};

class DummyJob : public CJob
{
  Flags* m_flags;
public:
  inline DummyJob(Flags* flags) : m_flags(flags)
  {
  }

  bool DoWork() override
  {
    m_flags->started = true;
    while (m_flags->lingerAtWork)
      std::this_thread::yield();

    if (ShouldCancel(0,0))
      m_flags->wasCanceled = true;

    m_flags->finished = true;
    return true;
  }
};

class ReallyDumbJob : public CJob
{
  Flags* m_flags;
public:
  inline ReallyDumbJob(Flags* flags) : m_flags(flags) {}

  bool DoWork() override
  {
    m_flags->finished = true;
    return true;
  }
};

class TestJobManager : public testing::Test
{
protected:
  TestJobManager() { CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>()); }

  ~TestJobManager() override
  {
    /* Always cancel jobs test completion */
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::GetJobManager()->Restart();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestJobManager, AddJob)
{
  Flags* flags = new Flags();
  ReallyDumbJob* job = new ReallyDumbJob(flags);
  CServiceBroker::GetJobManager()->AddJob(job, nullptr);
  ASSERT_TRUE(poll([flags]() -> bool { return flags->finished; }));
  delete flags;
}

TEST_F(TestJobManager, CancelJob)
{
  unsigned int id;
  Flags* flags = new Flags();
  DummyJob* job = new DummyJob(flags);
  id = CServiceBroker::GetJobManager()->AddJob(job, nullptr);

  // wait for the worker thread to be entered
  ASSERT_TRUE(poll([flags]() -> bool { return flags->started; }));

  // cancel the job
  CServiceBroker::GetJobManager()->CancelJob(id);

  // let the worker thread continue
  flags->lingerAtWork = false;

  // make sure the job finished.
  ASSERT_TRUE(poll([flags]() -> bool { return flags->finished; }));

  // ... and that it was canceled.
  EXPECT_TRUE(flags->wasCanceled);
  delete flags;
}

namespace
{
struct JobControlPackage
{
  JobControlPackage()
  {
    // We're not ready to wait yet
    jobCreatedMutex.lock();
  }

  ~JobControlPackage()
  {
    jobCreatedMutex.unlock();
  }

  bool ready = false;
  XbmcThreads::ConditionVariable jobCreatedCond;
  CCriticalSection jobCreatedMutex;
};

class BroadcastingJob :
  public CJob
{
public:
  BroadcastingJob(JobControlPackage& package) : m_package(package) {}

  void FinishAndStopBlocking()
  {
    std::unique_lock lock(m_blockMutex);

    m_finish = true;
    m_block.notifyAll();
  }

  const char * GetType() const override
  {
    return "BroadcastingJob";
  }

  bool DoWork() override
  {
    {
      std::unique_lock lock(m_package.jobCreatedMutex);

      m_package.ready = true;
      m_package.jobCreatedCond.notifyAll();
    }

    std::unique_lock blockLock(m_blockMutex);

    // Block until we're told to go away
    while (!m_finish)
      m_block.wait(m_blockMutex);
    return true;
  }

private:

  JobControlPackage &m_package;

  XbmcThreads::ConditionVariable m_block;
  CCriticalSection m_blockMutex;
  bool m_finish = false;
};

BroadcastingJob *
WaitForJobToStartProcessing(CJob::PRIORITY priority, JobControlPackage &package)
{
  BroadcastingJob* job = new BroadcastingJob(package);
  CServiceBroker::GetJobManager()->AddJob(job, nullptr, priority);

  // We're now ready to wait, wait and then unblock once ready
  while (!package.ready)
    package.jobCreatedCond.wait(package.jobCreatedMutex);

  return job;
}
}

TEST_F(TestJobManager, PauseLowPriorityJob)
{
  JobControlPackage package;
  BroadcastingJob *job (WaitForJobToStartProcessing(CJob::PRIORITY_LOW_PAUSABLE, package));

  EXPECT_TRUE(CServiceBroker::GetJobManager()->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE));
  CServiceBroker::GetJobManager()->PauseJobs();
  EXPECT_FALSE(CServiceBroker::GetJobManager()->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE));
  CServiceBroker::GetJobManager()->UnPauseJobs();
  EXPECT_TRUE(CServiceBroker::GetJobManager()->IsProcessing(CJob::PRIORITY_LOW_PAUSABLE));

  job->FinishAndStopBlocking();
}

TEST_F(TestJobManager, IsProcessing)
{
  JobControlPackage package;
  BroadcastingJob *job (WaitForJobToStartProcessing(CJob::PRIORITY_LOW_PAUSABLE, package));

  EXPECT_EQ(0, CServiceBroker::GetJobManager()->IsProcessing(""));

  job->FinishAndStopBlocking();
}

namespace
{
/*! \brief Records how many of these run at once, holding each until released

 CJob::Equals() is false by default, so several of these are distinct jobs rather than one the
 manager collapses into the first.
 */
class CountingJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<int> running{0};
    std::atomic<int> peak{0};
    std::atomic<int> finished{0};
    std::atomic<bool> release{false};
  };

  explicit CountingJob(Shared& shared) : m_shared(shared) {}

  const char* GetType() const override { return "CountingJob"; }

  bool DoWork() override
  {
    const int running{++m_shared.running};
    for (int peak = m_shared.peak;
         running > peak && !m_shared.peak.compare_exchange_weak(peak, running);)
      ;

    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));

    --m_shared.running;
    ++m_shared.finished;
    return true;
  }

private:
  Shared& m_shared;
};

void AddCountingJobs(CountingJob::Shared& shared, unsigned int count, CJob::PRIORITY priority)
{
  for (unsigned int i = 0; i < count; ++i)
    CServiceBroker::GetJobManager()->AddJob(new CountingJob(shared), nullptr, priority);
}

/*! \brief Lets the jobs holding this finish, and waits until they have

 A failed assertion returns from the test at once, so without this the jobs would be left waiting
 to be released - which the fixture's CancelJobs() then waits on forever - and what they are
 waiting on would go out of scope underneath them.
 */
class Releaser
{
public:
  explicit Releaser(CountingJob::Shared& shared) : m_shared(shared) {}

  ~Releaser()
  {
    m_shared.release = true;
    poll([this]() { return m_shared.running == 0; });
  }

  Releaser(const Releaser&) = delete;
  Releaser& operator=(const Releaser&) = delete;

private:
  CountingJob::Shared& m_shared;
};
} // namespace

TEST_F(TestJobManager, PausableJobsRunInParallelFromCold)
{
  // Nothing has run yet, so there are no workers waiting for these and one has to be made for
  // each of them
  const auto expected{static_cast<int>(CJobManager::GetMaxPausableWorkers())};

  CountingJob::Shared shared;
  AddCountingJobs(shared, expected * 2, CJob::PRIORITY_LOW_PAUSABLE);

  EXPECT_TRUE(poll([&shared, expected]() { return shared.peak == expected; }));

  shared.release = true;
  ASSERT_TRUE(poll([&shared, expected]() { return shared.finished == expected * 2; }));
  EXPECT_EQ(expected, shared.peak);
}

TEST_F(TestJobManager, PausableJobsQueuedWhilePausedRunOnUnPause)
{
  CServiceBroker::GetJobManager()->PauseJobs();

  CountingJob::Shared shared;
  shared.release = true;
  AddCountingJobs(shared, 1, CJob::PRIORITY_LOW_PAUSABLE);

  EXPECT_FALSE(poll(500, [&shared]() { return shared.finished > 0; }));

  CServiceBroker::GetJobManager()->UnPauseJobs();

  EXPECT_TRUE(poll([&shared]() { return shared.finished == 1; }));
}

TEST_F(TestJobManager, PausableJobsDoNotConsumeTheBudgetOfOtherPriorities)
{
  const auto pausableLimit{CJobManager::GetMaxPausableWorkers()};

  // One at a time, waiting for each to be running before asking for the next, so that reaching
  // the limit doesn't depend on how a burst of them is dispatched
  CountingJob::Shared pausable;
  const Releaser releaser{pausable};
  for (unsigned int i = 1; i <= pausableLimit; ++i)
  {
    AddCountingJobs(pausable, 1, CJob::PRIORITY_LOW_PAUSABLE);
    ASSERT_TRUE(poll([&pausable, i]() { return pausable.running == static_cast<int>(i); }));
  }

  // PRIORITY_LOW has the smallest allowance of those sharing one, so it is the first to be
  // starved were the jobs above counted against it
  CountingJob::Shared low;
  low.release = true;
  AddCountingJobs(low, 1, CJob::PRIORITY_LOW);
  EXPECT_TRUE(poll([&low]() { return low.finished == 1; }));

  EXPECT_EQ(static_cast<int>(pausableLimit), pausable.peak);

  pausable.release = true;
  ASSERT_TRUE(poll([&pausable, pausableLimit]()
                   { return pausable.finished == static_cast<int>(pausableLimit); }));
}

namespace
{
class BlockingCallback : public IJobCallback
{
public:
  ~BlockingCallback() override { Release(); }

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override { Block(); }

  void OnJobAbort(unsigned int jobID, CJob* job) override { Block(); }

  bool HasEntered() const { return m_entered; }

  void Release()
  {
    m_blocked = false;
    while (m_entered && !m_exited)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

private:
  void Block()
  {
    m_entered = true;
    while (m_blocked)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    m_exited = true;
  }

  std::atomic<bool> m_blocked{true};
  std::atomic<bool> m_entered{false};
  std::atomic<bool> m_exited{false};
};

unsigned int AddDumbJob(Flags& flags, IJobCallback* callback, CJob::PRIORITY priority)
{
  return CServiceBroker::GetJobManager()->AddJob(new ReallyDumbJob(&flags), callback, priority);
}
} // namespace

TEST_F(TestJobManager, BlockedCallbackDoesNotStallOtherJobs)
{
  BlockingCallback callback;
  Flags blockedFlags;
  AddDumbJob(blockedFlags, &callback, CJob::PRIORITY_NORMAL);
  ASSERT_TRUE(poll([&callback]() { return callback.HasEntered(); }));

  Flags flags;
  AddDumbJob(flags, nullptr, CJob::PRIORITY_NORMAL);
  EXPECT_TRUE(poll([&flags]() { return flags.finished.load(); }));

  callback.Release();
}

TEST_F(TestJobManager, BlockedCallbackDoesNotStallDedicatedJobs)
{
  BlockingCallback callback;
  Flags blockedFlags;
  AddDumbJob(blockedFlags, &callback, CJob::PRIORITY_NORMAL);
  ASSERT_TRUE(poll([&callback]() { return callback.HasEntered(); }));

  Flags flags;
  AddDumbJob(flags, nullptr, CJob::PRIORITY_DEDICATED);
  EXPECT_TRUE(poll([&flags]() { return flags.finished.load(); }));

  callback.Release();
}

TEST_F(TestJobManager, CallbacksCountTowardsTheConcurrencyLimit)
{
  const auto limit{CJobManager::GetMaxPausableWorkers()};

  std::vector<std::unique_ptr<Flags>> blockedFlags;
  std::vector<std::unique_ptr<BlockingCallback>> callbacks;
  for (unsigned int i = 0; i < limit; ++i)
  {
    auto& flags{*blockedFlags.emplace_back(std::make_unique<Flags>())};
    auto& callback{*callbacks.emplace_back(std::make_unique<BlockingCallback>())};
    AddDumbJob(flags, &callback, CJob::PRIORITY_LOW_PAUSABLE);
    ASSERT_TRUE(poll([&callback]() { return callback.HasEntered(); }));
  }

  Flags flags;
  AddDumbJob(flags, nullptr, CJob::PRIORITY_LOW_PAUSABLE);
  EXPECT_FALSE(poll(1000, [&flags]() { return flags.finished.load(); }));

  for (auto& callback : callbacks)
    callback->Release();

  EXPECT_TRUE(poll([&flags]() { return flags.finished.load(); }));
}

namespace
{
//! \brief Holds until released, telling when it has started and when it has been destroyed
class HeldJob : public CJob
{
public:
  struct Shared
  {
    std::atomic<bool> started{false};
    std::atomic<bool> release{false};
    std::atomic<int> created{0};
    std::atomic<int> destroyed{0};
  };

  HeldJob(Shared& shared, bool reportProgress = false)
    : m_shared(shared),
      m_reportProgress(reportProgress)
  {
    ++m_shared.created;
  }
  ~HeldJob() override { ++m_shared.destroyed; }

  const char* GetType() const override { return "HeldJob"; }

  bool DoWork() override
  {
    m_shared.started = true;
    if (m_reportProgress)
      ShouldCancel(1, 2);
    while (!m_shared.release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return true;
  }

private:
  Shared& m_shared;
  bool m_reportProgress{false};
};

//! \brief Equal to any other of its kind, so that the manager collapses them into one job
class MergingJob : public HeldJob
{
public:
  using HeldJob::HeldJob;
  bool Equals(const CJob* job) const override
  {
    return dynamic_cast<const MergingJob*>(job) != nullptr;
  }
};

//! \brief Counts the calls made to it, each held inside the call until released
class HoldingCallback : public IJobCallback
{
public:
  ~HoldingCallback() override
  {
    Release();
    while (m_inside > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override { Hold(); }
  void OnJobProgress(unsigned int jobID,
                     unsigned int progress,
                     unsigned int total,
                     const CJob* job) override
  {
    Hold();
  }

  int GetCalls() const { return m_calls; }
  void Release() { m_release = true; }

private:
  void Hold()
  {
    ++m_inside;
    ++m_calls;
    while (!m_release)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    --m_inside;
  }

  std::atomic<int> m_calls{0};
  std::atomic<int> m_inside{0};
  std::atomic<bool> m_release{false};
};

//! \brief Removes a callback on a thread of its own, so that a test can see whether that waits
class Remover
{
public:
  explicit Remover(const IJobCallback& callback)
    : m_thread{[this, &callback]()
               {
                 CServiceBroker::GetJobManager()->RemoveCallback(&callback);
                 m_done = true;
               }}
  {
  }
  ~Remover() { m_thread.join(); }

  Remover(const Remover&) = delete;
  Remover& operator=(const Remover&) = delete;

  bool IsDone() const { return m_done; }

private:
  std::atomic<bool> m_done{false};
  std::thread m_thread;
};

//! \brief Removes itself from within its own call
class SelfRemovingCallback : public IJobCallback
{
public:
  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    CServiceBroker::GetJobManager()->RemoveCallback(this);
    m_removed = true;
  }

  bool HasRemoved() const { return m_removed; }

private:
  std::atomic<bool> m_removed{false};
};

//! \brief Hands itself to a new job as its first call ends, as a queue does with its next job
class ResubmittingCallback : public HoldingCallback
{
public:
  explicit ResubmittingCallback(HeldJob::Shared& next) : m_next(next) {}

  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    HoldingCallback::OnJobComplete(jobID, success, job);
    if (GetCalls() == 1)
      CServiceBroker::GetJobManager()->AddJob(new HeldJob(m_next), this);
  }

private:
  HeldJob::Shared& m_next;
};

//! \brief As Releaser, for held jobs and the calls held in a HoldingCallback
class HeldReleaser
{
public:
  explicit HeldReleaser(std::vector<HeldJob::Shared*> jobs, HoldingCallback* callback = nullptr)
    : m_jobs(std::move(jobs)),
      m_callback(callback)
  {
  }

  ~HeldReleaser()
  {
    if (m_callback)
      m_callback->Release();
    for (HeldJob::Shared* shared : m_jobs)
    {
      shared->release = true;
      poll([shared]() { return shared->destroyed == shared->created; });
    }
  }

  HeldReleaser(const HeldReleaser&) = delete;
  HeldReleaser& operator=(const HeldReleaser&) = delete;

private:
  std::vector<HeldJob::Shared*> m_jobs;
  HoldingCallback* m_callback{nullptr};
};

/*! \brief Long enough to show that RemoveCallback() is waiting, short enough not to drag

 The tests assume that RemoveCallback() gets to its wait within this time; if it doesn't, they pass
 without showing the wait.
 */
constexpr unsigned int STILL_WAITING{300};
} // namespace

TEST_F(TestJobManager, RemoveCallbackWaitsForAProgressCallInProgress)
{
  HeldJob::Shared shared;
  HoldingCallback callback;
  const HeldReleaser releaser{{&shared}, &callback};
  CServiceBroker::GetJobManager()->AddJob(new HeldJob(shared, true), &callback);
  ASSERT_TRUE(poll([&callback]() { return callback.GetCalls() == 1; }));

  {
    const Remover remover{callback};
    EXPECT_FALSE(poll(STILL_WAITING, [&remover]() { return remover.IsDone(); }));

    callback.Release();
    EXPECT_TRUE(poll([&remover]() { return remover.IsDone(); }));
  }
  shared.release = true;
  EXPECT_TRUE(poll([&shared]() { return shared.destroyed == 1; }));
  EXPECT_EQ(1, callback.GetCalls());
}

// A regression here hangs rather than fails: the callback would wait for itself forever
TEST_F(TestJobManager, RemoveCallbackDoesNotWaitForACallOnItsOwnThread)
{
  HeldJob::Shared shared;
  shared.release = true;
  SelfRemovingCallback callback;
  CServiceBroker::GetJobManager()->AddJob(new HeldJob(shared), &callback);

  EXPECT_TRUE(poll([&callback]() { return callback.HasRemoved(); }));
  EXPECT_TRUE(poll([&shared]() { return shared.destroyed == 1; }));
}

TEST_F(TestJobManager, RemoveCallbackStopsCallsForAJobAddedByTheCallItWaitsFor)
{
  HeldJob::Shared first;
  first.release = true;
  HeldJob::Shared next;
  ResubmittingCallback callback{next};
  const HeldReleaser releaser{{&first, &next}, &callback};
  CServiceBroker::GetJobManager()->AddJob(new HeldJob(first), &callback);
  ASSERT_TRUE(poll([&callback]() { return callback.GetCalls() == 1; }));

  {
    const Remover remover{callback};
    EXPECT_FALSE(poll(STILL_WAITING, [&remover]() { return remover.IsDone(); }));

    // Only now, with the removal waiting for the call, does the call hand the callback on
    callback.Release();
    EXPECT_TRUE(poll([&remover]() { return remover.IsDone(); }));
  }
  next.release = true;
  ASSERT_TRUE(poll([&next]() { return next.destroyed == 1; }));
  EXPECT_EQ(1, callback.GetCalls());
}

namespace
{
//! \brief Notes how many callbacks the job still had to notify when it got to this one
class PendingCountingCallback : public IJobCallback
{
public:
  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override
  {
    m_pending = job->GetPendingCallbackCount();
  }

  size_t GetPending() const { return m_pending; }

private:
  std::atomic<size_t> m_pending{0};
};
} // namespace

TEST_F(TestJobManager, PendingCallbackCountIncludesTheCallbackBeingCalled)
{
  HeldJob::Shared shared;
  PendingCountingCallback first;
  PendingCountingCallback second;
  const HeldReleaser releaser{{&shared}};
  CServiceBroker::GetJobManager()->AddJob(new MergingJob(shared), &first);
  ASSERT_TRUE(poll([&shared]() { return shared.started.load(); }));
  CServiceBroker::GetJobManager()->AddJob(new MergingJob(shared), &second);
  shared.release = true;

  ASSERT_TRUE(poll([&shared]() { return shared.destroyed == 2; }));
  EXPECT_EQ(2u, std::max(first.GetPending(), second.GetPending()));
  EXPECT_EQ(1u, std::min(first.GetPending(), second.GetPending()));
}

TEST_F(TestJobManager, CancelJobWaitsForInFlightAbort)
{
  Flags flags;
  BlockingCallback callback;
  const auto manager = CServiceBroker::GetJobManager();
  const unsigned int id = manager->AddJob(new DummyJob(&flags), &callback);

  const bool started = poll([&flags]() { return flags.started.load(); });
  if (!started)
  {
    flags.lingerAtWork = false;
    callback.Release();
    manager->CancelJobs();
    FAIL() << "Job did not start";
  }

  std::thread shutdown([&manager]() { manager->CancelJobs(); });
  const bool abortEntered = poll([&callback]() { return callback.HasEntered(); });
  if (!abortEntered)
  {
    flags.lingerAtWork = false;
    callback.Release();
    shutdown.join();
    FAIL() << "Abort callback did not start";
  }

  std::atomic<bool> cancelStarted{false};
  std::atomic<bool> cancelReturned{false};
  std::thread canceller(
      [&]()
      {
        cancelStarted = true;
        manager->CancelJob(id);
        cancelReturned = true;
      });
  EXPECT_TRUE(poll([&cancelStarted]() { return cancelStarted.load(); }));
  EXPECT_FALSE(poll(200, [&cancelReturned]() { return cancelReturned.load(); }));

  flags.lingerAtWork = false;
  callback.Release();
  canceller.join();
  shutdown.join();
}

namespace
{
class ScanJob : public CJob
{
public:
  ScanJob(std::string dir, Flags* flags) : m_dir(std::move(dir)), m_flags(flags) {}

  const char* GetType() const override { return "ScanJob"; }

  bool Equals(const CJob* job) const override
  {
    const auto* other = dynamic_cast<const ScanJob*>(job);
    return other && m_dir == other->m_dir;
  }

  bool DoWork() override
  {
    m_flags->started = true;
    while (m_flags->lingerAtWork)
      std::this_thread::yield();
    m_flags->finished = true;
    return true;
  }

private:
  std::string m_dir;
  Flags* m_flags;
};

class CompleteCallback : public IJobCallback
{
public:
  void OnJobComplete(unsigned int jobID, bool success, CJob* job) override { completed = true; }

  std::atomic<bool> completed{false};
};
} // namespace

TEST_F(TestJobManager, AddJobDoesNotMergeIntoJobWithCancelledSubscribers)
{
  Flags flags1;
  Flags flags2;
  flags2.lingerAtWork = false;
  CompleteCallback cb1;
  CompleteCallback cb2;

  const auto manager = CServiceBroker::GetJobManager();
  const unsigned int id1 = manager->AddJob(new ScanJob("/music", &flags1), &cb1);
  const bool started = poll([&flags1]() { return flags1.started.load(); });
  EXPECT_TRUE(started);
  if (started)
  {
    manager->CancelJob(id1, &cb1);
    manager->AddJob(new ScanJob("/music", &flags2), &cb2);
    EXPECT_TRUE(poll([&cb2]() { return cb2.completed.load(); }));
    EXPECT_TRUE(flags2.finished);
  }

  flags1.lingerAtWork = false;
  manager->CancelJobs();
}

TEST_F(TestJobManager, CancelJobWithUnknownIdReturns)
{
  // Job ids start at 1; 0 is the AddJob failure value. Neither it nor an id
  // matching no work item may wait on an abort that does not exist.
  auto returned = std::make_shared<std::atomic<bool>>(false);
  std::thread canceller(
      [manager = CServiceBroker::GetJobManager(), returned]()
      {
        manager->CancelJob(0);
        manager->CancelJob(424242);
        *returned = true;
      });
  if (poll([&returned]() { return returned->load(); }))
    canceller.join();
  else
  {
    canceller.detach();
    ADD_FAILURE() << "Cancelling an unknown job did not return";
  }
}
