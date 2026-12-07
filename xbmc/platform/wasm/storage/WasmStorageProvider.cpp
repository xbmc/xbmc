/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WasmStorageProvider.h"

#include "filesystem/wasm/DeviceFolder.h"
#include "utils/URIUtils.h"

#include <optional>

namespace
{
std::optional<XFILE::DeviceFolder> FindChosenFolder(const std::string& path)
{
  for (const XFILE::DeviceFolder& folder : XFILE::CDeviceFolderDirectory::GetFolders())
  {
    if (URIUtils::CompareWithoutSlashAtEnd(folder.path, path))
      return folder;
  }
  return std::nullopt;
}
} // namespace

std::unique_ptr<IStorageProvider> IStorageProvider::CreateInstance()
{
  return std::make_unique<CWasmStorageProvider>();
}

void CWasmStorageProvider::GetLocalDrives(std::vector<CMediaSource>& localDrives)
{
  CMediaSource share;
  share.strPath = "/";
  share.strName = "Root";
  share.m_iDriveType = SourceType::LOCAL;
  localDrives.push_back(share);

  for (const XFILE::DeviceFolder& folder : XFILE::CDeviceFolderDirectory::GetFolders())
  {
    CMediaSource folderShare;
    folderShare.strPath = folder.path;
    folderShare.strName = folder.name;
    folderShare.m_iDriveType = SourceType::LOCAL;
    localDrives.push_back(folderShare);
  }
}

std::vector<std::string> CWasmStorageProvider::GetDiskUsage()
{
  return {};
}

bool CWasmStorageProvider::CanAddLocalDrive()
{
  return XFILE::CDeviceFolderDirectory::IsPickerAvailable();
}

bool CWasmStorageProvider::AddLocalDrive(CMediaSource& drive)
{
  XFILE::DeviceFolder folder;
  if (!XFILE::CDeviceFolderDirectory::PickFolder(folder))
    return false;

  drive.strPath = folder.path;
  drive.strName = folder.name;
  drive.m_iDriveType = SourceType::LOCAL;
  return true;
}

bool CWasmStorageProvider::CanRemoveLocalDrive(const std::string& path)
{
  return FindChosenFolder(path).has_value();
}

bool CWasmStorageProvider::RemoveLocalDrive(const std::string& path)
{
  const std::optional<XFILE::DeviceFolder> folder = FindChosenFolder(path);
  return folder && XFILE::CDeviceFolderDirectory::RemoveFolder(*folder);
}
