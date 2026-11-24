/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "jobs/Job.h"
#include "jobs/LambdaJob.h"
#include "threads/Condition.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <list>
#include <queue>
#include <string>
#include <thread>
#include <vector>

class IJobCallback;

/*!
 \ingroup jobs
 \brief Job Manager class for scheduling asynchronous jobs.

 Controls asynchronous job execution, by allowing clients to add and cancel jobs.
 Should be accessed via CServiceBroker::GetJobManager().  Jobs are allocated based
 on priority levels.  Lower priority jobs are executed only if there are sufficient
 spare worker threads free to allow for higher priority jobs that may arise.

 \sa CJob and IJobCallback
 */
class CJobManager final
{
public:
  CJobManager() = default;

  /*!
   \brief Returns whether the job manager is currently running.
   \return True if the job manager is running and able to process jobs, false if it has been stopped or not started.
   The method will return false after the job manager has been shut down or before it has been started.
   \sa CJob
   */
  bool IsRunning() const;

  /*!
   \brief Add a job to the threaded job manager.
   On completion or abort of the job or in case the job could not be added successfully, the CJob object will be destroyed.
   \param job a pointer to the job to add. The job should be subclassed from CJob
   \param callback a pointer to an IJobCallback instance to receive job progress and completion notices.
   \param priority the priority that this job should run at.
   \param survivingJob if non-null, receives the CJob that was actually queued. When an equal job
   is already queued or processing, \a job is merged into it and deleted, and \a survivingJob
   receives that existing job instead.
   \return On success, a unique identifier for this job, to be used with other interaction, 0 otherwise.
   In case of failure, the passed CJob object will be deleted before returning from this method.
   \sa CJob, IJobCallback, CancelJob()
   */
  unsigned int AddJob(CJob* job,
                      IJobCallback* callback,
                      CJob::PRIORITY priority = CJob::PRIORITY_LOW,
                      CJob** survivingJob = nullptr);

  /*!
   \brief Add a function f to this job manager for asynchronous execution.
   \param f the function to add.
   \param priority the priority that this job should run at.
   \sa CJob, AddJob()
   */
  template<typename F>
  void Submit(F f, CJob::PRIORITY priority = CJob::PRIORITY_LOW)
  {
    AddJob(new CLambdaJob<F>(std::move(f)), nullptr, priority);
  }

  /*!
   \brief Add a function f to this job manager for asynchronous execution.
   \param f the function to add.
   \param callback a pointer to an IJobCallback instance to receive job progress and completion notices.
   \param priority the priority that this job should run at.
   \sa CJob, IJobCallback, AddJob()
   */
  template<typename F>
  void Submit(F f, IJobCallback* callback, CJob::PRIORITY priority = CJob::PRIORITY_LOW)
  {
    AddJob(new CLambdaJob<F>(std::move(f)), callback, priority);
  }

  /*!
   \brief Cancel a job with the given id.
   \param jobID the id of the job to cancel, retrieved previously from AddJob()
   \param callback optional callback to unsubscribe; when non-null on a shared job,
                   other subscribers keep receiving notifications.
   \sa AddJob()
   */
  void CancelJob(unsigned int jobID, const IJobCallback* callback = nullptr);

  /*!
   \brief Cancel all remaining jobs, preparing for shutdown
   Should be called prior to destroying any objects that may be being used as callbacks
   \sa CancelJob(), AddJob()
   */
  void CancelJobs();

  /*!
   \brief Stop calling back an object that is about to be destroyed
   Takes the callback off every job, and returns once no other thread is calling it; it is not
   called again after that. A job left without callbacks still runs, but ShouldCancel() then tells
   it to stop. A call being made on this thread is not waited for, so that a callback may remove
   itself.
   Must not be called holding a lock that the callback takes, nor from a job's destructor or
   OnJobAbort(), which run with the job manager's own lock held. Nor may calls on two threads each
   remove the callback that the other is in, as each would then wait for the other.
   \param callback the callback to remove
   \sa AddJob()
   */
  void RemoveCallback(const IJobCallback* callback);

  /*!
   \brief Re-start accepting jobs again
   Called after calling CancelJobs() to allow this manager to accept more jobs
   \throws std::logic_error if the manager was not previously cancelled
   \sa CancelJobs()
   */
  void Restart();

  /*!
   \brief Checks to see if any jobs of a specific type are currently processing.
   \param type Job type to search for
   \return Number of matching jobs
   */
  int IsProcessing(const std::string& type) const;

  /*!
   \brief Suspends queueing of jobs with priority PRIORITY_LOW_PAUSABLE until unpaused
   Useful to (for ex) stop queuing thumb jobs during video start/playback.
   Does not affect currently processing jobs, use IsProcessing to see if any need to be waited on
   \sa UnPauseJobs()
   */
  void PauseJobs();

  /*!
   \brief Resumes queueing of (previously paused) jobs with priority PRIORITY_LOW_PAUSABLE
   \sa PauseJobs()
   */
  void UnPauseJobs();

  /*! \brief Whether jobs of priority PRIORITY_LOW_PAUSABLE are currently suspended
   \sa PauseJobs, UnPauseJobs
   */
  bool ArePausableJobsPaused() const;

  /*! \brief Maximum jobs to run at once at PRIORITY_LOW_PAUSABLE

   \return the limit
   \sa CJobQueue
   */
  static unsigned int GetMaxPausableWorkers();

  /*!
   \brief Checks to see if any jobs with specific priority are currently processing.
   \param priority to search for
   \return true if processing jobs, else returns false
   */
  bool IsProcessing(const CJob::PRIORITY& priority) const;

  /*!
   \brief Callback from CJobWorker after a job has completed.
   Calls IJobCallback::OnJobComplete(), and then destroys job.
   \param job a pointer to the calling subclassed CJob instance.
   \param success the result from the DoWork call
   \sa IJobCallback, CJob
   */
  void OnJobComplete(bool success, CJob* job);

  /*!
   \brief Callback from CJob to report progress and check for cancellation.
   Checks for cancellation, and calls IJobCallback::OnJobProgress().
   \param progress amount of processing performed to date, out of total.
   \param total total amount of processing.
   \param job pointer to the calling subclassed CJob instance.
   \return true if the job has been cancelled, else returns false.
   \sa IJobCallback, CJob
   */
  bool OnJobProgress(unsigned int progress, unsigned int total, const CJob* job);

  /*!
   \brief Get the number of pending callbacks for a job during completion.
   \param job pointer to the job to check.
   \return number of callbacks still waiting to be notified, 0 if job is not in completion phase.
   \sa CJob::IsShared()
   */
  size_t GetPendingCallbackCount(const CJob* job) const;

private:
  CJobManager(const CJobManager&) = delete;
  CJobManager const& operator=(CJobManager const&) = delete;

  class CJobWorker;
  class CUnlockedCall;
  struct JobFinder;

  /*!
   \brief Get a new job to process. Blocks until a new job is available, or a timeout has occurred.
   \param worker the worker asking, removed from the workers when there is no job for it.
   \sa CJob
   */
  CJob* GetNextJob(const CJobWorker* worker);

  class CWorkItem
  {
  public:
    CWorkItem(CJob* job, unsigned int id, CJob::PRIORITY priority, IJobCallback* callback)
      : m_job(job),
        m_id(id),
        m_priority(priority)
    {
      if (callback)
        m_callbacks.push_back(callback);
    }

    void FreeJob()
    {
      delete m_job;
      m_job = nullptr;
    }

    bool Cancel(const IJobCallback* callback = nullptr)
    {
      const bool hadCallbacks = !m_callbacks.empty();
      if (callback)
        std::erase(m_callbacks, callback);
      else
        m_callbacks.clear();
      m_subscribersCancelled |= hadCallbacks && m_callbacks.empty();
      return m_callbacks.empty();
    }
    //! Whether every subscriber was cancelled while the job may still run
    bool SubscribersCancelled() const { return m_subscribersCancelled; }
    CJob* GetJob() const { return m_job; }
    unsigned int GetId() const { return m_id; }
    const std::vector<IJobCallback*>& GetCallbacks() const { return m_callbacks; }
    bool HasCallback(const IJobCallback* callback) const
    {
      return std::ranges::find(m_callbacks, callback) != m_callbacks.end();
    }
    void AddCallback(IJobCallback* callback)
    {
      if (callback && !HasCallback(callback))
        m_callbacks.push_back(callback);
    }
    void RemoveCallback(const IJobCallback* callback) { std::erase(m_callbacks, callback); }
    IJobCallback* PopCallback()
    {
      if (m_callbacks.empty())
        return nullptr;
      IJobCallback* callback = m_callbacks.back();
      m_callbacks.pop_back();
      return callback;
    }
    CJob::PRIORITY GetPriority() const { return m_priority; }

  private:
    CJob* m_job{nullptr};
    unsigned int m_id{0};
    std::vector<IJobCallback*> m_callbacks;
    CJob::PRIORITY m_priority{CJob::PRIORITY::PRIORITY_LOW};
    bool m_subscribersCancelled{false};
  };

  /*! \brief Pop a job off the job queue and add to the processing queue ready to process
   \return the job to process, nullptr if no jobs are available
   */
  CJob* PopJob();

  /*! \brief Workers that are unavailable: running a job, or still in its callbacks.
   Must be called with m_section held.
   */
  size_t GetBusyCount() const;

  /*! \brief Take a callback off every job, queued, running or completing
   Must be called with m_section held.
   */
  void RemoveFromJobs(const IJobCallback* callback);

  void StartWorkers(CJob::PRIORITY priority);
  void RemoveWorker(const CJobWorker* worker);

  /*! \brief Number of workers available to a priority
   Each level leaves headroom for the ones above it, so that a busy background never stops
   higher-priority work from starting.
   */
  static unsigned int GetMaxWorkers(CJob::PRIORITY priority);

  /*! \brief How many jobs are waiting to be picked up
   Excludes those of a priority that is currently suspended, as nothing will take them.
   \return the count, across every priority
   */
  size_t CountQueuedJobs() const;

  /*! \brief Whether another job of this priority may start now
   \param priority priority of the job wanting to start
   \return true if there is room for it
   */
  bool CanStart(CJob::PRIORITY priority) const;

  unsigned int m_jobCounter{0};

  using JobQueue = std::deque<CWorkItem>;
  using Processing = std::vector<CWorkItem>;
  using Workers = std::vector<CJobWorker*>;

  std::array<JobQueue, CJob::PRIORITY_DEDICATED + 1> m_jobQueue;
  bool m_pauseJobs{false};
  Processing m_processing;
  // Jobs out of m_processing whose callbacks are still running
  std::list<CWorkItem> m_completing;
  // Work items moved out of m_processing for abort notification; CancelJob can
  // still unsubscribe their callbacks until they run
  Processing m_runningNotify;
  //! Job id whose abort callback is currently inside OnJobAbort, 0 if none
  unsigned int m_abortingJob{0};
  std::thread::id m_abortingThread{};
  Workers m_workers;

  // A call into a callback, made without m_section held
  struct Call
  {
    const IJobCallback* m_callback{nullptr};
    std::thread::id m_thread;
    bool operator==(const Call&) const = default;
  };
  std::vector<Call> m_calls;
  XbmcThreads::ConditionVariable m_callEnded;

  mutable CCriticalSection m_section;
  CEvent m_jobEvent;
  //! Notified when worker membership or the in-flight abort callback changes
  std::condition_variable_any m_stateCv;
  bool m_running{true};
};
