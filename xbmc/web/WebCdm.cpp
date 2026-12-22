/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebCdm.h"

#include "FileItemList.h"
#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#ifdef TARGET_WINDOWS
#include "platform/win32/dirent.h" // For S_ISREG compatibility macro
#endif
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace KODI::WEB
{
inline constexpr std::size_t MAX_ENGINE_ABILITIES_DEPTH = 1;

std::string WidevineCdmDirectory()
{
  ADDON::AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon("inputstream.adaptive", addon,
                                              ADDON::AddonType::INPUTSTREAM,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return {};

  const std::string path = addon->GetSetting("DECRYPTERPATH");
  return path.empty() ? path : CSpecialProtocol::TranslatePath(path);
}

// hidden files too, and archives as files: the fingerprint covers the directory as installed
std::string WidevineCdmIn(const std::string& directory)
{
  if (directory.empty() || !XFILE::CDirectory::Exists(directory))
    return {};

  CFileItemList files;
  if (!XFILE::CDirectory::GetDirectory(directory, files, "",
                                       XFILE::DIR_FLAG_NO_FILE_DIRS | XFILE::DIR_FLAG_GET_HIDDEN))
    return {};

  std::vector<std::string> names;
  for (const auto& file : files)
    names.push_back(file->GetPath());
  std::ranges::sort(names);

  std::string fingerprint;
  for (const std::string& name : names)
  {
    struct __stat64 info = {};
    if (XFILE::CFile::Stat(name, &info) != 0 || !S_ISREG(info.st_mode))
      continue;
    fingerprint += StringUtils::Format("{} {} {}", name, info.st_size, info.st_mtime);
  }
  return fingerprint;
}

bool WebAppWantsCdm(const ADDON::IAddon& webapp, const WebViewSetup& setup)
{
  if (!setup.encryptedMedia ||
      std::ranges::none_of(webapp.GetDependencies(), [](const ADDON::DependencyInfo& dependency)
                           { return dependency.id == INPUTSTREAMHELPER; }))
    return false;

  ADDON::AddonPtr helper;
  return CServiceBroker::GetAddonMgr().GetAddon(INPUTSTREAMHELPER, helper,
                                                ADDON::OnlyEnabled::CHOICE_YES) &&
         WidevineCdmIn(WidevineCdmDirectory()).empty();
}

std::optional<WebEngineAbilities> LoadEngineAbilities(const std::string& file,
                                                      const std::string& addonId,
                                                      const std::string& addonVersion)
{
  std::vector<uint8_t> content;
  if (!XFILE::CFile::Exists(file, false) || XFILE::CFile().LoadFile(file, content) <= 0)
    return {};

  CVariant report;
  if (!CJSONVariantParser::Parse(std::string(content.begin(), content.end()), report,
                                 MAX_ENGINE_ABILITIES_DEPTH) ||
      !report.isObject() || report["addon"].asString() != addonId ||
      report["version"].asString() != addonVersion || addonId.empty())
    return {};

  WebEngineAbilities abilities;
  abilities.engine = report["engine"].asString();
  abilities.product = report["product"].asString();
  abilities.encryptedMedia = report["encryptedMedia"].asBoolean();
  abilities.cdmFromKodi = report["cdmFromKodi"].asBoolean();
  abilities.uplink = report["uplink"].asBoolean();
  abilities.videoToKodi = report["videoToKodi"].asBoolean();
  abilities.audioToKodi = report["audioToKodi"].asBoolean();
  abilities.contentRules = report["contentRules"].asBoolean();
  return abilities;
}

void SaveEngineAbilities(const std::string& file,
                         const std::string& addonId,
                         const std::string& addonVersion,
                         const WebEngineAbilities& abilities)
{
  CVariant report(CVariant::VariantTypeObject);
  report["addon"] = addonId;
  report["version"] = addonVersion;
  report["engine"] = abilities.engine;
  report["product"] = abilities.product;
  report["encryptedMedia"] = abilities.encryptedMedia;
  report["cdmFromKodi"] = abilities.cdmFromKodi;
  report["uplink"] = abilities.uplink;
  report["videoToKodi"] = abilities.videoToKodi;
  report["audioToKodi"] = abilities.audioToKodi;
  report["contentRules"] = abilities.contentRules;

  std::string content;
  XFILE::CFile out;
  if (!CJSONVariantWriter::Write(report, content, true) || !out.OpenForWrite(file, true) ||
      out.Write(content.data(), content.size()) != static_cast<ssize_t>(content.size()))
    CLog::Log(LOGERROR, "cannot keep the report of the web engine in {}", file);
}

} // namespace KODI::WEB
