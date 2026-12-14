/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Thread.h: interface for the CThread class.
//
//////////////////////////////////////////////////////////////////////

#include "Event.h"

#include <atomic>
#include <future>
#ifdef TARGET_DARWIN
#include <mach/mach.h>
#endif
#include <stdint.h>
#include <string>
#include <thread>

enum class ThreadPriority
{
  LOWEST,
  BELOW_NORMAL,
  NORMAL,
  ABOVE_NORMAL,
  HIGHEST,

  /*!
   * \brief Do not use this for priority. It is only needed to count the
   *        amount of values in the ThreadPriority enum.
   *
   */
  PRIORITY_COUNT,
};

enum class ThreadTask
{
  AUDIO,
};

class IRunnable;
class IThreadImpl;
class CThread
{
protected:
  explicit CThread(const char* ThreadName);

public:
  CThread(IRunnable* pRunnable, const char* ThreadName);
  virtual ~CThread();
  void Create(bool bAutoDelete = false);

  template<typename Rep, typename Period>
  void Sleep(std::chrono::duration<Rep, Period> duration)
  {
    if (duration > std::chrono::milliseconds(10) && IsCurrentThread())
      m_StopEvent.Wait(duration);
    else
      std::this_thread::sleep_for(duration);
  }

  bool IsAutoDelete() const;
  virtual void StopThread(bool bWait = true);
  bool IsRunning() const;

  bool IsCurrentThread() const;
  bool Join(std::chrono::milliseconds duration);

  inline static const std::thread::id GetCurrentThreadId()
  {
    return std::this_thread::get_id();
  }

  /*!
   * \brief Set the threads priority. This uses the platforms
   *        native threading library to do so.
   *
   */
  bool SetPriority(const ThreadPriority& priority);

  /*!
   * \brief Assign the current thread a task for OS scheduling (platform dependent)
   * \param[in] task Type of task
   * \return true for success, false for failure
   */
  bool SetTask(const ThreadTask& task);

  /*!
   * \brief Revert the current thread to normal scheduling (platform dependent)
   * \return true for success, false for failure
   */
  bool RevertTask();

  static CThread* GetCurrentThread();

  //! Set once another thread is blocked in StopThread() waiting for this one
  CEvent& GetStopWaitEvent() { return m_StopWaitEvent; }

  virtual void OnException(){} // signal termination handler

protected:
  virtual void OnStartup() {}
  virtual void OnExit() {}
  virtual void Process();

  std::atomic<bool> m_bStop;

  //! Set by StopThread(), i.e. once the owner may be blocked waiting for this thread
  CEvent& GetStopEvent() { return m_StopEvent; }

  enum WaitResponse { WAIT_INTERRUPTED = -1, WAIT_SIGNALED = 0, WAIT_TIMEDOUT = 1 };

  /**
   * This call will wait on a CEvent in an interruptible way such that if
   *  stop is called on the thread the wait will return with a response
   *  indicating what happened.
   */
  inline WaitResponse AbortableWait(CEvent& event,
                                    std::chrono::milliseconds duration =
                                        std::chrono::milliseconds(-1) /* indicates wait forever*/)
  {
    XbmcThreads::CEventGroup group{&event, &m_StopEvent};
    const CEvent* result =
        duration < std::chrono::milliseconds::zero() ? group.wait() : group.wait(duration);
    return  result == &event ? WAIT_SIGNALED :
      (result == NULL ? WAIT_TIMEDOUT : WAIT_INTERRUPTED);
  }

private:
  void Action();

  bool m_bAutoDelete = false;
  CEvent m_StopEvent;
  CEvent m_StopWaitEvent{true};
  CEvent m_StartEvent;
  CCriticalSection m_CriticalSection;
  IRunnable* m_pRunnable;

  std::string m_ThreadName;
  std::thread* m_thread = nullptr;
  // identifies m_thread across a restart, which may reuse the address of a deleted thread
  uint64_t m_threadGeneration = 0;
  std::shared_future<bool> m_future;

#if defined(TARGET_SWITCH)
  // Horizon: newlib's pthread_cond_timedwait is not implemented and returns ENOSYS,
  // so any std::future::wait_for() that actually waits throws std::system_error.
  // Inside CThread::Join() - called from the implicitly noexcept ~CThread - that
  // becomes std::unexpected -> std::terminate and the whole app dies mid-playback.
  // Track completion with an atomic instead and poll it.
  std::atomic<bool> m_finished{true};
#endif

  std::unique_ptr<IThreadImpl> m_impl;
};
