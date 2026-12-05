/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/PlatformFileSystem.h"

#include "platform/win10/filesystem/WinLibraryDirectory.h"
#include "platform/win10/filesystem/WinLibraryFile.h"
#include "platform/win32/filesystem/Win32Directory.h"
#include "platform/win32/filesystem/Win32File.h"

using namespace XFILE;

IFile* XFILE::CreatePlatformFile(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
  {
    if (CWinLibraryFile::IsInAccessList(url))
      return new CWinLibraryFile();
    return new CWin32File();
  }
  if (CWinLibraryFile::IsValid(url))
    return new CWinLibraryFile();
  return nullptr;
}

IDirectory* XFILE::CreatePlatformDirectory(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CWin32Directory();
  if (CWinLibraryDirectory::IsValid(url))
    return new CWinLibraryDirectory();
  return nullptr;
}
