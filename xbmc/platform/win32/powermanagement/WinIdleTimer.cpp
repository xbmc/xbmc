/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#include "powermanagement/WinIdleTimer.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"

#include "platform/win32/powermanagement/Win32PowerSyscall.h"

#include <atomic>

#include <windows.h>

namespace
{
class CKeepAwakeRequest
{
public:
  CKeepAwakeRequest()
  {
    wchar_t reason[] = L"Kodi media playback";
    POWER_REQUEST_CONTEXT context = {};
    context.Version = POWER_REQUEST_CONTEXT_VERSION;
    context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    context.Reason.SimpleReasonString = reason;
    m_request = PowerCreateRequest(&context);
  }

  ~CKeepAwakeRequest()
  {
    Reset();
    if (m_request != INVALID_HANDLE_VALUE)
      CloseHandle(m_request);
  }

  bool IsActive() const { return m_active; }

  void Reset()
  {
    if (m_active)
      Set(false);
  }

  void Set(bool active)
  {
    if (m_request == INVALID_HANDLE_VALUE || m_active == active)
      return;

    if (active)
    {
      PowerSetRequest(m_request, PowerRequestSystemRequired);
      PowerSetRequest(m_request, PowerRequestDisplayRequired);
    }
    else
    {
      PowerClearRequest(m_request, PowerRequestDisplayRequired);
      PowerClearRequest(m_request, PowerRequestSystemRequired);
    }
    m_active = active;
  }

private:
  HANDLE m_request{INVALID_HANDLE_VALUE};
  std::atomic_bool m_active{false};
};

CKeepAwakeRequest& GetKeepAwakeRequest()
{
  static CKeepAwakeRequest request;
  return request;
}
} // namespace

void CWinIdleTimer::StartZero()
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  // During video playback the persistent power request handles this, so avoid
  // the periodic calls that abort Modern Standby's Screen Off phase. All other
  // activity paths still need to reset the Windows idle timers here.
  if (!appPower->IsDPMSActive() && !GetKeepAwakeRequest().IsActive() &&
      !CWin32PowerSyscall::IsModernStandbyDisplayOff())
    SetThreadExecutionState(ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
  CStopWatch::StartZero();
}

void CWinIdleTimer::SetKeepAwake(bool active)
{
  const bool wasActive = GetKeepAwakeRequest().IsActive();
  GetKeepAwakeRequest().Set(active);

  // The request replaces the periodic idle-timer resets during video playback.
  // On the transition back to inactivity, refresh the timer once so that input
  // Windows did not see (e.g. JSON-RPC) does not leave an already expired
  // timer behind. Do not wake the display while DPMS is active.
  if (wasActive && !active)
  {
    const auto& components = CServiceBroker::GetAppComponents();
    const auto appPower = components.GetComponent<CApplicationPowerHandling>();
    if (!appPower->IsDPMSActive() && !CWin32PowerSyscall::IsModernStandbyDisplayOff())
      SetThreadExecutionState(ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
  }
}

void CWinIdleTimer::ResetKeepAwake()
{
  GetKeepAwakeRequest().Reset();
}
