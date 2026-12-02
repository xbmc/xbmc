/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/PlatformFileSystem.h"

#include "platform/win32/filesystem/Win32Directory.h"
#include "platform/win32/filesystem/Win32File.h"

using namespace XFILE;

IFile* XFILE::CreatePlatformFile(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CWin32File();
  return nullptr;
}

IDirectory* XFILE::CreatePlatformDirectory(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CWin32Directory();
  return nullptr;
}
