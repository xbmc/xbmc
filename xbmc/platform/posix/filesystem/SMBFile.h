/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// SMBFile.h: interface for the CSMBFile class.

//

//////////////////////////////////////////////////////////////////////

#include "SMBContextPool.h"
#include "URL.h"
#include "filesystem/IFile.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#define NT_STATUS_CONNECTION_REFUSED long(0xC0000000 | 0x0236)
#define NT_STATUS_INVALID_HANDLE long(0xC0000000 | 0x0008)
#define NT_STATUS_ACCESS_DENIED long(0xC0000000 | 0x0022)
#define NT_STATUS_OBJECT_NAME_NOT_FOUND long(0xC0000000 | 0x0034)
#define NT_STATUS_INVALID_COMPUTER_NAME long(0xC0000000 | 0x0122)

struct _SMBCCTX;
typedef _SMBCCTX SMBCCTX;
struct _SMBCFILE;
typedef _SMBCFILE SMBCFILE;

/*!
 \brief Kodi's libsmbclient contexts, one for each server. Its lock is held to set libsmbclient up
 (smb.conf, and making and freeing contexts, as libsmbclient's configuration is global), and,
 where calls are made one at a time (CallsOneAtATime()), around every call.

 libsmbclient isn't thread-safe, even with a context for each thread and thread functions given
 (Samba bug 11413): a call that names a path, or sets up a session, goes through state of the
 process's that it doesn't guard, such as the talloc parent strstr_m() makes its buffers under for a
 path with characters outside ASCII, and Heimdal's random generator. So such calls are made one at a
 time, whatever their contexts (Call()), and only the reads, writes and seeks of a file already
 open, which use no more than its connection, at once (CallOnOpenFile()).
 */
class CSMB : public CCriticalSection
{
public:
  CSMB();
  ~CSMB();
  /*!
   \brief Closes every context: those without users now, those in use once their users have
   released them. Until each of the former is closed, a checkout for its server, where the server
   has no other context, waits for it, as for an idle one (CSmbContextPool::CLOSE_WAIT).
   */
  void Deinit();
  /*!
   \brief Gives calls new contexts from now on, as after the device woke from sleep, when the
   connections of those it had may have died with the network. Those in use close as their users
   release them, the others on a job for each server, as logging off a dead connection waits for its
   timeout; a checkout waits for those as Deinit() has it.
   */
  void Reset();
  /*!
   \brief Leaves a file open on its context, as one whose connection got no answer, retires the
   context, and lets go of the use of it. The file is closed as the context is, before its
   connections: on a job where that was its last use, counted as closing as Reset() has those it
   closes; else as its last user releases it.
   */
  void Abandon(CSmbContextLease context, SMBCFILE* file);
  //! \brief Closes the contexts that have been unused for long enough, on a job
  void CheckIfIdle();

  /*!
   \brief A use of a context of url's server, empty where none could be made. A server gets up to
   <network><smbmaxconnections> contexts, where libsmbclient takes calls on several threads at
   once, and one where it doesn't.
   */
  CSmbContextLease GetContext(const CURL& url);
  //! \brief The key the contexts of url's server are pooled under: its host in lower case, an IPv6
  //! address in brackets, and its port where it has one other than 445, SMB's own
  static std::string GetServerKey(const CURL& url);
  //! \brief Whether a call got no answer from its server, as where it timed out or the network
  //! couldn't reach the server, rather than the server's answer. A server that refuses or closes a
  //! connection answers, as one at its limit of sessions does.
  static bool IsConnectionError(int error);
  /*!
   \brief The most contexts a server is given: <network><smbmaxconnections> where libsmbclient
   takes calls on several threads at once, else one
   */
  static unsigned int MaxContextsPerServer();
  //! \brief The contexts url's server has
  size_t GetContexts(const CURL& url);
  //! \brief The connections the contexts of url's server hold between them
  size_t GetCachedServers(const CURL& url);
  //! \brief The most connections the contexts of url's server held at once, those being made
  //! included, since it got its first
  size_t GetMostConnections(const CURL& url);

  /*!
   \brief Runs call on context, with what a call needs held: the context's lock, the lock of the
   calls made one at a time, as every call but the reads, writes and seeks of a file already open
   is, and where all calls are (CallsOneAtATime()), this lock too. The call waits for its turn
   without its context's lock. errno is as call left it.
   */
  template<typename Function>
  void Call(CSmbContext& context, const Function& call)
  {
    MakeCall(context, CCallRef(call), false);
  }

  /*!
   \brief Runs a read, write or seek of a file already open on context, as Call() does but beside
   other calls: it uses the file's connection and nothing of the process's. Where all calls are made
   one at a time (CallsOneAtATime()), it takes its turn too.
   */
  template<typename Function>
  void CallOnOpenFile(CSmbContext& context, const Function& call)
  {
    MakeCall(context, CCallRef(call), true);
  }

  /*!
   \brief Whether libsmbclient's calls are made one at a time, whatever their context: where it has
   no thread support, and while Samba logs more than its errors, as Kodi's SMB component logging has
   it. Samba formats each message in one buffer of the process's, without a lock.
   */
  bool CallsOneAtATime() const;

  //! Whether libsmbclient may take calls on several threads at once, each on its own context, as
  //! known once a context has been asked for
  bool HasThreadSupport() const { return m_threadSupport; }

  std::string URLEncode(const std::string &value);
  std::string URLEncode(const CURL &url);

  DWORD ConvertUnixToNT(int error);
  static CURL GetResolvedUrl(const CURL& url);

private:
  class CMaintenanceJob;
  //! A call, held by reference so that making one allocates nothing
  class CCallRef
  {
  public:
    template<typename Function>
    explicit CCallRef(const Function& function)
      : m_function(std::addressof(function)),
        m_invoke([](const void* f, SMBCCTX* c) { (*static_cast<const Function*>(f))(c); })
    {
    }
    void operator()(SMBCCTX* c) const { m_invoke(m_function, c); }

  private:
    const void* m_function;
    void (*m_invoke)(const void*, SMBCCTX*);
  };
  //! Call() and CallOnOpenFile(): the latter is made beside others, unless all are made one at a time
  void MakeCall(CSmbContext& context, CCallRef call, bool onOpenFile);
  //! A read, write or seek made beside other calls has ended
  void EndCallBeside();
  void CloseIdleContexts();
  //! Closes the contexts CSmbContextPool::RetireAll(true) handed back, one at a time, reporting each
  //! closed to the pool
  void CloseRetired(std::vector<std::shared_ptr<CSmbContext>> contexts);
  //! Closes contexts as CloseRetired() does, on a job of their own where there is a job manager
  void CloseRetiredOnJob(std::vector<std::shared_ptr<CSmbContext>> contexts);
  std::shared_ptr<CSmbContext> NewContext(const std::string& key);
  //! Whether context's server takes it, as a session of its own, on url's share; where not, error
  //! is set to the call's errno
  bool TakesSession(CSmbContext& context, const CURL& url, int* error = nullptr);
  void FreeContext(SMBCCTX* context);
  void WriteConfig(const std::string& home);

  CSmbContextPool m_pool;
  //! The contexts set up and not yet freed, under the lock. libsmbclient sets itself up, reading
  //! smb.conf, as the first is made, and tears that down as the last is freed.
  unsigned int m_contexts = 0;
  //! Contexts that failed to set up, freed once none is, under the lock
  std::vector<SMBCCTX*> m_failedContexts;
  std::atomic<bool> m_threadSupport{false};
  //! The contexts set up to log more than Samba's errors, and the level the last one made set, as
  //! Samba keeps one for the process
  std::atomic<unsigned int> m_loggingContexts{0};
  std::atomic<int> m_sambaLogLevel{0};
  //! A maintenance job, which closes idle contexts, is queued or running
  std::atomic<bool> m_maintenancePending{false};
  //! Held around each call made one at a time, every call but a read, write or seek made beside
  //! others, and as a context is made or freed, but for the close of its connections; taken after
  //! this lock and the call's context's lock where those are held, and waited for without the
  //! context's lock
  std::mutex m_callsLock;
  //! The reads, writes and seeks being made beside other calls, and the closes of the connections of
  //! contexts being freed, which a context made to log more than errors waits for (NewContext()), as
  //! Samba formats what it logs in one buffer of the process's
  std::atomic<unsigned int> m_callsBeside{0};
  std::mutex m_besideLock;
  //! The waits on m_besideEnded, changed under m_besideLock
  std::atomic<unsigned int> m_besideWaiters{0};
  //! Signalled, under m_besideLock, as the last of those ends where m_besideWaiters is not zero
  std::condition_variable m_besideEnded;
  static bool IsFirstInit;
};

extern CSMB smb;

namespace XFILE
{
namespace SMBFileRecovery
{
class ISMBFileOperations
{
public:
  virtual ~ISMBFileOperations() = default;

  //! A use of a context of url's server, for a call, or for as long as a file is open on it
  virtual CSmbContextLease GetContext(const CURL& url) = 0;
  virtual CURL Resolve(const CURL& url) = 0;
  virtual std::string URLEncode(const CURL& url) = 0;

  // Calls on a context, which take its lock. A file is used on the context it was opened on.
  virtual SMBCFILE* Open(CSmbContext& context, const std::string& path, int flags) = 0;
  virtual SMBCFILE* Create(CSmbContext& context, const std::string& path) = 0;
  virtual int Close(CSmbContext& context, SMBCFILE* file) = 0;
  virtual ssize_t Read(CSmbContext& context, SMBCFILE* file, void* buffer, size_t size) = 0;
  virtual ssize_t Write(CSmbContext& context, SMBCFILE* file, const void* buffer, size_t size) = 0;
  virtual int64_t Seek(CSmbContext& context, SMBCFILE* file, int64_t offset, int whence) = 0;
  virtual int Stat(CSmbContext& context, const std::string& path, struct stat* buffer) = 0;
  virtual int FStat(CSmbContext& context, SMBCFILE* file, struct stat* buffer) = 0;
  virtual int Unlink(CSmbContext& context, const std::string& path) = 0;
  virtual int Rename(CSmbContext& context, const std::string& from, const std::string& to) = 0;

  /*!
   \brief Lets go of a file without closing it, with the use of the context it is open on: the
   context is retired, and closes with the file once its last user lets go of it, on a job where
   that is this use. For a file whose connection got no answer, which closing would wait on for
   libsmbclient's timeout twice: for the CLOSE, and, as libsmbclient then drops the connection, for
   its TREE_DISCONNECT.
   */
  virtual void Abandon(CSmbContextLease context, SMBCFILE* file) = 0;
  //! How long a file left so is reopened again while its server doesn't answer
  virtual std::chrono::milliseconds AnswerWait() = 0;
};

constexpr bool IsReconnectableReadError(int error) noexcept
{
  switch (error)
  {
#ifdef ENETRESET
    case ENETRESET:
#endif
    case ECONNRESET:
    case ECONNABORTED:
    case ENOTCONN:
    case EPIPE:
    case ETIMEDOUT:
      return true;
    default:
      return false;
  }
}

constexpr bool IsValidEof(int64_t offset, int64_t fileSize) noexcept
{
  return offset >= fileSize;
}
} // namespace SMBFileRecovery

class CSMBFile : public IFile
{
public:
  CSMBFile();
  ~CSMBFile() override;
  void Close() override;
  int64_t Seek(int64_t iFilePosition, int iWhence = SEEK_SET) override;
  ssize_t Read(void* lpBuf, size_t uiBufSize) override;
  bool Open(const CURL& url) override;
  bool Exists(const CURL& url) override;
  int Stat(const CURL& url, struct __stat64* buffer) override;
  int Stat(struct __stat64* buffer) override;
  int Truncate(int64_t size) override;
  int64_t GetLength() override;
  int64_t GetPosition() override;
  ssize_t Write(const void* lpBuf, size_t uiBufSize) override;

  bool OpenForWrite(const CURL& url, bool bOverWrite = false) override;
  bool Delete(const CURL& url) override;
  bool Rename(const CURL& url, const CURL& urlnew) override;
  int GetChunkSize() override;
  int IoControl(IOControl request, void* param) override;

protected:
  explicit CSMBFile(SMBFileRecovery::ISMBFileOperations& fileOperations);
  CURL m_url;
  bool IsValidFile(const std::string& strFileName);
  std::string GetAuthenticatedPath(const CURL &url);
  int64_t m_fileSize;
  SMBCFILE* m_file{nullptr};
  bool m_allowRetry;

private:
  bool CanAttemptRecoveryLocked();
  bool BeginRecoveryAttemptLocked();
  void ResetRecoveryStateLocked();
  //! Lets go of the file's context once it can't be read any more, as after a recovery that failed.
  //! Takes lock, held by the caller, again where it was let go of.
  void ReleaseContextIfDone(std::unique_lock<CCriticalSection>& lock);
  bool ReopenAtPositionLocked(int64_t offset,
                              int whence,
                              const std::string& reopenPath,
                              int64_t& resolvedPosition);
  //! Lets go of file, which failed with error, and was taken off the file. Where error is no answer
  //! (CSMB::IsConnectionError()), it is left to its context to close (Abandon()), with the context.
  void LetGoOfFailedFileLocked(SMBCFILE* file, int error);
  //! Whether a reopen that failed with error is tried again
  bool MayRetryReopenLocked(int error) const;
  //! Whether a reopen that failed with error is tried again, attempts spent or not, as until
  //! m_answerDeadline after the file was left to its context: where it got no answer, or one worth
  //! a reconnect, as a tunnel or forward that takes the connection gives while it can't reach the
  //! server
  bool AwaitingAnswerLocked(int error) const;
  //! The wait before the next attempt to reopen
  std::chrono::milliseconds RecoveryBackoffLocked() const;

  SMBFileRecovery::ISMBFileOperations& m_fileOperations;
  //! Guards the file's state. Taken before a context's lock, never after it.
  CCriticalSection m_lock;
  //! The context m_file is open on, kept while a reopen is due
  CSmbContextLease m_context;
  bool m_reopenEnabled{false};
  bool m_reopenOnNextRead{false};
  int64_t m_readPosition{0};
  uint64_t m_positionGeneration{0};
  uint64_t m_reopenInProgressGeneration{0};
  unsigned int m_recoveryAttempts{0};
  int m_lastRecoveryError{0};
  //! Until when a reopen that gets no answer is tried again, set as a file is first left to its
  //! context in a recovery: the server may answer once the network is back, as after the device woke
  std::chrono::steady_clock::time_point m_answerDeadline{};
};
}
