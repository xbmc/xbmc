/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/ScraperCalls.h"

#include <chrono>
#include <cstddef>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace ADDON;
using namespace std::chrono_literals;

namespace
{
//! The place in line of the calls made on the calling thread, as a scan gives it
thread_local size_t t_place{0};

size_t Place()
{
  return t_place;
}
} // unnamed namespace

// A call made on a thread with no gate goes ahead, even while a scan's call is being made
TEST(TestScraperCalls, ACallOnAThreadWithNoGateGoesAhead)
{
  CScraperCalls calls;
  const CScraperCalls::CScope gate{calls};
  std::optional<CScraperCalls::CTurn> made{std::in_place};
  auto other{std::async(std::launch::async, [] { const CScraperCalls::CTurn call; })};

  const bool through{other.wait_for(5s) == std::future_status::ready};
  made.reset();
  EXPECT_TRUE(through);
}

// A call waits while another is being made
TEST(TestScraperCalls, ACallWaitsForItsTurn)
{
  CScraperCalls calls;
  const CScraperCalls::CScope gate{calls};
  std::optional<CScraperCalls::CTurn> made{std::in_place};
  auto waiting{std::async(std::launch::async,
                          [&calls]
                          {
                            const CScraperCalls::CScope gate{calls};
                            const CScraperCalls::CTurn call;
                          })};

  const bool waited{waiting.wait_for(200ms) == std::future_status::timeout};
  made.reset();
  const bool placed{waiting.wait_for(5s) == std::future_status::ready};
  // Lets it through, should it still be waiting, so that the test ends
  calls.CancelAll();
  EXPECT_TRUE(waited);
  EXPECT_TRUE(placed);
}

// A stopped scan lets the calls waiting for their turn go ahead, to be given up at once
TEST(TestScraperCalls, AStopLetsTheWaitingCallsThrough)
{
  CScraperCalls calls;
  const CScraperCalls::CScope gate{calls};
  std::optional<CScraperCalls::CTurn> made{std::in_place};
  auto waiting{std::async(std::launch::async,
                          [&calls]
                          {
                            const CScraperCalls::CScope gate{calls};
                            const CScraperCalls::CTurn call;
                          })};

  calls.CancelAll();
  const bool through{waiting.wait_for(5s) == std::future_status::ready};
  // Frees its turn, should it still be waiting, so that the test ends
  made.reset();
  EXPECT_TRUE(through);
}

// Of the calls waiting, the one with the lowest place goes first
TEST(TestScraperCalls, TheCallWithTheLowestPlaceGoesFirst)
{
  CScraperCalls calls{&Place, nullptr};
  const CScraperCalls::CScope gate{calls};
  std::optional<CScraperCalls::CTurn> made{std::in_place};
  std::mutex lock;
  std::vector<std::string> turns;
  const auto call{[&calls, &lock, &turns](size_t place, std::string name)
                  {
                    return std::async(std::launch::async,
                                      [&calls, &lock, &turns, place, name]
                                      {
                                        t_place = place;
                                        const CScraperCalls::CScope gate{calls};
                                        const CScraperCalls::CTurn turn;
                                        std::unique_lock guard(lock);
                                        turns.push_back(name);
                                      });
                  }};
  std::vector<std::future<void>> waiting;
  waiting.push_back(call(5, "sixth"));
  waiting.push_back(call(0, "first"));
  waiting.push_back(call(1, "second"));
  const auto deadline{std::chrono::steady_clock::now() + 5s};
  while (calls.Waiting() < waiting.size() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);

  made.reset();
  bool through{true};
  for (std::future<void>& waited : waiting)
    through = waited.wait_for(5s) == std::future_status::ready && through;
  // Lets them through, should any still be waiting, and lets them finish before their turns are
  // read
  calls.CancelAll();
  for (std::future<void>& waited : waiting)
    waited.wait();

  EXPECT_TRUE(through);
  EXPECT_EQ((std::vector<std::string>{"first", "second", "sixth"}), turns);
}

// The gate's observer is told of a call made, and not of one a stop let through
TEST(TestScraperCalls, TheObserverIsToldOfTheCallsMade)
{
  int told{0};
  CScraperCalls calls{nullptr, [&told](auto, auto) { ++told; }};
  const CScraperCalls::CScope gate{calls};
  {
    const CScraperCalls::CTurn call;
  }
  calls.CancelAll();
  {
    const CScraperCalls::CTurn call;
  }
  EXPECT_EQ(1, told);
}

// A gate put on a thread inside another is the thread's until it goes, and then the other is
TEST(TestScraperCalls, AGateInsideAnotherIsTheThreadsUntilItGoes)
{
  int outerCalls{0};
  int innerCalls{0};
  CScraperCalls outer{nullptr, [&outerCalls](auto, auto) { ++outerCalls; }};
  CScraperCalls inner{nullptr, [&innerCalls](auto, auto) { ++innerCalls; }};
  {
    const CScraperCalls::CScope outerGate{outer};
    {
      const CScraperCalls::CScope innerGate{inner};
      const CScraperCalls::CTurn call;
    }
    const CScraperCalls::CTurn call;
  }
  {
    const CScraperCalls::CTurn call; // at no gate
  }
  EXPECT_EQ(1, outerCalls);
  EXPECT_EQ(1, innerCalls);
}
