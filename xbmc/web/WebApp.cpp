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
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "web/WebViewManager.h"
#include "web/filters/ContentRules.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <system_error>
#include <utility>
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

bool LoadFile(const ADDON::CAddon& webapp,
              const std::string& module,
              const std::string& file,
              std::string& content)
{
  std::string folder;
  std::vector<uint8_t> data;
  if (!FolderOfFile(webapp, module, folder) ||
      XFILE::CFile().LoadFile(URIUtils::AddFileToFolder(folder, file), data) < 0)
    return false;

  content.assign(data.begin(), data.end());
  return true;
}

//! The filters of a file of the app, under the name of the file, which no other filter of the
//! view has
bool AddContentFilter(WebViewSetup& setup,
                      const std::string& module,
                      const std::string& file,
                      const std::string& filters)
{
  const std::string name =
      module.empty() ? URIUtils::GetFileName(file) : module + "." + URIUtils::GetFileName(file);
  if (std::ranges::any_of(setup.contentFilters,
                          [&name](const WebContentFilter& filter) { return filter.name == name; }))
    return false;

  ContentRules rules = ConvertAdblockFilters(filters);
  if (rules.count == 0 || rules.count > MAX_CONTENT_RULES)
    return false;

  setup.contentFilters.push_back({name, std::move(rules.json)});
  return true;
}

unsigned int ViewportSize(const ADDON::CExtValues& values, const std::string& attribute)
{
  return static_cast<unsigned int>(std::max(values.GetValue(attribute).asInteger(), 0));
}

void AddContentFilterLists(const ADDON::AddonPtr& addon, std::vector<std::string>& lists)
{
  if (const auto webapp = std::dynamic_pointer_cast<ADDON::CAddon>(addon))
    std::ranges::move(WebAppContentFilterLists(*webapp), std::back_inserter(lists));
}

template<typename T>
std::optional<T> HbbTVId(const std::string& text)
{
  const bool hexadecimal = StringUtils::StartsWithNoCase(text, "0x");
  const char* first = text.data() + (hexadecimal ? 2 : 0);
  const char* last = text.data() + text.size();
  T value{};
  const auto [end, error] = std::from_chars(first, last, value, hexadecimal ? 16 : 10);
  if (first == last || error != std::errc() || end != last)
    return {};
  return value;
}

//! \p url with the query parameter, which the fragment, if any, still follows
std::string WithQueryParameter(const std::string& url, const std::string& parameter)
{
  const size_t fragment = url.find('#');
  std::string result = url.substr(0, fragment);
  result += result.find('?') == std::string::npos ? '?' : '&';
  result += parameter;
  if (fragment != std::string::npos)
    result += url.substr(fragment);
  return result;
}

// An HbbTV application is the same however it starts, so an app of HbbTV pages follows the PVR
// setting of every HbbTV application unless the user decided for the app.
bool SoftwareVideoDecoding(ADDON::CAddon& webapp, const ADDON::CAddonType& type)
{
  if (!WebAppIsHbbTVApplication(type))
  {
    bool allowed = false;
    return webapp.GetSettingBool(SETTING_SOFTWARE_VIDEO_DECODING, allowed) && allowed;
  }

  int choice = static_cast<int>(WebAppSoftwareDecoding::AS_FOR_HBBTV);
  webapp.GetSettingInt(SETTING_HBBTV_SOFTWARE_VIDEO_DECODING, choice);
  switch (static_cast<WebAppSoftwareDecoding>(choice))
  {
    case WebAppSoftwareDecoding::ALLOWED:
      return true;
    case WebAppSoftwareDecoding::NOT_ALLOWED:
      return false;
    default:
      return CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
          CSettings::SETTING_PVRPLAYBACK_HBBTVSOFTWAREVIDEODECODING);
  }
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

bool WebKeySystemsSupported(const CWebViewManager& manager)
{
  return manager.HasCapability(WebCapability::PLATFORM_KEY_SYSTEMS) ||
         manager.HasCapability(WebCapability::CDM_FROM_KODI);
}

bool WebKeySystemsSupported()
{
  return WebKeySystemsSupported(
      *CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>());
}

bool WebSoftwareDecodingChoiceSupported(const CWebViewManager& manager)
{
  return manager.HasCapability(WebCapability::SOFTWARE_DECODING_CHOICE);
}

bool WebSoftwareDecodingChoiceSupported()
{
  return WebSoftwareDecodingChoiceSupported(
      *CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>());
}

bool WebUplinkSupported(const CWebViewManager& manager)
{
  return manager.HasCapability(WebCapability::UPLINK);
}

bool WebUplinkSupported()
{
  return WebUplinkSupported(*CServiceBroker::GetAppComponents().GetComponent<CWebViewManager>());
}

bool WebAppEncryptedMediaOptional(const ADDON::CAddonType& type)
{
  for (const auto& [element, values] : type.GetValues())
  {
    if (element == "encryptedmedia" &&
        values.GetValue("encryptedmedia@optional").asString() == "true")
      return true;
  }
  return false;
}

bool WebAppIsHbbTVApplication(const ADDON::CAddonType& type)
{
  return std::ranges::any_of(type.GetValues(),
                             [](const auto& value) { return value.first == "hbbtv"; });
}

WebAppHbbTVIds WebAppHbbTVApplicationIds(const ADDON::CAddonType& type)
{
  return {HbbTVId<uint32_t>(type.GetValue("hbbtv@orgid").asString()),
          HbbTVId<uint16_t>(type.GetValue("hbbtv@appid").asString())};
}

bool WebAppNamesHbbTVApplication(const ADDON::CAddonType& type,
                                 uint32_t organisation,
                                 uint16_t application)
{
  const WebAppHbbTVIds ids = WebAppHbbTVApplicationIds(type);
  return ids.organisation == organisation && (!ids.application || ids.application == application);
}

bool WebAppHasRedButton(const ADDON::CAddonType& type)
{
  return !type.GetValue("redbutton@on").empty() || !type.GetValue("redbutton@off").empty();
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

  bool redButtonHides = false;
  if (!WebAppHasRedButton(*type) ||
      !webapp.GetSettingBool(SETTING_RED_BUTTON_HIDES, redButtonHides))
    return url;

  const std::string parameter =
      type->GetValue(redButtonHides ? "redbutton@on" : "redbutton@off").asString();
  return parameter.empty() ? url : WithQueryParameter(url, parameter);
}

std::vector<std::string> WebAppContentFilterLists(const ADDON::CAddon& webapp)
{
  std::vector<std::string> lists;
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  if (!type)
    return lists;

  for (const auto& [element, values] : type->GetValues())
  {
    const std::string list = values.GetValue("contentfilter@list").asString();
    if (element == "contentfilter" && !list.empty())
      lists.push_back(list);
  }
  return lists;
}

std::vector<std::string> EnabledWebAppContentFilterLists()
{
  std::vector<std::string> lists;
  ADDON::VECADDONS addons;
  CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::WEBAPP);
  for (const auto& addon : addons)
    AddContentFilterLists(addon, lists);
  return lists;
}

std::vector<std::string> EnabledWebAppContentFilterLists(const std::string& id)
{
  std::vector<std::string> lists;
  ADDON::AddonPtr addon;
  if (CServiceBroker::GetAddonMgr().GetAddon(id, addon, ADDON::AddonType::WEBAPP,
                                             ADDON::OnlyEnabled::CHOICE_YES))
    AddContentFilterLists(addon, lists);
  return lists;
}

bool WebAppViewSetup(ADDON::CAddon& webapp, WebViewSetup& setup, std::string& failed)
{
  const ADDON::CAddonType* type = webapp.Type(ADDON::AddonType::WEBAPP);
  if (!type)
  {
    failed = "addon.xml";
    return false;
  }

  if (!webapp.HasSettings())
  {
    failed = "resources/settings.xml";
    CLog::LogF(LOGERROR, "{}: the web app's settings cannot be loaded", webapp.ID());
    return false;
  }

  setup.storageProfile = webapp.ID();
  setup.uplink = webapp.GetSetting(SETTING_UPLINK);

  bool allowed = false;
  setup.encryptedMedia = !WebAppEncryptedMediaOptional(*type) ||
                         (webapp.GetSettingBool(SETTING_ENCRYPTED_MEDIA, allowed) && allowed);
  setup.softwareVideoDecoding = SoftwareVideoDecoding(webapp, *type);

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
    const std::string list = values.GetValue("contentfilter@list").asString();
    if (element == "contentfilter" && !list.empty())
    {
      setup.contentFilterLists.push_back(list);
      continue;
    }
    if (element != "userscript" && element != "contentfilter")
      continue;

    const std::string file = values.GetValue(element).asString();
    const std::string module = values.GetValue(element + "@addon").asString();
    std::string content;
    if (!LoadFile(webapp, module, file, content) ||
        (element == "contentfilter" && !AddContentFilter(setup, module, file, content)))
    {
      failed = module.empty() ? file : module + "/" + file;
      CLog::LogF(LOGERROR, "{}: the web app's file {} is missing or cannot be used", webapp.ID(),
                 failed);
      return false;
    }
    if (element == "userscript")
      setup.documentStartScripts.push_back({std::move(content), true});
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

std::shared_ptr<ADDON::CAddon> EnabledWebAppOfPage(const std::string& url)
{
  ADDON::VECADDONS addons;
  CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::WEBAPP);
  for (const auto& addon : addons)
  {
    auto webapp = std::dynamic_pointer_cast<ADDON::CAddon>(addon);
    if (webapp && std::ranges::any_of(WebAppStartUrls(*webapp), [&url](const std::string& start)
                                      { return IsSamePage(url, start); }))
      return webapp;
  }
  return {};
}

std::shared_ptr<ADDON::CAddon> EnabledWebAppOfHbbTVApplication(uint32_t organisation,
                                                               uint16_t application)
{
  ADDON::VECADDONS addons;
  CServiceBroker::GetAddonMgr().GetAddons(addons, ADDON::AddonType::WEBAPP);
  for (const auto& addon : addons)
  {
    auto webapp = std::dynamic_pointer_cast<ADDON::CAddon>(addon);
    const ADDON::CAddonType* type = webapp ? webapp->Type(ADDON::AddonType::WEBAPP) : nullptr;
    if (type && WebAppNamesHbbTVApplication(*type, organisation, application))
      return webapp;
  }
  return {};
}

} // namespace KODI::WEB
