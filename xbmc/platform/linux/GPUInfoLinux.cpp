/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GPUInfoLinux.h"

#include "ServiceBroker.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/Temperature.h"

#include "platform/linux/SysfsPath.h"

#include <array>
#include <string>
#include <string_view>

#include <dirent.h>

namespace
{
constexpr std::array<std::string_view, 4> SENSORS = {
    "amdgpu",
    "radeon",
    "nouveau",
    "gpu_thermal",
};

int DisplayAdapterCount()
{
  int count = 0;

  DIR* dir = opendir("/sys/bus/pci/devices");
  if (!dir)
    return 0;

  struct dirent* entry;
  while ((entry = readdir(dir)) != nullptr)
  {
    if (entry->d_name[0] == '.')
      continue;

    const auto cls = CSysfsPath{std::string{"/sys/bus/pci/devices/"} + entry->d_name + "/class"}
                         .Get<std::string>();
    if (cls.has_value() && cls->size() >= 4 && cls->substr(0, 4) == "0x03")
      ++count;
  }

  closedir(dir);

  return count;
}

std::string FindSensor()
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  const auto advancedSettings = settings ? settings->GetAdvancedSettings() : nullptr;

  if (advancedSettings && !advancedSettings->m_gpuTempHwmon.empty())
    return HwmonTemperaturePathExact(advancedSettings->m_gpuTempHwmon);

  // with several display adapters a built-in name cannot say whose
  // temperature it reports
  if (DisplayAdapterCount() > 1)
  {
    CLog::LogF(LOGWARNING, "several display adapters present, no GPU temperature sensor selected, "
                           "use gputemphwmon in advancedsettings.xml to name one");
    return {};
  }

  // the PCI scan misses GPUs that are not on PCI (a built-in GPU next to a PCIe
  // card, for example); several resolvable names are the same ambiguity
  std::string path;
  for (const auto& sensor : SENSORS)
  {
    const std::string candidate{HwmonTemperaturePathExact(sensor)};
    if (candidate.empty())
      continue;

    if (!path.empty())
    {
      CLog::LogF(LOGWARNING,
                 "several GPU temperature sensors found ({} and {}), no sensor selected, "
                 "use gputemphwmon in advancedsettings.xml to name one",
                 path, candidate);
      return {};
    }

    path = candidate;
  }

  return path;
}
} // namespace

std::unique_ptr<CGPUInfo> CGPUInfo::GetGPUInfo()
{
  return std::make_unique<CGPUInfoLinux>();
}

const std::string& CGPUInfoLinux::TemperaturePath() const
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  const auto advancedSettings = settings ? settings->GetAdvancedSettings() : nullptr;
  const std::string selector = advancedSettings ? advancedSettings->m_gpuTempHwmon : std::string{};

  // re-resolve when a profile switch changes the configured sensor
  if (!m_tempPathResolved || selector != m_sensorSelector)
  {
    m_tempPath = FindSensor();
    m_sensorSelector = selector;
    m_tempPathResolved = true;
  }

  return m_tempPath;
}

bool CGPUInfoLinux::SupportsPlatformTemperature() const
{
  return !TemperaturePath().empty();
}

bool CGPUInfoLinux::GetGPUPlatformTemperature(CTemperature& temperature) const
{
  auto temp = CSysfsPath(TemperaturePath()).Get<double>();
  if (!temp.has_value())
    return false;

  temperature = CTemperature::CreateFromCelsius(*temp / 1000.0);
  temperature.SetValid(true);

  return true;
}
