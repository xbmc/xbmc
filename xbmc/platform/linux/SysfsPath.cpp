/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SysfsPath.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <limits.h>
#include <vector>

#include <dirent.h>
#include <unistd.h>

bool CSysfsPath::Exists()
{
  std::ifstream file(m_path);

  if (!file.is_open())
    return false;

  return true;
}

template<>
std::optional<std::string> CSysfsPath::Get()
{
  try
  {
    std::ifstream file(m_path);

    std::string value;

    std::getline(file, value);

    if (file.bad())
    {
      CLog::LogF(LOGERROR, "error reading from '{}'", m_path);
      return std::nullopt;
    }

    return value;
  }
  catch (const std::exception& e)
  {
    CLog::LogF(LOGERROR, "exception reading from '{}': {}", m_path, e.what());
    return std::nullopt;
  }
}

namespace
{
struct HwmonDevice
{
  int index;
  std::string name;
  std::string identity; // last component of the resolved "device" link
};

std::string HwmonDir(int index)
{
  return "/sys/class/hwmon/hwmon" + std::to_string(index);
}

std::string DeviceIdentity(const std::string& dir)
{
  char buffer[PATH_MAX + 1];
  const ssize_t length = readlink((dir + "/device").c_str(), buffer, sizeof(buffer) - 1);
  if (length <= 0)
    return {};

  const std::string target{buffer, static_cast<std::size_t>(length)};
  const std::size_t slash = target.find_last_of('/');
  return slash == std::string::npos ? target : target.substr(slash + 1);
}

std::vector<HwmonDevice> HwmonDevices()
{
  std::vector<HwmonDevice> devices;

  DIR* dir = opendir("/sys/class/hwmon");
  if (!dir)
    return devices;

  struct dirent* entry;
  while ((entry = readdir(dir)) != nullptr)
  {
    const std::string_view entryName{entry->d_name};
    if (!entryName.starts_with("hwmon"))
      continue;

    char* end;
    const long index = strtol(entry->d_name + 5, &end, 10);
    if (end == entry->d_name + 5 || *end != '\0')
      continue;

    const std::string dirName{HwmonDir(static_cast<int>(index))};

    CSysfsPath namePath{dirName + "/name"};
    if (!namePath.Exists())
      continue;

    const auto name = namePath.Get<std::string>();
    if (!name.has_value())
      continue;

    devices.push_back({static_cast<int>(index), *name, DeviceIdentity(dirName)});
  }

  closedir(dir);

  std::sort(devices.begin(), devices.end(),
            [](const HwmonDevice& lhs, const HwmonDevice& rhs) { return lhs.index < rhs.index; });

  return devices;
}

} // namespace

std::string HwmonTemperaturePath(std::string_view sensor)
{
  const std::size_t slash = sensor.find('/');
  const std::string_view name = sensor.substr(0, slash);
  const std::string input{slash == std::string_view::npos ? "temp1_input"
                                                          : sensor.substr(slash + 1)};

  for (const auto& device : HwmonDevices())
  {
    if (device.name != name)
      continue;

    const std::string temperature{HwmonDir(device.index) + "/" + input};
    if (CSysfsPath{temperature}.Exists())
      return temperature;
  }

  return {};
}

std::string HwmonTemperaturePathExact(std::string_view sensor)
{
  const std::size_t slash = sensor.find('/');
  const std::string_view wanted = sensor.substr(0, slash);
  const std::string input{slash == std::string_view::npos ? "temp1_input"
                                                          : sensor.substr(slash + 1)};

  const auto devices = HwmonDevices();

  // the selector names a device, or the identity of the device it is backed by
  const bool byIdentity = std::none_of(devices.begin(), devices.end(), [wanted](const auto& device)
                                       { return device.name == wanted; });

  int matches = 0;
  std::optional<int> index;

  for (const auto& device : devices)
  {
    const std::string_view match{byIdentity ? device.identity : device.name};
    if (match.empty() || match != wanted)
      continue;

    index = device.index;
    ++matches;
  }

  if (matches == 0)
    return {};

  if (matches > 1)
  {
    CLog::LogF(LOGWARNING, "hwmon sensor '{}' matches {} devices, name one of them to select it",
               wanted, matches);
    return {};
  }

  const std::string temperature{HwmonDir(*index) + "/" + input};
  if (!CSysfsPath{temperature}.Exists())
    return {};

  return temperature;
}
