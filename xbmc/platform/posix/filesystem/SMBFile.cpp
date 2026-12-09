/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// SMBFile.cpp: implementation of the CSMBFile class.
//
//////////////////////////////////////////////////////////////////////

#include "SMBFile.h"

#include "PasswordManager.h"
#include "SMBDirectory.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "commons/Exception.h"
#include "filesystem/PlatformFileSystem.h"
#include "filesystem/SpecialProtocol.h"
#include "jobs/Job.h"
#include "jobs/JobManager.h"
#include "network/DNSNameCache.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/TimeUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <inttypes.h>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <regex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <arpa/inet.h>
#include <dlfcn.h>
#include <libsmbclient.h>
#include <pthread.h>

using namespace XFILE;

#if !defined(TARGET_DARWIN)
// In Samba's util library, which is built into libsmbclient where Samba is linked statically
extern "C" int smb_thread_set_functions(const void* functions) __attribute__((weak));
#endif

namespace
{
/*
 libsmbclient takes calls on several threads at once, each on a context of its own, only once it
 has locks and thread local storage for its global state, as its stack of talloc frames. They are
 given to it by smb_thread_set_functions(), of Samba's util library. libsmbclient.h declares
 smbc_thread_posix() to give it pthread's, but Samba has never built that into libsmbclient since
 4.0, so Kodi gives them itself, as smbc_thread_posix() would have.
*/

// struct smb_thread_functions of Samba's lib/util/smb_threads.h, unchanged since Samba 3.4
struct SmbThreadFunctions
{
  int (*createMutex)(const char* lockName, void** lock, const char* location);
  void (*destroyMutex)(void* lock, const char* location);
  int (*lockMutex)(void* lock, int lockType, const char* location);
  int (*createTls)(const char* keyName, void** key, const char* location);
  void (*destroyTls)(void** key, const char* location);
  int (*setTls)(void* key, const void* value, const char* location);
  void* (*getTls)(void* key, const char* location);
};
constexpr int SMB_THREAD_UNLOCK = 2; // enum smb_thread_lock_type

const SmbThreadFunctions PTHREAD_FUNCTIONS{
    [](const char*, void** lock, const char*) -> int
    {
      auto* mutex = new (std::nothrow) pthread_mutex_t;
      if (!mutex)
        return ENOMEM;
      if (const int result = pthread_mutex_init(mutex, nullptr); result != 0)
      {
        delete mutex;
        return result;
      }
      *lock = mutex;
      return 0;
    },
    [](void* lock, const char*)
    {
      if (!lock)
        return;
      auto* mutex = static_cast<pthread_mutex_t*>(lock);
      pthread_mutex_destroy(mutex);
      delete mutex;
    },
    [](void* lock, int lockType, const char*) -> int
    {
      // Where smb_thread_set_functions() fails part way, Samba keeps the functions with some of its
      // locks never made. Kodi then makes one call at a time, which needs none of them.
      if (!lock)
        return 0;
      auto* mutex = static_cast<pthread_mutex_t*>(lock);
      return lockType == SMB_THREAD_UNLOCK ? pthread_mutex_unlock(mutex)
                                           : pthread_mutex_lock(mutex);
    },
    [](const char*, void** key, const char*) -> int
    {
      auto* tlsKey = new (std::nothrow) pthread_key_t;
      if (!tlsKey)
        return ENOMEM;
      if (const int result = pthread_key_create(tlsKey, nullptr); result != 0)
      {
        delete tlsKey;
        return result;
      }
      *key = tlsKey;
      return 0;
    },
    [](void** key, const char*)
    {
      if (!*key)
        return;
      auto* tlsKey = static_cast<pthread_key_t*>(*key);
      pthread_key_delete(*tlsKey);
      delete tlsKey;
      *key = nullptr;
    },
    [](void* key, const void* value, const char*) -> int
    { return pthread_setspecific(*static_cast<pthread_key_t*>(key), value); },
    [](void* key, const char*) -> void*
    { return key ? pthread_getspecific(*static_cast<pthread_key_t*>(key)) : nullptr; },
};

//! Gives libsmbclient the means to take calls on several threads. Before its first call, once.
bool TurnOnThreadSupport()
{
  using SetFunctions = int (*)(const void*);
  SetFunctions setFunctions = nullptr;
#if !defined(TARGET_DARWIN)
  setFunctions = smb_thread_set_functions;
#endif
  // Where Samba is shared, the util library is loaded with libsmbclient but not linked to Kodi
  if (!setFunctions)
    setFunctions = reinterpret_cast<SetFunctions>(dlsym(RTLD_DEFAULT, "smb_thread_set_functions"));

  if (!setFunctions)
  {
    CLog::Log(LOGINFO, "SMB: libsmbclient has no thread support here, it takes one call at a time");
    return false;
  }
  if (const int result = setFunctions(&PTHREAD_FUNCTIONS); result != 0)
  {
    CLog::Log(
        LOGERROR,
        "SMB: libsmbclient's thread support couldn't be turned on ({}), it takes one call at a "
        "time",
        result);
    return false;
  }
  CLog::Log(LOGINFO, "SMB: libsmbclient takes calls on several threads at once");
  return true;
}
} // unnamed namespace

// ---------------------------------------------------------------
// [Fix] LRU cache for SMB server sessions.
//
// Desktop Windows limits SMB sessions to 20 per user. Kodi's library
// scanner accesses every available share to look for artwork, which
// quickly exhausts that limit when more than 20 shares exist.
//
// This implementation overrides all four libsmbclient cache hooks
// (get / add / remove / purge) so that an LRU-based cache of each
// context is the sole, authoritative owner of that context's server
// connections. MAX_CACHED_SERVERS (15) is the budget of sessions a
// server's contexts hold between them, counting those being made, not
// a cap: a call that needs a connection reserves it before
// libsmbclient connects, and where the server has none to spare, first
// evicts the least recently used connection no file is open on - one
// of its own context's, else one of another of the server's contexts
// not in a call. Where there is none, it connects over the budget,
// after waiting a while only where another context's read, write or
// seek may leave one idle (MakeRoom()). So contexts connecting at once
// can't take the server over between them, and none waits for a
// connection to fail before another is let go.
//
// Eviction is synchronous, via remove_unused_server(). The call is
// made without holding the cache's mutex, because on success the
// library calls back into our own remove_cached_srv_fn which needs to
// acquire that mutex (avoiding a self-deadlock).
//
// libsmbclient adds a small overhead of 1-3 sessions (transport,
// IPC$, etc.) that are not visible to our cache.
// With MAX_CACHED_SERVERS = 15 the total stays below the Windows
// 20-session limit, unless MakeRoom() connects over the budget, as
// where every connection is in use.
// ---------------------------------------------------------------
namespace
{
// 15 leaves room under 20 for the library's additional overhead, unless
// MakeRoom() connects over the budget.
constexpr size_t MAX_CACHED_SERVERS = 15;
// SMB over TCP, which libsmbclient tries first where a URL gives no port
constexpr int SMB_TCP_PORT = 445;
// How long a call waits for room for a connection, while another of its server's contexts is in a
// read, write or seek that may leave one idle, before it connects all the same
constexpr std::chrono::seconds MAKE_ROOM_TIMEOUT{3};
constexpr std::chrono::milliseconds MAKE_ROOM_RETRY{5};
constexpr std::array<std::chrono::milliseconds, 3> SMB_RECONNECT_BACKOFF{
    std::chrono::milliseconds{100}, std::chrono::milliseconds{250}, std::chrono::milliseconds{500}};

class CLibsmbFileOperations final : public SMBFileRecovery::ISMBFileOperations
{
public:
  CSmbContextLease GetContext(const CURL& url) override { return smb.GetContext(url); }
  CURL Resolve(const CURL& url) override { return CSMB::GetResolvedUrl(url); }
  std::string URLEncode(const CURL& url) override { return smb.URLEncode(url); }

  SMBCFILE* Open(CSmbContext& context, const std::string& path, int flags) override
  {
    SMBCFILE* file = nullptr;
    smb.Call(context,
             [&](SMBCCTX* c) { file = smbc_getFunctionOpen(c)(c, path.c_str(), flags, 0); });
    return file;
  }
  SMBCFILE* Create(CSmbContext& context, const std::string& path) override
  {
    SMBCFILE* file = nullptr;
    smb.Call(context, [&](SMBCCTX* c) { file = smbc_getFunctionCreat(c)(c, path.c_str(), 0); });
    return file;
  }
  int Close(CSmbContext& context, SMBCFILE* file) override
  {
    int result = -1;
    // made one at a time, as libsmbclient lets go of the file's connection where closing it fails
    smb.Call(context, [&](SMBCCTX* c) { result = smbc_getFunctionClose(c)(c, file); });
    return result;
  }
  ssize_t Read(CSmbContext& context, SMBCFILE* file, void* buffer, size_t size) override
  {
    ssize_t result = -1;
    smb.CallOnOpenFile(context, [&](SMBCCTX* c)
                       { result = smbc_getFunctionRead(c)(c, file, buffer, size); });
    return result;
  }
  ssize_t Write(CSmbContext& context, SMBCFILE* file, const void* buffer, size_t size) override
  {
    ssize_t result = -1;
    smb.CallOnOpenFile(context, [&](SMBCCTX* c)
                       { result = smbc_getFunctionWrite(c)(c, file, buffer, size); });
    return result;
  }
  int64_t Seek(CSmbContext& context, SMBCFILE* file, int64_t offset, int whence) override
  {
    int64_t result = -1;
    smb.CallOnOpenFile(context, [&](SMBCCTX* c)
                       { result = smbc_getFunctionLseek(c)(c, file, offset, whence); });
    return result;
  }
  int Stat(CSmbContext& context, const std::string& path, struct stat* buffer) override
  {
    int result = -1;
    smb.Call(context,
             [&](SMBCCTX* c) { result = smbc_getFunctionStat(c)(c, path.c_str(), buffer); });
    return result;
  }
  int FStat(CSmbContext& context, SMBCFILE* file, struct stat* buffer) override
  {
    int result = -1;
    // made one at a time, as libsmbclient parses and resolves the file's path again for it
    smb.Call(context, [&](SMBCCTX* c) { result = smbc_getFunctionFstat(c)(c, file, buffer); });
    return result;
  }
  int Unlink(CSmbContext& context, const std::string& path) override
  {
    int result = -1;
    smb.Call(context, [&](SMBCCTX* c) { result = smbc_getFunctionUnlink(c)(c, path.c_str()); });
    return result;
  }
  int Rename(CSmbContext& context, const std::string& from, const std::string& to) override
  {
    int result = -1;
    smb.Call(context, [&](SMBCCTX* c)
             { result = smbc_getFunctionRename(c)(c, from.c_str(), c, to.c_str()); });
    return result;
  }
  void Abandon(CSmbContextLease context, SMBCFILE* file) override
  {
    smb.Abandon(std::move(context), file);
  }
  std::chrono::milliseconds AnswerWait() override
  {
    // as long as closing the file would have waited, for the CLOSE and the TREE_DISCONNECT
    const auto settingsComponent = CServiceBroker::GetSettingsComponent();
    const auto advancedSettings =
        settingsComponent ? settingsComponent->GetAdvancedSettings() : nullptr;
    return 2 * std::chrono::seconds(advancedSettings ? advancedSettings->m_sambaclienttimeout : 30);
  }
};

SMBFileRecovery::ISMBFileOperations& GetDefaultFileOperations()
{
  static CLibsmbFileOperations operations;
  return operations;
}

//! Runs a function as it goes
template<typename Function>
class CAtExit
{
public:
  explicit CAtExit(Function function) : m_function(std::move(function)) {}
  ~CAtExit() { m_function(); }
  CAtExit(const CAtExit&) = delete;
  CAtExit& operator=(const CAtExit&) = delete;

private:
  Function m_function;
};

bool AddOffset(int64_t base, int64_t offset, int64_t& result)
{
  if ((offset > 0 && base > std::numeric_limits<int64_t>::max() - offset) ||
      (offset < 0 && base < std::numeric_limits<int64_t>::min() - offset))
    return false;

  result = base + offset;
  return true;
}

enum class SeekStatus
{
  SUCCESS,
  ERROR,
  POSITION_INVALID,
};

SeekStatus SeekFileExactly(SMBFileRecovery::ISMBFileOperations& fileOperations,
                           CSmbContext& context,
                           SMBCFILE* file,
                           int64_t offset,
                           int whence,
                           int64_t& resolvedPosition)
{
  errno = 0;
  resolvedPosition = fileOperations.Seek(context, file, offset, whence);
  if (resolvedPosition < 0)
  {
    if (errno == 0)
      errno = EIO;
    return SeekStatus::ERROR;
  }

  if (whence == SEEK_SET)
  {
    if (resolvedPosition != offset)
    {
      errno = EIO;
      return SeekStatus::POSITION_INVALID;
    }

    errno = 0;
    return SeekStatus::SUCCESS;
  }

  if (whence != SEEK_END)
  {
    errno = EINVAL;
    return SeekStatus::ERROR;
  }

  errno = 0;
  const int64_t validatedPosition = fileOperations.Seek(context, file, resolvedPosition, SEEK_SET);
  if (validatedPosition != resolvedPosition)
  {
    if (validatedPosition >= 0)
      errno = EIO;
    else if (errno == 0)
      errno = EIO;
    return SeekStatus::POSITION_INVALID;
  }

  errno = 0;
  return SeekStatus::SUCCESS;
}

// Build a cache key from the four components that libsmbclient uses
// internally. Backslashes are used as separators because they cannot
// appear in share names or workgroup / user names.
std::string MakeKey(const std::string& server,
                    const std::string& share,
                    const std::string& username,
                    const std::string& workgroup)
{
  std::string key;
  key.reserve(server.size() + share.size() + username.size() + workgroup.size() + 3);
  key.append(server).push_back('\\');
  key.append(share).push_back('\\');
  key.append(username).push_back('\\');
  key.append(workgroup);
  return key;
}

// Cache entry stores the key and the associated server pointer
// so eviction can call remove_unused_server directly.
struct CacheEntry
{
  std::string key;
  SMBCSRV* srv = nullptr;
};

class CServerCache;

// The connections a server's contexts hold between them, up to MAX_CACHED_SERVERS. One context may
// hold all of them, so that browsing, which mostly runs on one, keeps as many shares connected as
// when a server had one context.
struct CServerBudget
{
  explicit CServerBudget(size_t limit) : m_limit(limit) {}

  const size_t m_limit;
  std::atomic<size_t> m_tracked{0};

  // m_lock guards the members below, and the m_evictions of its caches. It is taken before a
  // cache's lock, never after it, and a context's lock is only tried while it is held.
  std::mutex m_lock;
  // signalled as a call ends an eviction from another context's cache
  std::condition_variable m_evicted;
  // connections being made, each reserved by the call that needs it before libsmbclient connects
  size_t m_connecting{0};
  // the most held and being made at once
  size_t m_most{0};
  // the caches of the server's contexts, for a call that needs room to evict from
  std::vector<CServerCache*> m_caches;
};

// server key -> its budget, while it has contexts. Guarded by the CSMB lock.
std::map<std::string, std::weak_ptr<CServerBudget>> g_budgets;

// The servers of one context, kept in the context's user data. libsmbclient's remove_unused_server()
// looks for a server's open files among those of the context it is called for, so a context may
// only be handed, and may only evict, servers it made itself.
class CServerCache
{
public:
  CServerCache(std::shared_ptr<CServerBudget> budget, SMBCCTX* context)
    : m_budget(std::move(budget)),
      m_context(context)
  {
  }

  // shared with the server's other contexts
  const std::shared_ptr<CServerBudget> m_budget;
  SMBCCTX* const m_context;
  // the context whose lock every call on m_context holds, set as it is made
  CSmbContext* m_owner{nullptr};
  // a connection the call on the context reserved and hasn't made yet, under the owner's lock
  bool m_reserved{false};
  // calls on other contexts evicting from this one, under the budget's lock: it isn't freed
  // meanwhile
  unsigned int m_evictions{0};
  // the connections the call on the context has used, under the owner's lock
  std::vector<SMBCSRV*> m_callUses;
  // m_lock protects the members below. In practice every caller already
  // holds the context's lock, so this mutex is not doing independent
  // serialisation work - it is kept as cheap future-proofing in case a code
  // path ever calls the cache hooks without the outer lock.
  std::mutex m_lock;
  // LRU list - front is most-recently-used, back is least-recently-used.
  std::list<CacheEntry> m_lru;
  // Map from key to LRU iterator for O(1) lookup.
  std::unordered_map<std::string, std::list<CacheEntry>::iterator> m_map;
  // Reverse index: remove_cached_srv_fn only gives us an SMBCSRV*,
  // so we need to map back to a key to clean up m_lru/m_map.
  std::unordered_map<SMBCSRV*, std::string> m_srvToKey;
  // files left open on the context, as by a recovery whose connection got no answer
  // (CSMB::Abandon()), closed as the context is freed
  std::vector<SMBCFILE*> m_abandoned;
};

CServerCache* GetServerCache(SMBCCTX* c)
{
  return c ? static_cast<CServerCache*>(smbc_getOptionUserData(c)) : nullptr;
}

// The share url names, empty for a server's share list
std::string ShareOf(const CURL& url)
{
  const std::string& path = url.GetFileName();
  return path.substr(0, path.find('/'));
}

// Whether a cache key, server\share\user\workgroup, is share's
bool IsKeyOfShare(const std::string& key, const std::string& share)
{
  const size_t start = key.find('\\');
  const size_t end = key.find('\\', start + 1);
  return end != std::string::npos &&
         StringUtils::EqualsNoCase(key.substr(start + 1, end - start - 1), share);
}

// Whether context holds a connection to share, made with whatever credentials
bool HoldsShare(const CSmbContext& context, const std::string& share)
{
  CServerCache* cache = GetServerCache(context.Get());
  if (!cache)
    return false;
  std::lock_guard<std::mutex> lock(cache->m_lock);
  return std::ranges::any_of(cache->m_lru, [&share](const CacheEntry& entry)
                             { return IsKeyOfShare(entry.key, share); });
}

// With the lock of c's context held: closes its connections to share that no file is open on, so
// that the next call there connects afresh, as libsmbclient keeps one whose request timed out
void DropShare(SMBCCTX* c, const std::string& share)
{
  CServerCache* cache = GetServerCache(c);
  const smbc_remove_unused_server_fn removeUnused = smbc_getFunctionRemoveUnusedServer(c);
  if (!cache || !removeUnused)
    return;
  std::vector<SMBCSRV*> held;
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);
    for (const CacheEntry& entry : cache->m_lru)
    {
      if (IsKeyOfShare(entry.key, share))
        held.push_back(entry.srv);
    }
  }
  for (SMBCSRV* srv : held)
    removeUnused(c, srv);
}

// -----------------------------------------------------------------
// With the lock of c's context held: evicts the least recently used
// of its connections that no file is open on, and returns whether
// there was one. Where keepCallUses, never one the call under way has
// used, which it may still be using. remove_unused_server() closes the
// connection, a network call, so it runs WITHOUT the cache's mutex
// held: on success it calls back into xb_smbc_cache_remove(), which
// takes that mutex itself (std::mutex isn't recursive).
// -----------------------------------------------------------------
bool EvictIdle(SMBCCTX* c, bool keepCallUses)
{
  CServerCache* cache = GetServerCache(c);
  const smbc_remove_unused_server_fn removeUnused = smbc_getFunctionRemoveUnusedServer(c);
  if (!cache || !removeUnused)
    return false;

  std::vector<CacheEntry> candidates; // the least recently used first
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);
    candidates.assign(cache->m_lru.rbegin(), cache->m_lru.rend());
  }
  if (keepCallUses)
    std::erase_if(
        candidates, [cache](const CacheEntry& candidate)
        { return std::ranges::find(cache->m_callUses, candidate.srv) != cache->m_callUses.end(); });

  for (const CacheEntry& candidate : candidates)
  {
    const auto start = std::chrono::steady_clock::now();
    // fails, without a network call, where a file is open on it
    if (removeUnused(c, candidate.srv) != 0)
      continue;
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    if (elapsedMs > 50)
      CLog::LogF(LOGWARNING, "[SMB_SESSION_LIMIT] '{}' eviction took {} ms", candidate.key,
                 elapsedMs);
    else
      CLog::LogF(LOGDEBUG, "[SMB_SESSION_LIMIT] '{}' evicted (cache full)", candidate.key);
    return true;
  }
  return false;
}

// Whether a call on another of the server's contexts that needs room may evict from cache's. Not
// once the context is retired, as every one is by a reset as the device wakes from sleep: it closes
// on a job, and evicting a connection of its that died in sleep would hold up the call for
// libsmbclient's timeout, which the reset spares calls.
bool Evictable(const CServerCache& cache)
{
  return cache.m_owner && !cache.m_owner->IsRetired();
}

// Evicts an idle connection of another of the server's contexts than cache's, one not in a call,
// and sets busy where one was in a call, as in a read, write or seek, which may leave one idle.
// The budget's lock is let go while the connection closes, a network call, so that a server that
// stalls holds up no other context's call, and the context is marked meanwhile so that
// FreeContext() waits for it.
bool EvictIdleOfAnother(const CServerCache& cache, bool& busy)
{
  CServerBudget& budget = *cache.m_budget;
  std::vector<const CServerCache*> tried;
  while (true)
  {
    CServerCache* other = nullptr;
    std::unique_lock<CCriticalSection> call;
    {
      std::lock_guard<std::mutex> lock(budget.m_lock);
      for (CServerCache* candidate : budget.m_caches)
      {
        if (candidate == &cache || !Evictable(*candidate) ||
            std::ranges::find(tried, candidate) != tried.end())
          continue;
        tried.push_back(candidate);
        // Tried, never waited for: its call may be waiting for room too
        std::unique_lock<CCriticalSection> owner(*candidate->m_owner, std::try_to_lock);
        if (!owner.owns_lock())
        {
          busy = true;
          continue;
        }
        other = candidate;
        call = std::move(owner);
        ++other->m_evictions;
        break;
      }
    }
    if (!other)
      return false;

    const bool evicted = EvictIdle(other->m_context, false);
    // its lock is let go before FreeContext() may go on and free the context
    call.unlock();
    {
      std::lock_guard<std::mutex> lock(budget.m_lock);
      --other->m_evictions;
    }
    budget.m_evicted.notify_all();
    if (evicted)
      return true;
  }
}

// -----------------------------------------------------------------
// With the lock of cache's context held, as libsmbclient is about to
// connect for the call on it: reserves the connection within the
// server's budget. Where the server has none to spare, evicts an idle
// connection first, one of the context's own, else one of another of
// the server's contexts; where there is none, as where every one has
// a file open on it, connects all the same. It waits for one, up to
// MAKE_ROOM_TIMEOUT, only while another of the server's contexts it
// may evict from (Evictable()) is in a call, which then is a read,
// write or seek of a file open on it that may leave a connection
// idle: every other call, a close too, takes its turn after this one
// (CSMB::Call()), so none can let a connection go meanwhile, and a
// call waiting for its turn holds no lock of its context. A call
// can't be failed from here, and waiting
// without end could hold up the UI thread. A connection over the
// budget so serves a call made while every one the server had was in
// use, by a file open on it or by a call under way on its context; the
// next call to connect once some are idle again evicts down to the
// budget. So the overage is bounded by the connections in use at once,
// not by the timeouts, and each is logged.
// -----------------------------------------------------------------
void MakeRoom(CServerCache& cache)
{
  CServerBudget& budget = *cache.m_budget;
  const auto start = std::chrono::steady_clock::now();
  bool waited = false;
  while (true)
  {
    {
      std::lock_guard<std::mutex> lock(budget.m_lock);
      if (budget.m_tracked + budget.m_connecting < budget.m_limit)
      {
        ++budget.m_connecting;
        budget.m_most = std::max(budget.m_most, budget.m_tracked + budget.m_connecting);
        cache.m_reserved = true;
        break;
      }
    }
    bool othersBusy = false;
    if (EvictIdle(cache.m_context, true) || EvictIdleOfAnother(cache, othersBusy))
      continue;

    {
      std::lock_guard<std::mutex> lock(budget.m_lock);
      if (!othersBusy || std::chrono::steady_clock::now() - start >= MAKE_ROOM_TIMEOUT)
      {
        CLog::LogF(LOGWARNING,
                   "[SMB_SESSION_LIMIT] No connection could be let go, connecting over the budget "
                   "(held: {}, being made: {})",
                   budget.m_tracked.load(), budget.m_connecting);
        ++budget.m_connecting;
        budget.m_most = std::max(budget.m_most, budget.m_tracked + budget.m_connecting);
        cache.m_reserved = true;
        return;
      }
    }
    waited = true;
    std::this_thread::sleep_for(MAKE_ROOM_RETRY);
  }
  if (waited)
    CLog::LogF(LOGDEBUG, "[SMB_SESSION_LIMIT] Waited {} ms for room for a connection",
               std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - start)
                   .count());
}

// After a call on c: forgets the connections it used, and lets go of one it reserved and didn't
// make, as where connecting failed
void EndCall(SMBCCTX* c)
{
  CServerCache* cache = GetServerCache(c);
  if (!cache)
    return;
  cache->m_callUses.clear();
  if (!cache->m_reserved)
    return;
  cache->m_reserved = false;
  std::lock_guard<std::mutex> lock(cache->m_budget->m_lock);
  --cache->m_budget->m_connecting;
}

// -----------------------------------------------------------------
// get_cached_srv_fn - pure lookup against our own tracking.
// Because we own all four hooks, an entry that is not in the map
// genuinely does not exist yet; libsmbclient's SMBC_server()
// will create a new connection and report it back via
// xb_smbc_cache_add(). The call makes room for it first, which may
// evict a connection.
// -----------------------------------------------------------------
SMBCSRV* xb_smbc_cache_get(
    SMBCCTX* c, const char* server, const char* share, const char* workgroup, const char* username)
{
  CServerCache* cache = GetServerCache(c);
  if (!cache)
    return nullptr;
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);

    const std::string key = MakeKey(server ? server : "", share ? share : "",
                                    username ? username : "", workgroup ? workgroup : "");

    auto it = cache->m_map.find(key);
    if (it != cache->m_map.end())
    {
      // Move to front (most recently used)
      cache->m_lru.splice(cache->m_lru.begin(), cache->m_lru, it->second);
      if (std::ranges::find(cache->m_callUses, it->second->srv) == cache->m_callUses.end())
        cache->m_callUses.push_back(it->second->srv);
      return it->second->srv;
    }
  }

  // libsmbclient may look again, as after asking for credentials: one reservation will do
  if (!cache->m_reserved)
    MakeRoom(*cache);
  return nullptr;
}

// -----------------------------------------------------------------
// remove_cached_srv_fn - called whenever a server is actually torn
// down: either by our own synchronous eviction, or by libsmbclient's
// built-in staleness check. This keeps the map and LRU list accurate.
// -----------------------------------------------------------------
int xb_smbc_cache_remove(SMBCCTX* c, SMBCSRV* srv)
{
  CServerCache* cache = GetServerCache(c);
  if (!cache)
    return 0;
  std::lock_guard<std::mutex> lock(cache->m_lock);

  std::erase(cache->m_callUses, srv);
  auto keyIt = cache->m_srvToKey.find(srv);
  if (keyIt == cache->m_srvToKey.end())
    return 0; // not tracked - already gone, or never entered our cache

  auto mapIt = cache->m_map.find(keyIt->second);
  if (mapIt != cache->m_map.end())
  {
    cache->m_lru.erase(mapIt->second);
    cache->m_map.erase(mapIt);
    --cache->m_budget->m_tracked;
  }
  cache->m_srvToKey.erase(keyIt);
  return 0;
}

// -----------------------------------------------------------------
// purge_cached_fn - tells smbc_free_context()'s shutdown path
// whether we still hold anything. If we report "not fully purged",
// it falls back to force-closing every remaining live server
// itself - a safety net we must not silently disable.
// -----------------------------------------------------------------
int xb_smbc_cache_purge(SMBCCTX* c)
{
  CServerCache* cache = GetServerCache(c);
  if (!cache)
    return 0;
  std::lock_guard<std::mutex> lock(cache->m_lock);
  return cache->m_lru.empty() ? 0 : 1;
}

// -----------------------------------------------------------------
// add_cached_srv_fn - called by libsmbclient exactly once,
// right after it creates a genuinely new connection.
// This is the single correct point for a new entry to enter our cache.
// The call reserved it, unless it waited for room in vain: then an
// idle one is evicted, as one may have been let go meanwhile.
// -----------------------------------------------------------------
int xb_smbc_cache_add(SMBCCTX* c,
                      SMBCSRV* srv,
                      const char* server,
                      const char* share,
                      const char* workgroup,
                      const char* username)
{
  CServerCache* cache = GetServerCache(c);
  if (!cache)
    return 0;
  {
    std::lock_guard<std::mutex> lock(cache->m_budget->m_lock);
    ++cache->m_budget->m_tracked;
    if (cache->m_reserved)
    {
      cache->m_reserved = false;
      --cache->m_budget->m_connecting;
    }
    cache->m_budget->m_most = std::max(cache->m_budget->m_most,
                                       cache->m_budget->m_tracked + cache->m_budget->m_connecting);
  }
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);
    const std::string key = MakeKey(server ? server : "", share ? share : "",
                                    username ? username : "", workgroup ? workgroup : "");
    cache->m_lru.push_front({key, srv});
    cache->m_map[key] = cache->m_lru.begin();
    cache->m_srvToKey[srv] = key;
    cache->m_callUses.push_back(srv);
    CLog::LogF(LOGDEBUG,
               "[SMB_SESSION_LIMIT] Server cache ADD '{}' (cached for the server: {}, on this "
               "context: {})",
               key, cache->m_budget->m_tracked.load(), cache->m_lru.size());
  }

  while (cache->m_budget->m_tracked > cache->m_budget->m_limit && EvictIdle(c, true))
  {
  }
  return 0;
}

// -----------------------------------------------------------------
// Called as a context is freed - synchronously close everything
// it still tracks before the context goes.
// Snapshot the servers first, then call remove_unused_server()
// WITHOUT the cache's mutex held to avoid the deadlock described
// in EvictIdle(). Entries that still fail (busy)
// are left tracked; purge will then report "not fully purged" and
// smbc_free_context()'s own force-close fallback will finish them.
// -----------------------------------------------------------------
void ClearServerCache(SMBCCTX* c)
{
  CServerCache* cache = GetServerCache(c);
  if (!cache)
    return;

  // first the files left open on it: libsmbclient lets go of no server with a file open on it. Each
  // that closes on a connection that died waits for the timeout, and lets go of the connection.
  std::vector<SMBCFILE*> abandoned;
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);
    abandoned.swap(cache->m_abandoned);
  }
  for (SMBCFILE* file : abandoned)
    smbc_getFunctionClose(c)(c, file);

  std::list<SMBCSRV*> toClose;
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);
    for (const auto& entry : cache->m_lru)
      toClose.push_back(entry.srv);
  }

  const smbc_remove_unused_server_fn removeUnused = smbc_getFunctionRemoveUnusedServer(c);
  if (removeUnused)
  {
    for (SMBCSRV* srv : toClose)
    {
      if (!srv)
        continue;
      int rc = removeUnused(c, srv);
      if (rc != 0)
        CLog::LogF(LOGWARNING,
                   "[SMB_SESSION_LIMIT] ClearServerCache: remove_unused_server failed (rc={}) - "
                   "left tracked for smbc_free_context's own cleanup",
                   rc);
    }
  }
  else
  {
    CLog::LogF(LOGWARNING,
               "[SMB_SESSION_LIMIT] ClearServerCache: remove_unused_server not available");
  }
}
} // unnamed namespace

void xb_smbc_log(void* private_ptr, int level, const char* msg)
{
  const int logLevel = [level]()
  {
    switch (level)
    {
      case 0:
        return LOGWARNING;
      case 1:
        return LOGINFO;
      default:
        return LOGDEBUG;
    }
  }();

  if (std::strchr(msg, '@'))
  {
    // redact User/pass in URLs
    static const std::regex redact("(\\w+://)\\S+:\\S+@");
    CLog::Log(logLevel, "smb: {}", std::regex_replace(msg, redact, "$1USERNAME:PASSWORD@"));
  }
  else
    CLog::Log(logLevel, "smb: {}", msg);
}

void xb_smbc_auth(
    const char* srv, const char* shr, char* wg, int wglen, char* un, int unlen, char* pw, int pwlen)
{
}

// Track whether initialization has completed so an existing SMB configuration
// directory is accepted only during the first initialization.
bool CSMB::IsFirstInit = true;

CSMB::CSMB() = default;

CSMB::~CSMB()
{
  Deinit();
}

void CSMB::Deinit()
{
  // The contexts without users are closed now, the others as their last user releases them. A
  // server that takes one session at a time would refuse a new one while an old one logs off, so a
  // checkout waits for those closes as for an idle context's.
  CloseRetired(m_pool.RetireAll(true));
}

void CSMB::Reset()
{
  // the unused ones, to close on a job, are taken out as the others are retired, so that none
  // released meanwhile closes on this thread, and counted as closing, as Deinit() has them
  std::vector<std::shared_ptr<CSmbContext>> unused = m_pool.RetireAll(true);
  CLog::Log(LOGDEBUG, "SMB: Calls get new contexts, {} unused ones close", unused.size());
  // A job for each server, as logging off a dead connection waits for its timeout, which would hold
  // up the other servers' closes, and a checkout for those servers waiting for them
  std::map<std::string, std::vector<std::shared_ptr<CSmbContext>>> servers;
  for (std::shared_ptr<CSmbContext>& context : unused)
    servers[context->GetKey()].push_back(std::move(context));
  for (auto& server : servers)
    CloseRetiredOnJob(std::move(server.second));
}

void CSMB::Abandon(CSmbContextLease context, SMBCFILE* file)
{
  if (!context)
    return;
  if (CServerCache* cache = GetServerCache(context->Get()))
  {
    std::lock_guard<std::mutex> lock(cache->m_lock);
    cache->m_abandoned.push_back(file);
  }
  std::shared_ptr<CSmbContext> unused = m_pool.RetireAndRelease(std::move(context));
  if (!unused)
    return;
  std::vector<std::shared_ptr<CSmbContext>> contexts;
  contexts.push_back(std::move(unused));
  CloseRetiredOnJob(std::move(contexts));
}

void CSMB::CloseRetiredOnJob(std::vector<std::shared_ptr<CSmbContext>> contexts)
{
  const auto jobManager = CServiceBroker::GetJobManager();
  if (!jobManager)
  {
    CloseRetired(std::move(contexts));
    return;
  }
  // on a worker of its own, as the lower priorities share a few, and a close may wait for
  // libsmbclient's timeout
  jobManager->Submit([this, contexts = std::move(contexts)]() mutable
                     { CloseRetired(std::move(contexts)); }, CJob::PRIORITY_DEDICATED);
}

void CSMB::CloseRetired(std::vector<std::shared_ptr<CSmbContext>> contexts)
{
  for (std::shared_ptr<CSmbContext>& context : contexts)
  {
    const std::string key = context->GetKey();
    context.reset();
    m_pool.Closed(key);
  }
}

std::string CSMB::GetServerKey(const CURL& url)
{
  const std::string& host = url.GetHostName();
  std::string key = StringUtils::ToLower(host);
  // an IPv6 address in brackets, so that its last group isn't taken for the port, and in one
  // spelling, so that its others share its contexts; its scope, an interface's name, is kept as
  // given
  if (host.find(':') != std::string::npos)
  {
    const size_t scope = host.find('%');
    const std::string zone = scope == std::string::npos ? "" : host.substr(scope);
    key = StringUtils::ToLower(host.substr(0, scope));
    in6_addr address{};
    std::array<char, INET6_ADDRSTRLEN> spelling{};
    if (inet_pton(AF_INET6, key.c_str(), &address) == 1 &&
        inet_ntop(AF_INET6, &address, spelling.data(), spelling.size()))
      key = spelling.data();
    key = "[" + key + zone + "]";
  }
  // without SMB's own port, which libsmbclient connects to where a URL gives none, so that the server
  // has the one budget however its URLs are written
  if (url.HasPort() && url.GetPort() != SMB_TCP_PORT)
    key += StringUtils::Format(":{}", url.GetPort());
  return key;
}

bool CSMB::IsConnectionError(int error)
{
  // libsmbclient gives an errno of the NT status it maps a socket's error to: a reset comes back as
  // ENETRESET, a connection the server closed as ECONNABORTED. Both, and a connection refused, are
  // the server's answer: one at its limit of sessions turns the connection away so, as Samba's
  // 'max smbd processes' closes it.
  switch (error)
  {
    case ETIMEDOUT:
    case ENETDOWN:
    case ENETUNREACH:
    case EHOSTDOWN:
    case EHOSTUNREACH:
      return true;
    default:
      return false;
  }
}

unsigned int CSMB::MaxContextsPerServer()
{
  // before libsmbclient's first call
  static const bool threadSupport = TurnOnThreadSupport();
  smb.m_threadSupport = threadSupport;

  // Several contexts of a server only take calls at once where libsmbclient has thread support
  if (!threadSupport)
    return 1;
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto advancedSettings =
      settingsComponent ? settingsComponent->GetAdvancedSettings() : nullptr;
  return advancedSettings ? std::max(advancedSettings->m_smbMaxConnections, 1u) : 1;
}

CSmbContextLease CSMB::GetContext(const CURL& url)
{
  // By the address the name resolves to, which libsmbclient connects to: a server's name and its
  // address share its contexts, and so its budget
  const std::string key = GetServerKey(GetResolvedUrl(url));
  // A server's share list is no call to run beside others, and an extra context would first log on
  // (to IPC$) for the list itself, unchecked: it goes on a context the server has, or on its first,
  // in one checkout, which a limit of one gives
  const std::string share = ShareOf(url);
  // whatever the URL, as it turns libsmbclient's thread support on before its first call
  const unsigned int contexts = MaxContextsPerServer();
  const unsigned int maxContexts = share.empty() ? 1 : contexts;
  bool made = false;
  CSmbContextLease context = m_pool.Checkout(key, maxContexts,
                                             [this, &key, &made]
                                             {
                                               std::shared_ptr<CSmbContext> context =
                                                   NewContext(key);
                                               made = context != nullptr;
                                               return context;
                                             });
  // Each context is a session of its own on each share it connects to, and a server, or a share,
  // may limit the sessions it takes, as a small NAS or Samba's 'max connections' does. A server's
  // first context is taken as the server is. An extra one goes to no other call until the server
  // has taken it, and any context the server has others beside, its first too, is asked again the
  // first time it is used for another share. Where one isn't taken, the call goes on a context that
  // holds the share rather than failing, and an extra one leaves the server at the contexts it has.
  if (!context || share.empty() || (made && !context->IsExtra()) ||
      (!made && (HoldsShare(*context, share) || m_pool.Count(key) == 1)))
    return context;
  int error = 0;
  bool reached = TakesSession(*context, url, &error);
  // A check that got no answer, as across a device's sleep, or from a server that didn't answer in
  // time, isn't the share refusing a session: the context's connection to the share is dropped and
  // the share asked again
  if (!reached && IsConnectionError(error))
  {
    Call(*context, [&share](SMBCCTX* c) { DropShare(c, share); });
    reached = TakesSession(*context, url, &error);
  }
  if (reached)
  {
    if (made)
      m_pool.Confirm(*context);
    return context;
  }
  const bool refused = !IsConnectionError(error);
  // The share may be one the server doesn't have, or won't open with these credentials, rather
  // than a session it won't take: then each context that holds the share, tried in turn, as one
  // may hold another user's session, or else one the server took already, fails on it too
  std::vector<const CSmbContext*> tried{&*context};
  const auto untried = [&tried](const CSmbContext& other)
  { return std::ranges::find(tried, &other) == tried.end(); };
  CSmbContextLease taken;
  bool holders = true;
  while (!taken)
  {
    // the contexts that hold the share, then the least used of the others not tried, once
    CSmbContextLease candidate =
        m_pool.ShareConfirmed(key, [&](const CSmbContext& other)
                              { return untried(other) && (!holders || HoldsShare(other, share)); });
    if (!candidate || !untried(*candidate))
    {
      if (!holders)
        break;
      holders = false;
      continue;
    }
    const bool holds = HoldsShare(*candidate, share);
    tried.push_back(&*candidate);
    if (TakesSession(*candidate, url))
      taken = std::move(candidate);
    else if (!holds)
      break;
  }
  if (!taken)
  {
    if (made)
      m_pool.Confirm(*context);
    return context;
  }
  if (!refused)
  {
    // its connection failed again where another context reaches the share: it goes, the server
    // keeping as many contexts as it had
    CLog::Log(LOGINFO, "SMB: A context of {} couldn't reach {}, its calls go on the others", key,
              share);
    m_pool.Retire(*context);
    return taken;
  }
  CLog::Log(LOGINFO, "SMB: {} didn't take another session on {}, its calls go on the ones it has",
            key, share);
  // the server's first context still serves its other shares
  if (context->IsExtra())
    m_pool.Refused(*context);
  return taken;
}

size_t CSMB::GetContexts(const CURL& url)
{
  return m_pool.Count(GetServerKey(GetResolvedUrl(url)));
}

bool CSMB::TakesSession(CSmbContext& context, const CURL& url, int* error)
{
  // the share of url, as url's credentials reach it
  const std::string share = ShareOf(url);
  CURL shareUrl(GetResolvedUrl(url));
  shareUrl.SetFileName(share);
  CPasswordManager::GetInstance().AuthenticateURL(shareUrl);
  const std::string encoded = URLEncode(shareUrl);

  struct stat info = {};
  int result = -1;
  Call(context, [&](SMBCCTX* c) { result = smbc_getFunctionStat(c)(c, encoded.c_str(), &info); });
  if (result != 0 && error)
    *error = errno;
  return result == 0;
}

bool CSMB::CallsOneAtATime() const
{
  return !m_threadSupport || m_loggingContexts > 0 || m_sambaLogLevel > 0;
}

void CSMB::Call(CSmbContext& context, const std::function<void(SMBCCTX*)>& call)
{
  MakeCall(context, call, false);
}

void CSMB::CallOnOpenFile(CSmbContext& context, const std::function<void(SMBCCTX*)>& call)
{
  MakeCall(context, call, true);
}

void CSMB::MakeCall(CSmbContext& context,
                    const std::function<void(SMBCCTX*)>& call,
                    bool onOpenFile)
{
  // A read, write or seek of a file already open is made beside other calls, unless all are made
  // one at a time. It counts itself before it looks, so that a context made to log either sees it,
  // and waits for it to end before Samba logs (NewContext()), or is seen.
  bool beside = false;
  if (onOpenFile)
  {
    ++m_callsBeside;
    beside = !CallsOneAtATime();
    if (!beside)
      EndCallBeside();
  }
  std::unique_lock serial(*this, std::defer_lock);
  if (!beside && CallsOneAtATime())
    serial.lock();
  // Every other call takes its turn under the calls lock, whether or not all are made one at a time,
  // so that none is made beside another as that changes. The turn is taken after the context's lock,
  // for the call alone, and waited for without the context's lock, so that a call making room for a
  // connection may evict from the context of one waiting (MakeRoom()).
  std::unique_lock lock(context, std::defer_lock);
  std::unique_lock calls(m_callsLock, std::defer_lock);
  while (true)
  {
    lock.lock();
    if (beside || calls.try_lock())
      break;
    lock.unlock();
    const std::lock_guard turn(m_callsLock);
  }

  call(context.Get());
  EndCall(context.Get());

  const int error = errno;
  if (calls.owns_lock())
    calls.unlock();
  lock.unlock();
  if (serial.owns_lock())
    serial.unlock();
  if (beside)
    EndCallBeside();
  errno = error;
}

void CSMB::EndCallBeside()
{
  if (--m_callsBeside == 0)
  {
    const std::lock_guard besideLock(m_besideLock);
    m_besideEnded.notify_all();
  }
}

void CSMB::WriteConfig(const std::string& home)
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  // Create ~/.kodi/.smb/smb.conf. This file is used by libsmbclient.
  // http://us1.samba.org/samba/docs/man/manpages-3/libsmbclient.7.html
  // http://us1.samba.org/samba/docs/man/manpages-3/smb.conf.5.html
  std::string smb_conf = home + "/.smb";
  int result = mkdir(smb_conf.c_str(), 0755);
  if (result == 0 || (errno == EEXIST && IsFirstInit))
  {
    smb_conf += "/smb.conf";
    FILE* f = fopen(smb_conf.c_str(), "w");
    if (f != NULL)
    {
      fprintf(f, "[global]\n");

      fprintf(f, "\tlock directory = %s/.smb/\n", home.c_str());

      // set minimum smbclient protocol version
      switch (settings->GetInt(CSettings::SETTING_SMB_MINPROTOCOL))
      {
        case 0:
        default:
          break;
        case 1:
          fprintf(f, "\tclient min protocol = NT1\n");
          break;
        case 2:
          fprintf(f, "\tclient min protocol = SMB2_02\n");
          break;
        case 21:
          fprintf(f, "\tclient min protocol = SMB2_10\n");
          break;
        case 3:
          fprintf(f, "\tclient min protocol = SMB3\n");
          break;
      }

      // set maximum smbclient protocol version
      switch (settings->GetInt(CSettings::SETTING_SMB_MAXPROTOCOL))
      {
        case 0:
        default:
          break;
        case 1:
          fprintf(f, "\tclient max protocol = NT1\n");
          break;
        case 2:
          fprintf(f, "\tclient max protocol = SMB2_02\n");
          break;
        case 21:
          fprintf(f, "\tclient max protocol = SMB2_10\n");
          break;
        case 3:
          fprintf(f, "\tclient max protocol = SMB3\n");
          break;
      }

      // set legacy security options
      if (settings->GetBool(CSettings::SETTING_SMB_LEGACYSECURITY) &&
          (settings->GetInt(CSettings::SETTING_SMB_MAXPROTOCOL) == 1))
      {
        fprintf(f, "\tclient NTLMv2 auth = no\n");
        fprintf(f, "\tclient use spnego = no\n");
      }

      // set wins server if there's one. name resolve order defaults to 'lmhosts host wins bcast'.
      // if no WINS server has been specified the wins method will be ignored.
      if (!settings->GetString(CSettings::SETTING_SMB_WINSSERVER).empty() &&
          !StringUtils::EqualsNoCase(settings->GetString(CSettings::SETTING_SMB_WINSSERVER),
                                     "0.0.0.0"))
      {
        fprintf(f, "\twins server = %s\n",
                settings->GetString(CSettings::SETTING_SMB_WINSSERVER).c_str());
        fprintf(f, "\tname resolve order = bcast wins host\n");
      }
      else
        fprintf(f, "\tname resolve order = bcast host\n");

      // use user-configured charset. if no charset is specified,
      // samba tries to use charset 850 but falls back to ASCII in case it is not available
      if (!CServiceBroker::GetSettingsComponent()
               ->GetAdvancedSettings()
               ->m_sambadoscodepage.empty())
        fprintf(f, "\tdos charset = %s\n",
                CServiceBroker::GetSettingsComponent()
                    ->GetAdvancedSettings()
                    ->m_sambadoscodepage.c_str());

      // include users configuration if available
      fprintf(f, "\tinclude = %s/.smb/user.conf\n", home.c_str());

      fclose(f);
    }
  }
}

std::shared_ptr<CSmbContext> CSMB::NewContext(const std::string& key)
{
  std::unique_lock lock(*this);
  // libsmbclient's setup is the process's, so a context isn't made during another's call
  std::unique_lock calls(m_callsLock);

  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  // libsmbclient sets itself up as its first context is made, from the smb.conf in $HOME/.smb,
  // so force it to use our own by overriding HOME then
  const bool first = m_contexts == 0;
  std::string truehome;
  if (first)
  {
    truehome = getenv("HOME");
    setenv("HOME", CSpecialProtocol::TranslatePath("special://home").c_str(), 1);
    std::string home(getenv("HOME"));
    URIUtils::RemoveSlashAtEnd(home);
    WriteConfig(home);
  }

  // setup our context
  SMBCCTX* context = smbc_new_context();

  // restore HOME
  if (first)
    setenv("HOME", truehome.c_str(), 1);

  if (!context)
  {
    CLog::LogF(LOGERROR, "smbc_new_context() failed");
    return {};
  }

  // Use the modern Samba 4 API (non-deprecated setter functions).
  // Samba formats what it logs in one buffer of the process's, without a lock, so calls are made one
  // at a time from before the level is set until the last context that logs more than errors is
  // freed, and a context that logs errors only is made (CallsOneAtATime())
  const int logLevel = CServiceBroker::GetLogging().CanLogComponent(LOGSAMBA) ? 10 : 0;
  if (logLevel > 0)
  {
    ++m_loggingContexts;
    // the reads, writes and seeks made beside other calls until now end first: those after take
    // their turns
    std::unique_lock besideLock(m_besideLock);
    m_besideEnded.wait(besideLock, [this] { return m_callsBeside == 0; });
  }
  m_sambaLogLevel = logLevel;
  smbc_setDebug(context, logLevel);
  smbc_setLogCallback(context, this, xb_smbc_log);
  smbc_setFunctionAuthData(context, xb_smbc_auth);
  // Install our cache hooks: get, add, remove, purge - we are
  // the sole authoritative owner of server caching.
  // the server's budget of cached connections, shared with its other contexts
  std::erase_if(g_budgets, [](const auto& entry) { return entry.second.expired(); });
  std::shared_ptr<CServerBudget> budget = g_budgets[key].lock();
  if (!budget)
  {
    budget = std::make_shared<CServerBudget>(MAX_CACHED_SERVERS);
    g_budgets[key] = budget;
  }
  smbc_setOptionUserData(context, new CServerCache(budget, context));
  smbc_setFunctionGetCachedServer(context, xb_smbc_cache_get);
  smbc_setFunctionAddCachedServer(context, xb_smbc_cache_add);
  smbc_setFunctionRemoveCachedServer(context, xb_smbc_cache_remove);
  smbc_setFunctionPurgeCachedServers(context, xb_smbc_cache_purge);
  smbc_setOptionOneSharePerServer(context, false);
  smbc_setOptionBrowseMaxLmbCount(context, 0);
  smbc_setTimeout(
      context,
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_sambaclienttimeout * 1000);

  // Some older Samba 4.x headers (pre-4.9 / 4.8) still declare these functions
  // with non-const char* parameters, so a const_cast is needed for compatibility.
  if (!settings->GetString(CSettings::SETTING_SMB_WORKGROUP).empty())
    smbc_setWorkgroup(
        context, const_cast<char*>(settings->GetString(CSettings::SETTING_SMB_WORKGROUP).c_str()));
  smbc_setUser(context, const_cast<char*>("guest"));

  // initialize samba and do some hacking into the settings
  if (!smbc_init_context(context))
  {
    CLog::LogF(LOGERROR, "smbc_init_context() failed for {}", key);
    if (logLevel > 0)
      --m_loggingContexts;
    delete GetServerCache(context);
    smbc_setOptionUserData(context, nullptr);
    // smbc_free_context() takes one off libsmbclient's count of the contexts set up whether or not
    // this one was, and libsmbclient tears itself down as that comes to none, so the context is
    // freed only where no other is set up, else once none is
    if (m_contexts == 0)
      smbc_free_context(context, 1);
    else
      m_failedContexts.push_back(context);
    return {};
  }

  IsFirstInit = false;
  ++m_contexts;
  CLog::Log(LOGDEBUG, "SMB: Made a context for {} ({} now)", key, m_contexts);
  auto made = std::make_shared<CSmbContext>(key, context, [this](SMBCCTX* c) { FreeContext(c); });
  // a call on another of the server's contexts that needs room may evict from this one, under its
  // lock
  CServerCache* cache = GetServerCache(context);
  cache->m_owner = made.get();
  {
    std::lock_guard<std::mutex> budgetLock(budget->m_lock);
    budget->m_caches.push_back(cache);
  }
  return made;
}

void CSMB::FreeContext(SMBCCTX* context)
{
  // no call on another context evicts from it now, and one that is has finished
  if (CServerCache* cache = GetServerCache(context))
  {
    std::unique_lock<std::mutex> budgetLock(cache->m_budget->m_lock);
    cache->m_budget->m_evicted.wait(budgetLock, [cache] { return cache->m_evictions == 0; });
    std::erase(cache->m_budget->m_caches, cache);
  }

  // Closing the files left open on it (CSMB::Abandon()), and its servers, waits on them, for
  // libsmbclient's timeout where a connection died. The context has no users left and a close
  // uses its own connections, so it is made beside other calls, as a read is, rather than hold up
  // every call meanwhile, and counted as one, so that a context made to log waits for it
  // (NewContext()). Where all calls are made one at a time, it takes its turn too. Freeing the
  // context takes its turn, as libsmbclient tears down there what it set up for the context.
  std::unique_lock lock(*this, std::defer_lock);
  std::unique_lock calls(m_callsLock, std::defer_lock);
  ++m_callsBeside;
  const bool beside = !CallsOneAtATime();
  if (!beside)
  {
    EndCallBeside();
    lock.lock();
    calls.lock();
  }
  ClearServerCache(context);
  if (beside)
  {
    EndCallBeside();
    lock.lock();
    calls.lock();
  }

  CServerCache* cache = GetServerCache(context);
  const bool logged = smbc_getDebug(context) > 0;
  /* samba goes loco if deinited while it has some files opened */
  smbc_free_context(context, 1);
  if (logged)
    --m_loggingContexts;
  if (cache)
    cache->m_budget->m_tracked -= cache->m_lru.size();
  delete cache;
  --m_contexts;

  // those that failed to set up, now that freeing them can count none down
  if (m_contexts == 0)
  {
    for (SMBCCTX* failed : m_failedContexts)
      smbc_free_context(failed, 1);
    m_failedContexts.clear();
  }
}

class CSMB::CMaintenanceJob : public CJob
{
public:
  explicit CMaintenanceJob(CSMB& smb) : m_smb(smb) {}
  // also where the job is cancelled before it ran
  ~CMaintenanceJob() override { m_smb.m_maintenancePending = false; }

  bool DoWork() override
  {
    m_smb.CloseIdleContexts();
    return true;
  }
  const char* GetType() const override { return "smbmaintenance"; }

private:
  CSMB& m_smb;
};

void CSMB::CheckIfIdle()
{
  // This is called from CApplication::ProcessSlow(), on the UI thread, which waits neither for the
  // pool, whose lock a checkout holds while it makes a context, nor for the servers a context logs
  // off from as it closes. A job takes the idle contexts and closes them.
  if (m_maintenancePending || !m_pool.HasExpired(std::chrono::steady_clock::now()))
    return;
  const auto jobManager = CServiceBroker::GetJobManager();
  if (!jobManager)
    return;
  m_maintenancePending = true;
  jobManager->AddJob(new CMaintenanceJob(*this), nullptr, CJob::PRIORITY_LOW);
}

void CSMB::CloseIdleContexts()
{
  // One at a time, each as it is about to close, so that the others stay in the pool, to be used
  // again, while one logs off from its servers
  while (std::shared_ptr<CSmbContext> unused =
             m_pool.TakeOneUnused(std::chrono::steady_clock::now()))
  {
    const std::string key = unused->GetKey();
    CLog::Log(LOGDEBUG, "SMB: Closing a context of {} unused for a while", key);
    unused.reset();
    m_pool.Closed(key);
  }
}

size_t CSMB::GetMostConnections(const CURL& url)
{
  const std::string key = GetServerKey(GetResolvedUrl(url));
  std::unique_lock lock(*this);
  const auto entry = g_budgets.find(key);
  const std::shared_ptr<CServerBudget> budget =
      entry != g_budgets.end() ? entry->second.lock() : nullptr;
  if (!budget)
    return 0;
  std::lock_guard<std::mutex> budgetLock(budget->m_lock);
  return budget->m_most;
}

size_t CSMB::GetCachedServers(const CURL& url)
{
  const std::string key = GetServerKey(GetResolvedUrl(url));
  std::unique_lock lock(*this);
  const auto entry = g_budgets.find(key);
  if (entry == g_budgets.end())
    return 0;
  const std::shared_ptr<CServerBudget> budget = entry->second.lock();
  return budget ? budget->m_tracked.load() : 0;
}

std::string CSMB::URLEncode(const CURL& url)
{
  /* due to smb wanting encoded urls we have to build it manually */

  std::string flat = "smb://";

  /* Samba's URL parser is modern and handles missing username gracefully,
     but we keep the explicit check for safety. */
  if (!url.GetUserName().empty() /* || url.GetPassWord().length() > 0 */)
  {
    if (!url.GetDomain().empty())
    {
      flat += URLEncode(url.GetDomain());
      flat += ";";
    }
    flat += URLEncode(url.GetUserName());
    if (!url.GetPassWord().empty())
    {
      flat += ":";
      flat += URLEncode(url.GetPassWord());
    }
    flat += "@";
  }
  /* libsmbclient takes the first literal ':' in the server as the port separator and
     doesn't understand brackets, so the colons of an IPv6 host have to stay encoded */
  flat += URLEncode(url.GetHostName());

  if (url.HasPort())
  {
    flat += StringUtils::Format(":{}", url.GetPort());
  }

  /* okey sadly since a slash is an invalid name we have to tokenize */
  std::vector<std::string> parts;
  StringUtils::Tokenize(url.GetFileName(), parts, "/");
  for (const std::string& it : parts)
  {
    flat += "/";
    flat += URLEncode((it));
  }

  /* okey options should go here, thou current samba doesn't support any */

  return flat;
}

std::string CSMB::URLEncode(const std::string& value)
{
  return CURL::Encode(value);
}

CURL CSMB::GetResolvedUrl(const CURL& url)
{
  CURL tmpUrl(url);
  std::string resolvedHostName;

  // a name is left as it is where no name cache is registered, as in kodi-test
  const std::shared_ptr<CDNSNameCache> names = CServiceBroker::GetDNSNameCache();
  if (names && names->Lookup(tmpUrl.GetHostName(), resolvedHostName))
    tmpUrl.SetHostName(resolvedHostName);

  return tmpUrl;
}

CSMB smb;

CSMBFile::CSMBFile() : CSMBFile(GetDefaultFileOperations())
{
}

CSMBFile::CSMBFile(SMBFileRecovery::ISMBFileOperations& fileOperations)
  : m_fileOperations(fileOperations)
{
  m_allowRetry = true;
}

CSMBFile::~CSMBFile()
{
  Close();
}

int64_t CSMBFile::GetPosition()
{
  std::unique_lock lock(m_lock);
  if (!m_file)
    return -1;
  return m_fileOperations.Seek(*m_context, m_file, 0, SEEK_CUR);
}

int64_t CSMBFile::GetLength()
{
  std::unique_lock lock(m_lock);
  if (!m_file && !m_reopenOnNextRead)
    return -1;
  return m_fileSize;
}

bool CSMBFile::Open(const CURL& url)
{
  Close();

  // we can't open files like smb://file.f or smb://server/file.f
  // if a file matches the if below return false, it can't exist on a samba share.
  if (!IsValidFile(url.GetFileName()))
  {
    CLog::Log(LOGINFO, "SMBFile->Open: Bad URL : '{}'", url.GetRedacted());
    return false;
  }

  std::unique_lock lock(m_lock);

  // Keep the URL used for reconnects password-free. Explicit credentials are
  // copied to the password manager after the initial open succeeds.
  m_url = CURL(url.GetWithoutUserDetails());
  m_url.SetDomain(url.GetDomain());
  m_url.SetUserName(url.GetUserName());

  // opening a file to another computer share will create a new session
  // when opening smb://server xbms will try to find folder.jpg in all shares
  // listed, which will create lot's of open sessions.

  const std::string strFileName = GetAuthenticatedPath(m_fileOperations.Resolve(url));
  // the file stays on this context until it is closed
  CSmbContextLease context = m_fileOperations.GetContext(url);
  if (context)
    m_file = m_fileOperations.Open(*context, strFileName, O_RDONLY);
  const int openErrno = context ? errno : ENOTCONN;

  CLog::Log(LOGDEBUG, "CSMBFile::Open - opened {}, file {}", url.GetRedacted(),
            static_cast<const void*>(m_file));
  if (!m_file)
  {
    // write error to logfile
    CLog::Log(LOGERROR, "SMBFile->Open: Unable to open file : '{}'\nunix_err:'{:x}' error : '{}'",
              CURL::GetRedacted(strFileName), openErrno, strerror(openErrno));
    return false;
  }
  m_context = std::move(context);

  if (!url.GetPassWord().empty())
  {
    CPasswordManager& passwordManager = CPasswordManager::GetInstance();
    passwordManager.SaveAuthenticatedURL(url, false);

    const CURL resolvedUrl = m_fileOperations.Resolve(url);
    if (resolvedUrl.GetHostName() != url.GetHostName())
      passwordManager.SaveAuthenticatedURL(resolvedUrl, false);
  }

  struct stat tmpBuffer;
  if (m_fileOperations.Stat(*m_context, strFileName, &tmpBuffer) < 0)
  {
    m_fileOperations.Close(*m_context, m_file);
    m_file = nullptr;
    m_context.Reset();
    return false;
  }

  m_fileSize = tmpBuffer.st_size;

  int64_t ret = m_fileOperations.Seek(*m_context, m_file, 0, SEEK_SET);
  if (ret < 0)
  {
    m_fileOperations.Close(*m_context, m_file);
    m_file = nullptr;
    m_context.Reset();
    return false;
  }

  m_reopenEnabled = true;
  m_reopenOnNextRead = false;
  m_readPosition = ret;
  ++m_positionGeneration;
  m_reopenInProgressGeneration = 0;
  ResetRecoveryStateLocked();

  // We've successfully opened the file!
  return true;
}

bool CSMBFile::Exists(const CURL& url)
{
  // we can't open files like smb://file.f or smb://server/file.f
  // if a file matches the if below return false, it can't exist on a samba share.
  if (!IsValidFile(url.GetFileName()))
    return false;

  std::string strFileName = GetAuthenticatedPath(m_fileOperations.Resolve(url));

  struct stat info;

  const CSmbContextLease context = m_fileOperations.GetContext(url);
  if (!context)
    return false;
  int iResult = m_fileOperations.Stat(*context, strFileName, &info);

  if (iResult < 0)
    return false;
  return true;
}

int CSMBFile::Stat(struct __stat64* buffer)
{
  struct stat tmpBuffer = {};

  std::unique_lock lock(m_lock);
  if (!m_file)
    return -1;
  int iResult = m_fileOperations.FStat(*m_context, m_file, &tmpBuffer);
  if (iResult == 0)
    m_fileSize = tmpBuffer.st_size;
  CUtil::StatToStat64(buffer, &tmpBuffer);
  return iResult;
}

int CSMBFile::Stat(const CURL& url, struct __stat64* buffer)
{
  std::string strFileName = GetAuthenticatedPath(m_fileOperations.Resolve(url));

  const CSmbContextLease context = m_fileOperations.GetContext(url);
  if (!context)
    return -1;
  struct stat tmpBuffer = {};
  int iResult = m_fileOperations.Stat(*context, strFileName, &tmpBuffer);
  CUtil::StatToStat64(buffer, &tmpBuffer);
  return iResult;
}

int CSMBFile::Truncate(int64_t size)
{
  if (!m_file)
    return 0;
  /*
 * This would force us to be dependant on SMBv3.2 which is GPLv3
 * This is only used by the TagLib writers, which are not currently in use
 * So log and warn until we implement TagLib writing & can re-implement this better.
  std::unique_lock lock(smb); // Init not called since it has to be "inited" by now

#if defined(TARGET_ANDROID)
  int iResult = 0;
#else
  int iResult = smbc_ftruncate(m_file, size);
#endif
*/
  CLog::Log(LOGWARNING, "{} - Warning(smbc_ftruncate called and not implemented)", __FUNCTION__);
  return 0;
}

bool CSMBFile::CanAttemptRecoveryLocked()
{
  if (!m_reopenEnabled || (m_recoveryAttempts >= SMB_RECONNECT_BACKOFF.size() &&
                           !AwaitingAnswerLocked(m_lastRecoveryError)))
  {
    m_reopenEnabled = false;
    m_reopenOnNextRead = false;
    errno = m_lastRecoveryError != 0 ? m_lastRecoveryError : EIO;
    return false;
  }

  return true;
}

bool CSMBFile::BeginRecoveryAttemptLocked()
{
  if (!CanAttemptRecoveryLocked())
    return false;
  ++m_recoveryAttempts;
  return true;
}

void CSMBFile::ResetRecoveryStateLocked()
{
  m_recoveryAttempts = 0;
  m_lastRecoveryError = 0;
  m_answerDeadline = {};
}

void CSMBFile::LetGoOfFailedFileLocked(SMBCFILE* file, int error)
{
  if (!CSMB::IsConnectionError(error))
  {
    m_fileOperations.Close(*m_context, file);
    return;
  }
  // Closing a file whose connection got no answer would wait for libsmbclient's timeout twice: for
  // the CLOSE, and, as libsmbclient then drops the connection, for its TREE_DISCONNECT. The file is
  // left to its context, which closes on a job, and reopened on another, again while the server
  // doesn't answer, as after the device woke before its network was back, for as long as the close
  // would have waited.
  if (m_answerDeadline == std::chrono::steady_clock::time_point{})
    m_answerDeadline = std::chrono::steady_clock::now() + m_fileOperations.AnswerWait();
  m_fileOperations.Abandon(std::move(m_context), file);
}

bool CSMBFile::MayRetryReopenLocked(int error) const
{
  return SMBFileRecovery::IsReconnectableReadError(error) || AwaitingAnswerLocked(error);
}

bool CSMBFile::AwaitingAnswerLocked(int error) const
{
  // A tunnel or forward that takes the connection, as an SSH tunnel or a VPN client may, can drop
  // it while the server can't be reached, as a reset, rather than leave it without an answer
  return (CSMB::IsConnectionError(error) || SMBFileRecovery::IsReconnectableReadError(error)) &&
         std::chrono::steady_clock::now() < m_answerDeadline;
}

std::chrono::milliseconds CSMBFile::RecoveryBackoffLocked() const
{
  // the longest, once the attempts are spent and an answer is awaited
  return SMB_RECONNECT_BACKOFF[std::min<size_t>(m_recoveryAttempts,
                                                SMB_RECONNECT_BACKOFF.size() - 1)];
}

bool CSMBFile::ReopenAtPositionLocked(int64_t offset,
                                      int whence,
                                      const std::string& reopenPath,
                                      int64_t& resolvedPosition)
{
  if (!m_reopenEnabled)
  {
    errno = EINVAL;
    return false;
  }

  // A context the pool no longer hands out, as after Deinit(), is left for another of the server's
  if (!m_context || m_context->IsRetired())
  {
    m_context = m_fileOperations.GetContext(m_url);
    if (!m_context)
    {
      errno = ENOTCONN;
      return false;
    }
  }

  errno = 0;
  SMBCFILE* const newFile = m_fileOperations.Open(*m_context, reopenPath, O_RDONLY);
  if (!newFile)
  {
    if (errno == 0)
      errno = EIO;
    return false;
  }

  struct stat tmpBuffer = {};
  errno = 0;
  const bool fileSizeAvailable = m_fileOperations.FStat(*m_context, newFile, &tmpBuffer) == 0;
  if (fileSizeAvailable)
    m_fileSize = tmpBuffer.st_size;

  if (SeekFileExactly(m_fileOperations, *m_context, newFile, offset, whence, resolvedPosition) !=
      SeekStatus::SUCCESS)
  {
    const int seekErrno = errno;
    LetGoOfFailedFileLocked(newFile, seekErrno);
    errno = seekErrno;
    return false;
  }

  m_file = newFile;
  return true;
}

void CSMBFile::ReleaseContextIfDone()
{
  std::unique_lock lock(m_lock);
  if (!m_file && !m_reopenEnabled)
    m_context.Reset();
}

ssize_t CSMBFile::Read(void* lpBuf, size_t uiBufSize)
{
  const CAtExit releaseIfDone{[this] { ReleaseContextIfDone(); }};
  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

  // Some external libs (libass) use test read with zero size and
  // null buffer pointer to check whether file is readable, but
  // libsmbclient always return "-1" if called with null buffer
  // regardless of buffer size.
  // To overcome this, force return "0" in that case.
  std::unique_lock lock(m_lock);
  if (uiBufSize == 0 && lpBuf == NULL)
    return !m_file ? -1 : 0;

  if (!m_file)
  {
    if (!m_reopenOnNextRead)
      return -1;
    if (m_reopenInProgressGeneration != 0)
    {
      errno = EAGAIN;
      return -1;
    }

    const CURL reopenUrl = m_url;
    const int64_t reopenOffset = m_readPosition;
    const uint64_t reopenGeneration = m_positionGeneration;
    m_reopenInProgressGeneration = reopenGeneration;
    lock.unlock();
    const std::string reopenPath = GetAuthenticatedPath(reopenUrl);
    lock.lock();

    if (!m_reopenOnNextRead || m_positionGeneration != reopenGeneration ||
        m_reopenInProgressGeneration != reopenGeneration)
    {
      errno = ECANCELED;
      return -1;
    }

    int64_t resolvedPosition = -1;
    if (!BeginRecoveryAttemptLocked() ||
        !ReopenAtPositionLocked(reopenOffset, SEEK_SET, reopenPath, resolvedPosition))
    {
      const int reopenErrno = errno != 0 ? errno : EIO;
      m_lastRecoveryError = reopenErrno;
      if (!MayRetryReopenLocked(reopenErrno))
      {
        m_reopenEnabled = false;
        m_reopenOnNextRead = false;
      }
      if (m_reopenInProgressGeneration == reopenGeneration)
        m_reopenInProgressGeneration = 0;
      errno = reopenErrno;
      return -1;
    }
    m_reopenOnNextRead = false;
    m_reopenInProgressGeneration = 0;
  }

  const int64_t failedReadOffset = m_readPosition;
  auto readLocked = [&]()
  {
    errno = 0;
    ssize_t result = m_fileOperations.Read(*m_context, m_file, lpBuf, uiBufSize);
    int readErrno = result < 0 ? errno : 0;

    if (m_allowRetry && result < 0 && readErrno == EINVAL)
    {
      CLog::Log(LOGERROR, "{} - Error( {}, {}, {} ) - Retrying", __FUNCTION__, result, readErrno,
                strerror(readErrno));
      errno = 0;
      result = m_fileOperations.Read(*m_context, m_file, lpBuf, uiBufSize);
      readErrno = result < 0 ? errno : 0;
    }

    if (result < 0 && readErrno == 0)
      readErrno = EIO;
    errno = readErrno;
    return result;
  };

  ssize_t bytesRead = readLocked();
  if (bytesRead > 0)
  {
    m_readPosition += bytesRead;
    ResetRecoveryStateLocked();
    return bytesRead;
  }

  int readErrno = errno;
  const bool unexpectedEof =
      bytesRead == 0 && !SMBFileRecovery::IsValidEof(failedReadOffset, m_fileSize);
  if (!m_reopenEnabled || (!unexpectedEof && !SMBFileRecovery::IsReconnectableReadError(readErrno)))
  {
    if (bytesRead == 0 && !unexpectedEof)
      ResetRecoveryStateLocked();
    if (bytesRead < 0)
      CLog::Log(LOGERROR, "{} - Error( {}, {}, {} )", __FUNCTION__, bytesRead, readErrno,
                strerror(readErrno));
    errno = readErrno;
    return bytesRead;
  }

  const int originalReadErrno = unexpectedEof ? EIO : readErrno;
  m_lastRecoveryError = originalReadErrno;
  const uint64_t recoveryGeneration = m_positionGeneration;

  if (!m_allowRetry)
  {
    // Let the caller schedule retries, but ensure its next Read() reopens the connection instead of
    // using the failed descriptor again.
    SMBCFILE* const failedFile = m_file;
    m_file = nullptr;
    m_reopenOnNextRead = true;
    m_reopenInProgressGeneration = 0;
    LetGoOfFailedFileLocked(failedFile, originalReadErrno);
    errno = originalReadErrno;
    return bytesRead;
  }

  int finalErrno = originalReadErrno;
  const CURL reopenUrl = m_url;
  SMBCFILE* const failedFile = m_file;
  m_file = nullptr;
  m_reopenOnNextRead = true;
  m_reopenInProgressGeneration = recoveryGeneration;
  LetGoOfFailedFileLocked(failedFile, originalReadErrno);
  errno = originalReadErrno;
  lock.unlock();

  unsigned int attempts = 0;
  while (true)
  {
    lock.lock();
    if (!m_reopenOnNextRead || m_positionGeneration != recoveryGeneration || m_file ||
        m_reopenInProgressGeneration != recoveryGeneration)
    {
      lock.unlock();
      errno = ECANCELED;
      return -1;
    }

    if (!CanAttemptRecoveryLocked())
    {
      finalErrno = errno;
      attempts = m_recoveryAttempts;
      lock.unlock();
      break;
    }

    const auto backoff = RecoveryBackoffLocked();
    lock.unlock();
    std::this_thread::sleep_for(backoff);
    const std::string reopenPath = GetAuthenticatedPath(reopenUrl);
    lock.lock();

    if (!m_reopenOnNextRead || m_positionGeneration != recoveryGeneration || m_file ||
        m_reopenInProgressGeneration != recoveryGeneration)
    {
      lock.unlock();
      errno = ECANCELED;
      return -1;
    }

    if (!BeginRecoveryAttemptLocked())
    {
      finalErrno = errno;
      attempts = m_recoveryAttempts;
      lock.unlock();
      break;
    }
    attempts = m_recoveryAttempts;

    int64_t resolvedPosition = -1;
    if (!ReopenAtPositionLocked(failedReadOffset, SEEK_SET, reopenPath, resolvedPosition))
    {
      finalErrno = errno != 0 ? errno : EIO;
      m_lastRecoveryError = finalErrno;
      const bool retry = MayRetryReopenLocked(finalErrno);
      lock.unlock();
      if (!retry)
        break;
      continue;
    }

    bytesRead = readLocked();
    readErrno = errno;
    if (bytesRead > 0)
    {
      m_reopenOnNextRead = false;
      m_reopenInProgressGeneration = 0;
      m_readPosition += bytesRead;
      ResetRecoveryStateLocked();
      CLog::Log(LOGWARNING, "SMB read recovered at offset {} on attempt {}", failedReadOffset,
                attempts);
      errno = 0;
      return bytesRead;
    }

    if (bytesRead == 0 && SMBFileRecovery::IsValidEof(failedReadOffset, m_fileSize))
    {
      m_reopenOnNextRead = false;
      m_reopenInProgressGeneration = 0;
      ResetRecoveryStateLocked();
      CLog::Log(LOGWARNING, "SMB read recovered at offset {} on attempt {}", failedReadOffset,
                attempts);
      errno = 0;
      return 0;
    }

    const bool retryUnexpectedEof = bytesRead == 0;
    finalErrno = retryUnexpectedEof ? originalReadErrno : readErrno;
    m_lastRecoveryError = finalErrno;
    SMBCFILE* const replacementFile = m_file;
    m_file = nullptr;
    // an end too soon is the server's answer: no more is awaited
    if (retryUnexpectedEof)
      m_answerDeadline = {};
    LetGoOfFailedFileLocked(replacementFile, retryUnexpectedEof ? EIO : readErrno);
    errno = finalErrno;
    const bool retry = retryUnexpectedEof || MayRetryReopenLocked(finalErrno);
    lock.unlock();

    if (!retry)
      break;
  }

  lock.lock();
  if (m_positionGeneration != recoveryGeneration)
  {
    lock.unlock();
    errno = ECANCELED;
    return -1;
  }
  m_file = nullptr;
  m_reopenEnabled = false;
  m_reopenOnNextRead = false;
  if (m_reopenInProgressGeneration == recoveryGeneration)
    m_reopenInProgressGeneration = 0;
  m_lastRecoveryError = finalErrno;
  lock.unlock();

  CLog::Log(LOGERROR, "SMB read recovery failed at offset {} after {} attempts: errno {}",
            failedReadOffset, attempts, finalErrno);
  errno = finalErrno;

  return -1;
}

int64_t CSMBFile::Seek(int64_t iFilePosition, int iWhence)
{
  const CAtExit releaseIfDone{[this] { ReleaseContextIfDone(); }};
  std::unique_lock lock(m_lock);
  if (m_file && !m_reopenEnabled)
    return m_fileOperations.Seek(*m_context, m_file, iFilePosition, iWhence);

  const bool seekFromEnd = iWhence == SEEK_END;
  int64_t target = iFilePosition;
  if (iWhence == SEEK_CUR)
  {
    if (!AddOffset(m_readPosition, iFilePosition, target))
    {
      errno = EOVERFLOW;
      return -1;
    }
  }
  else if (iWhence != SEEK_SET && !seekFromEnd)
  {
    errno = EINVAL;
    return -1;
  }

  if (!seekFromEnd && target < 0)
  {
    errno = EINVAL;
    return -1;
  }

  if (m_file)
  {
    int64_t resolvedPosition = -1;
    const SeekStatus seekStatus =
        SeekFileExactly(m_fileOperations, *m_context, m_file, seekFromEnd ? iFilePosition : target,
                        seekFromEnd ? SEEK_END : SEEK_SET, resolvedPosition);
    if (seekStatus == SeekStatus::SUCCESS)
    {
      target = resolvedPosition;
      if (seekFromEnd)
      {
        struct stat tmpBuffer = {};
        if (m_fileOperations.FStat(*m_context, m_file, &tmpBuffer) == 0)
          m_fileSize = tmpBuffer.st_size;
      }
      m_readPosition = target;
      ++m_positionGeneration;
      errno = 0;
      return target;
    }

    const int seekErrno = errno != 0 ? errno : EIO;
    if (seekStatus == SeekStatus::POSITION_INVALID &&
        !SMBFileRecovery::IsReconnectableReadError(seekErrno))
    {
      SMBCFILE* const failedFile = m_file;
      m_file = nullptr;
      m_reopenEnabled = false;
      m_reopenOnNextRead = false;
      m_reopenInProgressGeneration = 0;
      m_lastRecoveryError = seekErrno;
      ++m_positionGeneration;
      LetGoOfFailedFileLocked(failedFile, seekErrno);
      errno = seekErrno;
      return -1;
    }

    if (!SMBFileRecovery::IsReconnectableReadError(seekErrno))
    {
      CLog::Log(LOGERROR, "{} - Error( {}, {}, {} )", __FUNCTION__, resolvedPosition, seekErrno,
                strerror(seekErrno));
      errno = seekErrno;
      return -1;
    }

    SMBCFILE* const failedFile = m_file;
    m_lastRecoveryError = seekErrno;
    m_file = nullptr;
    m_reopenOnNextRead = true;
    LetGoOfFailedFileLocked(failedFile, seekErrno);
  }
  else if (!m_reopenEnabled || !m_reopenOnNextRead)
  {
    return -1;
  }

  const uint64_t seekGeneration = ++m_positionGeneration;
  m_reopenInProgressGeneration = seekGeneration;
  const CURL reopenUrl = m_url;
  int finalErrno = m_lastRecoveryError != 0 ? m_lastRecoveryError : EIO;
  unsigned int attempts = 0;

  while (true)
  {
    if (!CanAttemptRecoveryLocked())
    {
      finalErrno = errno;
      attempts = m_recoveryAttempts;
      break;
    }

    const auto backoff = RecoveryBackoffLocked();
    lock.unlock();
    std::this_thread::sleep_for(backoff);
    const std::string reopenPath = GetAuthenticatedPath(reopenUrl);
    lock.lock();

    if (!m_reopenOnNextRead || m_positionGeneration != seekGeneration || m_file ||
        m_reopenInProgressGeneration != seekGeneration)
    {
      errno = ECANCELED;
      return -1;
    }

    if (!BeginRecoveryAttemptLocked())
    {
      finalErrno = errno;
      attempts = m_recoveryAttempts;
      break;
    }
    attempts = m_recoveryAttempts;

    int64_t resolvedPosition = -1;
    if (ReopenAtPositionLocked(seekFromEnd ? iFilePosition : target,
                               seekFromEnd ? SEEK_END : SEEK_SET, reopenPath, resolvedPosition))
    {
      target = resolvedPosition;
      m_readPosition = target;
      m_reopenOnNextRead = false;
      m_reopenInProgressGeneration = 0;
      CLog::Log(LOGWARNING, "SMB seek recovered at offset {} on attempt {}", target, attempts);
      errno = 0;
      return target;
    }

    finalErrno = errno != 0 ? errno : EIO;
    m_lastRecoveryError = finalErrno;
    if (!MayRetryReopenLocked(finalErrno))
    {
      m_reopenEnabled = false;
      m_reopenOnNextRead = false;
      break;
    }
  }

  m_file = nullptr;
  m_reopenEnabled = false;
  m_reopenOnNextRead = false;
  if (m_reopenInProgressGeneration == seekGeneration)
    m_reopenInProgressGeneration = 0;
  m_lastRecoveryError = finalErrno;
  CLog::Log(LOGERROR, "SMB seek recovery failed at offset {} after {} attempts: errno {}", target,
            attempts, finalErrno);
  errno = finalErrno;
  return -1;
}

void CSMBFile::Close()
{
  std::unique_lock lock(m_lock);

  SMBCFILE* const file = m_file;
  m_file = nullptr;
  m_reopenEnabled = false;
  m_reopenOnNextRead = false;
  m_reopenInProgressGeneration = 0;
  m_readPosition = 0;
  ++m_positionGeneration;
  ResetRecoveryStateLocked();

  if (file && m_context)
  {
    CLog::Log(LOGDEBUG, "CSMBFile::Close closing file {}", static_cast<const void*>(file));
    m_fileOperations.Close(*m_context, file);
  }
  m_context.Reset();
}

ssize_t CSMBFile::Write(const void* lpBuf, size_t uiBufSize)
{
  std::unique_lock lock(m_lock);
  if (!m_file)
    return -1;

  return m_fileOperations.Write(*m_context, m_file, lpBuf, uiBufSize);
}

bool CSMBFile::Delete(const CURL& url)
{
  std::string strFile = GetAuthenticatedPath(m_fileOperations.Resolve(url));

  const CSmbContextLease context = m_fileOperations.GetContext(url);
  if (!context)
    return false;

  int result = m_fileOperations.Unlink(*context, strFile);

  if (result != 0)
    CLog::Log(LOGERROR, "{} - Error( {} )", __FUNCTION__, strerror(errno));

  return (result == 0);
}

bool CSMBFile::Rename(const CURL& url, const CURL& urlnew)
{
  std::string strFile = GetAuthenticatedPath(m_fileOperations.Resolve(url));
  std::string strFileNew = GetAuthenticatedPath(m_fileOperations.Resolve(urlnew));
  const CSmbContextLease context = m_fileOperations.GetContext(url);
  if (!context)
    return false;

  int result = m_fileOperations.Rename(*context, strFile, strFileNew);

  if (result != 0)
    CLog::Log(LOGERROR, "{} - Error( {} )", __FUNCTION__, strerror(errno));

  return (result == 0);
}

bool CSMBFile::OpenForWrite(const CURL& url, bool bOverWrite)
{
  m_fileSize = 0;

  Close();

  // we can't open files like smb://file.f or smb://server/file.f
  // if a file matches the if below return false, it can't exist on a samba share.
  if (!IsValidFile(url.GetFileName()))
    return false;

  std::string strFileName = GetAuthenticatedPath(m_fileOperations.Resolve(url));
  std::unique_lock lock(m_lock);
  CSmbContextLease context = m_fileOperations.GetContext(url);
  if (!context)
    return false;

  if (bOverWrite)
  {
    CLog::Log(LOGWARNING, "SMBFile::OpenForWrite() called with overwriting enabled! - {}",
              CURL::GetRedacted(strFileName));
    m_file = m_fileOperations.Create(*context, strFileName);
  }
  else
  {
    m_file = m_fileOperations.Open(*context, strFileName, O_RDWR);
  }

  if (!m_file)
  {
    const int openErrno = errno;
    // write error to logfile
    CLog::Log(LOGERROR, "SMBFile->Open: Unable to open file : '{}'\nunix_err:'{:x}' error : '{}'",
              CURL::GetRedacted(strFileName), openErrno, strerror(openErrno));
    return false;
  }

  // the file stays on this context until it is closed
  m_context = std::move(context);
  // We've successfully opened the file!
  return true;
}

bool CSMBFile::IsValidFile(const std::string& strFileName)
{
  if (strFileName.find('/') == std::string::npos || /* doesn't have sharename */
      StringUtils::EndsWith(strFileName, "/.") || /* not current folder */
      StringUtils::EndsWith(strFileName, "/..")) /* not parent folder */
    return false;
  return true;
}

std::string CSMBFile::GetAuthenticatedPath(const CURL& url)
{
  CURL authURL(m_fileOperations.Resolve(url));
  CPasswordManager::GetInstance().AuthenticateURL(authURL);
  return m_fileOperations.URLEncode(authURL);
}

int CSMBFile::IoControl(IOControl request, void* param)
{
  if (request == IOControl::SEEK_POSSIBLE)
    return 1;

  if (request == IOControl::SET_RETRY)
  {
    m_allowRetry = *(bool*)param;
    return 0;
  }

  return -1;
}

int CSMBFile::GetChunkSize()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  if (!settings)
    return (64 * 1024);

  // Only SMBv2.1 and SMBv3 supports large MTU
  if (settings->GetInt(CSettings::SETTING_SMB_MINPROTOCOL) > 2)
  {
    return (settings->GetInt(CSettings::SETTING_SMB_CHUNKSIZE) * 1024);
  }

  return (64 * 1024);
}

IFile* XFILE::CreateSMBFile()
{
  return new CSMBFile();
}
