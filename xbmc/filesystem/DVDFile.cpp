/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDFile.h"

#include "URL.h"
#include "utils/URIUtils.h"

using namespace XFILE;

std::string CDVDFile::TranslatePath(const CURL& url)
{
  const std::string path{url.Get()};
  if (!URIUtils::IsDiscMenuPath(path) && URIUtils::GetDiscTitleFromPath(path) < 1)
    return {};
  return URIUtils::GetDiscFile(path);
}
