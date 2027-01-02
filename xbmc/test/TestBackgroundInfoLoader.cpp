/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BackgroundInfoLoader.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "test/MtTestUtils.h"
#include "threads/CancellationScope.h"
#include "threads/Event.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
class CRecordingLoader : public CBackgroundInfoLoader
{
public:
  ~CRecordingLoader() override { StopThread(); }

  bool LoadItemCached(CFileItem* item) override { return Record("cached:", *item); }
  bool LoadItemLookup(CFileItem* item) override
  {
    if (item == m_blockLookupOf)
    {
      m_lookupStarted.Set();
      m_continueLookup.Wait();
      m_cancelled = CCancellationScope::IsCancelled();
    }
    if (item == m_waitForCancelOf)
    {
      // stands for a probe blocked in I/O, which only gives up when it is told to
      m_lookupStarted.Set();
      const auto end{std::chrono::steady_clock::now() + 10s};
      while (!CCancellationScope::IsCancelled() && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(10ms);
      m_cancelled = CCancellationScope::IsCancelled();
    }
    if (item == m_giveUpOnce)
    {
      // stands for a probe that was given up for a hold, and succeeds when done again
      m_giveUpOnce = nullptr;
      m_lookupStarted.Set();
      const auto end{std::chrono::steady_clock::now() + 10s};
      while (!CCancellationScope::IsCancelled() && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(10ms);
      CCancellationScope::SetGivenUp();
    }
    return Record("lookup:", *item);
  }

  std::vector<std::string> Calls()
  {
    std::unique_lock lock(m_callsLock);
    return m_calls;
  }

  const CFileItem* m_blockLookupOf{nullptr};
  const CFileItem* m_waitForCancelOf{nullptr};
  const CFileItem* m_giveUpOnce{nullptr};
  std::atomic<bool> m_cancelled{false};
  CEvent m_lookupStarted;
  CEvent m_continueLookup;

private:
  bool Record(const std::string& stage, const CFileItem& item)
  {
    std::unique_lock lock(m_callsLock);
    m_calls.emplace_back(stage + item.GetPath());
    return false;
  }

  CCriticalSection m_callsLock;
  std::vector<std::string> m_calls;
};

void AddItems(CFileItemList& items)
{
  items.Add(std::make_shared<CFileItem>("a", false));
  items.Add(std::make_shared<CFileItem>("b", false));
}
} // namespace

TEST(TestBackgroundInfoLoader, HeldItemIsLoadedAfterRelease)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  {
    const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
    loader.Load(items);
    ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 2; }));
    EXPECT_EQ(loader.Calls(), (std::vector<std::string>{"cached:b", "lookup:b"}));
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
  EXPECT_EQ(loader.Calls(),
            (std::vector<std::string>{"cached:b", "lookup:b", "cached:a", "lookup:a"}));
}

TEST(TestBackgroundInfoLoader, HoldWaitsOnlyForItemInProgress)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  loader.m_blockLookupOf = items[0].get();
  loader.Load(items);
  ASSERT_TRUE(loader.m_lookupStarted.Wait(5s));

  {
    // not the item in progress, so no wait
    const CBackgroundInfoLoader::CItemHold hold{loader, items[1].get()};
  }

  std::atomic<bool> held{false};
  std::thread holder(
      [&]
      {
        const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
        held = true;
      });
  std::this_thread::sleep_for(200ms);
  EXPECT_FALSE(held);
  loader.m_continueLookup.Set();
  holder.join();
  EXPECT_TRUE(held);
}

TEST(TestBackgroundInfoLoader, StopWakesWaitForHeldItem)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
  loader.Load(items);
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 2; }));

  // the loader thread waits for the held item now and must return without it
  loader.StopThread();
  EXPECT_FALSE(loader.IsLoading());
  EXPECT_EQ(loader.Calls(), (std::vector<std::string>{"cached:b", "lookup:b"}));
}

TEST(TestBackgroundInfoLoader, ItemHeldTwiceIsLoadedAfterBothHolds)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  {
    const CBackgroundInfoLoader::CItemHold outer{loader, items[0].get()};
    {
      const CBackgroundInfoLoader::CItemHold inner{loader, items[0].get()};
      loader.Load(items);
      ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 2; }));
    }
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(loader.Calls(), (std::vector<std::string>{"cached:b", "lookup:b"}));
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
  EXPECT_EQ(loader.Calls(),
            (std::vector<std::string>{"cached:b", "lookup:b", "cached:a", "lookup:a"}));
}

TEST(TestBackgroundInfoLoader, HoldCancelsLoadInProgress)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  loader.m_waitForCancelOf = items[0].get();
  loader.Load(items);
  ASSERT_TRUE(loader.m_lookupStarted.Wait(5s));

  // the load of the held item is blocked: the hold has to get it to give up, not wait for it
  const auto start{std::chrono::steady_clock::now()};
  {
    const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    EXPECT_TRUE(loader.m_cancelled);
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
}

TEST(TestBackgroundInfoLoader, HoldDoesNotCancelLoadOfOtherItem)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  loader.m_blockLookupOf = items[0].get();
  loader.Load(items);
  ASSERT_TRUE(loader.m_lookupStarted.Wait(5s));

  {
    const CBackgroundInfoLoader::CItemHold hold{loader, items[1].get()};
    loader.m_continueLookup.Set();
    ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 3; }));
    EXPECT_FALSE(loader.m_cancelled);
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
}

TEST(TestBackgroundInfoLoader, LoadGivenUpForHoldIsDoneAgain)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  loader.m_giveUpOnce = items[0].get();
  loader.Load(items);
  ASSERT_TRUE(loader.m_lookupStarted.Wait(5s));

  {
    const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));

  const auto calls{loader.Calls()};
  EXPECT_EQ(std::ranges::count(calls, "lookup:a"), 2);
}

TEST(TestBackgroundInfoLoader, StopAsyncCancelsLoadInProgress)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  loader.m_waitForCancelOf = items[0].get();
  loader.Load(items);
  ASSERT_TRUE(loader.m_lookupStarted.Wait(5s));

  // as when an item is played from the list the loader is probing: stop, then hold the item
  const auto start{std::chrono::steady_clock::now()};
  loader.StopAsync();
  {
    const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    EXPECT_TRUE(loader.m_cancelled);
  }
  loader.StopThread();
}
