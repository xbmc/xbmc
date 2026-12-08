/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/Condition.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct _SMBCCTX;
typedef _SMBCCTX SMBCCTX;

class CSmbContextPool;

/*!
 \brief One libsmbclient context, with a session of its own on each share of its server it reaches.
 A context takes one call at a time: lock it around every call on Get().
 */
class CSmbContext : public CCriticalSection
{
public:
  using Free = std::function<void(SMBCCTX*)>;

  //! \param free frees context once this is destroyed, if given
  CSmbContext(std::string key, SMBCCTX* context, Free free = {});
  ~CSmbContext();
  CSmbContext(const CSmbContext&) = delete;
  CSmbContext& operator=(const CSmbContext&) = delete;

  SMBCCTX* Get() const { return m_context; }
  //! The server it is for, as CSmbContextPool knows it
  const std::string& GetKey() const { return m_key; }
  //! Whether the pool has stopped handing it out
  bool IsRetired() const { return m_retired; }
  //! Whether it was made while its server had others, rather than as its first
  bool IsExtra() const { return m_extra; }

private:
  friend class CSmbContextPool;

  const std::string m_key;
  SMBCCTX* const m_context;
  const Free m_free;

  // guarded by the pool's lock
  unsigned int m_users = 0;
  std::chrono::steady_clock::time_point m_lastUsed;
  std::atomic<bool> m_retired{false};
  bool m_extra = false;
  //! An extra context is handed out only once its server has taken it
  bool m_confirmed = true;
};

/*!
 \brief One use of a context: by an open file for as long as it is open, else for a single call or
 listing. A context is not closed while it has users.
 */
class CSmbContextLease
{
public:
  CSmbContextLease() = default;
  CSmbContextLease(CSmbContextPool& pool, std::shared_ptr<CSmbContext> context);
  ~CSmbContextLease();
  CSmbContextLease(CSmbContextLease&& other) noexcept;
  CSmbContextLease& operator=(CSmbContextLease&& other) noexcept;
  CSmbContextLease(const CSmbContextLease&) = delete;
  CSmbContextLease& operator=(const CSmbContextLease&) = delete;

  void Reset();
  explicit operator bool() const { return m_context != nullptr; }
  CSmbContext& operator*() const { return *m_context; }
  CSmbContext* operator->() const { return m_context.get(); }

private:
  friend class CSmbContextPool;

  CSmbContextPool* m_pool = nullptr;
  std::shared_ptr<CSmbContext> m_context;
};

/*!
 \brief The contexts of each server and their users. Its lock is never held across a call on a
 context, nor while waiting for a context's lock.
 */
class CSmbContextPool
{
public:
  using Factory = std::function<std::shared_ptr<CSmbContext>()>;
  using TimePoint = std::chrono::steady_clock::time_point;

  //! How long a server's first context is kept once unused
  static constexpr std::chrono::seconds FIRST_CONTEXT_TIMEOUT{60};
  //! How long its other contexts are kept once unused
  static constexpr std::chrono::seconds OTHER_CONTEXT_TIMEOUT{30};
  //! How long a checkout waits for its server's last context to close, as the idle job closes it.
  //! A close that takes longer, as to a server that stalls, isn't waited for: the UI thread may be
  //! the one waiting, and a server that takes one session at a time may then refuse the new one, as
  //! it would any over its limit.
  static constexpr std::chrono::seconds CLOSE_WAIT{2};

  /*!
   \brief Takes a use of a context of a server: one without users, else a new one from create(),
   or the least used where create() makes none,
   called with the pool's lock held, while the server has fewer than maxContexts, or than it took
   before it Refused() one, else the one with the fewest users, whose calls then take turns. An
   extra context, one made while its server had others, goes to no other call until Confirm().
   \return the use, empty where create() made none
   */
  CSmbContextLease Checkout(const std::string& key,
                            unsigned int maxContexts,
                            const Factory& create);

  //! \brief Stops handing a context out. It is closed once its last user releases it.
  void Retire(const CSmbContext& context);
  /*!
   \brief Retires every context. Those in use are closed as their last users release them.
   \param countClosing where true, each context handed back is counted as closing, as
   TakeOneUnused() counts one, until the caller reports it Closed(): meanwhile a checkout for a
   server left with no contexts waits for them, up to CLOSE_WAIT
   \return those without users, taken out as the others are retired, for the caller to close
   */
  std::vector<std::shared_ptr<CSmbContext>> RetireAll(bool countClosing = false);
  /*!
   \brief Retires the lease's context and lets go of the lease's use of it.
   \return the context, where that was its last use, for the caller to close, counted as closing
   until the caller reports it Closed(), as RetireAll(true) counts those it hands back; else empty,
   and the context is closed as its last user releases it
   */
  std::shared_ptr<CSmbContext> RetireAndRelease(CSmbContextLease lease);

  /*!
   \brief Retires a context its server wouldn't take, as a server does that limits its sessions,
   and gives the server no more contexts than it has left, until it has none. The caller holds a
   use of the context.
   */
  void Refused(const CSmbContext& context);

  //! \brief Lets an extra context, which its server has taken, go to other calls too
  void Confirm(CSmbContext& context);

  //! \brief A use of the context of a server that goes to other calls with the fewest users, if any
  //! \param preferred where given, the least used of the contexts it picks, if any, rather than
  //! of all; called with the pool's lock held
  CSmbContextLease ShareConfirmed(const std::string& key,
                                  const std::function<bool(const CSmbContext&)>& preferred = {});

  //! \brief The contexts a server has
  size_t Count(const std::string& key) const;

  /*!
   \brief Takes out the contexts without users that were last used longer ago than their timeout,
   or every context without users if all, for the caller to close
   */
  std::vector<std::shared_ptr<CSmbContext>> TakeUnused(TimePoint now, bool all);
  /*!
   \brief Takes out one context TakeUnused(now, false) would take, if any, for the caller to close
   and then report Closed(). Until then, a checkout for its server, where the server has no other
   context, waits for it, up to CLOSE_WAIT: a server that takes one session at a time would refuse
   a new one while the old one logs off.
   */
  std::shared_ptr<CSmbContext> TakeOneUnused(TimePoint now);
  //! \brief A context of key's that TakeOneUnused() or RetireAll(true) took out has been closed
  void Closed(const std::string& key);
  //! \brief The checkouts waiting for a context to close, as tests wait for
  size_t WaitingForClose() const;

  /*!
   \brief Whether TakeUnused() would find a context to take. It doesn't wait for the pool's lock,
   which a checkout holds while it makes a context, and says no while that is held.
   */
  bool HasExpired(TimePoint now) const;

private:
  friend class CSmbContextLease;
  //! A lease lets go of its context, and of its reference to it under m_lock, so that a context
  //! taken for unused from then on, as by RetireAll(), is held by its taker alone
  void Release(std::shared_ptr<CSmbContext> lease);
  //! The confirmed context with the fewest users, the oldest of those with as few, if any
  static std::shared_ptr<CSmbContext> LeastUsedConfirmed(
      const std::vector<std::shared_ptr<CSmbContext>>& contexts);

  mutable CCriticalSection m_lock;
  // server -> contexts, oldest first
  std::map<std::string, std::vector<std::shared_ptr<CSmbContext>>> m_contexts;
  // server -> its contexts TakeOneUnused() or RetireAll(true) took out that aren't closed yet
  std::map<std::string, unsigned int> m_closing;
  size_t m_waitingForClose = 0;
  XbmcThreads::ConditionVariable m_closed;
  // server -> the most contexts it takes, where it refused one
  std::map<std::string, unsigned int> m_limits;
  std::vector<std::shared_ptr<CSmbContext>> m_retired; // until their last user leaves
};
