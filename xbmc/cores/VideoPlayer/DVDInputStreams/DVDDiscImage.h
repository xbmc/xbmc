/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"

#include <string>

namespace KODI::VIDEO::DVD
{
// The disc image that path is the root folder of, or an empty string if it is any other folder
inline std::string GetDiscImageOfRoot(const std::string& path)
{
  const CURL url(path);
  const bool isInsideImage{url.IsProtocol("udf") || url.IsProtocol("iso9660")};
  return isInsideImage && url.GetFileName().empty() ? url.GetHostName() : std::string{};
}
} // namespace KODI::VIDEO::DVD
