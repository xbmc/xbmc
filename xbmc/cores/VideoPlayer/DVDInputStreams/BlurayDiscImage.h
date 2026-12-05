/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "utils/URIUtils.h"

#include <string>

namespace KODI::VIDEO::BLURAY
{
// The disc image a bluray:// path reads from, or an empty string if the path is not inside one.
// A udf:// root is unwrapped only when it names the image itself, so a folder inside the image
// keeps its place.
inline std::string GetDiscImageRoot(const std::string& path)
{
  if (!URIUtils::IsProtocol(path, "bluray"))
    return {};

  std::string root{CURL(path).GetHostName()};
  const CURL url(root);
  if (url.IsProtocol("udf") && url.GetFileName().empty())
    root = url.GetHostName();

  return CURL(root).IsDiscImage() ? root : std::string{};
}
} // namespace KODI::VIDEO::BLURAY
