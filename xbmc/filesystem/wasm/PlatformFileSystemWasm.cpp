/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "URL.h"
#include "filesystem/PlatformFileSystem.h"
#include "filesystem/wasm/DeviceFolder.h"
#include "filesystem/wasm/XhrFile.h"

#include "platform/posix/filesystem/PosixDirectory.h"
#include "platform/posix/filesystem/PosixFile.h"
#include "platform/wasm/network/TizenSockets.h"

using namespace XFILE;

IFile* XFILE::CreatePlatformFile(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CPosixFile();
  if (url.IsProtocol("device"))
    return new CDeviceFolderFile();
  if ((url.IsProtocol("http") || url.IsProtocol("https")) && !kodi_wasm_has_sockets())
    return new CXhrFile();
  return nullptr;
}

IDirectory* XFILE::CreatePlatformDirectory(const CURL& url)
{
  if (url.IsProtocol("file") || url.GetProtocol().empty())
    return new CPosixDirectory();
  if (url.IsProtocol("device"))
    return new CDeviceFolderDirectory();
  return nullptr;
}
