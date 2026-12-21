/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebApp.h"

#include "ServiceBroker.h"
#include "URL.h"
#include "addons/Addon.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "filesystem/File.h"
#include "utils/StringUtils.h"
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

//! \p page and \p other name the same host and port, the host case-insensitive
bool SameHostAndPort(const CURL& page, const CURL& other)
{
  return !page.GetHostName().empty() &&
         StringUtils::EqualsNoCase(page.GetHostName(), other.GetHostName()) &&
         page.GetPort() == other.GetPort();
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

bool IsSamePage(std::string_view url, std::string_view other)
{
  const CURL page{std::string(url)};
  const CURL otherPage{std::string(other)};
  return SameHostAndPort(page, otherPage) && page.GetFileName() == otherPage.GetFileName();
}

std::vector<std::string> WebAppStartUrls(const ADDON::CAddon& webapp)
{
  std::vector<std::string> urls;
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  if (!type)
    return urls;

  for (const auto& [element, values] : type->GetValues())
  {
    if (element == "starturl")
      urls.push_back(values.GetValue(element).asString());
  }
  if (const std::string url = type->GetValue("@starturl").asString(); !url.empty())
    urls.push_back(url);
  return urls;
}

std::vector<std::string> WebAppHandledUrls(const ADDON::CAddon& webapp)
{
  std::vector<std::string> urls;
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  if (!type)
    return urls;

  for (const auto& [element, values] : type->GetValues())
  {
    if (element == "handles")
      urls.push_back(values.GetValue(element).asString());
  }
  return urls;
}

bool IsUnderPage(std::string_view url, std::string_view pattern)
{
  const CURL page{std::string(url)};
  const CURL patternPage{std::string(pattern)};
  if (!SameHostAndPort(page, patternPage))
    return false;

  const std::string_view protocol = page.GetProtocol();
  if ((protocol != "http" && protocol != "https") || protocol != patternPage.GetProtocol())
    return false;

  const std::string_view path = page.GetFileName();
  const std::string_view patternPath = patternPage.GetFileName();
  return path == patternPath ||
         (path.starts_with(patternPath) &&
          (patternPath.empty() || patternPath.back() == '/' || path.at(patternPath.size()) == '/'));
}

bool WebAppOpensUrl(const ADDON::CAddon& webapp, const std::string& url)
{
  return std::ranges::any_of(WebAppStartUrls(webapp),
                             [&url](const std::string& start) { return IsSamePage(url, start); }) ||
         std::ranges::any_of(WebAppHandledUrls(webapp), [&url](const std::string& pattern)
                             { return IsUnderPage(url, pattern); });
}

} // namespace KODI::WEB
