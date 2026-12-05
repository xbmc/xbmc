/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/PlatformFileSystem.h"

#include "platform/darwin/tvos/filesystem/TVOSDirectory.h"
#include "platform/darwin/tvos/filesystem/TVOSFile.h"
#include "platform/posix/filesystem/PosixDirectory.h"
#include "platform/posix/filesystem/PosixFile.h"

using namespace XFILE;

IFile* XFILE::CreatePlatformFile(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
  {
    if (CTVOSFile::WantsFile(url))
      return new CTVOSFile();
    return new CPosixFile();
  }
  return nullptr;
}

IDirectory* XFILE::CreatePlatformDirectory(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
  {
    if (CTVOSDirectory::WantsDirectory(url))
      return new CTVOSDirectory();
    return new CPosixDirectory();
  }
  return nullptr;
}
