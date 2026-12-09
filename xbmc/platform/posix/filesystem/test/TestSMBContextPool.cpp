/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/posix/filesystem/SMBContextPool.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
constexpr unsigned int MAX_CONTEXTS = 4;
constexpr auto KEY = "server";

class TestSmbContextPool : public testing::Test
{
protected:
  // As CSMB::GetContext() checks out, where the server takes every context
  CSmbContextLease Checkout(const std::string& key = KEY, unsigned int maxContexts = MAX_CONTEXTS)
  {
    CSmbContextLease lease = CheckoutUnconfirmed(key, maxContexts);
    if (lease)
      m_pool.Confirm(*lease);
    return lease;
  }

  // An extra context made is left to be confirmed
  CSmbContextLease CheckoutUnconfirmed(const std::string& key = KEY,
                                       unsigned int maxContexts = MAX_CONTEXTS)
  {
    return m_pool.Checkout(key, maxContexts,
                           [this, &key]
                           {
                             m_created++;
                             return std::make_shared<CSmbContext>(key, nullptr);
                           });
  }

  // Checks out a context on each of count threads at once, and holds them all.
  std::vector<CSmbContextLease> CheckoutConcurrently(unsigned int count)
  {
    std::vector<CSmbContextLease> leases(count);
    std::vector<std::thread> threads;
    for (unsigned int i = 0; i < count; ++i)
      threads.emplace_back([this, &leases, i] { leases[i] = Checkout(); });
    for (auto& thread : threads)
      thread.join();
    return leases;
  }

  static std::map<CSmbContext*, unsigned int> CountUsers(
      const std::vector<CSmbContextLease>& leases)
  {
    std::map<CSmbContext*, unsigned int> users;
    for (const auto& lease : leases)
      users[&*lease]++;
    return users;
  }

  CSmbContextPool m_pool;
  std::atomic<unsigned int> m_created{0};
};
} // namespace

TEST_F(TestSmbContextPool, ReusesContextWithoutUsers)
{
  CSmbContext* first = nullptr;
  {
    const CSmbContextLease lease = Checkout();
    first = &*lease;
  }
  const CSmbContextLease lease = Checkout();
  EXPECT_EQ(first, &*lease);
  EXPECT_EQ(1u, m_created);
}

TEST_F(TestSmbContextPool, ConcurrentCheckoutsTakeDistinctContexts)
{
  for (int round = 0; round < 100; ++round)
  {
    const auto leases = CheckoutConcurrently(MAX_CONTEXTS);
    EXPECT_EQ(MAX_CONTEXTS, CountUsers(leases).size());
  }
  EXPECT_EQ(MAX_CONTEXTS, m_created);
}

TEST_F(TestSmbContextPool, SaturatedPoolSharesContextsEvenly)
{
  // the contexts made and confirmed first, as an extra one goes to no other call until then
  std::vector<CSmbContextLease> leases;
  for (unsigned int i = 0; i < MAX_CONTEXTS; ++i)
    leases.push_back(Checkout());
  for (auto& lease : CheckoutConcurrently(MAX_CONTEXTS * 2))
    leases.push_back(std::move(lease));

  const auto users = CountUsers(leases);
  EXPECT_EQ(MAX_CONTEXTS, users.size());
  for (const auto& [context, count] : users)
    EXPECT_EQ(3u, count);
  EXPECT_EQ(MAX_CONTEXTS, m_created);
}

TEST_F(TestSmbContextPool, ServersHaveSeparateContexts)
{
  const CSmbContextLease first = Checkout("one", 1);
  const CSmbContextLease second = Checkout("two", 1);
  EXPECT_NE(&*first, &*second);
  EXPECT_EQ("one", first->GetKey());
  EXPECT_EQ("two", second->GetKey());
  EXPECT_EQ(2u, m_created);
}

TEST_F(TestSmbContextPool, AServerOfOneContextSharesIt)
{
  const CSmbContextLease first = Checkout(KEY, 1);
  const CSmbContextLease second = Checkout(KEY, 1);
  EXPECT_EQ(&*first, &*second);
  EXPECT_EQ(1u, m_created);
}

TEST_F(TestSmbContextPool, RetiredContextIsNotHandedOut)
{
  std::vector<CSmbContextLease> leases;
  for (unsigned int i = 0; i < MAX_CONTEXTS; ++i)
    leases.push_back(Checkout());

  // held throughout, as by a file still open on it
  const CSmbContextLease retired = std::move(leases.front());
  m_pool.Retire(*retired);
  EXPECT_TRUE(retired->IsRetired());
  leases.clear();

  for (unsigned int i = 0; i < MAX_CONTEXTS * 2; ++i)
    leases.push_back(Checkout());
  const auto users = CountUsers(leases);
  EXPECT_EQ(MAX_CONTEXTS, users.size());
  EXPECT_FALSE(users.contains(&*retired));
  EXPECT_EQ(MAX_CONTEXTS + 1, m_created);
}

TEST_F(TestSmbContextPool, FailedCreationTakesNoPlace)
{
  const CSmbContextLease failed =
      m_pool.Checkout(KEY, 1, [] { return std::shared_ptr<CSmbContext>(); });
  EXPECT_FALSE(failed);

  const CSmbContextLease lease = Checkout(KEY, 1);
  EXPECT_TRUE(lease);
  EXPECT_EQ(1u, m_created);
}

TEST_F(TestSmbContextPool, OtherContextsCloseBeforeTheFirst)
{
  CSmbContextLease first = Checkout();
  CSmbContextLease other = Checkout();
  CSmbContext* const firstContext = &*first;
  CSmbContext* const otherContext = &*other;
  first.Reset();
  other.Reset();

  const auto now = std::chrono::steady_clock::now();
  const auto idle = m_pool.TakeUnused(now + 45s, false);
  ASSERT_EQ(1u, idle.size());
  EXPECT_EQ(otherContext, idle.front().get());
  EXPECT_TRUE(idle.front()->IsRetired());

  const auto expired = m_pool.TakeUnused(now + 61s, false);
  ASSERT_EQ(1u, expired.size());
  EXPECT_EQ(firstContext, expired.front().get());
}

// A file open for longer than the timeout leaves its context for the timeout once closed
TEST_F(TestSmbContextPool, AContextIsKeptForItsTimeoutFromItsLastUse)
{
  CSmbContextLease lease = Checkout();
  // used for a while: its timeout runs from the release, not the checkout
  std::this_thread::sleep_for(200ms);
  lease.Reset();
  const auto released = std::chrono::steady_clock::now();

  EXPECT_TRUE(m_pool.TakeUnused(released + 60s - 100ms, false).empty());
  EXPECT_EQ(1u, m_pool.TakeUnused(released + 60s + 100ms, false).size());
}

TEST_F(TestSmbContextPool, AContextInUseIsNeverClosed)
{
  const CSmbContextLease lease = Checkout();
  EXPECT_TRUE(m_pool.TakeUnused(std::chrono::steady_clock::now() + 1h, false).empty());
}

TEST_F(TestSmbContextPool, TakingAllUnusedLeavesContextsInUse)
{
  CSmbContextLease inUse = Checkout();
  CSmbContext* const usedContext = &*inUse;
  CSmbContext* unusedContext = nullptr;
  {
    const CSmbContextLease lease = Checkout();
    unusedContext = &*lease;
  }

  const auto now = std::chrono::steady_clock::now();
  const auto unused = m_pool.TakeUnused(now, true);
  ASSERT_EQ(1u, unused.size());
  EXPECT_EQ(unusedContext, unused.front().get());

  inUse.Reset();
  const auto released = m_pool.TakeUnused(now, true);
  ASSERT_EQ(1u, released.size());
  EXPECT_EQ(usedContext, released.front().get());
}

TEST_F(TestSmbContextPool, RetiredContextIsDestroyedWithItsLastLease)
{
  std::weak_ptr<CSmbContext> created;
  const auto create = [&created]
  {
    auto context = std::make_shared<CSmbContext>(KEY, nullptr);
    created = context;
    return context;
  };

  CSmbContextLease first = m_pool.Checkout(KEY, 1, create);
  CSmbContextLease second = m_pool.Checkout(KEY, 1, create);
  m_pool.Retire(*first);

  first.Reset();
  EXPECT_FALSE(created.expired());
  second.Reset();
  EXPECT_TRUE(created.expired());
}

TEST_F(TestSmbContextPool, RetiringAllClosesTheUnusedAndKeepsTheUsed)
{
  std::vector<std::weak_ptr<CSmbContext>> created;
  const auto create = [&created]
  {
    auto context = std::make_shared<CSmbContext>(KEY, nullptr);
    created.push_back(context);
    return context;
  };

  CSmbContextLease used = m_pool.Checkout(KEY, 2, create);
  m_pool.Checkout(KEY, 2, create).Reset();
  ASSERT_EQ(2u, created.size());

  m_pool.RetireAll();
  EXPECT_FALSE(created[0].expired());
  EXPECT_TRUE(created[1].expired());
  EXPECT_TRUE(used->IsRetired());

  used.Reset();
  EXPECT_TRUE(created[0].expired());
}

// As the device wakes from sleep: the contexts without users are handed back, to be closed on a job,
// taken out as the others are retired
TEST_F(TestSmbContextPool, RetiringAllHandsTheUnusedBackToClose)
{
  std::vector<std::weak_ptr<CSmbContext>> created;
  const auto create = [&created]
  {
    auto context = std::make_shared<CSmbContext>(KEY, nullptr);
    created.push_back(context);
    return context;
  };

  CSmbContextLease used = m_pool.Checkout(KEY, 2, create);
  m_pool.Checkout(KEY, 2, create).Reset();
  ASSERT_EQ(2u, created.size());

  std::vector<std::shared_ptr<CSmbContext>> unused = m_pool.RetireAll();
  ASSERT_EQ(1u, unused.size());
  EXPECT_EQ(created[1].lock(), unused.front());
  EXPECT_TRUE(unused.front()->IsRetired());
  EXPECT_EQ(0u, m_pool.Count(KEY));
  unused.clear();
  EXPECT_TRUE(created[1].expired());

  EXPECT_FALSE(created[0].expired());
  used.Reset();
  EXPECT_TRUE(created[0].expired());
}

// As the device goes to sleep or wakes: a server that takes one session at a time would refuse a new
// one while a context retired with the others logs off
TEST_F(TestSmbContextPool, ACheckoutWaitsWhileAContextRetiredWithTheOthersCloses)
{
  Checkout().Reset();
  std::vector<std::shared_ptr<CSmbContext>> closing = m_pool.RetireAll(true);
  ASSERT_EQ(1u, closing.size());

  std::atomic<bool> closed{false};
  std::atomic<bool> madeOnceClosed{false};
  std::thread checkout(
      [this, &closed, &madeOnceClosed]
      {
        const CSmbContextLease lease =
            m_pool.Checkout(KEY, MAX_CONTEXTS,
                            [&closed, &madeOnceClosed]
                            {
                              madeOnceClosed = closed.load();
                              return std::make_shared<CSmbContext>(KEY, nullptr);
                            });
      });
  // the checkout is waiting for the close before it is reported
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (m_pool.WaitingForClose() == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  const bool waiting = m_pool.WaitingForClose() == 1;
  closing.clear();
  closed = true;
  m_pool.Closed(KEY);
  checkout.join();
  EXPECT_TRUE(waiting);
  EXPECT_TRUE(madeOnceClosed);
}

// As a file whose connection got no answer leaves its context to close: the context is handed back
// with its last use, and counted as closing until then
TEST_F(TestSmbContextPool, RetiringWithAUseHandsTheContextBackWithItsLastUse)
{
  CSmbContextLease file = Checkout(KEY, 1);
  CSmbContextLease call = Checkout(KEY, 1);
  ASSERT_EQ(&*file, &*call);
  // not its last use
  EXPECT_FALSE(m_pool.RetireAndRelease(std::move(call)));
  EXPECT_TRUE(file->IsRetired());
  EXPECT_EQ(0u, m_pool.Count(KEY));

  std::shared_ptr<CSmbContext> last = m_pool.RetireAndRelease(std::move(file));
  ASSERT_TRUE(last);
  EXPECT_TRUE(last->IsRetired());

  // a checkout for the server waits for its close before it is reported
  std::atomic<bool> closed{false};
  std::atomic<bool> madeOnceClosed{false};
  std::thread checkout(
      [this, &closed, &madeOnceClosed]
      {
        const CSmbContextLease lease =
            m_pool.Checkout(KEY, MAX_CONTEXTS,
                            [&closed, &madeOnceClosed]
                            {
                              madeOnceClosed = closed.load();
                              return std::make_shared<CSmbContext>(KEY, nullptr);
                            });
      });
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (m_pool.WaitingForClose() == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  const bool waiting = m_pool.WaitingForClose() == 1;
  last.reset();
  closed = true;
  m_pool.Closed(KEY);
  checkout.join();
  EXPECT_TRUE(waiting);
  EXPECT_TRUE(madeOnceClosed);
}

// The idle check runs on the UI thread
TEST_F(TestSmbContextPool, AnIdleCheckDoesntWaitForAContextBeingMade)
{
  Checkout().Reset();
  const auto later = std::chrono::steady_clock::now() + 1h;

  std::promise<void> making;
  std::promise<void> made;
  std::shared_future<void> release{made.get_future()};
  std::thread maker{[&]
                    {
                      m_pool.Checkout("other", 1,
                                      [&]
                                      {
                                        making.set_value();
                                        release.wait();
                                        return std::make_shared<CSmbContext>("other", nullptr);
                                      });
                    }};
  making.get_future().wait();

  // asked on a thread of its own, so that a check that waited fails rather than hangs
  auto expired = std::async(std::launch::async, [&] { return m_pool.HasExpired(later); });
  const bool answered = expired.wait_for(1s) == std::future_status::ready;
  made.set_value();
  maker.join();
  ASSERT_TRUE(answered);
  EXPECT_FALSE(expired.get());

  EXPECT_TRUE(m_pool.HasExpired(later));
  EXPECT_FALSE(m_pool.HasExpired(std::chrono::steady_clock::now()));
}

// Each is taken as it is about to close, so that the others can still be used meanwhile
TEST_F(TestSmbContextPool, IdleContextsAreTakenOneAtATime)
{
  Checkout("one", 1).Reset();
  Checkout("two", 1).Reset();
  const auto later = std::chrono::steady_clock::now() + 1h;

  const std::shared_ptr<CSmbContext> first = m_pool.TakeOneUnused(later);
  ASSERT_TRUE(first);
  EXPECT_TRUE(first->IsRetired());
  EXPECT_TRUE(m_pool.HasExpired(later));
  const std::shared_ptr<CSmbContext> second = m_pool.TakeOneUnused(later);
  ASSERT_TRUE(second);
  EXPECT_NE(first->GetKey(), second->GetKey());
  EXPECT_FALSE(m_pool.TakeOneUnused(later));
  EXPECT_FALSE(m_pool.HasExpired(later));
}

// A server that takes one session at a time would refuse a new one while its old one logs off
TEST_F(TestSmbContextPool, ACheckoutWaitsWhileTheServersLastContextCloses)
{
  Checkout().Reset();
  std::shared_ptr<CSmbContext> closing =
      m_pool.TakeOneUnused(std::chrono::steady_clock::now() + 1h);
  ASSERT_TRUE(closing);

  std::atomic<bool> closed{false};
  std::atomic<bool> madeOnceClosed{false};
  std::thread checkout(
      [this, &closed, &madeOnceClosed]
      {
        const CSmbContextLease lease =
            m_pool.Checkout(KEY, MAX_CONTEXTS,
                            [&closed, &madeOnceClosed]
                            {
                              madeOnceClosed = closed.load();
                              return std::make_shared<CSmbContext>(KEY, nullptr);
                            });
      });
  // the checkout is waiting for the close before it is reported
  const auto deadline = std::chrono::steady_clock::now() + 1s;
  while (m_pool.WaitingForClose() == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  const bool waiting = m_pool.WaitingForClose() == 1;
  closing.reset();
  closed = true;
  m_pool.Closed(KEY);
  checkout.join();
  EXPECT_TRUE(waiting);
  EXPECT_TRUE(madeOnceClosed);
}

// Only for a while, and only a checkout for its own server
TEST_F(TestSmbContextPool, ACheckoutWaitsForAClosingContextOnlyAWhile)
{
  Checkout().Reset();
  const std::shared_ptr<CSmbContext> closing =
      m_pool.TakeOneUnused(std::chrono::steady_clock::now() + 1h);
  ASSERT_TRUE(closing);

  const auto start = std::chrono::steady_clock::now();
  EXPECT_TRUE(Checkout("other"));
  EXPECT_LT(std::chrono::steady_clock::now() - start, 500ms);
  EXPECT_TRUE(Checkout());
  EXPECT_GE(std::chrono::steady_clock::now() - start, CSmbContextPool::CLOSE_WAIT);
}

TEST(TestSmbContext, ItsLibsmbclientContextIsFreedWithIt)
{
  // never dereferenced
  SMBCCTX* const handle = reinterpret_cast<SMBCCTX*>(uintptr_t{0x1000});
  std::vector<SMBCCTX*> freed;
  {
    const CSmbContext context("server", handle, [&freed](SMBCCTX* c) { freed.push_back(c); });
    EXPECT_EQ(handle, context.Get());
    EXPECT_TRUE(freed.empty());
  }
  ASSERT_EQ(1u, freed.size());
  EXPECT_EQ(handle, freed.front());
}

TEST_F(TestSmbContextPool, AServersFirstContextIsNotExtraItsOthersAre)
{
  const CSmbContextLease first = Checkout();
  const CSmbContextLease second = Checkout();
  EXPECT_FALSE(first->IsExtra());
  EXPECT_TRUE(second->IsExtra());
}

// As a server does that limits the sessions it takes
TEST_F(TestSmbContextPool, ARefusedContextLeavesItsServerAtTheContextsItHas)
{
  std::vector<CSmbContextLease> leases;
  for (unsigned int i = 0; i < 3; ++i)
    leases.push_back(Checkout());
  m_pool.Refused(*leases.back());
  EXPECT_TRUE(leases.back()->IsRetired());
  leases.pop_back();

  for (unsigned int i = 0; i < MAX_CONTEXTS * 2; ++i)
    leases.push_back(Checkout());
  EXPECT_EQ(2u, CountUsers(leases).size());
  EXPECT_EQ(3u, m_created);
}

TEST_F(TestSmbContextPool, AServerTakesMoreContextsOnceItsLastHasClosed)
{
  {
    CSmbContextLease first = Checkout();
    CSmbContextLease refused = Checkout();
    m_pool.Refused(*refused);
  }
  m_pool.TakeUnused(std::chrono::steady_clock::now(), true);

  const auto leases = CheckoutConcurrently(MAX_CONTEXTS);
  EXPECT_EQ(MAX_CONTEXTS, CountUsers(leases).size());
}

// As the idle job closes them, one at a time
TEST_F(TestSmbContextPool, AServerTakesMoreContextsOnceTheIdleJobHasClosedItsLast)
{
  {
    CSmbContextLease first = Checkout();
    CSmbContextLease refused = Checkout();
    m_pool.Refused(*refused);
  }
  const auto later = std::chrono::steady_clock::now() + 1h;
  while (const std::shared_ptr<CSmbContext> unused = m_pool.TakeOneUnused(later))
    m_pool.Closed(unused->GetKey());

  const auto leases = CheckoutConcurrently(MAX_CONTEXTS);
  EXPECT_EQ(MAX_CONTEXTS, CountUsers(leases).size());
}

// It belongs to the call that made it until its server has taken it
TEST_F(TestSmbContextPool, AnExtraContextGoesToNoOtherCallUntilConfirmed)
{
  const CSmbContextLease first = Checkout(KEY, 2);
  const CSmbContextLease extra = CheckoutUnconfirmed(KEY, 2);
  ASSERT_TRUE(extra->IsExtra());

  // at the limit: the first is shared, not the extra
  const CSmbContextLease shared = CheckoutUnconfirmed(KEY, 2);
  EXPECT_EQ(&*first, &*shared);
  EXPECT_EQ(&*first, &*m_pool.ShareConfirmed(KEY));

  m_pool.Confirm(*extra);
  EXPECT_EQ(&*extra, &*CheckoutUnconfirmed(KEY, 2));
  EXPECT_EQ(2u, m_created);
}

TEST_F(TestSmbContextPool, AnExtraContextThatCantBeMadeLeavesTheCallToTheServersOwn)
{
  const CSmbContextLease first = Checkout(KEY, 2);
  const CSmbContextLease lease =
      m_pool.Checkout(KEY, 2, [] { return std::shared_ptr<CSmbContext>(); });
  ASSERT_TRUE(lease);
  EXPECT_EQ(&*first, &*lease);
  EXPECT_EQ(1u, m_pool.Count(KEY));
}

// As for the share a call is for, where one context holds a session on it
TEST_F(TestSmbContextPool, ASharedContextIsOneTheCallerPrefersWhereAnyIs)
{
  const CSmbContextLease first = Checkout();
  const CSmbContextLease second = Checkout();
  const CSmbContextLease third = Checkout();
  CSmbContext* const preferred = &*second;
  const CSmbContextLease shared = m_pool.ShareConfirmed(KEY, [preferred](const CSmbContext& context)
                                                        { return &context == preferred; });
  EXPECT_EQ(preferred, &*shared);
  const CSmbContextLease any = m_pool.ShareConfirmed(KEY, [](const CSmbContext&) { return false; });
  EXPECT_TRUE(any);
}

TEST_F(TestSmbContextPool, NoContextIsSharedForAServerWithout)
{
  EXPECT_FALSE(m_pool.ShareConfirmed(KEY));
  EXPECT_EQ(0u, m_pool.Count(KEY));
}

// As RetireAll() can run while a server is asked whether it takes an extra context
TEST_F(TestSmbContextPool, TheRefusalOfARetiredContextLimitsNoneOfTheNewOnes)
{
  const CSmbContextLease first = Checkout();
  const CSmbContextLease extra = CheckoutUnconfirmed();
  m_pool.RetireAll();

  const CSmbContextLease next = Checkout();
  m_pool.Refused(*extra);
  // the server isn't held to the one it has
  EXPECT_NE(&*next, &*Checkout());
  EXPECT_EQ(2u, m_pool.Count(KEY));
}

TEST_F(TestSmbContextPool, ARefusedContextLimitsOnlyItsServer)
{
  CSmbContextLease first = Checkout();
  CSmbContextLease refused = Checkout();
  m_pool.Refused(*refused);

  std::vector<CSmbContextLease> leases;
  for (unsigned int i = 0; i < MAX_CONTEXTS; ++i)
    leases.push_back(Checkout("other"));
  EXPECT_EQ(MAX_CONTEXTS, CountUsers(leases).size());
}
