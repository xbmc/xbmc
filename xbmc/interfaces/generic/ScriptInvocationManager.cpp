/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScriptInvocationManager.h"

#include "ServiceBroker.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "interfaces/generic/ILanguageInvocationHandler.h"
#include "interfaces/generic/ILanguageInvoker.h"
#include "interfaces/generic/LanguageInvokerThread.h"
#include "interfaces/generic/ScriptRunner.h"
#include "threads/SystemClock.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <typeinfo>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// how long Uninitialize() waits for scripts it asked to stop
constexpr auto SCRIPT_STOP_TIMEOUT = 5s;
// and for those that stop() already gave 5 s and SystemExit
constexpr auto SCRIPT_STOP_GRACE = 1s;

//! \brief Whether \p addon needs \p addonId, directly or through the add-ons it needs.
bool DependsOn(const ADDON::IAddon& addon, const std::string& addonId, std::set<std::string>& seen)
{
  return std::ranges::any_of(addon.GetDependencies(),
                             [&addonId, &seen](const ADDON::DependencyInfo& dependency)
                             {
                               if (dependency.id == addonId)
                                 return true;
                               ADDON::AddonPtr next;
                               return seen.insert(dependency.id).second &&
                                      CServiceBroker::GetAddonMgr().GetAddon(
                                          dependency.id, next, ADDON::OnlyEnabled::CHOICE_NO) &&
                                      DependsOn(*next, addonId, seen);
                             });
}
} // namespace

CScriptInvocationManager::~CScriptInvocationManager()
{
  Uninitialize();
}

CScriptInvocationManager& CScriptInvocationManager::GetInstance()
{
  static CScriptInvocationManager s_instance;
  return s_instance;
}

void CScriptInvocationManager::Process()
{
  std::unique_lock lock(m_critSection);
  // go through all active threads and find and remove all which are done
  std::erase_if(m_scripts,
                [&paths = m_scriptPaths](const auto& it)
                {
                  const auto& [key, script] = it;
                  if (!script.done)
                    return false;
                  // Only this run's: other runs of the script can still be running
                  const auto [first, last] = paths.equal_range(script.script);
                  if (const auto path = std::find_if(first, last, [id = key](const auto& entry)
                                                     { return entry.second == id; });
                      path != last)
                    paths.erase(path);
                  return true;
                });

  ReleaseRetiredThreads();

  // we can leave the lock now
  lock.unlock();

  // let the invocation handlers do their processing
  std::ranges::for_each(m_invocationHandlers, [](auto& handler) { handler.second->Process(); });
}

void CScriptInvocationManager::Uninitialize()
{
  std::unique_lock lock(m_critSection);

  // execute Process() once more to handle the remaining scripts
  Process();

  // it is safe to release early, thread must be in m_scripts too
  m_reusableThreads.clear();

  // make sure all scripts are done
  std::vector<LanguageInvokerThread> tempList;
  std::ranges::transform(m_scripts, std::back_inserter(tempList),
                         [](const auto& script) { return script.second; });

  m_scripts.clear();
  m_scriptPaths.clear();

  // we can leave the lock now
  lock.unlock();

  // A forgotten script is no longer running; wake its waiters in WaitForScript's lock order.
  {
    std::lock_guard waitLock(m_waitMutex);
    m_scriptDoneCv.notify_all();
  }

  // finally stop and remove the finished threads but we do it outside of any
  // locks in case of any callbacks from the stop or destruction logic of
  // CLanguageInvokerThread or the ILanguageInvoker implementation
  std::ranges::for_each(tempList,
                        [](auto& val)
                        {
                          if (!val.done)
                            val.thread->Stop(false);
                        });

  // a script that catches SystemExit or blocks in a call that never returns would keep
  // Kodi from exiting, so don't wait for it forever
  XbmcThreads::EndTime<> timeout(SCRIPT_STOP_TIMEOUT);
  XbmcThreads::EndTime<> grace(SCRIPT_STOP_GRACE);
  std::ranges::for_each(tempList,
                        [&timeout, &grace](auto& val)
                        {
                          const auto& end =
                              val.thread->GetState() == InvokerStateFailed ? grace : timeout;
                          if (val.done || val.thread->WaitForExit(end.GetTimeLeft()))
                            return;
                          CLog::Log(LOGERROR,
                                    "CScriptInvocationManager: script {} did not stop, not "
                                    "waiting for it",
                                    val.script);
                          // never released: destroying the thread would join it
                          new std::shared_ptr<CLanguageInvokerThread>(val.thread);
                        });

  lock.lock();

  tempList.clear();

  // uninitialize all invocation handlers and then remove them
  std::ranges::for_each(m_invocationHandlers,
                        [](auto& handler) { handler.second->Uninitialize(); });

  m_invocationHandlers.clear();
}

void CScriptInvocationManager::RegisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler, const std::string& extension)
{
  if (invocationHandler == nullptr || extension.empty())
    return;

  std::string ext = extension;
  StringUtils::ToLower(ext);
  if (!StringUtils::StartsWithNoCase(ext, "."))
    ext = "." + ext;

  std::unique_lock lock(m_critSection);

  const bool known =
      std::ranges::any_of(m_invocationHandlers, [invocationHandler](const auto& handler)
                          { return handler.second == invocationHandler; });

  bool inserted;
  std::tie(std::ignore, inserted) = m_invocationHandlers.emplace(ext, invocationHandler);

  // automatically initialize the invocation handler if it's a new one
  if (inserted && !known)
    invocationHandler->Initialize();
}

void CScriptInvocationManager::RegisterLanguageInvocationHandler(
    ILanguageInvocationHandler* invocationHandler, const std::set<std::string>& extensions)
{
  if (invocationHandler == nullptr || extensions.empty())
    return;

  std::ranges::for_each(extensions, [&invocationHandler, this](const auto& extension)
                        { RegisterLanguageInvocationHandler(invocationHandler, extension); });
}

void CScriptInvocationManager::UnregisterLanguageInvocationHandler(ILanguageInvocationHandler *invocationHandler)
{
  if (invocationHandler == nullptr)
    return;

  std::unique_lock lock(m_critSection);
  //  get all extensions of the given language invoker
  std::erase_if(m_invocationHandlers, [&invocationHandler](const auto& handler)
                { return handler.second == invocationHandler; });

  // automatically uninitialize the invocation handler
  invocationHandler->Uninitialize();
}

bool CScriptInvocationManager::HasLanguageInvoker(const std::string &script) const
{
  std::string extension = URIUtils::GetExtension(script);
  StringUtils::ToLower(extension);

  std::unique_lock lock(m_critSection);
  const auto it = m_invocationHandlers.find(extension);
  return it != m_invocationHandlers.end() && it->second != nullptr;
}

void CScriptInvocationManager::ReleaseReusableThreads(const std::string& script)
{
  std::erase_if(
      m_reusableThreads,
      [this, &script](const ReusableThread& reusable)
      {
        // Kept while claimed, and while a run given to it is yet to start: a run without a handle
        // stops claiming its thread once given to it, and a thread let go then ends without it
        if (reusable.claimed || reusable.thread->RunPending())
          return false;

        if (const LanguageInvokerThread running{getInvokerThread(reusable.thread->GetId())};
            running.thread == nullptr || running.done)
          return true;

        // One still finishing its last run is kept for the next, and one bound to an affinity is
        // left to its runs until the affinity goes
        if (reusable.script == script || reusable.affinity != 0)
          return false;

        reusable.thread->Release();
        return true;
      });
}

namespace
{
//! The affinity of the CScope living on the thread, if any
thread_local const CScriptInvocationManager::CAffinity* currentAffinity{nullptr};
std::atomic<uint64_t> lastAffinity{0};

//! How long a run waits for the thread bound to its affinity to finish a run already released
constexpr auto FINISHING_WAIT{std::chrono::seconds(1)};
constexpr auto RELEASE_POLL{std::chrono::milliseconds(10)};
} // namespace

CScriptInvocationManager::CAffinity::CAffinity() : m_id(++lastAffinity)
{
}

CScriptInvocationManager::CAffinity::~CAffinity()
{
  GetInstance().ForgetAffinity(m_id);
}

CScriptInvocationManager::CAffinity::CScope::CScope(const CAffinity& affinity)
  : m_previous(currentAffinity)
{
  currentAffinity = &affinity;
}

CScriptInvocationManager::CAffinity::CScope::~CScope()
{
  currentAffinity = m_previous;
}

int CScriptInvocationManager::GetReusablePluginHandle(const std::string& script)
{
  std::unique_lock lock(m_critSection);

  const uint64_t affinity{currentAffinity ? currentAffinity->m_id : 0};
  // The thread bound to the run's affinity, waited for while another run has it, unless a slow one
  // of its affinity, and for a moment while a run finishes once released
  auto finishedBy{std::chrono::steady_clock::now() + FINISHING_WAIT};
  bool boundIsSlow{false};
  while (true)
  {
    ReleaseReusableThreads(script);
    const auto bound{std::ranges::find_if(m_reusableThreads,
                                          [affinity, &script](const ReusableThread& reusable)
                                          {
                                            return affinity != 0 && reusable.affinity == affinity &&
                                                   reusable.script == script && !reusable.retired;
                                          })};
    if (bound == m_reusableThreads.end())
      break;
    if (!bound->claimed && bound->thread->Reuseable(script))
    {
      bound->claimed = true;
      bound->claimedAt = std::chrono::steady_clock::now();
      return bound->pluginHandle;
    }
    if (bound->claimed)
    {
      // One borrowed by another affinity is waited for, however long, as it is for one run
      if (!bound->borrowed && std::chrono::steady_clock::now() - bound->claimedAt >= m_slowRun)
      {
        boundIsSlow = true;
        break;
      }
      finishedBy = std::chrono::steady_clock::now() + FINISHING_WAIT;
    }
    // Still finishing a run its caller has done with: this run has a thread of its own
    else if (std::chrono::steady_clock::now() >= finishedBy)
      return -1;
    // A caller that has stopped waits no longer, and starts no run (CRunningScriptsHandler)
    if (CScriptRunner::CAbandonWhen::IsSet())
      return -1;
    m_released.wait_for(lock, RELEASE_POLL);
  }

  // Else a free thread no affinity is bound to, bound to the run's unless its own is in use, or,
  // for a run that doesn't wait for its own, one bound to another affinity, borrowed for the run
  const auto isFree{
      [&script](const ReusableThread& reusable)
      { return !reusable.claimed && !reusable.retired && reusable.thread->Reuseable(script); }};
  auto free{std::ranges::find_if(m_reusableThreads, [&isFree](const ReusableThread& reusable)
                                 { return reusable.affinity == 0 && isFree(reusable); })};
  if (free == m_reusableThreads.end() && boundIsSlow)
    free = std::ranges::find_if(m_reusableThreads, isFree);
  if (free == m_reusableThreads.end())
    return -1;

  free->claimed = true;
  free->claimedAt = std::chrono::steady_clock::now();
  if (free->affinity != 0)
    free->borrowed = true;
  else if (!boundIsSlow)
    free->affinity = affinity;
  return free->pluginHandle;
}

void CScriptInvocationManager::ReleasePluginHandle(int pluginHandle)
{
  if (pluginHandle < 0)
    return;

  std::unique_lock lock(m_critSection);
  for (ReusableThread& reusable : m_reusableThreads)
  {
    if (reusable.pluginHandle == pluginHandle)
    {
      reusable.claimed = false;
      reusable.borrowed = false;
    }
  }
  m_released.notify_all();
}

void CScriptInvocationManager::OnAddonEvent(const ADDON::AddonEvent& event)
{
  if (typeid(event) == typeid(ADDON::AddonEvents::Enabled) ||
      typeid(event) == typeid(ADDON::AddonEvents::Disabled) ||
      typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
      typeid(event) == typeid(ADDON::AddonEvents::UnInstalled))
    RetireAddon(event.addonId);
}

void CScriptInvocationManager::RetireAddon(const std::string& addonId)
{
  std::vector<ADDON::AddonPtr> addons;
  {
    std::unique_lock lock(m_critSection);
    for (const ReusableThread& reusable : m_reusableThreads)
    {
      if (const ADDON::AddonPtr& addon = reusable.thread->GetAddon(); addon != nullptr)
        addons.emplace_back(addon);
    }
  }

  // Asked outside the lock, so that the add-on manager's lock is never taken under it
  std::set<std::string> retired;
  for (const ADDON::AddonPtr& addon : addons)
  {
    if (std::set<std::string> seen; addon->ID() == addonId || DependsOn(*addon, addonId, seen))
      retired.insert(addon->ID());
  }

  std::unique_lock lock(m_critSection);
  for (ReusableThread& reusable : m_reusableThreads)
  {
    if (const ADDON::AddonPtr& addon = reusable.thread->GetAddon();
        addon != nullptr && retired.contains(addon->ID()))
      reusable.retired = true;
  }
  ReleaseRetiredThreads();
}

void CScriptInvocationManager::ReleaseRetiredThreads()
{
  // Released while a run it was given is yet to start, the thread would end without it
  std::erase_if(m_reusableThreads,
                [](const ReusableThread& reusable)
                {
                  if (!reusable.retired || reusable.claimed || reusable.thread->RunPending())
                    return false;
                  reusable.thread->Release();
                  return true;
                });
}

void CScriptInvocationManager::ForgetAffinity(uint64_t affinity)
{
  std::unique_lock lock(m_critSection);
  for (ReusableThread& reusable : m_reusableThreads)
  {
    if (reusable.affinity == affinity)
      reusable.affinity = 0;
  }
  m_released.notify_all();
}

std::shared_ptr<ILanguageInvoker> CScriptInvocationManager::GetLanguageInvoker(
    const std::string& script, int pluginHandle /* = -1 */)
{
  std::unique_lock lock(m_critSection);

  if (const auto claimed = std::ranges::find_if(
          m_reusableThreads, [pluginHandle](const ReusableThread& reusable)
          { return reusable.claimed && reusable.pluginHandle == pluginHandle; });
      pluginHandle >= 0 && claimed != m_reusableThreads.end() && !claimed->retired &&
      claimed->thread->Reuseable(script))
  {
    CLog::Log(LOGDEBUG, "{} - Reusing LanguageInvokerThread {} for script {}", __FUNCTION__,
              claimed->thread->GetId(), script);
    return claimed->thread->GetInvoker();
  }

  // Threads kept for other scripts go first, also for a run that then takes a free kept thread
  ReleaseReusableThreads(script);

  // A run without a handle, such as a plugin's action, takes a free kept thread for the run
  if (pluginHandle < 0)
  {
    const auto free{std::ranges::find_if(m_reusableThreads,
                                         [&script](const ReusableThread& reusable)
                                         {
                                           return !reusable.claimed && !reusable.retired &&
                                                  reusable.affinity == 0 &&
                                                  reusable.thread->Reuseable(script);
                                         })};
    if (free != m_reusableThreads.end())
    {
      free->claimed = true;
      return free->thread->GetInvoker();
    }
  }

  std::string extension = URIUtils::GetExtension(script);
  StringUtils::ToLower(extension);

  const auto it = m_invocationHandlers.find(extension);
  if (it != m_invocationHandlers.end() && it->second != nullptr)
    return it->second->CreateInvoker();

  return {};
}

int CScriptInvocationManager::ExecuteAsync(
    const std::string& script,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    bool reuseable /* = false */,
    int pluginHandle /* = -1 */)
{
  if (script.empty())
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    return -1;
  }

  auto invoker = GetLanguageInvoker(script, pluginHandle);
  return ExecuteAsync(script, invoker, addon, arguments, reuseable, pluginHandle);
}

int CScriptInvocationManager::ExecuteAsync(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& languageInvoker,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    bool reuseable /* = false */,
    int pluginHandle /* = -1 */)
{
  if (script.empty() || languageInvoker == nullptr)
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    // A run without a handle lets go of the kept thread it took for the run, as it does once the
    // run is queued
    if (pluginHandle < 0)
    {
      std::unique_lock lock(m_critSection);
      for (ReusableThread& kept : m_reusableThreads)
      {
        if (kept.thread->GetInvoker() == languageInvoker)
          kept.claimed = false;
      }
      m_released.notify_all();
    }
    return -1;
  }

  std::unique_lock lock(m_critSection);
  // Also for a run given an invoker of its own, such as a context menu item's, which didn't look for
  // a kept thread
  ReleaseReusableThreads(script);

  if (const auto reusable =
          std::ranges::find_if(m_reusableThreads, [&languageInvoker](const ReusableThread& reusable)
                               { return reusable.thread->GetInvoker() == languageInvoker; });
      reusable != m_reusableThreads.end())
  {
    if (addon != nullptr)
      reusable->thread->SetAddon(addon);

    // After we leave the lock, the thread can be released -> copy!
    auto invokerThread = reusable->thread;
    lock.unlock();
    invokerThread->Execute(script, arguments);

    // No ReleasePluginHandle() follows a run without a handle. The thread isn't free again until
    // the run ends.
    if (pluginHandle < 0)
    {
      lock.lock();
      for (ReusableThread& kept : m_reusableThreads)
      {
        if (kept.thread == invokerThread)
          kept.claimed = false;
      }
      m_released.notify_all();
    }

    return invokerThread->GetId();
  }

  // A thread claimed with this handle that couldn't run the script again goes, so that no two
  // threads kept share a handle
  if (pluginHandle >= 0)
  {
    std::erase_if(m_reusableThreads,
                  [pluginHandle](const ReusableThread& reusable)
                  {
                    if (reusable.pluginHandle != pluginHandle)
                      return false;
                    reusable.thread->Release();
                    return true;
                  });
  }

  // Kept only with a plugin handle to be run with again. A plugin other than a scraper, whose
  // calls can come from several threads at once, keeps one, as each thread kept holds the add-on's
  // interpreter.
  const bool keep =
      reuseable && pluginHandle >= 0 && m_reusableThreads.size() < MAX_REUSABLE_THREADS &&
      (addon == nullptr || addon->Type() != ADDON::AddonType::PLUGIN ||
       std::ranges::none_of(m_reusableThreads, [&script](const ReusableThread& reusable)
                            { return reusable.script == script; }));
  auto invokerThread = std::make_shared<CLanguageInvokerThread>(languageInvoker, this, keep);
  if (addon != nullptr)
    invokerThread->SetAddon(addon);

  invokerThread->SetId(m_nextId++);
  if (keep)
  {
    // Bound to the run's affinity, unless another thread is
    uint64_t affinity{currentAffinity ? currentAffinity->m_id : 0};
    if (std::ranges::any_of(m_reusableThreads, [affinity, &script](const ReusableThread& reusable)
                            { return reusable.affinity == affinity && reusable.script == script; }))
      affinity = 0;
    m_reusableThreads.push_back({.thread = invokerThread,
                                 .script = script,
                                 .pluginHandle = pluginHandle,
                                 .claimed = true,
                                 .affinity = affinity,
                                 .claimedAt = std::chrono::steady_clock::now()});
  }

  LanguageInvokerThread thread = {invokerThread, script, false};
  m_scripts.insert(std::make_pair(invokerThread->GetId(), thread));
  m_scriptPaths.insert(std::make_pair(script, invokerThread->GetId()));
  lock.unlock();
  invokerThread->Execute(script, arguments);

  return invokerThread->GetId();
}

int CScriptInvocationManager::ExecuteSync(
    const std::string& script,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    uint32_t timeoutMs /* = 0 */,
    bool waitShutdown /* = false */)
{
  if (script.empty())
    return -1;

  if (!CFileUtils::Exists(script, false))
  {
    CLog::Log(LOGERROR, "{} - Not executing non-existing script {}", __FUNCTION__, script);
    return -1;
  }

  auto invoker = GetLanguageInvoker(script);
  return ExecuteSync(script, invoker, addon, arguments, timeoutMs, waitShutdown);
}

int CScriptInvocationManager::ExecuteSync(
    const std::string& script,
    const std::shared_ptr<ILanguageInvoker>& languageInvoker,
    const ADDON::AddonPtr& addon /* = ADDON::AddonPtr() */,
    const std::vector<std::string>& arguments /* = std::vector<std::string>() */,
    uint32_t timeoutMs /* = 0 */,
    bool waitShutdown /* = false */)
{
  int scriptId = ExecuteAsync(script, languageInvoker, addon, arguments);
  if (scriptId < 0)
    return -1;

  const bool timedWait = timeoutMs > 0;
  const bool completed = WaitForScript(scriptId, timedWait ? std::chrono::milliseconds(timeoutMs)
                                                           : std::chrono::milliseconds::max());
  if (!completed && IsRunning(scriptId))
  {
    Stop(scriptId, waitShutdown);
    return ETIMEDOUT;
  }

  return 0;
}

bool CScriptInvocationManager::Stop(int scriptId, bool wait /* = false */)
{
  if (scriptId < 0)
    return false;

  std::shared_ptr<CLanguageInvokerThread> invokerThread;
  {
    std::unique_lock lock(m_critSection);
    invokerThread = getInvokerThread(scriptId).thread;
  }
  if (invokerThread == nullptr)
    return false;

  // Stop() can wait for the script thread, which needs m_critSection in
  // OnExecutionDone, so it must not run with the lock held.
  return invokerThread->Stop(wait);
}

void CScriptInvocationManager::StopRunningScripts(bool wait /* = false */)
{
  // Each run, as a script can have several at once
  std::vector<int> running;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& [id, script] : m_scripts)
    {
      if (!script.done)
        running.push_back(id);
    }
  }

  for (const int id : running)
    Stop(id, wait);
}

void CScriptInvocationManager::NotifyAllScriptsAborting()
{
  std::unique_lock lock(m_critSection);
  for (const auto& handler : m_invocationHandlers)
    handler.second->NotifyScriptAborting(nullptr);
}

bool CScriptInvocationManager::Stop(const std::string &scriptPath, bool wait /* = false */)
{
  if (scriptPath.empty())
    return false;

  // Each run of the script, as it can have several at once
  std::vector<int> running;
  {
    std::unique_lock lock(m_critSection);
    const auto [first, last] = m_scriptPaths.equal_range(scriptPath);
    for (auto script = first; script != last; ++script)
    {
      if (IsRunning(script->second))
        running.push_back(script->second);
    }
  }

  bool stopped{false};
  for (const int id : running)
    stopped |= Stop(id, wait);
  return stopped;
}

bool CScriptInvocationManager::IsRunning(int scriptId) const
{
  std::unique_lock lock(m_critSection);
  LanguageInvokerThread invokerThread = getInvokerThread(scriptId);
  if (invokerThread.thread == nullptr)
    return false;

  return !invokerThread.done;
}

bool CScriptInvocationManager::IsRunning(const std::string& scriptPath) const
{
  std::unique_lock lock(m_critSection);
  const auto [first, last] = m_scriptPaths.equal_range(scriptPath);
  return std::any_of(first, last, [this](const auto& script) { return IsRunning(script.second); });
}

bool CScriptInvocationManager::IsRunInProgress(int scriptId) const
{
  std::unique_lock lock(m_critSection);
  const LanguageInvokerThread invokerThread = getInvokerThread(scriptId);
  return invokerThread.thread != nullptr && !invokerThread.done && !invokerThread.thread->IsIdle();
}

bool CScriptInvocationManager::WaitForScript(int scriptId, std::chrono::milliseconds timeout) const
{
  // Hold m_waitMutex across the state check and the wait so OnExecutionDone cannot
  // notify between them. IsRunning takes m_critSection while m_waitMutex is held;
  // OnExecutionDone takes m_waitMutex before m_critSection, matching this order.
  std::unique_lock waitLock(m_waitMutex);
  const auto finished = [this, scriptId] { return !IsRunning(scriptId); };
  // A deadline at milliseconds::max() cannot be formed: now() + timeout overflows
  if (timeout == std::chrono::milliseconds::max())
  {
    m_scriptDoneCv.wait(waitLock, finished);
    return true;
  }
  return m_scriptDoneCv.wait_for(waitLock, timeout, finished);
}

void CScriptInvocationManager::OnExecutionDone(int scriptId)
{
  if (scriptId < 0)
    return;

  // Take m_waitMutex before m_critSection, matching WaitForScript's lock order.
  std::lock_guard waitLock(m_waitMutex);
  std::unique_lock lock(m_critSection);
  const auto script = m_scripts.find(scriptId);
  if (script != m_scripts.end())
    script->second.done = true;
  m_scriptDoneCv.notify_all();
}

CScriptInvocationManager::LanguageInvokerThread CScriptInvocationManager::getInvokerThread(int scriptId) const
{
  if (scriptId < 0)
    return LanguageInvokerThread();

  const auto script = m_scripts.find(scriptId);
  if (script == m_scripts.end())
    return LanguageInvokerThread();

  return script->second;
}
