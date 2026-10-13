/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "threads/Thread.h"

#include <atomic>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace
{
class CShortThread : public CThread
{
public:
  CShortThread() : CThread("TestThread") {}
  ~CShortThread() override { StopThread(); }

protected:
  void Process() override { ++m_runs; }

public:
  std::atomic<int> m_runs{0};
};
} // unnamed namespace

// Only a build with the address or thread sanitizer reliably catches a failure here
TEST(TestThread, IsRunningDuringRestart)
{
  constexpr int RESTARTS = 5000;

  CShortThread thread;
  std::atomic<bool> stop{false};

  std::vector<std::thread> readers;
  for (int i = 0; i < 4; ++i)
  {
    readers.emplace_back(
        [&thread, &stop]
        {
          while (!stop)
            thread.IsRunning();
        });
  }

  for (int i = 0; i < RESTARTS; ++i)
  {
    thread.Create();
    thread.StopThread();
  }

  stop = true;
  for (auto& reader : readers)
    reader.join();

  EXPECT_EQ(RESTARTS, thread.m_runs);
  EXPECT_FALSE(thread.IsRunning());
}
