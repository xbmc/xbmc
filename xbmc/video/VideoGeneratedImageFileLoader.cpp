/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoGeneratedImageFileLoader.h"

#include "DVDFileInfo.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "VideoInfoScannerLookups.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/IFileTypes.h"
#include "guilib/Texture.h"
#include "imagefiles/ImageFileURL.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/URIUtils.h"

#include <charconv>

namespace KODI::VIDEO
{

bool CVideoGeneratedImageFileLoader::CanLoad(const std::string& specialType) const
{
  return specialType == "video";
}

namespace
{
std::string GetPathWithRarOptions(const std::string& path)
{
  CURL url(path);
  std::string opts = url.GetOptions();
  if (opts.find("flags") != std::string::npos)
    return path;
  if (!opts.empty())
    opts += "&flags=8";
  else
    opts = "?flags=8";
  url.SetOptions(opts);
  g_directoryCache.ClearDirectory(CURL(url.GetWithoutFilename()));
  return url.Get();
}
} // namespace

std::unique_ptr<CTexture> CVideoGeneratedImageFileLoader::Load(
    const IMAGE_FILES::CImageFileURL& imageFile) const
{
  if (!CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_MYVIDEOS_EXTRACTTHUMB))
  {
    return {};
  }

  const std::string& filePath = imageFile.GetTargetFile();
  const CFileItem item{URIUtils::IsInRAR(filePath) ? GetPathWithRarOptions(filePath) : filePath,
                       false};

  std::string chapterOption = imageFile.GetOption("chapter");
  int chapter = 0;
  std::from_chars(chapterOption.data(), chapterOption.data() + chapterOption.size(), chapter);

  // Decoding a frame from a point in the file reads little of it, so while a scan probes files it
  // is read without the file cache, as they are
  return CDVDFileInfo::ExtractThumbToTexture(item, chapter,
                                             CScanProbe::Scanning() ? XFILE::READ_NO_CACHE : 0);
}

} // namespace KODI::VIDEO
