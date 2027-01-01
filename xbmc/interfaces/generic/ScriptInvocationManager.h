/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/IAddon.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "threads/CriticalSection.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

class CLanguageInvokerThread;

namespace ADDON
{
struct AddonEvent;
}

class CScriptInvocationManager
{
public:
  static CScriptInvocationManager& GetInstance();

  void Process();
  void Uninitialize();

  void RegisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler, const std::string &extension);
  void RegisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler, const std::set<std::string> &extensions);
  void UnregisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler);
  bool HasLanguageInvoker(const std::string& script) const;

  /*!
   * \brief The invoker to run \p script with: that of the thread claimed with \p pluginHandle if it
   * can run the script again, without a handle that of a free thread kept for the script, else a
   * new one. A thread taken for a run without a handle is free again once its run ends.
   */
  std::shared_ptr<ILanguageInvoker> GetLanguageInvoker(const std::string& script,
                                                       int pluginHandle = -1);

  /*!
   * \brief Claims a thread that has run \p script and waits to run it again, so that no other run
   * takes it until ReleasePluginHandle().
   * \return the plugin handle the thread was first run with, which the script can have kept, or -1
   * if no such thread is free, or if the caller stopped while it waited for one (see
   * CScriptRunner::CAbandonWhen)
   */
  int GetReusablePluginHandle(const std::string& script);

  /*!
   * \brief Frees the thread claimed with \p pluginHandle for another run of its script.
   */
  void ReleasePluginHandle(int pluginHandle);

  /*!
   * \brief Lets the threads kept for an add-on's runs go when it, or an add-on it needs, is
   * enabled, disabled, updated or uninstalled, so that its next run starts on the current code.
   */
  void OnAddonEvent(const ADDON::AddonEvent& event);

  /*!
   * \brief Ties the runs of a reusable plugin made for one purpose, such as the calls to a scraper
   * for one show, to one kept thread, so that what the plugin keeps in memory from one run serves
   * the next. A run started on a thread where a CScope for it lives is tied to the affinity (see
   * GetReusablePluginHandle()); runs tied to no affinity leave the threads bound to one alone.
   */
  class CAffinity
  {
  public:
    CAffinity();
    ~CAffinity();
    CAffinity(const CAffinity&) = delete;
    CAffinity& operator=(const CAffinity&) = delete;

    //! \brief While one lives on a thread, the plugin runs the thread starts are tied to the affinity
    class CScope
    {
    public:
      explicit CScope(const CAffinity& affinity);
      ~CScope();
      CScope(const CScope&) = delete;
      CScope& operator=(const CScope&) = delete;

    private:
      const CAffinity* const m_previous;
    };

  private:
    friend class CScriptInvocationManager;
    const uint64_t m_id;
  };

  /*!
   * \brief Executes the given script asynchronously in a separate thread.
   *
   * \param script Path to the script to be executed
   * \param addon (Optional) Addon to which the script belongs
   * \param arguments (Optional) List of arguments passed to the script
   * \return -1 if an error occurred, otherwise the ID of the script
   */
  int ExecuteAsync(const std::string& script,
                   const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                   const std::vector<std::string>& arguments = std::vector<std::string>(),
                   bool reuseable = false,
                   int pluginHandle = -1);
  /*!
  * \brief Executes the given script asynchronously in a separate thread.
  *
  * \param script Path to the script to be executed
  * \param languageInvoker Language invoker to be used to execute the script
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \return -1 if an error occurred, otherwise the ID of the script
  */
  int ExecuteAsync(const std::string& script,
                   const std::shared_ptr<ILanguageInvoker>& languageInvoker,
                   const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                   const std::vector<std::string>& arguments = std::vector<std::string>(),
                   bool reuseable = false,
                   int pluginHandle = -1);

  /*!
  * \brief Executes the given script synchronously.
  *
  * \details The script is actually executed asynchronously but the calling
  * thread is blocked until either the script has finished or the given timeout
  * has expired. If the given timeout has expired the script's execution is
  * stopped and depending on the specified wait behaviour we wait for the
  * script's execution to finish or not.
  *
  * \param script Path to the script to be executed
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \param timeout (Optional) Timeout (in milliseconds) for the script's execution
  * \param waitShutdown (Optional) Whether to wait when having to forcefully stop the script's execution or not.
  * \return -1 if an error occurred, 0 if the script terminated or ETIMEDOUT if the given timeout expired
  */
  int ExecuteSync(const std::string& script,
                  const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                  const std::vector<std::string>& arguments = std::vector<std::string>(),
                  uint32_t timeoutMs = 0,
                  bool waitShutdown = false);
  /*!
  * \brief Executes the given script synchronously.
  *
  * \details The script is actually executed asynchronously but the calling
  * thread is blocked until either the script has finished or the given timeout
  * has expired. If the given timeout has expired the script's execution is
  * stopped and depending on the specified wait behaviour we wait for the
  * script's execution to finish or not.
  *
  * \param script Path to the script to be executed
  * \param languageInvoker Language invoker to be used to execute the script
  * \param addon (Optional) Addon to which the script belongs
  * \param arguments (Optional) List of arguments passed to the script
  * \param timeout (Optional) Timeout (in milliseconds) for the script's execution
  * \param waitShutdown (Optional) Whether to wait when having to forcefully stop the script's execution or not.
  * \return -1 if an error occurred, 0 if the script terminated or ETIMEDOUT if the given timeout expired
  */
  int ExecuteSync(const std::string& script,
                  const std::shared_ptr<ILanguageInvoker>& languageInvoker,
                  const ADDON::AddonPtr& addon = ADDON::AddonPtr(),
                  const std::vector<std::string>& arguments = std::vector<std::string>(),
                  uint32_t timeoutMs = 0,
                  bool waitShutdown = false);
  bool Stop(int scriptId, bool wait = false);
  bool Stop(const std::string &scriptPath, bool wait = false);

  /*!
   *\brief Stop all running scripts
   *\param wait if kodi should wait for each script to finish (default false)
  */
  void StopRunningScripts(bool wait = false);

  /*!
   *\brief Tell all running scripts that they are about to be stopped
   *\note Stopping a script waits until it has finished. Notifying all
   *      scripts beforehand lets them shut down in parallel.
   */
  void NotifyAllScriptsAborting();

  bool IsRunning(int scriptId) const;
  bool IsRunning(const std::string& scriptPath) const;

  /*!
   * \brief Whether the run with the given id is still in progress.
   * \note Unlike IsRunning(), false once a run on a thread kept to run the script again is done,
   *       though the thread, and with it the id, lives on.
   */
  bool IsRunInProgress(int scriptId) const;

  /*!
   * \brief Block until the given script is no longer running or the timeout expires.
   * \param scriptId ID of the script as returned by ExecuteAsync
   * \param timeout Maximum time to wait; pass std::chrono::milliseconds::max() to wait indefinitely
   * \return true if the script finished, false on timeout
   */
  bool WaitForScript(int scriptId, std::chrono::milliseconds timeout) const;

protected:
  friend class CLanguageInvokerThread;
  friend class TestScriptInvocationManager;

  void OnExecutionDone(int scriptId);

private:
  CScriptInvocationManager() = default;
  CScriptInvocationManager(const CScriptInvocationManager&) = delete;
  CScriptInvocationManager const& operator=(CScriptInvocationManager const&) = delete;
  virtual ~CScriptInvocationManager();

  struct LanguageInvokerThread
  {
    std::shared_ptr<CLanguageInvokerThread> thread;
    std::string script;
    bool done;
  };
  using LanguageInvokerThreadMap = std::map<int, LanguageInvokerThread>;
  using LanguageInvocationHandlerMap = std::map<std::string, ILanguageInvocationHandler*>;

  LanguageInvokerThread getInvokerThread(int scriptId) const;

  //! A thread kept to run its script again
  struct ReusableThread
  {
    std::shared_ptr<CLanguageInvokerThread> thread;
    std::string script;
    //! The plugin handle it was first run with
    int pluginHandle;
    //! Whether a run has taken it
    bool claimed;
    //! The affinity it is bound to, or 0
    uint64_t affinity{0};
    //! When a run took it
    std::chrono::steady_clock::time_point claimedAt{};
    //! Whether the run that has it is of another affinity than its own
    bool borrowed{false};
    //! Whether it is to go once no run needs it, and to be given to no other
    bool retired{false};
  };

  //! Lets the free threads kept for scripts other than \p script go, and forgets those that ended
  void ReleaseReusableThreads(const std::string& script);

  //! Lets the threads kept for \p addonId and for the add-ons that need it go, one a run has
  //! claimed or that is to run once no run needs it
  void RetireAddon(const std::string& addonId);

  //! Lets the retired threads no run needs go
  void ReleaseRetiredThreads();

  //! Frees the thread bound to an affinity that has gone
  void ForgetAffinity(uint64_t affinity);

  //! How long another run of its affinity may have a thread before a run stops waiting for it: runs
  //! served by what the plugin kept take a few ms, and slower ones gain little from keeping to it
  static constexpr std::chrono::milliseconds SLOW_RUN{100};
  std::chrono::milliseconds m_slowRun{SLOW_RUN};

  LanguageInvocationHandlerMap m_invocationHandlers;
  LanguageInvokerThreadMap m_scripts;

  //! The most threads kept to run their script again. Runs alongside these have threads of their
  //! own, which end with them.
  static constexpr size_t MAX_REUSABLE_THREADS{4};
  std::vector<ReusableThread> m_reusableThreads;

  //! The runs of each script, which can have several at once
  std::multimap<std::string, int> m_scriptPaths;
  int m_nextId = 0;
  mutable CCriticalSection m_critSection;
  //! Told when a kept thread is released, or an affinity goes
  std::condition_variable_any m_released;
  mutable std::mutex m_waitMutex;
  mutable std::condition_variable m_scriptDoneCv;
};
