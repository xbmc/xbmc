/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/PlatformFileSystem.h"

#include "platform/android/filesystem/APKDirectory.h"
#include "platform/android/filesystem/APKFile.h"
#include "platform/android/filesystem/AndroidAppDirectory.h"
#include "platform/android/filesystem/AndroidAppFile.h"
#include "platform/posix/filesystem/PosixDirectory.h"
#include "platform/posix/filesystem/PosixFile.h"

using namespace XFILE;

IFile* XFILE::CreatePlatformFile(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CPosixFile();
  if (url.IsProtocol("apk"))
    return new CAPKFile();
  if (url.IsProtocol("androidapp"))
    return new CFileAndroidApp();
  return nullptr;
}

IDirectory* XFILE::CreatePlatformDirectory(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CPosixDirectory();
  if (url.IsProtocol("apk"))
    return new CAPKDirectory();
  if (url.IsProtocol("androidapp"))
    return new CAndroidAppDirectory();
  return nullptr;
}
