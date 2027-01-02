/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "JobManager.h"

#include "jobs/IJobCallback.h"
#include "threads/Thread.h"
#include "utils/Profiling.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

bool CJob::ShouldCancel(unsigned int progress, unsigned int total) const
{
  if (m_progressCallback)
    return m_progressCallback->OnJobProgress(progress, total, this);
  return false;
}

size_t CJob::GetPendingCallbackCount() const
{
  if (m_progressCallback)
    return m_progressCallback->GetPendingCallbackCount(this);
  return 0;
}

class CJobManager::CJobWorker : private CThread
{
public:
  explicit CJobWorker(CJobManager& manager) : CThread("JobWorker"), m_jobManager(manager)
  {
    Create(true); // start work immediately, and kill ourselves when we're done
  }

  ~CJobWorker() override
  {
    if (!IsAutoDelete())
      StopThread();
  }

  void Process() override
  {
    SetPriority(ThreadPriority::LOWEST);
    while (true)
    {
      // request an item from our manager (this call is blocking)
      CJob* job{m_jobManager.GetNextJob(this)};
      if (!job)
        break;

      bool success{false};
      try
      {
        KODI_PROFILE_ZONE("CJob::DoWork");
        KODI_PROFILE_ZONE_TEXT(job->GetType());

        success = job->DoWork();
      }
      catch (...)
      {
        CLog::LogF(LOGERROR, "Error processing job {}", job->GetType());
      }
      m_jobManager.OnJobComplete(success, job);
    }
  }

private:
  CJobManager& m_jobManager;
};

/*! \brief Releases m_section for a call into a callback
 The call is listed before m_section is released, so that RemoveCallback() either takes the
 callback off its job first, or waits for the call to end.
 */
class CJobManager::CUnlockedCall
{
public:
  CUnlockedCall(CJobManager& manager,
                std::unique_lock<CCriticalSection>& lock,
                const IJobCallback* callback)
    : m_manager(manager),
      m_lock(lock),
      m_call{callback, std::this_thread::get_id()}
  {
    m_manager.m_calls.push_back(m_call);
    m_lock.unlock();
  }

  ~CUnlockedCall()
  {
    m_lock.lock();
    m_manager.m_calls.erase(std::ranges::find(m_manager.m_calls, m_call));
    m_manager.m_callEnded.notifyAll();
  }

  CUnlockedCall(const CUnlockedCall&) = delete;
  CUnlockedCall& operator=(const CUnlockedCall&) = delete;

private:
  CJobManager& m_manager;
  std::unique_lock<CCriticalSection>& m_lock;
  const Call m_call;
};

struct CJobManager::JobFinder
{
  explicit JobFinder(const CJob* job) : m_job(job) {}
  bool operator()(const CWorkItem& workItem) const { return workItem.GetJob() == m_job; }

  const CJob* m_job{nullptr};
};

bool CJobManager::IsRunning() const
{
  std::unique_lock lock(m_section);
  return m_running;
}

void CJobManager::Restart()
{
  std::unique_lock lock(m_section);

  if (m_running)
    throw std::logic_error("CJobManager already running");
  m_running = true;
}

void CJobManager::CancelJobs()
{
  {
    std::unique_lock lock(m_section);
    m_running = false;

    // Move queued and processing items out so their callbacks can run without
    // m_section held; calling them under the lock would deadlock against a
    // callback that takes its own lock before calling back into the manager.
    // Queued jobs are owned by their items, processing jobs by the workers
    // still executing them; keep the items until the workers have finished,
    // as OnJobComplete will no longer find them to free the jobs.
    for (auto& queue : m_jobQueue)
    {
      m_runningNotify.insert(m_runningNotify.end(), std::make_move_iterator(queue.begin()),
                             std::make_move_iterator(queue.end()));
      queue.clear();
    }
    m_runningNotify.insert(m_runningNotify.end(), std::make_move_iterator(m_processing.begin()),
                           std::make_move_iterator(m_processing.end()));
    m_processing.clear();
  }

  // Pop callbacks one at a time under m_section so CancelJob can still unsubscribe
  // the remaining notifications while they run. The call itself is tracked like any
  // other callback call, so RemoveCallback() waits for an abort in flight.
  const auto notifyAbort = [this](CWorkItem& wi)
  {
    std::unique_lock lock(m_section);
    while (IJobCallback* callback = wi.PopCallback())
    {
      m_abortingJob = wi.GetId();
      m_abortingThread = std::this_thread::get_id();
      m_stateCv.notify_all();
      {
        const CUnlockedCall call(*this, lock, callback);
        try
        {
          callback->OnJobAbort(wi.GetId(), wi.GetJob());
        }
        catch (...)
        {
          CLog::LogF(LOGERROR, "Error aborting job {}", wi.GetJob()->GetType());
        }
      }
      m_abortingJob = 0;
      m_abortingThread = {};
      m_stateCv.notify_all();
    }
  };

  for (auto& wi : m_runningNotify)
    notifyAbort(wi);

  // tell our workers to finish
  std::unique_lock lock(m_section);
  while (!m_workers.empty())
  {
    m_jobEvent.Set();
    m_stateCv.wait(lock);
  }

  for (auto& wi : m_runningNotify)
    wi.FreeJob();

  m_runningNotify.clear();
}

unsigned int CJobManager::AddJob(CJob* job,
                                 IJobCallback* callback,
                                 CJob::PRIORITY priority,
                                 CJob** survivingJob)
{
  std::unique_lock lock(m_section);

  if (survivingJob)
    *survivingJob = nullptr;

  if (!m_running)
  {
    delete job;
    return 0;
  }

  // Check if we have this job already in the queue - if so, add callback to existing job
  auto it = std::ranges::find_if(m_jobQueue[priority],
                                 [job](const CWorkItem& wi) { return wi.GetJob()->Equals(job); });
  if (it != m_jobQueue[priority].end())
  {
    it->AddCallback(callback);
    if (survivingJob)
      *survivingJob = it->GetJob();
    delete job;
    return it->GetId();
  }

  // Check if an equal job is already processing - if so, add callback to it.
  // Note: Jobs that have moved to completion phase (removed from m_processing)
  // won't be found here, causing a new job to be created. This is intentional -
  // the completing job's results are about to be delivered to existing callbacks.
  // Work items whose subscribers all cancelled are skipped: merging would delete
  // the new job while the surviving one may already be cancelled itself.
  auto procIt =
      std::ranges::find_if(m_processing, [job](const CWorkItem& wi)
                           { return !wi.SubscribersCancelled() && wi.GetJob()->Equals(job); });
  if (procIt != m_processing.end())
  {
    procIt->AddCallback(callback);
    if (survivingJob)
      *survivingJob = procIt->GetJob();
    delete job;
    return procIt->GetId();
  }

  // increment the job counter, ensuring 0 (invalid job) is never hit
  m_jobCounter++;
  if (m_jobCounter == 0)
    m_jobCounter++;

  // create a work item for this job
  CWorkItem work(job, m_jobCounter, priority, callback);
  m_jobQueue[priority].emplace_back(work);

  if (survivingJob)
    *survivingJob = work.GetJob();

  StartWorkers(priority);
  return work.GetId();
}

void CJobManager::CancelJob(unsigned int jobID, const IJobCallback* callback)
{
  // Job ids start at 1; 0 is the AddJob failure value and can never match a
  // work item - and must not be mistaken for an in-flight abort below
  if (jobID == 0)
    return;

  std::unique_lock lock(m_section);

  // check whether we have this job in the queue
  for (unsigned int priority = CJob::PRIORITY_LOW_PAUSABLE; priority <= CJob::PRIORITY_DEDICATED;
       ++priority)
  {
    const auto i = std::ranges::find_if(m_jobQueue[priority],
                                        [jobID](const auto& wi) { return wi.GetId() == jobID; });
    if (i != m_jobQueue[priority].cend())
    {
      if (i->Cancel(callback))
      {
        CWorkItem item(std::move(*i));
        m_jobQueue[priority].erase(i);
        item.FreeJob();
      }
      return;
    }
  }
  // or if we're processing it
  const auto it =
      std::ranges::find_if(m_processing, [jobID](const auto& wi) { return wi.GetId() == jobID; });
  if (it != m_processing.cend())
  {
    it->Cancel(callback); // job is in progress, so only thing to do is to remove callback
    return;
  }
  // or waiting for its abort notification to run
  const auto dit = std::ranges::find_if(m_runningNotify,
                                        [jobID](const auto& wi) { return wi.GetId() == jobID; });
  if (dit != m_runningNotify.cend())
    dit->Cancel(callback);

  // Wait for an in-flight abort of this job to finish before returning, so the
  // caller can safely destroy itself - even without a callback argument, it may
  // own the callback currently inside OnJobAbort.
  const std::thread::id thisThread = std::this_thread::get_id();
  m_stateCv.wait(lock, [this, jobID, thisThread]
                 { return m_abortingJob != jobID || m_abortingThread == thisThread; });
}

void CJobManager::RemoveCallback(const IJobCallback* callback)
{
  std::unique_lock lock(m_section);
  RemoveFromJobs(callback);

  // A call already being made can't be taken back, so wait for it to end - unless it is being made
  // on this thread, and so is what removes the callback
  m_callEnded.wait(lock,
                   [this, callback, self = std::this_thread::get_id()]
                   {
                     return std::ranges::none_of(
                         m_calls, [callback, self](const Call& call)
                         { return call.m_callback == callback && call.m_thread != self; });
                   });

  // The calls waited for may have handed the callback to new jobs
  RemoveFromJobs(callback);
}

void CJobManager::RemoveFromJobs(const IJobCallback* callback)
{
  const auto remove{[callback](CWorkItem& item) { item.RemoveCallback(callback); }};
  for (auto& queue : m_jobQueue)
    std::ranges::for_each(queue, remove);
  std::ranges::for_each(m_processing, remove);
  std::ranges::for_each(m_completing, remove);
  std::ranges::for_each(m_runningNotify, remove);
}

void CJobManager::StartWorkers(CJob::PRIORITY priority)
{
  std::unique_lock lock(m_section);

  // check how many free threads we have
  if (!CanStart(priority))
    return;

  // Workers neither running a job nor in its callbacks (ie waiting for one, or between jobs and
  // about to ask for the next)
  const size_t busy{GetBusyCount()};
  const size_t free{m_workers.size() > busy ? m_workers.size() - busy : 0};

  // Each job already waiting has a claim on those ahead of this one
  const size_t wanted{std::min<size_t>(CountQueuedJobs(), GetMaxWorkers(priority))};

  // Waking idle workers for nothing would keep them from timing out
  if (wanted == 0)
    return;

  // Do we have any sleeping threads?
  if (free >= wanted)
  {
    m_jobEvent.Set();
    return;
  }

  // Everyone is busy - we need more workers
  m_workers.emplace_back(new CJobWorker(*this));
}

size_t CJobManager::CountQueuedJobs() const
{
  size_t queued{0};
  for (unsigned int priority = CJob::PRIORITY_LOW_PAUSABLE; priority <= CJob::PRIORITY_DEDICATED;
       ++priority)
  {
    // Nothing takes these until playback stops, so a worker made for one would only sit waiting
    if (priority == CJob::PRIORITY_LOW_PAUSABLE && m_pauseJobs)
      continue;

    queued += m_jobQueue[priority].size();
  }
  return queued;
}

CJob* CJobManager::PopJob()
{
  std::unique_lock lock(m_section);
  for (int priority = CJob::PRIORITY_DEDICATED; priority >= CJob::PRIORITY_LOW_PAUSABLE; --priority)
  {
    // Check whether we're pausing pausable jobs
    if (priority == CJob::PRIORITY_LOW_PAUSABLE && m_pauseJobs)
      continue;

    if (!m_jobQueue[priority].empty() && CanStart(CJob::PRIORITY(priority)))
    {
      // pop the job off the queue
      const CWorkItem job{m_jobQueue[priority].front()};
      m_jobQueue[priority].pop_front();

      // add to the processing vector
      m_processing.emplace_back(job);
      job.GetJob()->SetProgressCallback(this);
      return job.GetJob();
    }
  }
  return nullptr;
}

void CJobManager::PauseJobs()
{
  std::unique_lock lock(m_section);
  m_pauseJobs = true;
}

bool CJobManager::ArePausableJobsPaused() const
{
  std::unique_lock lock(m_section);
  return m_pauseJobs;
}

void CJobManager::UnPauseJobs()
{
  std::unique_lock lock(m_section);
  m_pauseJobs = false;

  // Nothing was made to run what was queued while paused, so it would sit until something else
  // was asked for
  StartWorkers(CJob::PRIORITY_LOW_PAUSABLE);
}

bool CJobManager::IsProcessing(const CJob::PRIORITY& priority) const
{
  std::unique_lock lock(m_section);

  if (m_pauseJobs && priority == CJob::PRIORITY::PRIORITY_LOW_PAUSABLE)
    return false;

  return std::ranges::any_of(m_processing,
                             [priority](const auto& wi) { return wi.GetPriority() == priority; });
}

int CJobManager::IsProcessing(const std::string& type) const
{
  std::unique_lock lock(m_section);

  return static_cast<int>(std::ranges::count_if(
      m_processing,
      [this, &type](const auto& wi)
      {
        return (!m_pauseJobs || wi.GetPriority() != CJob::PRIORITY::PRIORITY_LOW_PAUSABLE) &&
               (std::string(wi.GetJob()->GetType()) == type);
      }));
}

CJob* CJobManager::GetNextJob(const CJobWorker* worker)
{
  std::unique_lock lock(m_section);
  while (m_running)
  {
    // grab a job off the queue if we have one
    CJob* job = PopJob();
    if (job)
      return job;
    // no jobs are left - sleep for 30 seconds to allow new jobs to come in
    lock.unlock();
    bool newJob = m_jobEvent.Wait(30000ms);
    lock.lock();
    if (!newJob)
      break;
  }
  // ensure no jobs have come in during the period after
  // timeout and before we held the lock
  CJob* job{PopJob()};

  // Under the same lock, so that StartWorkers() never counts an exiting worker as free
  if (!job)
    RemoveWorker(worker);
  return job;
}

bool CJobManager::OnJobProgress(unsigned int progress, unsigned int total, const CJob* job)
{
  std::unique_lock lock(m_section);
  // find the job in the processing queue, and check whether it's cancelled (no callbacks)
  const auto i = std::ranges::find_if(m_processing, JobFinder(job));
  if (i == m_processing.cend() || i->GetCallbacks().empty())
    return true; // couldn't find the job, or it's been cancelled

  const CWorkItem item(*i);
  for (auto* callback : item.GetCallbacks())
  {
    // Skip one taken off the job while an earlier one was being called
    const auto current = std::ranges::find_if(m_processing, JobFinder(job));
    if (current == m_processing.cend() || !current->HasCallback(callback))
      continue;

    const CUnlockedCall call(*this, lock, callback);
    callback->OnJobProgress(item.GetId(), progress, total, job);
  }
  return false;
}

void CJobManager::OnJobComplete(bool success, CJob* job)
{
  std::unique_lock lock(m_section);
  const auto i = std::ranges::find_if(m_processing, JobFinder(job));
  if (i == m_processing.end())
    return;

  // Out of m_processing, as an equal job added from now on can't join this one, but still where
  // RemoveCallback() finds it
  const auto item = m_completing.insert(m_completing.end(), std::move(*i));
  m_processing.erase(i);

  while (IJobCallback* callback = item->PopCallback())
  {
    const CUnlockedCall call(*this, lock, callback);
    try
    {
      callback->OnJobComplete(item->GetId(), success, job);
    }
    catch (...)
    {
      CLog::LogF(LOGERROR, "Error processing job {}", job->GetType());
    }
  }

  m_completing.erase(item);
  lock.unlock();
  delete job;
}

size_t CJobManager::GetPendingCallbackCount(const CJob* job) const
{
  std::unique_lock lock(m_section);
  const auto item = std::ranges::find_if(m_completing, JobFinder(job));
  // The callback being called, and those yet to be
  return item != m_completing.end() ? item->GetCallbacks().size() + 1 : 0;
}

void CJobManager::RemoveWorker(const CJobWorker* worker)
{
  std::unique_lock lock(m_section);
  // remove our worker
  const auto i = std::ranges::find(m_workers, worker);
  if (i != m_workers.cend())
  {
    m_workers.erase(i); // workers auto-delete
    m_stateCv.notify_all();
  }
}

unsigned int CJobManager::GetMaxWorkers(CJob::PRIORITY priority)
{
  if (priority == CJob::PRIORITY_DEDICATED)
    return 10000; // A large number..
  if (priority == CJob::PRIORITY_LOW_PAUSABLE)
    return GetMaxPausableWorkers();

  static const unsigned int max_workers = 5;
  return max_workers - (CJob::PRIORITY_HIGH - priority);
}

unsigned int CJobManager::GetMaxPausableWorkers()
{
  // PRIORITY_LOW_PAUSABLE work waits on a source rather than on a core
  constexpr unsigned int SOURCE_REQUEST_LIMIT{4};
  constexpr unsigned int SMALL_DEVICE_LIMIT{2};

  // hardware_concurrency() rather than CCPUInfo, to keep the job manager free of the service
  // broker. It reports 0 when it cannot tell, which counts as "not many".
  return std::thread::hardware_concurrency() >= 4 ? SOURCE_REQUEST_LIMIT : SMALL_DEVICE_LIMIT;
}

bool CJobManager::CanStart(CJob::PRIORITY priority) const
{
  // PRIORITY_LOW_PAUSABLE is background work that spends its time waiting on a source rather than
  // on a core. Currently only used for texture cache.
  const auto isPausable{[](const CWorkItem& item)
                        { return item.GetPriority() == CJob::PRIORITY_LOW_PAUSABLE; }};
  const auto pausable{static_cast<size_t>(std::ranges::count_if(m_processing, isPausable) +
                                          std::ranges::count_if(m_completing, isPausable))};

  if (priority == CJob::PRIORITY_LOW_PAUSABLE)
    return pausable < GetMaxWorkers(priority);

  return GetBusyCount() - pausable < GetMaxWorkers(priority);
}

size_t CJobManager::GetBusyCount() const
{
  return m_processing.size() + m_completing.size();
}
