/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SMBContextPool.h"

#include <algorithm>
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
  {
    // the pool may hold the last other reference, so this one goes after it has let go
    std::shared_ptr<CSmbContext> context = std::move(m_context);
    m_pool->Release(*context);
  }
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
  std::shared_ptr<CSmbContext> context;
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

  context->m_users++;
  context->m_lastUsed = std::chrono::steady_clock::now();
  return CSmbContextLease(*this, std::move(context));
}

void CSmbContextPool::Release(CSmbContext& context)
{
  std::shared_ptr<CSmbContext> retired; // closed after m_lock is released
  std::unique_lock lock(m_lock);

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
    m_contexts.erase(entry);
}

void CSmbContextPool::RetireAll()
{
  decltype(m_contexts) contexts; // the unused ones are closed after m_lock is released
  std::unique_lock lock(m_lock);
  contexts.swap(m_contexts);

  for (auto& entry : contexts)
  {
    for (auto& context : entry.second)
    {
      context->m_retired = true;
      if (context->m_users > 0)
        m_retired.push_back(std::move(context));
    }
  }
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
          m_contexts.erase(entry);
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
      entry = m_contexts.erase(entry);
    else
      ++entry;
  }
  return unused;
}
