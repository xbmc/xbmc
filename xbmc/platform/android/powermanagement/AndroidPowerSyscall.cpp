/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AndroidPowerSyscall.h"

#include "utils/log.h"

#include "platform/android/activity/XBMCApp.h"

IPowerSyscall* CAndroidPowerSyscall::CreateInstance()
{
  return new CAndroidPowerSyscall();
}

void CAndroidPowerSyscall::Register()
{
  IPowerSyscall::RegisterPowerSyscall(CAndroidPowerSyscall::CreateInstance);
}

int CAndroidPowerSyscall::BatteryLevel()
{
  return CXBMCApp::Get().GetBatteryLevel();
}

bool CAndroidPowerSyscall::PumpPowerEvents(IPowerEventsCallback* callback)
{
  switch (m_state.exchange(REPORTED))
  {
    case SUSPENDED:
      if (m_suspended)
        return false;
      m_suspended = true;
      callback->OnSleep();
      CLog::Log(LOGINFO, "{}: OnSleep called", __FUNCTION__);
      return true;
    case RESUMED:
      if (!m_suspended)
        return false;
      m_suspended = false;
      callback->OnWake();
      CLog::Log(LOGINFO, "{}: OnWake called", __FUNCTION__);
      return true;
    default:
      return false;
  }
}
