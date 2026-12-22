/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebCdm.h"

#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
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

// the names the engine client looks for, in its order
std::string WidevineCdmIn(const std::string& directory)
{
  if (directory.empty())
    return {};

  for (const char* name : {"libwidevinecdm-vendor.so", "libwidevinecdm.so"})
  {
    const std::string file = URIUtils::AddFileToFolder(directory, name);
    struct __stat64 info = {};
    if (XFILE::CFile::Stat(file, &info) == 0)
      return StringUtils::Format("{} {} {}", file, info.st_size, info.st_mtime);
  }
  return {};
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
                                                      const std::string& client)
{
  std::vector<uint8_t> content;
  if (!XFILE::CFile::Exists(file, false) || XFILE::CFile().LoadFile(file, content) <= 0)
    return {};

  CVariant report;
  if (!CJSONVariantParser::Parse(std::string(content.begin(), content.end()), report) ||
      !report.isObject() || report["client"].asString() != client || client.empty())
    return {};

  WebEngineAbilities abilities;
  abilities.engine = report["engine"].asString();
  abilities.encryptedMedia = report["encryptedMedia"].asBoolean();
  abilities.cdmFromKodi = report["cdmFromKodi"].asBoolean();
  abilities.uplink = report["uplink"].asBoolean();
  abilities.videoToKodi = report["videoToKodi"].asBoolean();
  abilities.audioToKodi = report["audioToKodi"].asBoolean();
  return abilities;
}

void SaveEngineAbilities(const std::string& file,
                         const std::string& client,
                         const WebEngineAbilities& abilities)
{
  CVariant report(CVariant::VariantTypeObject);
  report["client"] = client;
  report["engine"] = abilities.engine;
  report["encryptedMedia"] = abilities.encryptedMedia;
  report["cdmFromKodi"] = abilities.cdmFromKodi;
  report["uplink"] = abilities.uplink;
  report["videoToKodi"] = abilities.videoToKodi;
  report["audioToKodi"] = abilities.audioToKodi;

  std::string content;
  XFILE::CFile out;
  if (!CJSONVariantWriter::Write(report, content, true) || !out.OpenForWrite(file, true) ||
      out.Write(content.data(), content.size()) != static_cast<ssize_t>(content.size()))
    CLog::Log(LOGERROR, "cannot keep the report of the web engine in {}", file);
}

} // namespace KODI::WEB
