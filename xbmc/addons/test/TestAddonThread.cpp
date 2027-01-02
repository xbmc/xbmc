/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "addons/kodi-dev-kit/include/kodi/tools/Thread.h"

#include <atomic>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace
{
class CShortThread : public kodi::tools::CThread
{
public:
  ~CShortThread() override { StopThread(); }

  std::atomic<int> m_runs{0};

protected:
  void Process() override { ++m_runs; }
};
} // unnamed namespace

// Only a build with the address or thread sanitizer reliably catches a failure here
TEST(TestAddonThread, IsRunningDuringRestart)
{
  constexpr int RESTARTS = 5000;

  AddonToKodiFuncTable_Addon toKodi{};
  toKodi.addon_log_msg = [](const KODI_ADDON_BACKEND_HDL, const int, const char*) {};
  AddonGlobalInterface addonInterface{};
  addonInterface.toKodi = &toKodi;
  // CPrivateBase::m_interface is defined in TestGameClientHardwareRendering.cpp
  AddonGlobalInterface* const previous = kodi::addon::CPrivateBase::m_interface;
  kodi::addon::CPrivateBase::m_interface = &addonInterface;

  {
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
      thread.CreateThread();
      thread.StopThread();
    }

    stop = true;
    for (auto& reader : readers)
      reader.join();

    EXPECT_EQ(RESTARTS, thread.m_runs);
    EXPECT_FALSE(thread.IsRunning());
  }

  kodi::addon::CPrivateBase::m_interface = previous;
}
