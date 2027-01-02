/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Temperature.h"

#include "platform/posix/CPUInfoPosix.h"

#include <map>
#include <string>
#include <vector>

class CCPUInfoLinux : public CCPUInfoPosix
{
public:
  CCPUInfoLinux();
  ~CCPUInfoLinux() = default;

  bool SupportsCoreUsage() const override { return true; }
  int GetUsedPercentage() override;
  float GetCPUFrequency() override;
  bool GetTemperature(CTemperature& temperature) override;
  std::vector<ThreadCpuTime> GetThreadCpuTimes() override;

private:
  std::string m_freqPath;
  std::string m_tempPath;
  std::map<int, CoreInfo> m_knownCores; //!< by number, also those that went offline
};
