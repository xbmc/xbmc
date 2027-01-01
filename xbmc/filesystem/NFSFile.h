/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// FileNFS.h: interface for the CNFSFile class.

#include "IFile.h"
#include "URL.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct nfs_context;
struct nfsfh;
struct nfs_stat_64;

class CNfsContextPool;

// One mounted nfs_context. Lock it around every libnfs call on GetNfsContext().
class CNfsContext : public CCriticalSection
{
public:
  CNfsContext(std::string key,
              std::string resolvedHostName,
              std::string exportPath,
              struct nfs_context* pNfsContext);
  ~CNfsContext();
  CNfsContext(const CNfsContext&) = delete;
  CNfsContext& operator=(const CNfsContext&) = delete;

  // Whether a call that gave this result has failed as the server didn't answer it, with libnfs 6.0
  // and later. Called under the same lock as the call.
  bool IsUnanswered(ssize_t result) const;

  // Whether to make a call again that gave this result, as the server didn't answer it and the
  // thread has a CWaitForServer. Gives up the lock for a second first.
  bool CallAgain(std::unique_lock<CNfsContext>& lock, ssize_t result);

  // Also has libnfs connect again if a call timed out, as the connection can be dead without notice.
  void unlock();

  struct nfs_context* GetNfsContext() const { return m_pNfsContext; }
  const std::string& GetConnectedIp() const { return m_resolvedHostName; }
  const std::string& GetConnectedExport() const { return m_exportPath; }
  uint64_t GetMaxReadChunkSize() const { return m_readChunkSize; }
  uint64_t GetMaxWriteChunkSize() const { return m_writeChunkSize; }
  int GetNfsVersion() const { return m_nfsVersion; }

  // Has libnfs connect again and send the calls in flight again, for a connection that can be dead
  // without notice, as when a router has dropped it. Returns false while it still connects. Called
  // with the context lock held.
  bool Reconnect();

  // The keep alive list may only be changed while holding the context lock.
  //adds the filehandle to the keep alive list or resets
  //the timeout for this filehandle if already in list
  //answeredAt: when the connection last worked, if the read this follows got data. A connection isn't
  //kept for reads that fail
  void resetKeepAlive(
      struct nfsfh* pFileHandle,
      std::optional<std::chrono::time_point<std::chrono::steady_clock>> answeredAt,
      std::chrono::time_point<std::chrono::steady_clock> now = std::chrono::steady_clock::now());
  //removes file handle from keep alive list
  void removeFromKeepAliveList(struct nfsfh* pFileHandle);

private:
  friend class CNfsConnection;
  friend class CNfsContextPool;

  enum class MountState
  {
    NONE,
    MOUNTED,
    FAILED
  };

  void Touch(std::chrono::time_point<std::chrono::steady_clock> now);
  bool IsExpired(std::chrono::time_point<std::chrono::steady_clock> now,
                 std::chrono::steady_clock::duration timeout) const;
  // Whether no read succeeded on it for CONTEXT_TIMEOUT. Other calls don't count, as they go on
  // failing on a lost NFSv4 connection, which libnfs before 6.0 doesn't make again.
  bool IsStale(std::chrono::time_point<std::chrono::steady_clock> now) const;
  std::vector<struct nfsfh*> GetDueKeepAlives(
      std::chrono::time_point<std::chrono::steady_clock> now) const;

  const std::string m_key; // key in CNfsContextPool
  const std::string m_resolvedHostName;
  const std::string m_exportPath;
  struct nfs_context* const m_pNfsContext;

  // written while mounting, under the context lock
  MountState m_mountState = MountState::NONE;
  uint64_t m_readChunkSize = 0;
  uint64_t m_writeChunkSize = 0;
  int m_nfsVersion = 3;
  uint64_t m_timedOutCalls = 0; // when the connection last worked, under the context lock

  // guarded by the pool's lock
  unsigned int m_users = 0;
  bool m_retired = false;

  mutable CCriticalSection m_stateLock; // guards the members below, never held across I/O
  std::chrono::time_point<std::chrono::steady_clock> m_lastUsed;
  std::chrono::time_point<std::chrono::steady_clock> m_lastRead; // or when it was created
  std::map<struct nfsfh*, std::chrono::time_point<std::chrono::steady_clock>> m_keepAliveTimeouts;
};

// One use of a context, by an open file or for a single call. The context is not expired while
// it has users.
class CNfsContextLease
{
public:
  CNfsContextLease() = default;
  CNfsContextLease(CNfsContextPool& pool, std::shared_ptr<CNfsContext> context);
  ~CNfsContextLease();
  CNfsContextLease(CNfsContextLease&& other) noexcept;
  CNfsContextLease& operator=(CNfsContextLease&& other) noexcept;
  CNfsContextLease(const CNfsContextLease&) = delete;
  CNfsContextLease& operator=(const CNfsContextLease&) = delete;

  void Reset();
  explicit operator bool() const { return m_context != nullptr; }
  CNfsContext& operator*() const { return *m_context; }
  CNfsContext* operator->() const { return m_context.get(); }

private:
  CNfsContextPool* m_pool = nullptr;
  std::shared_ptr<CNfsContext> m_context;
};

// The contexts of each export and their users. Its lock is never held across network I/O or
// while waiting for a context lock; it may be taken while holding a context lock.
class CNfsContextPool
{
public:
  using Factory = std::function<std::shared_ptr<CNfsContext>()>;
  using TimePoint = std::chrono::time_point<std::chrono::steady_clock>;

  // Takes a use of a context for key: one without users, else a new one from create(), called
  // under the pool lock, while key has fewer than maxContexts, else the one with fewest users.
  // Stale contexts without users are replaced.
  CNfsContextLease Checkout(const std::string& key,
                            unsigned int maxContexts,
                            const Factory& create,
                            TimePoint now = std::chrono::steady_clock::now());

  // Stops handing context out. It is dropped once its last user releases it.
  void Retire(const CNfsContext& context);
  void RetireAll();

  // Removes the contexts without users that have expired, or every one without users if all.
  // An export's first context expires after CONTEXT_TIMEOUT, its others after IDLE_TIMEOUT.
  std::vector<std::shared_ptr<CNfsContext>> TakeUnused(TimePoint now, bool all);

  // Contexts, retired ones included, with a keep alive due.
  std::vector<std::shared_ptr<CNfsContext>> GetKeepAlivesDue(TimePoint now) const;

private:
  friend class CNfsContextLease;
  void Release(CNfsContext& context);

  mutable CCriticalSection m_lock;
  // host + export -> contexts, oldest first
  std::map<std::string, std::vector<std::shared_ptr<CNfsContext>>> m_contexts;
  std::vector<std::shared_ptr<CNfsContext>> m_retired; // until their last user leaves
};

class CNfsConnection
{
public:
  CNfsConnection();
  ~CNfsConnection();
  // returns the mounted context to use for url and the path relative to its export
  CNfsContextLease GetContext(const CURL& url, std::string& relativePath);
  // no longer hands context out, its users keep it until they release it
  void RetireContext(const CNfsContext& context);
  // the same for every context, as a server that restarts drops the clients of all of them
  void RetireAllContexts();
  // Runs call on context, which lock holds. If the server has dropped the context's NFSv4 client or
  // session, runs it once more on a new context for url, which context and lock then hold. Over
  // NFSv4.2, a call whose answer was lost with the connection has run on the server, but fails. It is
  // run again too, unless canRunTwice is false, as for a delete: that would fail, or hit a new file of
  // the same name. In a thread with a CWaitForServer, a call that can run twice also waits for the
  // server.
  int Call(const CURL& url,
           CNfsContextLease& context,
           std::unique_lock<CNfsContext>& lock,
           const std::function<int(struct nfs_context*)>& call,
           bool canRunTwice = true);
  std::list<std::string> GetExportList(const CURL &url);
  //this functions splits the url into the exportpath (feed to mount) and the rest of the path
  //relative to the mounted export
  bool splitUrlIntoExportAndPath(const CURL& url, std::string &exportPath, std::string &relativePath, std::list<std::string> &exportList);
  bool splitUrlIntoExportAndPath(const CURL& url, std::string &exportPath, std::string &relativePath);

  //stats url on a pooled context of its export, which can be another one than the caller's
  //needed for getting intervolume symlinks to work
  int stat(const CURL& url, nfs_stat_64* statbuff);

  void AddActiveConnection();
  void AddIdleConnection();
  void CheckIfIdle();
  void Deinit();

private:
  class CMaintenanceJob;

  CNfsContextPool m_pool;
  std::atomic<bool> m_maintenancePending{false};

  // Guards the members below. Never held across network I/O or while waiting for a context
  // lock; it may be taken while holding a context lock.
  CCriticalSection m_lock;
  int m_OpenConnections = 0; //number of open connections
  std::chrono::time_point<std::chrono::steady_clock> m_IdleTimeout;
  std::map<std::string, std::list<std::string>> m_exportLists; // lower case host -> exports

  void mount(CNfsContext& context, const std::string& hostName);
  static std::string resolveHost(const CURL& url); //resolve hostname by dnslookup
  static bool keepAlive(CNfsContext& context, struct nfsfh* _pFileHandle);
  // returns the NFS version the context will use
  static int setOptions(struct nfs_context* context);
};

extern CNfsConnection gNfsConnection;

namespace XFILE
{
  class CNFSFile : public IFile
  {
  public:
    CNFSFile();
    ~CNFSFile() override;
    void Close() override;
    int64_t Seek(int64_t iFilePosition, int iWhence = SEEK_SET) override;
    ssize_t Read(void* lpBuf, size_t uiBufSize) override;
    bool Open(const CURL& url) override;
    bool Exists(const CURL& url) override;
    int Stat(const CURL& url, struct __stat64* buffer) override;
    int Stat(struct __stat64* buffer) override;
    int64_t GetLength() override;
    int64_t GetPosition() override;
    ssize_t Write(const void* lpBuf, size_t uiBufSize) override;
    int Truncate(int64_t iSize) override;

    //implement iocontrol for seek_possible for preventing the stat in File class for
    //getting this info ...
    int IoControl(IOControl request, void* param) override
    {
      return request == IOControl::SEEK_POSSIBLE ? 1 : -1;
    }
    int GetChunkSize() override;

    bool OpenForWrite(const CURL& url, bool bOverWrite = false) override;
    bool Delete(const CURL& url) override;
    bool Rename(const CURL& url, const CURL& urlnew) override;
  protected:
    CURL m_url;
    bool IsValidFile(const std::string& strFileName);
    int64_t m_fileSize = 0;
    struct nfsfh *m_pFileHandle;
    CNfsContextLease m_context;

  private:
    struct ReadAheadSlot;

    // Set with libnfs 6.0 and later, which don't time out a call whose answer stops half way.
    struct ReadLimit
    {
      // when libnfs connects again and sends the reads in flight again, once for a read
      std::optional<std::chrono::steady_clock::time_point> reconnect;
      std::optional<std::chrono::steady_clock::time_point> deadline;
    };

    // for reads in flight that are no longer wanted
    static constexpr std::chrono::seconds DISCARD_TIMEOUT{1};

    // Read() for one try, with the context lock held, as for the read-ahead members below.
    ssize_t ReadOnce(void* lpBuf, size_t uiBufSize);
    void FillReadAhead(uint64_t position);
    ssize_t ReadFromReadAhead(uint64_t position,
                              void* lpBuf,
                              size_t uiBufSize,
                              ReadLimit& limit,
                              std::optional<std::chrono::steady_clock::time_point>& answeredAt);
    // nfs_read() with a limit
    ssize_t ReadUntil(uint64_t position, void* lpBuf, size_t uiBufSize, ReadLimit& limit);
    bool WaitForAnswer(const ReadAheadSlot& slot, ReadLimit& limit);
    void LeaveToLibnfs(std::unique_ptr<ReadAheadSlot> slot);
    void DiscardReadAhead(
        std::optional<std::chrono::steady_clock::time_point> deadline = std::nullopt);
    static void OnReadAhead(int err, struct nfs_context* nfs, void* data, void* privateData);

    // reads in flight ahead of the position, in file order
    std::deque<std::unique_ptr<ReadAheadSlot>> m_readAhead;
    // their size, once the server has given less than a chunk for one
    std::optional<uint64_t> m_readAheadSize;
    // where the last read of a whole chunk ended
    std::optional<uint64_t> m_wholeChunkEnd;
    bool m_openedForWrite{false};
    // reads left to libnfs that it hasn't answered or failed yet, as on a failed connection
    std::shared_ptr<unsigned int> m_readsLeftToLibnfs{std::make_shared<unsigned int>(0)};
  };
}

