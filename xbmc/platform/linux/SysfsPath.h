/*
 *  Copyright (C) 2011-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/log.h"

#include <exception>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

class CSysfsPath
{
public:
  CSysfsPath() = default;
  CSysfsPath(const std::string& path) : m_path(path) {}
  ~CSysfsPath() = default;

  bool Exists();

  template<typename T>
  std::optional<T> Get()
  {
    try
    {
      std::ifstream file(m_path);

      T value;

      file >> value;

      // failbit is set when the extraction fails, e.g. the device disappeared,
      // badbit only on I/O errors
      if (!file)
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

private:
  std::string m_path;
};

template<>
std::optional<std::string> CSysfsPath::Get<std::string>();

/*! \brief Find a temperature input of a named hwmon device, "amdgpu" or
 *         "amdgpu/temp2_input"; the first match, empty if there is no such
 *         device or input */
std::string HwmonTemperaturePath(std::string_view sensor);

/*! \brief Find a temperature input of one specific hwmon device. \a sensor is
 *         the device name or the identity of the device it is backed by, e.g.
 *         the PCI address "0000:01:00.0", optionally followed by the input to
 *         read after a slash. Empty if there is no such device or input, or if
 *         the name matches more than one device and no identity was given to
 *         tell them apart */
std::string HwmonTemperaturePathExact(std::string_view sensor);
