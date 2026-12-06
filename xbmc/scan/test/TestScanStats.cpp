/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "scan/ScanLookups.h"
#include "scan/ScanStats.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::SCAN;

// A scan's statistics are its thread's for as long as their scope lives, and those before them after
TEST(TestScanStats, AScansStatisticsAreItsThreadsForAsLongAsTheirScopeLives)
{
  EXPECT_EQ(nullptr, CScanStats::Current());
  CScanStats outer;
  CScanStats inner;
  {
    const CScanStats::CScope outerScope{&outer};
    EXPECT_EQ(&outer, CScanStats::Current());
    {
      const CScanStats::CScope innerScope{&inner};
      EXPECT_EQ(&inner, CScanStats::Current());
    }
    EXPECT_EQ(&outer, CScanStats::Current());
  }
  EXPECT_EQ(nullptr, CScanStats::Current());
}

// The look-up threads count what they do to the scan they look up for
TEST(TestScanStats, ALookUpThreadCountsToTheScanItLooksUpFor)
{
  CScanStats stats;
  const CScanStats::CScope scope{&stats};
  std::atomic<bool> stop{false};
  std::mutex lock;
  std::vector<CScanStats*> seen;
  CScanLookups::Run(
      8, 4,
      [&](size_t)
      {
        std::unique_lock guard(lock);
        seen.push_back(CScanStats::Current());
      },
      [](size_t) { return true; }, stop);

  ASSERT_EQ(8u, seen.size());
  for (const CScanStats* current : seen)
    EXPECT_EQ(&stats, current);
}

// A probe counts to the scan's statistics, with its wait for a turn
TEST(TestScanStats, AProbeCountsToTheScansStatistics)
{
  CScanStats stats;
  stats.Start();
  {
    const CScanStats::CScope scope{&stats};
    EXPECT_TRUE(CScanProbes::Run({}, [] { return true; }));
  }
  EXPECT_TRUE(CScanProbes::Run({}, [] { return true; }));

  EXPECT_NE(std::string::npos, stats.Report(std::chrono::seconds(1)).front().find("probes: 1 "));
}

// The summary says where the scan's time went
TEST(TestScanStats, TheSummarySaysWhereTheTimeWent)
{
  using namespace std::chrono_literals;
  CScanStats stats;
  stats.Start();
  stats.AddScraperCall(2s, 1s);
  stats.AddScraperCall(2s, 1s);
  stats.AddProbe(1s, 500ms);
  stats.AddLookUpWait(4s);
  stats.AddDiscWait(3s);

  const std::vector<std::string> lines{stats.Report(10s)};
  ASSERT_FALSE(lines.empty());
  EXPECT_EQ("time - 10.0 s; scraper calls: 2 taking 4.0 s (40% of the scan), 2.0 s waited for a "
            "turn; probes: 1 taking 1.0 s, 0.5 s waited for a turn; the scan thread waited 4.0 s "
            "for look-ups and 3.0 s for discs",
            lines.front());

  // afresh as the next scan starts
  stats.Start();
  EXPECT_EQ(0u, stats.Report(1s).front().find("time - 1.0 s; scraper calls: 0 taking 0.0 s"));
}

// The process's memory is read where the platform tells it, and the summary gives it
TEST(TestScanStats, TheSummaryGivesTheProcesssMemory)
{
#if defined(TARGET_LINUX) || defined(TARGET_ANDROID) || defined(TARGET_WINDOWS_DESKTOP) || \
    defined(TARGET_DARWIN)
  const auto memory{CScanStats::ReadProcessMemory()};
  ASSERT_TRUE(memory.has_value());
  EXPECT_GT(memory->resident, 0u);

  CScanStats stats;
  stats.Start();
  stats.SampleMemory();
  const std::vector<std::string> lines{stats.Report(std::chrono::seconds(1))};
  ASSERT_EQ(2u, lines.size());
  EXPECT_EQ(0u, lines[1].find("memory - at the start resident "));
#else
  GTEST_SKIP() << "this platform doesn't tell a process's memory";
#endif
}

// Only a probe or a scraper call of 30 s or more is logged as it ends
TEST(TestScanStats, OnlyALongProbeOrCallIsSlow)
{
  using namespace std::chrono_literals;
  EXPECT_FALSE(CScanStats::Slow(29s));
  EXPECT_TRUE(CScanStats::Slow(30s));
}
