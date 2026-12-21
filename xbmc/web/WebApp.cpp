/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebApp.h"

#include "ServiceBroker.h"
#include "addons/Addon.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "filesystem/File.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "web/WebViewManager.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace KODI::WEB
{
namespace
{
//! The folder of a file the web app names: its own, or that of a web app module it depends on
bool FolderOfFile(const ADDON::CAddon& webapp, const std::string& module, std::string& folder)
{
  if (module.empty())
  {
    folder = webapp.Path();
    return true;
  }

  if (std::ranges::none_of(webapp.GetDependencies(), [&module](const ADDON::DependencyInfo& dep)
                           { return dep.id == module; }))
    return false;

  ADDON::AddonPtr owner;
  if (!CServiceBroker::GetAddonMgr().GetAddon(module, owner, ADDON::AddonType::WEBAPP_MODULE,
                                              ADDON::OnlyEnabled::CHOICE_YES))
    return false;

  folder = owner->Path();
  return true;
}

unsigned int ViewportSize(const ADDON::CExtValues& values, const std::string& attribute)
{
  return static_cast<unsigned int>(std::max(values.GetValue(attribute).asInteger(), 0));
}
} // namespace

bool WebAppsSupported(const CWebViewManager& manager)
{
  return manager.CanShowViews();
}

bool WebAppsSupported()
{
  return WebAppsSupported(*CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>());
}

std::string WebAppElement(const ADDON::CAddonType& type,
                          const std::string& element,
                          const std::string& id)
{
  for (const auto& [name, values] : type.GetValues())
  {
    if (name == element && values.GetValue(element + "@id").asString() == id)
      return values.GetValue(element).asString();
  }
  return {};
}

std::string WebAppStartUrl(ADDON::CAddon& webapp)
{
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  if (!type)
    return {};

  std::string url = WebAppElement(*type, "starturl", webapp.GetSetting("starturl"));
  if (url.empty())
    url = type->GetValue("@starturl").asString();
  return url;
}

bool WebAppViewSetup(ADDON::CAddon& webapp, WebViewSetup& setup, std::string& failed)
{
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  if (!type)
  {
    failed = "addon.xml";
    return false;
  }

  setup.storageProfile = webapp.ID();

  const std::string identity = webapp.GetSetting("identity");
  setup.userAgent = identity == "custom" ? webapp.GetSetting("useragent")
                                         : WebAppElement(*type, "useragent", identity);

  for (const auto& [element, values] : type->GetValues())
  {
    if (element == "viewport")
    {
      setup.viewportWidth = ViewportSize(values, "viewport@width");
      setup.viewportHeight = ViewportSize(values, "viewport@height");
      continue;
    }
    if (element != "userscript")
      continue;

    const std::string file = values.GetValue("userscript").asString();
    const std::string module = values.GetValue("userscript@addon").asString();
    std::string folder;
    std::vector<uint8_t> source;
    if (!FolderOfFile(webapp, module, folder) ||
        XFILE::CFile().LoadFile(URIUtils::AddFileToFolder(folder, file), source) < 0)
    {
      failed = module.empty() ? file : module + "/" + file;
      CLog::LogF(LOGERROR, "{}: the web app's file {} is missing or cannot be used", webapp.ID(),
                 failed);
      return false;
    }
    setup.documentStartScripts.push_back({std::string(source.begin(), source.end()), true});
  }
  return true;
}

} // namespace KODI::WEB
