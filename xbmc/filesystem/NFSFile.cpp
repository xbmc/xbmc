/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// FileNFS.cpp: implementation of the CNFSFile class.
//
//////////////////////////////////////////////////////////////////////

#include "NFSFile.h"

#include "ServiceBroker.h"
#include "filesystem/WaitForServer.h"
#include "jobs/JobManager.h"
#include "network/DNSNameCache.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <inttypes.h>
#include <mutex>
#include <random>
#include <thread>
#include <utility>

// clang-format off
#include <nfsc/libnfs-raw-mount.h>
#include <nfsc/libnfs.h>
#include <nfsc/libnfs-raw.h> // needs libnfs.h
// clang-format on

#ifdef TARGET_WINDOWS
#include <fcntl.h>
#include <sys\stat.h>
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFDIR) != 0)
#endif
#else
#include <poll.h>
#endif

#if defined(TARGET_WINDOWS)
#define S_IRGRP 0
#define S_IROTH 0
#define S_IWUSR _S_IWRITE
#define S_IRUSR _S_IREAD
#endif

using namespace XFILE;

using namespace std::chrono_literals;

namespace
{
// Default "lease_time" on most Linux NFSv4 servers are 90s.
// See: https://linux-nfs.org/wiki/index.php/NFS_lock_recovery_notes
// Keep alive interval should be always less than lease_time to avoid client session expires

constexpr auto CONTEXT_TIMEOUT = 60s; // 2/3 parts of lease_time
constexpr auto KEEP_ALIVE_TIMEOUT = 45s; // half of lease_time
constexpr auto KEEP_ALIVE_RETRY_TIME = 10s; // after a read or keep alive that failed
// close fast unused contexts when no active connections, and an export's extra contexts
constexpr auto IDLE_TIMEOUT = 30s;
constexpr int KEEP_ALIVE_READ_TIMEOUT_MS = 1000;

constexpr auto SETTING_NFS_VERSION = "nfs.version";
constexpr int DEFAULT_NFS_VERSION = 3; // libnfs's, when none is set
constexpr auto SETTING_NFS_CHUNKSIZE = "nfs.chunksize";

// Read-ahead for a reader of whole chunks, so that a link's round trip isn't paid for every chunk:
// at least two reads, and more while they add up to less than this.
constexpr uint64_t READ_AHEAD_BYTES = 512 * 1024;
constexpr size_t MIN_READ_AHEAD_SIZE = 4096;
constexpr int POLL_TIMEOUT_MS = 100;

// libnfs names a context's NFSv4 client after the process ID and the second it was created in.
// The server treats a second context with the same name as that client rebooting and discards
// the first one's state, so give every context a name of its own.
std::string NextClientName()
{
  static const uint64_t processId = []
  {
    std::random_device random;
    return (static_cast<uint64_t>(random()) << 32) | random();
  }();
  static std::atomic<unsigned int> counter{0};
  return StringUtils::Format("Kodi {:016x} {}", processId, ++counter);
}

// rpc_init_context() seeds each context's xids from an unguarded static. Kodi's own contexts are
// created under this lock. Those made inside mount_getexports() and nfs_find_local_servers()
// still race with them, which is harmless: a context only matches replies against its own xids.
struct nfs_context* InitNfsContext()
{
  static std::mutex lock;
  std::unique_lock initLock(lock);
  struct nfs_context* context{nfs_init_context()};
  // A folder's listing is read from the server each time. libnfs would serve it from its cache for
  // as long as the folder's own time is unchanged, which a file added to one of its subfolders, or
  // one of its files growing as it is copied, doesn't change: the cached entries' times and sizes
  // would be old.
  if (context)
    nfs_set_dircache(context, 0);
  return context;
}

// The error text from the server's status on. libnfs puts the path in front of it, which can hold the
// name of any error.
std::string GetStatus(struct nfs_context* nfs)
{
  const std::string error{nfs_get_error(nfs)};
  const size_t pos{error.rfind("failed with ")};
  return pos == std::string::npos ? error : error.substr(pos);
}

// Whether the server refused a call because libnfs had sent it before. After a reconnect libnfs sends
// unanswered calls again under the numbers they had in their NFSv4.2 session, and doesn't ask the
// server to keep its answers. The server then says that it has run the call and that its answer is
// gone, or, with NFS4ERR_DELAY, that it is still working on it. A new call gets a new number. Over
// NFSv4.0, NFS4ERR_DELAY only asks to send the call again later.
bool RepeatRefused(struct nfs_context* nfs, ssize_t ret)
{
  if (ret != -EIO)
    return false;
  const std::string status{GetStatus(nfs)};
  return StringUtils::Contains(status, "NFS4ERR_RETRY_UNCACHED_REP") ||
         StringUtils::Contains(status, "NFS4ERR_DELAY");
}

// Whether the server refused a call, without running it, because an earlier one on the same slot of
// the NFSv4.2 session never got there. libnfs takes that one's number for used, also when it failed
// it as it couldn't connect, so the slot stays ahead of the server. Each call takes the next slot.
bool SlotRefused(struct nfs_context* nfs, ssize_t ret)
{
  return ret == -EIO && StringUtils::Contains(GetStatus(nfs), "NFS4ERR_SEQ_MISORDERED");
}

// Whether a call's result can mean that the server has dropped the context's NFSv4 client, as when
// its lease expired or the server restarted. libnfs up to 6.0.2 looks NFSv4 errors up in its NFSv3
// table, so NFS4ERR_EXPIRED and the other NFSv4-only errors come back as -ERANGE, and NFS4ERR_DELAY
// as -EAGAIN; later versions return NFS4ERR_EXPIRED as -EAGAIN, NFS4ERR_STALE_CLIENTID as -EIO, and
// the loss of an NFSv4.2 session as -ENOTCONN. Any other error in those groups costs one retry.
// Called with the context lock held.
bool ClientDropped(const CNfsContext& context, int ret)
{
#ifdef LIBNFS_FEATURE_NFS4_2
  // over NFSv4.0 the server hasn't run a call that it answers with NFS4ERR_DELAY
  if (nfs_get_version(context.GetNfsContext()) == NFS_V4_2 &&
      RepeatRefused(context.GetNfsContext(), ret))
    return false;
#endif
  return context.GetNfsVersion() == 4 &&
         (ret == -ERANGE || ret == -EAGAIN || ret == -ENOTCONN || ret == -EIO);
}

// Whether the server's error means that it runs none of the context's calls. Once libnfs has noticed
// the loss of an NFSv4.2 session itself, it sends calls without one. A server that no longer accepts
// NFSv4.0 refuses its minor version. Also true if only the call's slot is refused.
bool AllCallsRefused(struct nfs_context* nfs)
{
  const std::string status{GetStatus(nfs)};
  return StringUtils::Contains(status, "NFS4ERR_OP_NOT_IN_SESSION") ||
         StringUtils::Contains(status, "NFS4ERR_SEQ_MISORDERED") ||
         StringUtils::Contains(status, "NFS4ERR_MINOR_VERS_MISMATCH");
}

// Runs call, and once more if RepeatRefused() is true for it. The first one can have taken effect
// too, so this is only for calls that can run twice. Goes past slots that are refused.
template<typename Function>
auto RepeatIfRefused(struct nfs_context* nfs, const Function& call)
{
  const auto callOnAnySlot = [&]
  {
    auto ret = call();
    for (int slots = 64; slots > 1 && SlotRefused(nfs, ret); --slots) // libnfs uses 64 at most
      ret = call();
    return ret;
  };
  const auto ret = callOnAnySlot();
  return RepeatRefused(nfs, ret) ? callOnAnySlot() : ret;
}

// Runs call as RepeatIfRefused() does, in a thread with a CWaitForServer until the server answers.
template<typename Function>
auto CallUntilAnswered(CNfsContext& context,
                       std::unique_lock<CNfsContext>& lock,
                       const Function& call)
{
  auto ret = RepeatIfRefused(context.GetNfsContext(), call);
  while (context.CallAgain(lock, ret))
    ret = RepeatIfRefused(context.GetNfsContext(), call);
  return ret;
}

// Serialises NFSv4 creates. libnfs makes their verifiers from an unguarded static, and two creates
// of one path that get the same verifier both succeed.
std::mutex nfs4CreateLock;

void ToStat64(const nfs_stat_64& nfsStat, struct __stat64* buffer)
{
  if (!buffer)
    return;

  *buffer = {};
  buffer->st_dev = nfsStat.nfs_dev;
  buffer->st_ino = nfsStat.nfs_ino;
  buffer->st_mode = nfsStat.nfs_mode;
  buffer->st_nlink = nfsStat.nfs_nlink;
  buffer->st_uid = nfsStat.nfs_uid;
  buffer->st_gid = nfsStat.nfs_gid;
  buffer->st_rdev = nfsStat.nfs_rdev;
  buffer->st_size = nfsStat.nfs_size;
  buffer->st_atime = nfsStat.nfs_atime;
  buffer->st_mtime = nfsStat.nfs_mtime;
  buffer->st_ctime = nfsStat.nfs_ctime;
}

// Services the context until done() holds, as libnfs does while it waits in its blocking calls.
// Returns false if the connection failed, or at the deadline.
template<typename Predicate>
bool ServiceUntil(struct nfs_context* nfs,
                  Predicate done,
                  std::optional<std::chrono::steady_clock::time_point> deadline = {})
{
  while (!done())
  {
    if (deadline && std::chrono::steady_clock::now() >= *deadline)
      return false;

    pollfd pfd{};
    pfd.fd = static_cast<decltype(pfd.fd)>(nfs_get_fd(nfs));
    pfd.events = static_cast<short>(nfs_which_events(nfs));
#ifdef TARGET_WINDOWS
    const int ret = WSAPoll(&pfd, 1, POLL_TIMEOUT_MS);
#else
    const int ret = poll(&pfd, 1, POLL_TIMEOUT_MS);
#endif
    if (nfs_service(nfs, ret < 0 ? -1 : pfd.revents) < 0)
      return false;
  }
  return true;
}

// The cause of an async call's failure for the log. libnfs sets no text for these, so that
// nfs_get_error() would give an earlier call's.
const char* GetAsyncError(struct nfs_context* nfs, int result)
{
  return result == -ETIMEDOUT || result == -EINTR || result == -EFAULT ? "no valid answer"
                                                                       : nfs_get_error(nfs);
}

#ifdef LIBNFS_API_V2
// A call that may only hold the context for less than the NFS timeout is left to libnfs after its
// limit, and its callback deletes it.
struct LimitedCall
{
  std::array<char, 32> buffer;
  int result = 0;
  bool done = false;
  bool abandoned = false;
};

void OnLimitedCall(int err, struct nfs_context* /* nfs */, void* /* data */, void* privateData)
{
  auto* call = static_cast<LimitedCall*>(privateData);
  if (call->abandoned)
  {
    delete call;
    return;
  }
  call->result = err;
  call->done = true;
}

// Makes the call that start() sends, returns its result or -ETIMEDOUT.
template<typename Start>
int CallWithLimit(struct nfs_context* nfs, std::chrono::milliseconds limit, Start start)
{
  auto call = std::make_unique<LimitedCall>();
  if (start(call.get()) != 0)
    return -EIO;

  ServiceUntil(nfs, [&call] { return call->done; }, std::chrono::steady_clock::now() + limit);
  if (call->done)
    return call->result;

  call->abandoned = true;
  call.release();
  return -ETIMEDOUT;
}

// Calls that timed out, also those that libnfs couldn't send as it had no connection
uint64_t CountTimedOutCalls(struct nfs_context* nfs)
{
  rpc_stats stats{};
  rpc_get_stats(nfs_get_rpc_context(nfs), &stats);
  return stats.num_timedout + stats.num_timedout_in_outqueue;
}
#endif
} // unnamed namespace

struct CNFSFile::ReadAheadSlot
{
  uint64_t offset = 0;
  std::vector<char> buffer; // sized to the read
  std::chrono::steady_clock::time_point sent;
  ssize_t result = 0; // bytes read, or a negative errno
  size_t consumed = 0;
  bool done = false;
  // set once libnfs owns it: its callback takes it off this count and deletes it
  std::shared_ptr<unsigned int> leftToLibnfs;
};

class CNfsConnection::CMaintenanceJob : public CJob
{
public:
  CMaintenanceJob(CNfsConnection& connection,
                  std::vector<std::shared_ptr<CNfsContext>> keepAlives,
                  std::vector<std::shared_ptr<CNfsContext>> released)
    : m_connection(connection),
      m_keepAlives(std::move(keepAlives)),
      m_released(std::move(released))
  {
  }

  // also runs when the job is cancelled before it starts
  ~CMaintenanceJob() override { m_connection.m_maintenancePending = false; }

  bool DoWork() override
  {
    for (const auto& context : m_keepAlives)
    {
      // A busy context has a call in flight, which keeps its lease. Waiting for it would hold up
      // the keep alives of every other context, so it is left due for the next pass.
      std::unique_lock lock(*context, std::try_to_lock);
      if (!lock.owns_lock())
        continue;

      // handles closed since CheckIfIdle() are no longer in the list
      for (struct nfsfh* pFileHandle : context->GetDueKeepAlives(std::chrono::steady_clock::now()))
      {
        const bool answered = keepAlive(*context, pFileHandle);
        const auto now = std::chrono::steady_clock::now();
        context->resetKeepAlive(pFileHandle, answered ? std::optional{now} : std::nullopt, now);
      }
    }
    m_released.clear();
    return true;
  }

  const char* GetType() const override { return "nfsmaintenance"; }

private:
  CNfsConnection& m_connection;
  std::vector<std::shared_ptr<CNfsContext>> m_keepAlives;
  std::vector<std::shared_ptr<CNfsContext>> m_released;
};

CNfsConnection::CNfsConnection() : m_IdleTimeout(std::chrono::steady_clock::now() + IDLE_TIMEOUT)
{
}

CNfsConnection::~CNfsConnection()
{
  Deinit();
}

std::string CNfsConnection::resolveHost(const CURL& url)
{
  std::string resolvedHostName;
  CServiceBroker::GetDNSNameCache()->Lookup(url.GetHostName(), resolvedHostName);
  return resolvedHostName;
}

std::list<std::string> CNfsConnection::GetExportList(const CURL& url)
{
  std::list<std::string> retList;
  const std::string resolvedHostName = resolveHost(url);

  struct exportnode *exportlist, *tmp;
#ifdef HAS_NFS_MOUNT_GETEXPORTS_TIMEOUT
  exportlist = mount_getexports_timeout(
      resolvedHostName.c_str(),
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_nfsTimeout * 1000);
#else
  exportlist = mount_getexports(resolvedHostName.c_str());
#endif

  for (tmp = exportlist; tmp != NULL; tmp = tmp->ex_next)
  {
    std::string exportStr = std::string(tmp->ex_dir);

    retList.push_back(exportStr);
  }

  mount_free_export_list(exportlist);
  retList.sort();
  retList.reverse();

  return retList;
}

bool CNfsConnection::splitUrlIntoExportAndPath(const CURL& url,
                                               std::string& exportPath,
                                               std::string& relativePath)
{
  const std::string hostName = StringUtils::ToLower(url.GetHostName());
  std::list<std::string> exportList;
  {
    std::unique_lock lock(m_lock);
    exportList = m_exportLists[hostName];
  }

  //refresh exportlist if empty
  if (exportList.empty())
  {
    const auto settingsComponent = CServiceBroker::GetSettingsComponent();
    if (!settingsComponent)
      return false;

    const auto settings = settingsComponent->GetSettings();
    if (!settings)
      return false;

    const int nfsVersion = settings->GetInt(SETTING_NFS_VERSION);

    if (nfsVersion == 4)
      exportList = {"/"};
    else
      exportList = GetExportList(url);

    std::unique_lock lock(m_lock);
    m_exportLists[hostName] = exportList;
  }

  return splitUrlIntoExportAndPath(url, exportPath, relativePath, exportList);
}

bool CNfsConnection::splitUrlIntoExportAndPath(const CURL& url,std::string &exportPath, std::string &relativePath, std::list<std::string> &exportList)
{
    bool ret = false;

    if(!exportList.empty())
    {
      relativePath = "";
      exportPath = "";

      std::string path = url.GetFileName();

      //GetFileName returns path without leading "/"
      //but we need it because the export paths start with "/"
      //and path.Find(*it) wouldn't work else
      if(path[0] != '/')
      {
        path = "/" + path;
      }

      for (const std::string& it : exportList)
      {
        //if path starts with the current export path
        if (URIUtils::PathHasParent(path, it))
        {
          /* It's possible that PathHasParent() may not find the correct match first/
           * As an example, if /path/ & and /path/sub/ are exported, but
           * the user specifies the path /path/subdir/ (from /path/ export).
           * If the path is longer than the exportpath, make sure / is next.
           */
          if ((path.length() > it.length()) && (path[it.length()] != '/') && it != "/")
            continue;
          exportPath = it;
          //handle special case where root is exported
          //in that case we don't want to strip off to
          //much from the path
          if( exportPath == path )
            relativePath = "//";
          else if( exportPath == "/" )
            relativePath = "//" + path.substr(exportPath.length());
          else
            relativePath = "//" + path.substr(exportPath.length()+1);
          ret = true;
          break;
        }
      }
    }
    return ret;
}

CNfsContext::CNfsContext(std::string key,
                         std::string resolvedHostName,
                         std::string exportPath,
                         struct nfs_context* pNfsContext)
  : m_key(std::move(key)),
    m_resolvedHostName(std::move(resolvedHostName)),
    m_exportPath(std::move(exportPath)),
    m_pNfsContext(pNfsContext),
    m_lastUsed(std::chrono::steady_clock::now()),
    m_lastRead(m_lastUsed)
{
}

CNfsContext::~CNfsContext()
{
  if (m_pNfsContext)
    nfs_destroy_context(m_pNfsContext);
}

bool CNfsContext::Reconnect()
{
  if (!(nfs_which_events(m_pNfsContext) & POLLIN))
    return false;

  const bool connecting = nfs_service(m_pNfsContext, -1) == 0;
#ifdef LIBNFS_API_V2
  m_timedOutCalls = CountTimedOutCalls(m_pNfsContext);
#endif
  return connecting;
}

bool CNfsContext::IsUnanswered([[maybe_unused]] ssize_t result) const
{
#ifdef LIBNFS_API_V2
  if (result >= 0)
    return false;

  // libnfs returns -EINTR for a call that timed out, but -ENOMEM for an NFSv3 listing if one of the
  // lookups timed out that it makes for the attributes a server leaves out
  if (result == -EINTR || result == -ETIMEDOUT ||
      (result == -ENOMEM && CountTimedOutCalls(m_pNfsContext) > m_timedOutCalls))
    return true;

  // The error of a call that failed as libnfs couldn't connect can also have other causes. It tries
  // that again with the next call, unless nfsretries is 0.
  const auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  return !(nfs_which_events(m_pNfsContext) & POLLIN) && settings->m_nfsRetries != 0;
#else
  return false;
#endif
}

bool CNfsContext::CallAgain(std::unique_lock<CNfsContext>& lock, ssize_t result)
{
  if (!CWaitForServer::IsActive() || !IsUnanswered(result))
    return false;

  lock.unlock();
  std::this_thread::sleep_for(1s);
  lock.lock();
  return true;
}

void CNfsContext::unlock()
{
#ifdef LIBNFS_API_V2
  if (m_mountState == MountState::MOUNTED)
  {
    const uint64_t timedOut = CountTimedOutCalls(m_pNfsContext);
    if (timedOut > m_timedOutCalls && !Reconnect())
      m_timedOutCalls = timedOut;
  }
#endif
  CCriticalSection::unlock();
}

void CNfsContext::Touch(std::chrono::time_point<std::chrono::steady_clock> now)
{
  std::unique_lock lock(m_stateLock);
  m_lastUsed = now;
}

bool CNfsContext::IsExpired(std::chrono::time_point<std::chrono::steady_clock> now,
                            std::chrono::steady_clock::duration timeout) const
{
  std::unique_lock lock(m_stateLock);
  return now - m_lastUsed > timeout;
}

CNfsContextLease::CNfsContextLease(CNfsContextPool& pool, std::shared_ptr<CNfsContext> context)
  : m_pool(&pool),
    m_context(std::move(context))
{
}

CNfsContextLease::~CNfsContextLease()
{
  Reset();
}

CNfsContextLease::CNfsContextLease(CNfsContextLease&& other) noexcept
  : m_pool(other.m_pool),
    m_context(std::move(other.m_context))
{
}

CNfsContextLease& CNfsContextLease::operator=(CNfsContextLease&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_pool = other.m_pool;
    m_context = std::move(other.m_context);
  }
  return *this;
}

void CNfsContextLease::Reset()
{
  if (m_context)
  {
    m_pool->Release(*m_context);
    m_context.reset();
  }
}

CNfsContextLease CNfsContextPool::Checkout(const std::string& key,
                                           unsigned int maxContexts,
                                           const Factory& create,
                                           TimePoint now)
{
  std::vector<std::shared_ptr<CNfsContext>> expired; // destroyed after m_lock is released
  std::unique_lock lock(m_lock);

  auto& contexts = m_contexts[key];
  for (auto it = contexts.begin(); it != contexts.end();)
  {
    if ((*it)->m_users == 0 && (*it)->IsStale(now))
    {
      CLog::Log(LOGDEBUG, "NFS: Old context timed out - destroying it");
      expired.push_back(std::move(*it));
      it = contexts.erase(it);
    }
    else
      ++it;
  }

  std::shared_ptr<CNfsContext> context;
  const auto leastUsed = std::ranges::min_element(contexts, {}, [](const auto& candidate)
                                                  { return candidate->m_users; });
  if (leastUsed != contexts.end() && ((*leastUsed)->m_users == 0 || contexts.size() >= maxContexts))
  {
    context = *leastUsed;
  }
  else
  {
    context = create();
    if (!context)
    {
      if (contexts.empty())
        m_contexts.erase(key);
      return {};
    }
    contexts.push_back(context);
  }

  context->Touch(now);
  context->m_users++;
  return CNfsContextLease(*this, std::move(context));
}

void CNfsContextPool::Release(CNfsContext& context)
{
  std::shared_ptr<CNfsContext> retired; // destroyed after m_lock is released
  std::unique_lock lock(m_lock);

  if (--context.m_users > 0 || !context.m_retired)
    return;

  const auto it = std::ranges::find_if(m_retired, [&context](const auto& retiredContext)
                                       { return retiredContext.get() == &context; });
  if (it != m_retired.end())
  {
    retired = std::move(*it);
    m_retired.erase(it);
  }
}

void CNfsContextPool::Retire(const CNfsContext& context)
{
  std::shared_ptr<CNfsContext> unused; // destroyed after m_lock is released
  std::unique_lock lock(m_lock);

  const auto entry = m_contexts.find(context.m_key);
  if (entry == m_contexts.end())
    return;

  auto& contexts = entry->second;
  const auto it = std::ranges::find_if(contexts, [&context](const auto& candidate)
                                       { return candidate.get() == &context; });
  if (it == contexts.end())
    return; // already retired

  if (context.m_users > 0)
  {
    (*it)->m_retired = true;
    m_retired.push_back(std::move(*it));
  }
  else
  {
    unused = std::move(*it);
  }
  contexts.erase(it);
  if (contexts.empty())
    m_contexts.erase(entry);
}

void CNfsContextPool::RetireAll()
{
  decltype(m_contexts) contexts; // destroyed after m_lock
  std::unique_lock lock(m_lock);
  contexts.swap(m_contexts);

  for (auto& entry : contexts)
  {
    for (auto& context : entry.second)
    {
      if (context->m_users > 0)
      {
        context->m_retired = true;
        m_retired.push_back(std::move(context));
      }
    }
  }
}

std::vector<std::shared_ptr<CNfsContext>> CNfsContextPool::TakeUnused(TimePoint now, bool all)
{
  std::vector<std::shared_ptr<CNfsContext>> unused;
  std::unique_lock lock(m_lock);

  for (auto entry = m_contexts.begin(); entry != m_contexts.end();)
  {
    auto& contexts = entry->second;
    for (auto it = contexts.begin(); it != contexts.end();)
    {
      const auto timeout = it == contexts.begin() ? CONTEXT_TIMEOUT : IDLE_TIMEOUT;
      if ((*it)->m_users == 0 && (all || (*it)->IsExpired(now, timeout)))
      {
        unused.push_back(std::move(*it));
        it = contexts.erase(it);
      }
      else
        ++it;
    }

    if (contexts.empty())
      entry = m_contexts.erase(entry);
    else
      ++entry;
  }
  return unused;
}

std::vector<std::shared_ptr<CNfsContext>> CNfsContextPool::GetKeepAlivesDue(TimePoint now) const
{
  std::vector<std::shared_ptr<CNfsContext>> due;
  std::unique_lock lock(m_lock);

  for (const auto& entry : m_contexts)
  {
    for (const auto& context : entry.second)
    {
      if (!context->GetDueKeepAlives(now).empty())
        due.push_back(context);
    }
  }
  for (const auto& context : m_retired)
  {
    if (!context->GetDueKeepAlives(now).empty())
      due.push_back(context);
  }
  return due;
}

bool CNfsContext::IsStale(std::chrono::time_point<std::chrono::steady_clock> now) const
{
  std::unique_lock lock(m_stateLock);
  return now - m_lastRead > CONTEXT_TIMEOUT;
}

std::vector<struct nfsfh*> CNfsContext::GetDueKeepAlives(
    std::chrono::time_point<std::chrono::steady_clock> now) const
{
  std::vector<struct nfsfh*> handles;
  std::unique_lock lock(m_stateLock);
  for (const auto& it : m_keepAliveTimeouts)
  {
    if (it.second < now)
      handles.push_back(it.first);
  }
  return handles;
}

//reset timeouts on read
void CNfsContext::resetKeepAlive(
    struct nfsfh* pFileHandle,
    std::optional<std::chrono::time_point<std::chrono::steady_clock>> answeredAt,
    std::chrono::time_point<std::chrono::steady_clock> now)
{
  std::unique_lock lock(m_stateLock);
  //refresh last access time of the context aswell
  m_lastUsed = now;
  if (answeredAt)
  {
    m_lastRead = std::max(m_lastRead, *answeredAt);
#ifdef LIBNFS_API_V2
    // reads in flight also time out when nobody looks at their answers, as during a pause
    if (m_mountState == MountState::MOUNTED)
      m_timedOutCalls = CountTimedOutCalls(m_pNfsContext);
#endif
  }
  //adds new keys - refreshes existing ones
  m_keepAliveTimeouts[pFileHandle] =
      m_lastUsed + (answeredAt ? KEEP_ALIVE_TIMEOUT : KEEP_ALIVE_RETRY_TIME);
}

//remove file handle from keep alive list on file close
void CNfsContext::removeFromKeepAliveList(struct nfsfh* pFileHandle)
{
  std::unique_lock lock(m_stateLock);
  m_keepAliveTimeouts.erase(pFileHandle);
}

CNfsContextLease CNfsConnection::GetContext(const CURL& url, std::string& relativePath)
{
  std::string exportPath;
  if (!splitUrlIntoExportAndPath(url, exportPath, relativePath))
    return {};

  const std::string resolvedHostName = resolveHost(url);
  const std::string key = url.GetHostName() + exportPath;

  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto advancedSettings =
      settingsComponent ? settingsComponent->GetAdvancedSettings() : nullptr;
  const unsigned int maxContexts = advancedSettings ? advancedSettings->m_nfsMaxConnections : 1;

  CNfsContextLease context = m_pool.Checkout(
      key, maxContexts,
      [&]() -> std::shared_ptr<CNfsContext>
      {
        CLog::Log(LOGDEBUG, "NFS: Creating a new context for {}.", key);
        struct nfs_context* pNfsContext = InitNfsContext();
        if (!pNfsContext)
        {
          CLog::Log(LOGERROR, "NFS: Error initcontext in GetContext.");
          return {};
        }
        return std::make_shared<CNfsContext>(key, resolvedHostName, exportPath, pNfsContext);
      });
  if (!context)
    return {};

  // Whoever locks a new context first mounts it, later callers wait here for the result.
  std::unique_lock lock(*context);
  if (context->m_mountState == CNfsContext::MountState::NONE)
    mount(*context, url.GetHostName());

  if (context->m_mountState != CNfsContext::MountState::MOUNTED)
    return {};

  return context;
}

// called with the context lock held
void CNfsConnection::mount(CNfsContext& context, const std::string& hostName)
{
  struct nfs_context* pNfsContext = context.GetNfsContext();
  context.m_nfsVersion = setOptions(pNfsContext);

  //we connect to the directory of the path. This will be the "root" path of this connection then.
  //So all fileoperations are relative to this mountpoint...
  int nfsRet =
      nfs_mount(pNfsContext, context.m_resolvedHostName.c_str(), context.m_exportPath.c_str());

#ifdef LIBNFS_FEATURE_NFS4_2
  // Version 4 is NFSv4.0 to libnfs, which doesn't negotiate the minor version and has no error code
  // for its refusal. nfs_set_version() fails where libnfs was built without NFSv4.2.
  if (nfsRet != 0 && context.m_nfsVersion == 4 &&
      StringUtils::Contains(GetStatus(pNfsContext), "NFS4ERR_MINOR_VERS_MISMATCH") &&
      nfs_set_version(pNfsContext, NFS_V4_2) == 0)
  {
    CLog::Log(LOGDEBUG, "NFS: Server {} doesn't support NFSv4.0, trying NFSv4.2", hostName);
    // Sends calls again as by default. When calls time out, libnfs can give up a session that the
    // server still has, and the server refuses later calls. Reads and closes have their own limits.
    nfs_set_retrans(pNfsContext, 2);
    nfsRet =
        nfs_mount(pNfsContext, context.m_resolvedHostName.c_str(), context.m_exportPath.c_str());
  }
#endif

  if (nfsRet != 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to mount nfs share: {} ({})", context.m_exportPath,
              nfs_get_error(pNfsContext));
    context.m_mountState = CNfsContext::MountState::FAILED;
    RetireContext(context);
    return;
  }
  CLog::Log(LOGDEBUG, "NFS: Connected to server {} and export {}", hostName, context.m_exportPath);

  // read chunksize only works after mount
  uint64_t readChunkSize = nfs_get_readmax(pNfsContext);
  uint64_t writeChunkSize = nfs_get_writemax(pNfsContext);

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const uint64_t chunkSize =
      settings ? (settings->GetInt(SETTING_NFS_CHUNKSIZE) * 1024) : (128 * 1024);

  if (readChunkSize == 0)
  {
    CLog::Log(LOGDEBUG, "NFS Server did not return max read chunksize - Using setting value {}",
              chunkSize);
    readChunkSize = chunkSize;
  }
  else if (chunkSize < readChunkSize)
  {
    CLog::Log(LOGDEBUG,
              "NFS Server max read chunksize ({}) is bigger than client setting - Using client "
              "value {}",
              readChunkSize, chunkSize);
    readChunkSize = chunkSize;
  }

  if (writeChunkSize == 0)
  {
    CLog::Log(LOGDEBUG, "NFS Server did not return max write chunksize - Using setting value {}",
              chunkSize);
    writeChunkSize = chunkSize;
  }
  else if (chunkSize < writeChunkSize)
  {
    CLog::Log(LOGDEBUG,
              "NFS Server max write chunksize ({}) is bigger than client setting - Using client "
              "value {}",
              writeChunkSize, chunkSize);
    writeChunkSize = chunkSize;
  }

  CLog::Log(LOGDEBUG, "NFS: chunks: r/w {}/{}", (int)readChunkSize, (int)writeChunkSize);

  context.m_readChunkSize = readChunkSize;
  context.m_writeChunkSize = writeChunkSize;
  context.m_mountState = CNfsContext::MountState::MOUNTED;
}

void CNfsConnection::RetireContext(const CNfsContext& context)
{
  m_pool.Retire(context);
}

void CNfsConnection::RetireAllContexts()
{
  m_pool.RetireAll();
}

int CNfsConnection::Call(const CURL& url,
                         CNfsContextLease& context,
                         std::unique_lock<CNfsContext>& lock,
                         const std::function<int(struct nfs_context*)>& call,
                         bool canRunTwice)
{
  const auto callOnContext = [&] { return call(context->GetNfsContext()); };
  const auto run = [&]
  { return canRunTwice ? CallUntilAnswered(*context, lock, callOnContext) : callOnContext(); };

  struct nfs_context* const nfs{context->GetNfsContext()};
  const int ret = run();
  // any other -EIO can be a lost connection, where the server may have run the call
  if (!ClientDropped(*context, ret) || (ret == -EIO && !AllCallsRefused(nfs)))
    return ret;

  CLog::LogF(LOGERROR, "NFS: trying again with a new context: error: '{}'", nfs_get_error(nfs));

  lock.unlock();
  RetireAllContexts();
  std::string relativePath;
  CNfsContextLease renewed = GetContext(url, relativePath);
  if (!renewed)
  {
    lock.lock();
    return ret;
  }
  context = std::move(renewed);
  lock = std::unique_lock(*context);
  return run();
}

void CNfsConnection::Deinit()
{
  m_pool.RetireAll();

  std::unique_lock lock(m_lock);
  m_exportLists.clear();
}

/* This is called from CApplication::ProcessSlow() and is used to tell if nfs have been idle for too long */
void CNfsConnection::CheckIfIdle()
{
  // The keep alives and the release of contexts run as a job, as a keep alive waits on the
  // context lock and the server.
  const auto jobManager = CServiceBroker::GetJobManager();
  if (!jobManager || m_maintenancePending)
    return;

  const auto now = std::chrono::steady_clock::now();
  bool idle = false;
  {
    std::unique_lock lock(m_lock);
    idle = m_OpenConnections == 0 && m_IdleTimeout < now;
    // read again on the next use, so that a new export or a change of NFS version is picked up
    if (idle)
      m_exportLists.clear();
  }

  std::vector<std::shared_ptr<CNfsContext>> released = m_pool.TakeUnused(now, idle);
  std::vector<std::shared_ptr<CNfsContext>> keepAlives = m_pool.GetKeepAlivesDue(now);
  if (released.empty() && keepAlives.empty())
    return;

  if (idle && !released.empty())
    CLog::Log(LOGINFO, "NFS is idle. Closing the remaining connections.");

  // dedicated: the lower priorities share a few workers, which can stay busy past a keep alive's
  // deadline
  m_maintenancePending = true;
  jobManager->AddJob(new CMaintenanceJob(*this, std::move(keepAlives), std::move(released)),
                     nullptr, CJob::PRIORITY_DEDICATED);
}

//keep alive the filehandles nfs connection
//by blindly doing a read 32bytes - seek back to where
//we were before
// called with the context lock held
bool CNfsConnection::keepAlive(CNfsContext& context, struct nfsfh* _pFileHandle)
{
  uint64_t offset = 0;
  struct nfs_context* pContext = context.GetNfsContext();

  CLog::LogF(LOGDEBUG, "sending keep alive.");

  nfs_lseek(pContext, _pFileHandle, 0, SEEK_CUR, &offset);

  // Bounded, as it holds the context: closing the file, to stop playback or exit, waits for it.
#ifdef LIBNFS_API_V2
  const auto read = [&]
  {
    return CallWithLimit(pContext, std::chrono::milliseconds(KEEP_ALIVE_READ_TIMEOUT_MS),
                         [&](LimitedCall* call)
                         {
                           return nfs_pread_async(pContext, _pFileHandle, call->buffer.data(),
                                                  call->buffer.size(), offset, OnLimitedCall, call);
                         });
  };
  int bytes = read();
  if (bytes == -ETIMEDOUT && context.Reconnect())
    bytes = read();
#else
  char buffer[32];
  const int timeout = nfs_get_timeout(pContext);
  nfs_set_timeout(pContext, timeout > 0 ? std::min(timeout, KEEP_ALIVE_READ_TIMEOUT_MS)
                                        : KEEP_ALIVE_READ_TIMEOUT_MS);
  int bytes = nfs_read(pContext, _pFileHandle, sizeof(buffer), buffer);
  nfs_set_timeout(pContext, timeout);
#endif
  if (bytes < 0)
  {
    CLog::LogF(LOGERROR, "nfs_read - Error ({}, {})", bytes, GetAsyncError(pContext, bytes));
    return false;
  }

  nfs_lseek(pContext, _pFileHandle, offset, SEEK_SET, &offset);
  return true;
}

int CNfsConnection::stat(const CURL& url, nfs_stat_64* statbuff)
{
  std::string relativePath;
  CNfsContextLease context = GetContext(url, relativePath);
  if (!context)
    return -1;

  std::unique_lock lock(*context);
  const int ret = Call(url, context, lock, [&](struct nfs_context* nfs)
                       { return nfs_stat64(nfs, relativePath.c_str(), statbuff); });
  return context->IsUnanswered(ret) ? -EINTR : ret;
}

/* The following two function is used to keep track on how many Opened files/directories there are.
needed for unloading the dylib*/
void CNfsConnection::AddActiveConnection()
{
  std::unique_lock lock(m_lock);
  m_OpenConnections++;
}

void CNfsConnection::AddIdleConnection()
{
  std::unique_lock lock(m_lock);
  m_OpenConnections--;
  /* If we close a file we reset the idle timer so that we don't have any weird behaviours if a user
   leaves the movie paused for a long while and then press stop */
  const auto now = std::chrono::steady_clock::now();
  m_IdleTimeout = now + IDLE_TIMEOUT;
}

int CNfsConnection::setOptions(struct nfs_context* context)
{
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return DEFAULT_NFS_VERSION;

  const auto advancedSettings = settingsComponent->GetAdvancedSettings();
  if (!advancedSettings)
    return DEFAULT_NFS_VERSION;

  uint32_t timeout = advancedSettings->m_nfsTimeout;
  nfs_set_timeout(context, timeout > 0 ? timeout * 1000 : -1);
#ifdef LIBNFS_API_V2
  // libnfs 6.0 and later otherwise send a call that timed out again, without end, and never fail it
  nfs_set_retrans(context, 0);
#endif

  int retries = advancedSettings->m_nfsRetries;
#ifdef LIBNFS_API_V2
  // Once libnfs has used up its tries, it never connects again, and a library job couldn't wait for
  // the server. A call ends at the timeout without a limit too.
  if (retries > 0)
    retries = -1;
#endif
  nfs_set_autoreconnect(context, retries);

  const auto settings = settingsComponent->GetSettings();
  if (!settings)
    return DEFAULT_NFS_VERSION;

  const int nfsVersion = settings->GetInt(SETTING_NFS_VERSION);

  int ret = nfs_set_version(context, nfsVersion);
  if (ret != 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to set nfs version: {} ({})", nfsVersion,
              nfs_get_error(context));
    return DEFAULT_NFS_VERSION;
  }

  // only NFSv4 uses the name, and libnfs leaks the default name it replaces
  if (nfsVersion == 4)
    nfs4_set_client_name(context, NextClientName().c_str());

  CLog::Log(LOGDEBUG, "NFS: version: {}", nfsVersion);
  return nfsVersion;
}

CNfsConnection gNfsConnection;

CNFSFile::CNFSFile() : m_pFileHandle(NULL)
{
  gNfsConnection.AddActiveConnection();
}

CNFSFile::~CNFSFile()
{
  Close();
  gNfsConnection.AddIdleConnection();
}

int CNFSFile::GetChunkSize()
{
  return m_context ? static_cast<int>(m_context->GetMaxReadChunkSize()) : 0;
}

int64_t CNFSFile::GetPosition()
{
  int ret = 0;
  uint64_t offset = 0;

  if (!m_context || m_pFileHandle == NULL)
    return 0;

  std::unique_lock lock(*m_context);
  ret = nfs_lseek(m_context->GetNfsContext(), m_pFileHandle, 0, SEEK_CUR, &offset);

  if (ret < 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to lseek({})", nfs_get_error(m_context->GetNfsContext()));
  }
  return offset;
}

int64_t CNFSFile::GetLength()
{
  if (m_pFileHandle == NULL) return 0;
  return m_fileSize;
}

bool CNFSFile::Open(const CURL& url)
{
  Close();
  // we can't open files like nfs://file.f or nfs://server/file.f
  // if a file matches the if below return false, it can't exist on a nfs share.
  if (!IsValidFile(url.GetFileName()))
  {
    CLog::Log(LOGINFO, "NFS: Bad URL : '{}'", url.GetFileName());
    return false;
  }

  std::string filename;

  m_context = gNfsConnection.GetContext(url, filename);
  if (!m_context)
    return false;

  std::unique_lock lock(*m_context);
  const auto open = [&]
  { return nfs_open(m_context->GetNfsContext(), filename.c_str(), O_RDONLY, &m_pFileHandle); };
  int ret = CallUntilAnswered(*m_context, lock, open);

  if (ClientDropped(*m_context, ret))
  {
    CLog::Log(LOGERROR,
              "CNFSFile::Open: Unable to open file - trying again with a new context: error: '{}'",
              nfs_get_error(m_context->GetNfsContext()));

    lock.unlock();
    gNfsConnection.RetireAllContexts();
    m_context = gNfsConnection.GetContext(url, filename);
    if (!m_context)
      return false;

    lock = std::unique_lock(*m_context);
    ret = CallUntilAnswered(*m_context, lock, open);
  }

  if (ret != 0)
  {
    CLog::Log(LOGERROR, "CNFSFile::Open: Unable to open file: '{}' error: '{}'", url.GetFileName(),
              nfs_get_error(m_context->GetNfsContext()));

    lock.unlock();
    m_context.Reset();
    return false;
  }
  lock.unlock();

  CLog::Log(LOGDEBUG, "CNFSFile::Open - opened {}", url.GetFileName());
  m_url=url;

  struct __stat64 tmpBuffer;

  // nfs_open succeeds on directories, which lets libdvdread / libbluray
  // mis-classify a folder structure (DVD VIDEO_TS, Bluray BDMV) as a disc image
  // and run UDF/BDMV parsing on it, which then fails. Reject directories here
  // so callers fall back to file-by-file mode, the correct behaviour for folder
  // structures on remote VFS shares.
  if (Stat(&tmpBuffer) != 0 || S_ISDIR(tmpBuffer.st_mode))
  {
    m_url.Reset();
    Close();
    return false;
  }

  m_fileSize = tmpBuffer.st_size;//cache the size of this file
  // We've successfully opened the file!
  return true;
}

bool CNFSFile::Exists(const CURL& url)
{
  return Stat(url,NULL) == 0;
}

int CNFSFile::Stat(struct __stat64* buffer)
{
  if (m_pFileHandle == NULL || !m_context)
    return Stat(m_url, buffer);

  // on the file's own context: a stat by URL could check out, and mount, another one
  nfs_stat_64 tmpBuffer = {};
  std::unique_lock lock(*m_context);
  struct nfs_context* const nfs{m_context->GetNfsContext()};
  if (CallUntilAnswered(*m_context, lock,
                        [&] { return nfs_fstat64(nfs, m_pFileHandle, &tmpBuffer); }) != 0)
  {
    CLog::Log(LOGERROR, "NFS: Failed to stat({}) {}", m_url.GetFileName(),
              nfs_get_error(m_context->GetNfsContext()));
    return -1;
  }
  ToStat64(tmpBuffer, buffer);
  return 0;
}


int CNFSFile::Stat(const CURL& url, struct __stat64* buffer)
{
  int ret = 0;
  std::string filename;

  CNfsContextLease context = gNfsConnection.GetContext(url, filename);
  if (!context)
    return -1;

  nfs_stat_64 tmpBuffer = {};

  std::unique_lock lock(*context);
  ret = gNfsConnection.Call(url, context, lock, [&](struct nfs_context* nfs)
                            { return nfs_stat64(nfs, filename.c_str(), &tmpBuffer); });

  //if buffer == NULL we where called from Exists - in that case don't spam the log with errors
  if (ret != 0 && buffer != NULL)
  {
    CLog::Log(LOGERROR, "NFS: Failed to stat({}) {}", url.GetFileName(),
              nfs_get_error(context->GetNfsContext()));
    ret = -1;
  }
  else
  {
    ToStat64(tmpBuffer, buffer);
  }
  return ret;
}

ssize_t CNFSFile::Read(void *lpBuf, size_t uiBufSize)
{
  if (uiBufSize > SSIZE_MAX)
    uiBufSize = SSIZE_MAX;

  if (m_pFileHandle == NULL || !m_context)
    return -1;

  std::unique_lock lock(*m_context);
  ssize_t ret;
  do
    ret = ReadOnce(lpBuf, uiBufSize);
  while (m_context->CallAgain(lock, ret));
  return ret;
}

ssize_t CNFSFile::ReadOnce(void* lpBuf, size_t uiBufSize)
{
  ssize_t numberOfBytesRead = -ETIMEDOUT;
  uint64_t position = 0;
  nfs_lseek(m_context->GetNfsContext(), m_pFileHandle, 0, SEEK_CUR, &position);

  if (!m_readAhead.empty() &&
      m_readAhead.front()->offset + m_readAhead.front()->consumed != position)
    DiscardReadAhead();
  // taken after the wait for reads that are no longer wanted, which could use up a short timeout
  // before this read is sent
  const auto start = std::chrono::steady_clock::now();

  // Read-ahead starts at the second whole chunk read in a row, as the file cache and CFile's stream
  // buffer read, not for one chunk read before a seek or close, as by a tag reader. It stops at the
  // size the file had when it was opened, which a growing file passes.
  const uint64_t chunkSize = m_context->GetMaxReadChunkSize(); // 0 if the setting is
  const bool wholeChunk = chunkSize > 0 && uiBufSize >= chunkSize;
  if (m_readAhead.empty() && wholeChunk && m_wholeChunkEnd == position &&
      position < static_cast<uint64_t>(m_fileSize))
    FillReadAhead(position);

  const bool readAhead = !m_readAhead.empty();
  std::optional<std::chrono::steady_clock::time_point> answeredAt;
  const int timeout = nfs_get_timeout(m_context->GetNfsContext());
  ReadLimit limit;
#ifdef LIBNFS_API_V2
  if (timeout > 0)
  {
    limit.reconnect = start + std::chrono::milliseconds(timeout) * 2 / 3;
    limit.deadline = start + std::chrono::milliseconds(timeout);
  }
#endif
  if (readAhead)
    numberOfBytesRead = ReadFromReadAhead(position, lpBuf, uiBufSize, limit, answeredAt);

  // libnfs fails a read in flight that isn't serviced within the timeout, as while playback is
  // paused, where a new read succeeds
  if (!readAhead || numberOfBytesRead < 0)
  {
    // The wait for reads in flight counts towards the timeout, so that a server that doesn't answer
    // holds the reader for it once.
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    if (timeout <= 0 || waited.count() < timeout)
    {
#ifdef LIBNFS_API_V2
      numberOfBytesRead = RepeatIfRefused(m_context->GetNfsContext(), [&]
                                          { return ReadUntil(position, lpBuf, uiBufSize, limit); });
#else
      const auto read = [&]
      { return nfs_read(m_context->GetNfsContext(), m_pFileHandle, uiBufSize, (char*)lpBuf); };
      if (timeout > 0)
        nfs_set_timeout(m_context->GetNfsContext(), timeout - static_cast<int>(waited.count()));
      numberOfBytesRead = RepeatIfRefused(m_context->GetNfsContext(), read);
      nfs_set_timeout(m_context->GetNfsContext(), timeout);
#endif
      if (numberOfBytesRead >= 0)
        answeredAt = std::chrono::steady_clock::now();
    }
  }

  //triggers keep alive timer reset for this filehandle
  m_context->resetKeepAlive(m_pFileHandle, answeredAt);

  //something went wrong ...
  if (numberOfBytesRead < 0)
    CLog::Log(LOGERROR, "{} - Error( {}, {} )", __FUNCTION__, (int64_t)numberOfBytesRead,
              GetAsyncError(m_context->GetNfsContext(), static_cast<int>(numberOfBytesRead)));

  if (wholeChunk && numberOfBytesRead > 0)
    m_wholeChunkEnd = position + numberOfBytesRead;
  else
    m_wholeChunkEnd.reset();

  return numberOfBytesRead;
}

bool CNFSFile::WaitForAnswer(const ReadAheadSlot& slot, ReadLimit& limit)
{
  struct nfs_context* nfs = m_context->GetNfsContext();
  const auto done = [&slot] { return slot.done; };
  if (limit.reconnect)
  {
    if (ServiceUntil(nfs, done, limit.reconnect))
      return true;
    m_context->Reconnect();
    limit.reconnect.reset();
  }
  // nfs_service() can run the callback and then report that the connection failed
  return ServiceUntil(nfs, done, limit.deadline) || slot.done;
}

void CNFSFile::FillReadAhead(uint64_t position)
{
  const uint64_t chunkSize = m_readAheadSize.value_or(m_context->GetMaxReadChunkSize());
  const size_t maxReads = static_cast<size_t>(std::max<uint64_t>(2, READ_AHEAD_BYTES / chunkSize));
  uint64_t offset = m_readAhead.empty()
                        ? position
                        : m_readAhead.back()->offset + m_readAhead.back()->buffer.size();

  while (m_readAhead.size() < maxReads && offset < static_cast<uint64_t>(m_fileSize))
  {
    auto slot = std::make_unique<ReadAheadSlot>();
    slot->offset = offset;
    slot->sent = std::chrono::steady_clock::now();
    slot->buffer.resize(
        static_cast<size_t>(std::min(chunkSize, static_cast<uint64_t>(m_fileSize) - offset)));
#ifdef LIBNFS_API_V2
    if (nfs_pread_async(m_context->GetNfsContext(), m_pFileHandle, slot->buffer.data(),
                        slot->buffer.size(), offset, OnReadAhead, slot.get()) != 0)
#else
    if (nfs_pread_async(m_context->GetNfsContext(), m_pFileHandle, offset, slot->buffer.size(),
                        OnReadAhead, slot.get()) != 0)
#endif
      break;

    offset += slot->buffer.size();
    m_readAhead.push_back(std::move(slot));
  }
}

ssize_t CNFSFile::ReadFromReadAhead(
    uint64_t position,
    void* lpBuf,
    size_t uiBufSize,
    ReadLimit& limit,
    std::optional<std::chrono::steady_clock::time_point>& answeredAt)
{
  struct nfs_context* nfs = m_context->GetNfsContext();
  size_t copied = 0;

  while (copied < uiBufSize && !m_readAhead.empty())
  {
    ReadAheadSlot& slot = *m_readAhead.front();
    if (!WaitForAnswer(slot, limit))
    {
      const bool expired = limit.deadline && std::chrono::steady_clock::now() >= *limit.deadline;
      DiscardReadAhead(limit.deadline);
      if (copied == 0)
        return expired ? -ETIMEDOUT : -EIO;
      break;
    }

    if (slot.result < 0)
    {
      const ssize_t error = slot.result;
      DiscardReadAhead(limit.deadline);
      if (copied == 0)
        return error;
      break;
    }

    const size_t bytes =
        std::min(static_cast<size_t>(slot.result) - slot.consumed, uiBufSize - copied);
    std::memcpy(static_cast<char*>(lpBuf) + copied, slot.buffer.data() + slot.consumed, bytes);
    slot.consumed += bytes;
    copied += bytes;
    // the answer can have arrived long ago, as before a pause in which the connection was lost
    answeredAt = slot.sent;

    if (slot.consumed == static_cast<size_t>(slot.result))
    {
      // the reads after a short one don't follow on from it
      const bool shortRead = slot.consumed < slot.buffer.size();
      // libnfs before 6.0 doesn't ask an NFSv4 server how much it gives for one read
      if (shortRead && slot.consumed >= MIN_READ_AHEAD_SIZE &&
          position + copied < static_cast<uint64_t>(m_fileSize))
        m_readAheadSize = slot.consumed;
      m_readAhead.pop_front();
      if (shortRead)
      {
        DiscardReadAhead(limit.deadline);
        break;
      }
      FillReadAhead(position + copied);
    }
  }

  uint64_t offset = 0;
  nfs_lseek(nfs, m_pFileHandle, position + copied, SEEK_SET, &offset);
  return copied;
}

#ifdef LIBNFS_API_V2
ssize_t CNFSFile::ReadUntil(uint64_t position, void* lpBuf, size_t uiBufSize, ReadLimit& limit)
{
  struct nfs_context* nfs = m_context->GetNfsContext();
  const size_t maxRead = nfs_get_readmax(nfs);
  auto slot = std::make_unique<ReadAheadSlot>();
  slot->buffer.resize(maxRead > 0 ? std::min(uiBufSize, maxRead) : uiBufSize);
  if (nfs_pread_async(nfs, m_pFileHandle, slot->buffer.data(), slot->buffer.size(), position,
                      OnReadAhead, slot.get()) != 0)
    return -EIO;

  if (!WaitForAnswer(*slot, limit))
  {
    LeaveToLibnfs(std::move(slot));
    return limit.deadline && std::chrono::steady_clock::now() >= *limit.deadline ? -ETIMEDOUT
                                                                                 : -EIO;
  }

  if (slot->result > 0)
  {
    std::memcpy(lpBuf, slot->buffer.data(), slot->result);
    uint64_t offset = 0;
    nfs_lseek(nfs, m_pFileHandle, position + slot->result, SEEK_SET, &offset);
  }
  return slot->result;
}
#endif

void CNFSFile::LeaveToLibnfs(std::unique_ptr<ReadAheadSlot> slot)
{
  ++*m_readsLeftToLibnfs;
  slot->leftToLibnfs = m_readsLeftToLibnfs;
  slot.release();
}

void CNFSFile::DiscardReadAhead(
    std::optional<std::chrono::steady_clock::time_point> deadline /* = std::nullopt */)
{
  if (m_readAhead.empty())
    return;

  const auto end = std::chrono::steady_clock::now() + DISCARD_TIMEOUT;
  // libnfs writes a read's data until its callback has run
  if (!ServiceUntil(
          m_context->GetNfsContext(), [this]
          { return std::ranges::all_of(m_readAhead, [](const auto& slot) { return slot->done; }); },
          deadline ? std::min(end, *deadline) : end))
  {
    // libnfs runs their callbacks when they are answered, or when it fails them or destroys the
    // context
    for (auto& slot : m_readAhead)
    {
      if (!slot->done)
        LeaveToLibnfs(std::move(slot));
    }
  }
  m_readAhead.clear();
}

void CNFSFile::OnReadAhead(int err,
                           struct nfs_context* /* nfs */,
                           [[maybe_unused]] void* data,
                           void* privateData)
{
  auto* slot = static_cast<ReadAheadSlot*>(privateData);
  if (slot->leftToLibnfs)
  {
    --*slot->leftToLibnfs;
    delete slot;
    return;
  }

#ifndef LIBNFS_API_V2
  // libnfs before 6.0 passes the data, valid during the callback only, and over NFSv4 as much as
  // the server sent
  if (err > 0)
  {
    err = std::min(err, static_cast<int>(slot->buffer.size()));
    std::memcpy(slot->buffer.data(), data, err);
  }
#endif
  slot->result = err;
  slot->done = true;
}

int64_t CNFSFile::Seek(int64_t iFilePosition, int iWhence)
{
  int ret = 0;
  uint64_t offset = 0;

  if (m_pFileHandle == NULL || !m_context)
    return -1;
  std::unique_lock lock(*m_context);

  ret = nfs_lseek(m_context->GetNfsContext(), m_pFileHandle, iFilePosition, iWhence, &offset);
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "{} - Error( seekpos: {}, whence: {}, fsize: {}, {})", __FUNCTION__,
              iFilePosition, iWhence, m_fileSize, nfs_get_error(m_context->GetNfsContext()));
    return -1;
  }
  return (int64_t)offset;
}

int CNFSFile::Truncate(int64_t iSize)
{
  int ret = 0;

  if (m_pFileHandle == NULL || !m_context)
    return -1;
  std::unique_lock lock(*m_context);
  DiscardReadAhead();

  struct nfs_context* const nfs{m_context->GetNfsContext()};
  ret = RepeatIfRefused(nfs, [&] { return nfs_ftruncate(nfs, m_pFileHandle, iSize); });
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "{} - Error( ftruncate: {}, fsize: {}, {})", __FUNCTION__, iSize,
              m_fileSize, nfs_get_error(m_context->GetNfsContext()));
    return -1;
  }
  return ret;
}

void CNFSFile::Close()
{
  if (m_pFileHandle != NULL && m_context)
  {
    std::unique_lock lock(*m_context);
    int ret = 0;
    CLog::Log(LOGDEBUG, "CNFSFile::Close closing file {}", m_url.GetFileName());
    DiscardReadAhead();
    // remove it from keep alive list before closing
    // so keep alive code doesn't process it anymore
    m_context->removeFromKeepAliveList(m_pFileHandle);
#ifndef LIBNFS_API_V2
    // before libnfs 6.0, the callback of a read uses the handle that nfs_close() frees, and a
    // read left to libnfs can still be answered, on a failed connection after a reconnect
    if (*m_readsLeftToLibnfs > 0)
      CLog::Log(LOGWARNING, "CNFSFile::Close: reads in flight, leaving {} open",
                m_url.GetFileName());
    else
#else
    // stopping playback waits for this, over NFSv4 for the server
    if (!m_openedForWrite)
      ret = CallWithLimit(m_context->GetNfsContext(), DISCARD_TIMEOUT,
                          [this](LimitedCall* call)
                          {
                            return nfs_close_async(m_context->GetNfsContext(), m_pFileHandle,
                                                   OnLimitedCall, call);
                          });
    else
#endif
      ret = nfs_close(m_context->GetNfsContext(), m_pFileHandle);

    if (ret < 0)
    {
      CLog::Log(LOGERROR, "Failed to close({}) - Error ({}, {})", m_url.GetFileName(), ret,
                GetAsyncError(m_context->GetNfsContext(), ret));
    }
    m_pFileHandle = NULL;
    m_fileSize = 0;
    m_wholeChunkEnd.reset();
    m_readAheadSize.reset();
    m_openedForWrite = false;
    m_readsLeftToLibnfs = std::make_shared<unsigned int>(0);
  }
  m_context.Reset();
}

//this was a bitch!
//for nfs write to work we have to write chunked
//otherwise this could crash on big files
ssize_t CNFSFile::Write(const void* lpBuf, size_t uiBufSize)
{
  size_t numberOfBytesWritten = 0;
  int writtenBytes = 0;
  size_t leftBytes = uiBufSize;

  if (m_pFileHandle == NULL || !m_context)
    return -1;

  //clamp max write chunksize to 32kb - fixme - this might be superfluous with future libnfs versions
  size_t chunkSize = m_context->GetMaxWriteChunkSize() > 32768
                         ? 32768
                         : static_cast<size_t>(m_context->GetMaxWriteChunkSize());

  std::unique_lock lock(*m_context);
  // read-ahead from before the write would give the old data
  DiscardReadAhead();

  //write as long as some bytes are left to be written
  while( leftBytes )
  {
    //the last chunk could be smalle than chunksize
    if(leftBytes < chunkSize)
    {
      chunkSize = leftBytes;//write last chunk with correct size
    }
    // a failed write leaves the position where it was, so a repeat writes the same bytes there
    struct nfs_context* const nfs{m_context->GetNfsContext()};
    const char* const data{static_cast<const char*>(lpBuf) + numberOfBytesWritten};
    writtenBytes = RepeatIfRefused(nfs,
                                   [&]
                                   {
#ifdef LIBNFS_API_V2
                                     return nfs_write(nfs, m_pFileHandle, data, chunkSize);
#else
                                     //! @bug libnfs < 2.0.0 isn't const correct
                                     return nfs_write(nfs, m_pFileHandle, chunkSize,
                                                      const_cast<char*>(data));
#endif
                                   });
    //danger - something went wrong
    if (writtenBytes < 0)
    {
      CLog::Log(LOGERROR, "Failed to pwrite({}) {}", m_url.GetFileName(),
                nfs_get_error(m_context->GetNfsContext()));
      if (numberOfBytesWritten == 0)
        return -1;

      break;
    }

    // no progress; retrying would spin forever holding the context lock
    if (writtenBytes == 0)
      break;

    //decrease left bytes
    leftBytes -= writtenBytes;
    //increase overall written bytes
    numberOfBytesWritten += writtenBytes;
  }
  //return total number of written bytes
  return numberOfBytesWritten;
}

bool CNFSFile::Delete(const CURL& url)
{
  int ret = 0;
  std::string filename;

  CNfsContextLease context = gNfsConnection.GetContext(url, filename);
  if (!context)
    return false;

  std::unique_lock lock(*context);
  ret = gNfsConnection.Call(
      url, context, lock,
      [&](struct nfs_context* nfs) { return nfs_unlink(nfs, filename.c_str()); }, false);

  if(ret != 0)
  {
    CLog::Log(LOGERROR, "{} - Error( {} )", __FUNCTION__, nfs_get_error(context->GetNfsContext()));
  }
  return (ret == 0);
}

bool CNFSFile::Rename(const CURL& url, const CURL& urlnew)
{
  int ret = 0;
  std::string strFile;

  CNfsContextLease context = gNfsConnection.GetContext(url, strFile);
  if (!context)
    return false;

  std::string strFileNew;
  std::string strDummy;
  gNfsConnection.splitUrlIntoExportAndPath(urlnew, strDummy, strFileNew);

  std::unique_lock lock(*context);
  ret = gNfsConnection.Call(
      url, context, lock, [&](struct nfs_context* nfs)
      { return nfs_rename(nfs, strFile.c_str(), strFileNew.c_str()); }, false);

  if(ret != 0)
  {
    CLog::Log(LOGERROR, "{} - Error( {} )", __FUNCTION__, nfs_get_error(context->GetNfsContext()));
  }
  return (ret == 0);
}

bool CNFSFile::OpenForWrite(const CURL& url, bool bOverWrite)
{
  int ret = 0;
  // we can't open files like nfs://file.f or nfs://server/file.f
  // if a file matches the if below return false, it can't exist on a nfs share.
  if (!IsValidFile(url.GetFileName())) return false;

  Close();
  std::string filename;

  m_context = gNfsConnection.GetContext(url, filename);
  if (!m_context)
    return false;

  if (bOverWrite)
  {
    CLog::Log(LOGWARNING, "FileNFS::OpenForWrite() called with overwriting enabled! - {}",
              filename);
  }

  // nfs_open2 handles both creation and open atomically;
  const int flags = bOverWrite ? O_CREAT | O_RDWR | O_EXCL : O_RDWR;
  const int mode = bOverWrite ? S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH : 0;

  // taken before the context lock, so that a waiting create holds up no other user of its context
  std::unique_lock createLock(nfs4CreateLock, std::defer_lock);
  if (bOverWrite && m_context->GetNfsVersion() == 4)
    createLock.lock();

  std::unique_lock lock(*m_context);
  const auto open = [&]
  { return nfs_open2(m_context->GetNfsContext(), filename.c_str(), flags, mode, &m_pFileHandle); };
  // Over NFSv4.2 a create isn't repeated: the server has made the file by then, or refused to as it
  // was there. Over NFSv4.0 it hasn't run one that it answers with NFS4ERR_DELAY, which is tried
  // again below.
  ret = bOverWrite ? open() : RepeatIfRefused(m_context->GetNfsContext(), open);

  // as when an otherwise idle context waits behind slow creates until its lease expires
  if (ClientDropped(*m_context, ret))
  {
    CLog::LogF(LOGERROR, "Unable to open file - trying again with a new context: error: '{}'",
               nfs_get_error(m_context->GetNfsContext()));

    lock.unlock();
    if (createLock.owns_lock())
      createLock.unlock();
    gNfsConnection.RetireAllContexts();
    m_context = gNfsConnection.GetContext(url, filename);
    if (!m_context)
      return false;

    if (bOverWrite && m_context->GetNfsVersion() == 4)
      createLock.lock();
    lock = std::unique_lock(*m_context);
    ret = open();
  }

  if (bOverWrite && ret == -EEXIST)
    ret = nfs_open2(m_context->GetNfsContext(), filename.c_str(), O_RDWR | O_TRUNC, 0,
                    &m_pFileHandle);

  if (ret || m_pFileHandle == NULL)
  {
    // write error to logfile
    CLog::Log(LOGERROR, "CNFSFile::Open: Unable to open file : '{}' error : '{}'", filename,
              nfs_get_error(m_context->GetNfsContext()));
    lock.unlock();
    m_context.Reset();
    return false;
  }
  lock.unlock();
  m_url=url;
  m_openedForWrite = true;

  struct __stat64 tmpBuffer = {};

  //only stat if file was not created
  if(!bOverWrite)
  {
    if(Stat(&tmpBuffer))
    {
      m_url.Reset();
      Close();
      return false;
    }
    m_fileSize = tmpBuffer.st_size;//cache filesize of this file
  }
  else//file was created - filesize is zero
  {
    m_fileSize = 0;
  }

  // We've successfully opened the file!
  return true;
}

bool CNFSFile::IsValidFile(const std::string& strFileName)
{
  if (strFileName.find('/') == std::string::npos || /* doesn't have sharename */
      StringUtils::EndsWith(strFileName, "/.") || /* not current folder */
      StringUtils::EndsWith(strFileName, "/.."))  /* not parent folder */
    return false;
  return true;
}
