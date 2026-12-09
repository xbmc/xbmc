/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SMBContextPool.h"

#include <algorithm>
#include <iterator>
#include <mutex>
#include <utility>

CSmbContext::CSmbContext(std::string key, SMBCCTX* context, Free free)
  : m_key(std::move(key)),
    m_context(context),
    m_free(std::move(free)),
    m_lastUsed(std::chrono::steady_clock::now())
{
}

CSmbContext::~CSmbContext()
{
  if (m_context && m_free)
    m_free(m_context);
}

CSmbContextLease::CSmbContextLease(CSmbContextPool& pool, std::shared_ptr<CSmbContext> context)
  : m_pool(&pool),
    m_context(std::move(context))
{
}

CSmbContextLease::~CSmbContextLease()
{
  Reset();
}

CSmbContextLease::CSmbContextLease(CSmbContextLease&& other) noexcept
  : m_pool(other.m_pool),
    m_context(std::move(other.m_context))
{
}

CSmbContextLease& CSmbContextLease::operator=(CSmbContextLease&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_pool = other.m_pool;
    m_context = std::move(other.m_context);
  }
  return *this;
}

void CSmbContextLease::Reset()
{
  if (m_context)
    m_pool->Release(std::move(m_context));
}

CSmbContextLease CSmbContextPool::Checkout(const std::string& key,
                                           unsigned int maxContexts,
                                           const Factory& create)
{
  std::unique_lock lock(m_lock);

  // A server that takes one session at a time would refuse a new one while its last context logs
  // off. The wait lets go of the pool's lock.
  if (!m_contexts.contains(key) && m_closing.contains(key))
  {
    ++m_waitingForClose;
    m_closed.wait(m_lock, CLOSE_WAIT, [this, &key] { return !m_closing.contains(key); });
    --m_waitingForClose;
  }

  auto& contexts = m_contexts[key];
  if (const auto limit = m_limits.find(key); limit != m_limits.end())
    maxContexts = std::min(maxContexts, limit->second);
  std::shared_ptr<CSmbContext> context;
  const std::shared_ptr<CSmbContext> leastUsed = LeastUsedConfirmed(contexts);
  if (leastUsed && (leastUsed->m_users == 0 || contexts.size() >= maxContexts))
  {
    context = leastUsed;
  }
  else if (contexts.size() < maxContexts)
  {
    context = create();
    if (context)
    {
      context->m_extra = !contexts.empty();
      context->m_confirmed = !context->m_extra;
      contexts.push_back(context);
    }
    // where another can't be made, the server's own takes the call
    else if (leastUsed)
    {
      context = leastUsed;
    }
    else
    {
      if (contexts.empty())
        m_contexts.erase(key);
      return {};
    }
  }
  else
  {
    // at its limit with none confirmed: the least used, rather than none
    context = *std::ranges::min_element(contexts, {},
                                        [](const auto& candidate) { return candidate->m_users; });
  }

  context->m_users++;
  context->m_lastUsed = std::chrono::steady_clock::now();
  return CSmbContextLease(*this, std::move(context));
}

void CSmbContextPool::Release(std::shared_ptr<CSmbContext> lease)
{
  std::shared_ptr<CSmbContext> retired; // closed after m_lock is released
  std::unique_lock lock(m_lock);

  // The lease's reference goes now, under m_lock, never the last: a context with users is in
  // m_contexts or m_retired. A context taken for unused once it has none, as RetireAll(true) may
  // take it, then closes as its taker lets go of it, before the taker reports it closed (Closed()),
  // not as the lease would after.
  CSmbContext& context = *lease;
  lease.reset();
  // the time it is kept unused for runs from its last use
  context.m_lastUsed = std::chrono::steady_clock::now();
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

void CSmbContextPool::Retire(const CSmbContext& context)
{
  std::shared_ptr<CSmbContext> unused; // closed after m_lock is released
  std::unique_lock lock(m_lock);

  const auto entry = m_contexts.find(context.m_key);
  if (entry == m_contexts.end())
    return;

  auto& contexts = entry->second;
  const auto it = std::ranges::find_if(contexts, [&context](const auto& candidate)
                                       { return candidate.get() == &context; });
  if (it == contexts.end())
    return; // already retired

  (*it)->m_retired = true;
  if (context.m_users > 0)
    m_retired.push_back(std::move(*it));
  else
    unused = std::move(*it);
  contexts.erase(it);
  if (contexts.empty())
  {
    m_limits.erase(entry->first);
    m_contexts.erase(entry);
  }
}

void CSmbContextPool::Refused(const CSmbContext& context)
{
  std::unique_lock lock(m_lock);
  const auto entry = m_contexts.find(context.m_key);
  if (entry == m_contexts.end())
    return;
  // One retired meanwhile, as by RetireAll(), says nothing of the contexts its server has now
  if (std::ranges::find_if(entry->second, [&context](const auto& candidate)
                           { return candidate.get() == &context; }) == entry->second.end())
    return;
  const auto others = std::ranges::count_if(entry->second, [&context](const auto& candidate)
                                            { return candidate.get() != &context; });

  // The lock is recursive, and the caller's use keeps the context from being closed in there
  Retire(context);
  if (others > 0)
    m_limits[context.m_key] = static_cast<unsigned int>(others);
}

void CSmbContextPool::Confirm(CSmbContext& context)
{
  std::unique_lock lock(m_lock);
  context.m_confirmed = true;
}

CSmbContextLease CSmbContextPool::ShareConfirmed(
    const std::string& key, const std::function<bool(const CSmbContext&)>& preferred)
{
  std::unique_lock lock(m_lock);
  const auto entry = m_contexts.find(key);
  if (entry == m_contexts.end())
    return {};
  std::shared_ptr<CSmbContext> context;
  if (preferred)
  {
    std::vector<std::shared_ptr<CSmbContext>> picked;
    std::ranges::copy_if(entry->second, std::back_inserter(picked),
                         [&preferred](const auto& candidate) { return preferred(*candidate); });
    context = LeastUsedConfirmed(picked);
  }
  if (!context)
    context = LeastUsedConfirmed(entry->second);
  if (!context)
    return {};
  context->m_users++;
  context->m_lastUsed = std::chrono::steady_clock::now();
  return CSmbContextLease(*this, std::move(context));
}

size_t CSmbContextPool::Count(const std::string& key) const
{
  std::unique_lock lock(m_lock);
  const auto entry = m_contexts.find(key);
  return entry == m_contexts.end() ? 0 : entry->second.size();
}

std::shared_ptr<CSmbContext> CSmbContextPool::LeastUsedConfirmed(
    const std::vector<std::shared_ptr<CSmbContext>>& contexts)
{
  std::shared_ptr<CSmbContext> leastUsed;
  for (const auto& candidate : contexts)
  {
    if (candidate->m_confirmed && (!leastUsed || candidate->m_users < leastUsed->m_users))
      leastUsed = candidate;
  }
  return leastUsed;
}

std::vector<std::shared_ptr<CSmbContext>> CSmbContextPool::RetireAll(bool countClosing)
{
  // closed by the caller, after m_lock is released
  std::vector<std::shared_ptr<CSmbContext>> unused;
  decltype(m_contexts) contexts;
  std::unique_lock lock(m_lock);
  contexts.swap(m_contexts);
  m_limits.clear();

  for (auto& entry : contexts)
  {
    for (auto& context : entry.second)
    {
      context->m_retired = true;
      if (context->m_users > 0)
      {
        m_retired.push_back(std::move(context));
      }
      else
      {
        if (countClosing)
          ++m_closing[entry.first];
        unused.push_back(std::move(context));
      }
    }
  }
  return unused;
}

std::shared_ptr<CSmbContext> CSmbContextPool::RetireAndRelease(CSmbContextLease lease)
{
  std::unique_lock lock(m_lock);
  std::shared_ptr<CSmbContext> context = std::move(lease.m_context);
  if (!context)
    return {};

  // The lock is recursive, and the lease's use keeps the context from being closed in there
  Retire(*context);
  if (--context->m_users > 0)
  {
    // closed as its last user releases it, from m_retired: this reference goes under m_lock, as a
    // lease's does (Release())
    context.reset();
    return {};
  }
  std::erase(m_retired, context);
  ++m_closing[context->GetKey()];
  return context;
}

bool CSmbContextPool::HasExpired(TimePoint now) const
{
  std::unique_lock lock(m_lock, std::try_to_lock);
  if (!lock.owns_lock())
    return false;

  for (const auto& entry : m_contexts)
  {
    const auto& contexts = entry.second;
    for (auto it = contexts.begin(); it != contexts.end(); ++it)
    {
      const auto timeout = it == contexts.begin() ? FIRST_CONTEXT_TIMEOUT : OTHER_CONTEXT_TIMEOUT;
      if ((*it)->m_users == 0 && now - (*it)->m_lastUsed > timeout)
        return true;
    }
  }
  return false;
}

void CSmbContextPool::Closed(const std::string& key)
{
  {
    std::unique_lock lock(m_lock);
    const auto closing = m_closing.find(key);
    if (closing != m_closing.end() && --closing->second == 0)
      m_closing.erase(closing);
  }
  m_closed.notifyAll();
}

size_t CSmbContextPool::WaitingForClose() const
{
  std::unique_lock lock(m_lock);
  return m_waitingForClose;
}

std::shared_ptr<CSmbContext> CSmbContextPool::TakeOneUnused(TimePoint now)
{
  std::unique_lock lock(m_lock);

  for (auto entry = m_contexts.begin(); entry != m_contexts.end(); ++entry)
  {
    auto& contexts = entry->second;
    for (auto it = contexts.begin(); it != contexts.end(); ++it)
    {
      const auto timeout = it == contexts.begin() ? FIRST_CONTEXT_TIMEOUT : OTHER_CONTEXT_TIMEOUT;
      if ((*it)->m_users == 0 && now - (*it)->m_lastUsed > timeout)
      {
        std::shared_ptr<CSmbContext> unused = std::move(*it);
        unused->m_retired = true;
        ++m_closing[entry->first];
        contexts.erase(it);
        if (contexts.empty())
        {
          m_limits.erase(entry->first);
          m_contexts.erase(entry);
        }
        return unused;
      }
    }
  }
  return {};
}

std::vector<std::shared_ptr<CSmbContext>> CSmbContextPool::TakeUnused(TimePoint now, bool all)
{
  std::vector<std::shared_ptr<CSmbContext>> unused;
  std::unique_lock lock(m_lock);

  for (auto entry = m_contexts.begin(); entry != m_contexts.end();)
  {
    auto& contexts = entry->second;
    for (auto it = contexts.begin(); it != contexts.end();)
    {
      const auto timeout = it == contexts.begin() ? FIRST_CONTEXT_TIMEOUT : OTHER_CONTEXT_TIMEOUT;
      if ((*it)->m_users == 0 && (all || now - (*it)->m_lastUsed > timeout))
      {
        (*it)->m_retired = true;
        unused.push_back(std::move(*it));
        it = contexts.erase(it);
      }
      else
        ++it;
    }

    if (contexts.empty())
    {
      m_limits.erase(entry->first);
      entry = m_contexts.erase(entry);
    }
    else
      ++entry;
  }
  return unused;
}
