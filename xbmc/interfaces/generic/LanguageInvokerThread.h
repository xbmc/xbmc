/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/generic/ILanguageInvoker.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

class CScriptInvocationManager;

class CLanguageInvokerThread : public ILanguageInvoker, protected CThread
{
public:
  CLanguageInvokerThread(std::shared_ptr<ILanguageInvoker> invoker,
                         CScriptInvocationManager* invocationManager,
                         bool reuseable);
  ~CLanguageInvokerThread() override;

  virtual InvokerState GetState() const;

  const std::string& GetScript() const { return m_script; }
  std::shared_ptr<ILanguageInvoker> GetInvoker() const { return m_invoker; }
  bool Reuseable(const std::string& script) const
  {
    // Not while a run given to it is yet to start, as its last run's state is still to be reset
    return !m_bStop && !m_restart && m_reusable && GetState() == InvokerStateScriptDone &&
           m_script == script;
  };
  virtual void Release();
  //! Whether a run given to it is yet to start
  bool RunPending() const { return m_restart; }
  //! Whether it is kept to run its script again and its last run is done
  bool IsIdle() const
  {
    // m_restart first: the thread resets the state before it clears m_restart
    return m_reusable && !m_restart && GetState() == InvokerStateScriptDone;
  }

  /*!
   * \brief Wait for the thread to end.
   * \param timeout How long to wait at most.
   * \return True if the thread is not running.
   */
  bool WaitForExit(std::chrono::milliseconds timeout)
  {
    return CThread::Join(timeout) || !CThread::IsRunning();
  }

protected:
  bool execute(const std::string &script, const std::vector<std::string> &arguments) override;
  bool stop(bool wait) override;

  void OnStartup() override;
  void Process() override;
  void OnExit() override;
  void OnException() override;

private:
  std::shared_ptr<ILanguageInvoker> m_invoker;
  CScriptInvocationManager *m_invocationManager;
  std::string m_script;
  std::vector<std::string> m_args;

  std::mutex m_mutex;
  std::condition_variable m_condition;
  //! Serializes stop() calls; m_mutex is held by the run loop while waiting
  std::recursive_mutex m_stopMutex;
  bool m_stopping{false};
  std::atomic<bool> m_restart{false};
  //! Read by the manager as its last run ends
  std::atomic<bool> m_reusable{false};
};
