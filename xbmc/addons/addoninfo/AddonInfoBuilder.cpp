/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AddonInfoBuilder.h"

#include "CompileInfo.h"
#include "addons/Addon.h"
#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "language/LanguageTag.h"
#include "utils/ArtTypes.h"
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <memory>
#include <regex>
#include <string_view>

namespace
{
// Note that all of these characters are url-safe
const std::string VALID_ADDON_IDENTIFIER_CHARACTERS = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_@!$";

// Extension points of add-on types Kodi no longer has
constexpr std::array<std::string_view, 1> REMOVED_TYPES{"xbmc.metadata.scraper.library"};

bool IsRemovedType(std::string_view point)
{
  return std::ranges::find(REMOVED_TYPES, point) != REMOVED_TYPES.end();
}

std::string GetSharedLibraryNameRegexPattern()
{
  // in most cases suffix starts with a dot
  // but even if it's not a dot, having a leading \ is still safe as it simply turns next character into literal match
  std::string suffix = CCompileInfo::CCompileInfo::GetSharedLibrarySuffix();
  if (!suffix.empty())
    suffix.insert(suffix.cbegin(), '\\');

  // linux is different and has the version number after the suffix
  return "^.*" + suffix + R"(\.?\d*\.?\d*\.?\d*$)";
}

/*!
 * \brief The languages an add-on states, as its addon.xml <language> element lists them.
 * \param[in] text The element's text: language tags separated by spaces.
 * \param[in] addonId The add-on, for the warning.
 * \return The languages, leaving out any text that names none.
 */
std::vector<KODI::LANGUAGE::CLanguageTag> ParseLanguages(const std::string& text,
                                                         const std::string& addonId)
{
  std::vector<KODI::LANGUAGE::CLanguageTag> languages;
  for (const auto& token : StringUtils::Split(text, " "))
  {
    if (token.empty())
      continue;

    if (const auto language = KODI::LANGUAGE::CLanguageTag::TryParse(token); language.has_value())
      languages.emplace_back(*language);
    else
      CLog::LogF(LOGWARNING, "{}: unknown language '{}', ignored", addonId, token);
  }

  return languages;
}

bool IsWebApp(const tinyxml2::XMLElement* addon)
{
  for (const auto* extension = addon->FirstChildElement("extension"); extension != nullptr;
       extension = extension->NextSiblingElement("extension"))
  {
    const std::string point = StringUtils::CreateFromCString(extension->Attribute("point"));
    if (ADDON::CAddonInfo::TranslateType(point) == ADDON::AddonType::WEBAPP)
      return true;
  }
  return false;
}

std::string GetAssetPath(const std::string& basePath, const std::string& asset, bool mayBeRemote)
{
  if (mayBeRemote && URIUtils::IsProtocol(asset, "https"))
    return asset;
  return URIUtils::AddFileToFolder(basePath, asset);
}
}

namespace ADDON
{

CAddonInfoBuilderFromDB::CAddonInfoBuilderFromDB() : m_addonInfo(std::make_shared<CAddonInfo>())
{
}

void CAddonInfoBuilderFromDB::SetId(std::string id)
{
  m_addonInfo->m_id = std::move(id);
}

void CAddonInfoBuilderFromDB::SetName(std::string name)
{
  m_addonInfo->m_name = std::move(name);
}

void CAddonInfoBuilderFromDB::SetSummary(std::string summary)
{
  m_addonInfo->m_summary.try_emplace("unk", std::move(summary));
}

void CAddonInfoBuilderFromDB::SetDescription(std::string description)
{
  m_addonInfo->m_description.try_emplace("unk", std::move(description));
}

void CAddonInfoBuilderFromDB::SetDisclaimer(std::string disclaimer)
{
  m_addonInfo->m_disclaimer.try_emplace("unk", std::move(disclaimer));
}

void CAddonInfoBuilderFromDB::SetAuthor(std::string author)
{
  m_addonInfo->m_author = std::move(author);
}

void CAddonInfoBuilderFromDB::SetIcon(std::string icon)
{
  m_addonInfo->m_icon = std::move(icon);
}

void CAddonInfoBuilderFromDB::SetArt(const std::string& type, std::string value)
{
  m_addonInfo->m_art[type] = std::move(value);
}

void CAddonInfoBuilderFromDB::SetArt(KODI::ART::Artwork art)
{
  m_addonInfo->m_art = std::move(art);
}

void CAddonInfoBuilderFromDB::SetScreenshots(std::vector<std::string> screenshots)
{
  m_addonInfo->m_screenshots = std::move(screenshots);
}

void CAddonInfoBuilderFromDB::SetChangelog(std::string changelog)
{
  m_addonInfo->m_changelog.try_emplace("unk", std::move(changelog));
}

void CAddonInfoBuilderFromDB::SetLifecycleState(AddonLifecycleState state, std::string description)
{
  m_addonInfo->m_lifecycleState = state;
  m_addonInfo->m_lifecycleStateDescription.emplace("unk", std::move(description));
}

void CAddonInfoBuilderFromDB::SetPath(std::string path)
{
  m_addonInfo->m_path = std::move(path);
}

void CAddonInfoBuilderFromDB::SetLibName(std::string libname)
{
  m_addonInfo->m_libname = std::move(libname);
}

void CAddonInfoBuilderFromDB::SetVersion(CAddonVersion version)
{
  m_addonInfo->m_version = std::move(version);
}

void CAddonInfoBuilderFromDB::SetDependencies(std::vector<DependencyInfo> dependencies)
{
  m_addonInfo->m_dependencies = std::move(dependencies);
}

void CAddonInfoBuilderFromDB::SetExtrainfo(InfoMap extrainfo)
{
  m_addonInfo->m_extrainfo = std::move(extrainfo);

  // The languages are persisted as the <language> text, so they are read from it as they were
  // from the addon.xml
  if (const auto it = m_addonInfo->m_extrainfo.find("language");
      it != m_addonInfo->m_extrainfo.end())
    m_addonInfo->m_languages = ParseLanguages(it->second, m_addonInfo->m_id);
}

void CAddonInfoBuilderFromDB::SetInstallDate(const CDateTime& installDate)
{
  m_addonInfo->m_installDate = installDate;
}

void CAddonInfoBuilderFromDB::SetLastUpdated(const CDateTime& lastUpdated)
{
  m_addonInfo->m_lastUpdated = lastUpdated;
}

void CAddonInfoBuilderFromDB::SetLastUsed(const CDateTime& lastUsed)
{
  m_addonInfo->m_lastUsed = lastUsed;
}

void CAddonInfoBuilderFromDB::SetOrigin(std::string origin)
{
  m_addonInfo->m_origin = std::move(origin);
}

void CAddonInfoBuilderFromDB::SetPackageSize(uint64_t size)
{
  m_addonInfo->m_packageSize = size;
}

void CAddonInfoBuilderFromDB::SetExtensions(CAddonType addonType)
{
  if (!addonType.GetValue("provides").empty())
    addonType.SetProvides(addonType.GetValue("provides").asString());

  m_addonInfo->m_types.push_back(std::move(addonType));
  m_addonInfo->m_mainType = addonType.m_type;
}

AddonInfoPtr CAddonInfoBuilder::Generate(const std::string& id, AddonType type)
{
  // Check addon identifier for forbidden characters
  // The identifier is used e.g. in URLs so we shouldn't allow just
  // any character to go through.
  if (id.empty() || id.find_first_not_of(VALID_ADDON_IDENTIFIER_CHARACTERS) != std::string::npos)
  {
    CLog::LogF(LOGERROR, "Identifier '{}' is invalid", id);
    return nullptr;
  }

  auto addon = std::make_shared<CAddonInfo>();
  addon->m_id = id;
  addon->m_mainType = type;
  return addon;
}

AddonInfoPtr CAddonInfoBuilder::Generate(const std::string& addonPath, bool platformCheck /*= true*/)
{
  auto addonRealPath = CSpecialProtocol::TranslatePath(addonPath);

  CXBMCTinyXML2 xmlDoc;
  if (!xmlDoc.LoadFile(URIUtils::AddFileToFolder(addonRealPath, "addon.xml")))
  {
    CLog::LogF(LOGERROR, "Unable to load '{}', Line: {}, Error: {}",
               URIUtils::AddFileToFolder(addonRealPath, "addon.xml"), xmlDoc.ErrorLineNum(),
               xmlDoc.ErrorStr());
    return nullptr;
  }

  auto addon = std::make_shared<CAddonInfo>();
  if (!ParseXML(addon, xmlDoc.RootElement(), addonRealPath))
    return nullptr;

  if (!platformCheck || PlatformSupportsAddon(addon))
    return addon;

  CLog::LogF(LOGERROR, "No platform for add-on {} (supported platforms: {})", addon->ID(),
             StringUtils::Join(addon->m_platforms, ", "));

  return nullptr;
}

AddonInfoPtr CAddonInfoBuilder::Generate(const tinyxml2::XMLElement* baseElement,
                                         const RepositoryDirInfo& repo,
                                         bool platformCheck /*= true*/)
{
  auto addon = std::make_shared<CAddonInfo>();
  if (!ParseXML(addon, baseElement, repo.datadir, repo))
    return nullptr;

  if (!platformCheck || PlatformSupportsAddon(addon))
    return addon;

  return nullptr;
}

AddonInfoPtr CAddonInfoBuilder::Generate(IAddon& addon)
{
  CAddon* baseAddon = dynamic_cast<CAddon*>(&addon);

  if (baseAddon != nullptr)
    return baseAddon->AddonInfo();

  return {};
}

bool CAddonInfoBuilder::HasRemovedType(const std::string& addonPath)
{
  CXBMCTinyXML2 xmlDoc;
  if (!xmlDoc.LoadFile(
          URIUtils::AddFileToFolder(CSpecialProtocol::TranslatePath(addonPath), "addon.xml")))
    return false;

  const auto* root = xmlDoc.RootElement();
  if (root == nullptr)
    return false;

  for (const auto* child = root->FirstChildElement("extension"); child != nullptr;
       child = child->NextSiblingElement("extension"))
  {
    const char* point = child->Attribute("point");
    if (point != nullptr && IsRemovedType(point))
      return true;
  }
  return false;
}

void CAddonInfoBuilder::SetInstallData(const AddonInfoPtr& addon,
                                       const CDateTime& installDate,
                                       const CDateTime& lastUpdated,
                                       const CDateTime& lastUsed,
                                       std::string_view origin)
{
  if (!addon)
    return;

  addon->m_installDate = installDate;
  addon->m_lastUpdated = lastUpdated;
  addon->m_lastUsed = lastUsed;
  addon->m_origin = origin;
}

bool CAddonInfoBuilder::ParseXML(const AddonInfoPtr& addon,
                                 const tinyxml2::XMLElement* element,
                                 const std::string& addonPath)
{
  return ParseXML(addon, element, addonPath, {});
}

bool CAddonInfoBuilder::ParseXML(const AddonInfoPtr& addon,
                                 const tinyxml2::XMLElement* element,
                                 const std::string& addonPath,
                                 const RepositoryDirInfo& repo)
{
  /*
   * Following values currently not set from creator:
   * - CDateTime installDate;
   * - CDateTime lastUpdated;
   * - CDateTime lastUsed;
   * - std::string origin;
   */

  if (!StringUtils::EqualsNoCase(element->Value(), "addon"))
  {
    CLog::LogF(LOGERROR, "File from '{}' doesn't contain <addon>", addonPath);
    return false;
  }

  /*
   * The function variable "repo" is only used when reading data stored on the internet.
   * A boolean value is then set here for easier identification.
   */
  const bool isRepoXMLContent = !repo.datadir.empty();

  /*
   * Parse addon.xml:
   * <addon id="???"
   *        name="???"
   *        version="???"
   *        provider-name="???">
   */
  addon->m_id = StringUtils::CreateFromCString(element->Attribute("id"));
  addon->m_name = StringUtils::CreateFromCString(element->Attribute("name"));
  addon->m_author = StringUtils::CreateFromCString(element->Attribute("provider-name"));

  const std::string version = StringUtils::CreateFromCString(element->Attribute("version"));
  addon->m_version = CAddonVersion(version);

  if (addon->m_id.empty() || addon->m_version.empty())
  {
    CLog::LogF(LOGERROR,
               "File '{}' doesn't contain required values on <addon ... > id='{}', version='{}'",
               addonPath, addon->m_id.empty() ? "missing" : addon->m_id,
               addon->m_version.empty() ? "missing" : addon->m_version.asString());
    return false;
  }

  // Check addon identifier for forbidden characters
  // The identifier is used e.g. in URLs so we shouldn't allow just
  // any character to go through.
  if (addon->m_id.find_first_not_of(VALID_ADDON_IDENTIFIER_CHARACTERS) != std::string::npos)
  {
    CLog::LogF(LOGERROR, "Identifier {} is invalid", addon->m_id);
    return false;
  }

  /*
   * Parse addon.xml:
   * <backwards-compatibility abi="???"/>
   */
  const auto* backwards = element->FirstChildElement("backwards-compatibility");
  if (backwards)
  {
    const std::string minVersion = StringUtils::CreateFromCString(backwards->Attribute("abi"));
    addon->m_minversion = CAddonVersion(minVersion);
  }

  /*
   * Parse addon.xml:
   * <requires>
   *   <import addon="???" minversion="???" version="???" optional="???"/>
   * </requires>
   */
  const auto* _requires = element->FirstChildElement("requires");
  if (_requires)
  {
    for (const auto* child = _requires->FirstChildElement("import"); child != nullptr;
         child = child->NextSiblingElement("import"))
    {
      if (child->Attribute("addon"))
      {
        const std::string minVersion =
            StringUtils::CreateFromCString(child->Attribute("minversion"));
        const std::string version = StringUtils::CreateFromCString(child->Attribute("version"));

        bool optional = false;
        child->QueryBoolAttribute("optional", &optional);

        addon->m_dependencies.emplace_back(child->Attribute("addon"), CAddonVersion(minVersion),
                                           CAddonVersion(version), optional);
      }
    }
  }

  std::string assetBasePath;
  if (!isRepoXMLContent && !addonPath.empty())
  {
    // Default for add-on information not loaded from repository
    assetBasePath = addonPath;
    addon->m_path = addonPath;
  }
  else
  {
    assetBasePath = URIUtils::AddFileToFolder(repo.artdir, addon->m_id);
    addon->m_path = URIUtils::AddFileToFolder(repo.datadir, addon->m_id, StringUtils::Format("{}-{}.zip", addon->m_id, addon->m_version.asString()));
  }

  addon->m_profilePath = StringUtils::Format("special://profile/addon_data/{}/", addon->m_id);

  const bool remoteAssets = IsWebApp(element);

  /*
   * Parse addon.xml:
   * <extension>
   *   ...
   * </extension>
   */
  for (const auto* child = element->FirstChildElement("extension"); child != nullptr;
       child = child->NextSiblingElement("extension"))
  {
    const std::string point = StringUtils::CreateFromCString(child->Attribute("point"));

    if (point == "kodi.addon.metadata" || point == "xbmc.addon.metadata")
    {
      /*
       * Parse addon.xml "<path">...</path>" (special related to repository path),
       * do first and if present override the default. Also set assetBasePath to
       * find screenshots and icons.
       */
      element = child->FirstChildElement("path");
      if (element && element->GetText() != nullptr && !repo.datadir.empty())
      {
        addon->m_path = URIUtils::AddFileToFolder(repo.datadir, element->GetText());
        assetBasePath = URIUtils::GetDirectory(URIUtils::AddFileToFolder(repo.artdir, element->GetText()));
      }

      /*
       * Parse addon.xml "<summary lang="..">...</summary>"
       */
      GetTextList(child, "summary", addon->m_summary, addon->m_id);

      /*
       * Parse addon.xml "<description lang="..">...</description>"
       */
      GetTextList(child, "description", addon->m_description, addon->m_id);

      /*
       * Parse addon.xml "<disclaimer lang="..">...</disclaimer>"
       */
      GetTextList(child, "disclaimer", addon->m_disclaimer, addon->m_id);

      /*
       * Parse addon.xml "<assets>...</assets>"
       */
      element = child->FirstChildElement("assets");
      if (element)
      {
        for (const auto* elementsAssets = element->FirstChildElement(); elementsAssets != nullptr;
             elementsAssets = elementsAssets->NextSiblingElement())
        {
          std::string value = elementsAssets->Value();
          if (value == KODI::ART::TYPE::ICON)
          {
            if (elementsAssets->GetText() != nullptr)
              addon->m_icon = GetAssetPath(assetBasePath, elementsAssets->GetText(), remoteAssets);
          }
          else if (value == "screenshot")
          {
            if (elementsAssets->GetText() != nullptr)
              addon->m_screenshots.emplace_back(
                  GetAssetPath(assetBasePath, elementsAssets->GetText(), remoteAssets));
          }
          else if (value == KODI::ART::TYPE::FANART)
          {
            if (elementsAssets->GetText() != nullptr)
              addon->m_art[value] =
                  GetAssetPath(assetBasePath, elementsAssets->GetText(), remoteAssets);
          }
          else if (value == KODI::ART::TYPE::BANNER)
          {
            if (elementsAssets->GetText() != nullptr)
              addon->m_art[value] =
                  GetAssetPath(assetBasePath, elementsAssets->GetText(), remoteAssets);
          }
          else if (value == "clearlogo")
          {
            if (elementsAssets->GetText() != nullptr)
              addon->m_art[value] =
                  GetAssetPath(assetBasePath, elementsAssets->GetText(), remoteAssets);
          }
          else if (value == KODI::ART::TYPE::THUMB)
          {
            if (elementsAssets->GetText() != nullptr)
              addon->m_art[value] =
                  GetAssetPath(assetBasePath, elementsAssets->GetText(), remoteAssets);
          }
        }
      }

      /* Parse addon.xml "<platform">...</platform>" */
      element = child->FirstChildElement("platform");
      if (element && element->GetText() != nullptr)
      {
        using namespace std::literals;
        auto platforms = StringUtils::Split(element->GetText(), {{" "sv, "\t"sv, "\n"sv, "\r"sv}});
        std::erase_if(platforms, [](std::string_view platform) { return platform.empty(); });
        addon->m_platforms = platforms;
      }

      /* Parse addon.xml "<license">...</license>" */
      element = child->FirstChildElement("license");
      if (element && element->GetText() != nullptr)
        addon->m_license = element->GetText();

      /* Parse addon.xml "<source">...</source>" */
      element = child->FirstChildElement("source");
      if (element && element->GetText() != nullptr)
        addon->m_source = element->GetText();

      /* Parse addon.xml "<email">...</email>" */
      element = child->FirstChildElement("email");
      if (element && element->GetText() != nullptr)
        addon->m_email = element->GetText();

      /* Parse addon.xml "<website">...</website>" */
      element = child->FirstChildElement("website");
      if (element && element->GetText() != nullptr)
        addon->m_website = element->GetText();

      /* Parse addon.xml "<forum">...</forum>" */
      element = child->FirstChildElement("forum");
      if (element && element->GetText() != nullptr)
        addon->m_forum = element->GetText();

      /* Parse addon.xml "<broken">...</broken>"
       * NOTE: Replaced with <lifecyclestate>, available for backward compatibility */
      element = child->FirstChildElement("broken");
      if (element && element->GetText() != nullptr)
      {
        addon->m_lifecycleState = AddonLifecycleState::BROKEN;
        addon->m_lifecycleStateDescription.try_emplace(KODI_ADDON_DEFAULT_LANGUAGE_CODE,
                                                       element->GetText());
      }

      /* Parse addon.xml "<lifecyclestate">...</lifecyclestate>" */
      element = child->FirstChildElement("lifecyclestate");
      if (element && element->GetText() != nullptr)
      {
        const char* lang = element->Attribute("type");
        if (lang)
        {
          if (strcmp(lang, "broken") == 0)
            addon->m_lifecycleState = AddonLifecycleState::BROKEN;
          else if (strcmp(lang, "deprecated") == 0)
            addon->m_lifecycleState = AddonLifecycleState::DEPRECATED;
          else
            addon->m_lifecycleState = AddonLifecycleState::NORMAL;

          GetTextList(child, "lifecyclestate", addon->m_lifecycleStateDescription, addon->m_id);
        }
      }

      /* Parse addon.xml "<language">...</language>" */
      element = child->FirstChildElement("language");
      if (element && element->GetText() != nullptr)
      {
        addon->AddExtraInfo("language", element->GetText());
        addon->m_languages = ParseLanguages(element->GetText(), addon->m_id);
      }

      /* Parse addon.xml "<reuselanguageinvoker">...</reuselanguageinvoker>" */
      element = child->FirstChildElement("reuselanguageinvoker");
      if (element && element->GetText() != nullptr)
        addon->AddExtraInfo("reuselanguageinvoker", element->GetText());

      /* Parse addon.xml "<size">...</size>" */
      element = child->FirstChildElement("size");
      if (element && element->GetText() != nullptr)
        addon->m_packageSize = StringUtils::ToUint64(element->GetText(), 0);

      /* Parse addon.xml "<news lang="..">...</news>"
       *
       * In the event that the changelog (news) in addon.xml is empty, check
       * whether it is an installed addon and read a changelog.txt as a
       * replacement, if available. */
      GetTextList(child, "news", addon->m_changelog, addon->m_id);
      if (addon->m_changelog.empty() && !isRepoXMLContent && !addonPath.empty())
      {
        using XFILE::CFile;

        const std::string changelog = URIUtils::AddFileToFolder(addonPath, "changelog.txt");
        if (CFile::Exists(changelog))
        {
          CFile file;
          std::vector<uint8_t> buf;
          if (file.LoadFile(changelog, buf) > 0)
            addon->m_changelog[KODI_ADDON_DEFAULT_LANGUAGE_CODE].assign(
                reinterpret_cast<char*>(buf.data()), buf.size());
        }
      }
    }
    else
    {
      AddonType type = CAddonInfo::TranslateType(point);
      if (type == AddonType::UNKNOWN || type >= AddonType::MAX_TYPES)
      {
        if (IsRemovedType(point))
        {
          CLog::LogF(LOGDEBUG, "Add-on '{}' has the removed type {}", addon->m_id, point);
          return false;
        }
        CLog::LogF(LOGERROR, "File '{}' doesn't contain a valid add-on type name ({})",
                   addon->m_path, point);
        return false;
      }

      CAddonType addonType(type);
      if (ParseXMLTypes(addonType, addon, child))
        addon->m_types.emplace_back(std::move(addonType));
    }
  }

  /*
   * If nothing is defined in addon.xml set addon as unknown to have minimum one
   * instance type present.
   */
  if (addon->m_types.empty())
  {
    CAddonType addonType(AddonType::UNKNOWN);
    addon->m_types.emplace_back(std::move(addonType));
  }

  addon->m_mainType = addon->m_types[0].Type();
  addon->m_libname = addon->m_types[0].m_libname;
  if (!addon->m_types[0].GetValue("provides").empty())
    addon->AddExtraInfo("provides", addon->m_types[0].GetValue("provides").asString());

  // Ensure binary types have a valid library for the platform
  if (addon->m_mainType == AddonType::VISUALIZATION ||
      addon->m_mainType == AddonType::SCREENSAVER || addon->m_mainType == AddonType::PVRDLL ||
      addon->m_mainType == AddonType::AUDIOENCODER ||
      addon->m_mainType == AddonType::AUDIODECODER || addon->m_mainType == AddonType::VFS ||
      addon->m_mainType == AddonType::IMAGEDECODER || addon->m_mainType == AddonType::INPUTSTREAM ||
      addon->m_mainType == AddonType::PERIPHERALDLL || addon->m_mainType == AddonType::GAMEDLL)
  {
    if (addon->m_libname.empty())
    {
      // Prevent log file entry if data is from repository, there normal on
      // addons for other OS's
      if (!isRepoXMLContent)
        CLog::LogF(LOGERROR,
                   "addon.xml from '{}' for binary type '{}' doesn't contain library and addon "
                   "becomes ignored",
                   addon->ID(), CAddonInfo::TranslateType(addon->m_mainType));
      return false;
    }
  }

  // A language pack is a language, so one naming none is not a language pack
  if (addon->m_mainType == AddonType::RESOURCE_LANGUAGE)
  {
    const std::string locale{addon->m_types[0].GetValue("@locale").asString()};
    if (!KODI::LANGUAGE::CLanguageTag::TryParse(locale).has_value())
    {
      CLog::LogF(LOGERROR, "{}: unknown locale '{}', ignored", addon->ID(), locale);
      return false;
    }
  }

  if (!isRepoXMLContent)
  {
    using XFILE::CFile;
    if (CFile::Exists(URIUtils::AddFileToFolder(addonPath, "resources", "settings.xml")))
      addon->m_supportsAddonSettings = true;
    if (CFile::Exists(URIUtils::AddFileToFolder(addonPath, "resources", "instance-settings.xml")))
      addon->m_supportsInstanceSettings = true;
  }

  addon->m_addonInstanceSupportType = CAddonInfo::InstanceSupportType(addon->m_mainType);

  return true;
}

bool CAddonInfoBuilder::ParseXMLTypes(CAddonType& addonType,
                                      const AddonInfoPtr& info,
                                      const tinyxml2::XMLElement* child)
{
  if (child)
  {
    addonType.m_path = info->Path();

    // Get add-on library file name (if present)
    const char* library = child->Attribute("library");
    if (library == nullptr)
      library = GetPlatformLibraryName(child);
    if (library != nullptr)
    {
      addonType.m_libname = library;

      try
      {
        static const std::regex libRegex{GetSharedLibraryNameRegexPattern()};
        if (std::regex_match(library, libRegex))
        {
          info->SetBinary(true);
          CLog::LogF(LOGDEBUG, "Binary addon found: {}", info->ID());
        }
      }
      catch (const std::regex_error& e)
      {
        CLog::LogF(LOGERROR, "Regex error caught: {}", e.what());
      }
    }

    if (!ParseXMLExtension(addonType, child))
    {
      CLog::LogF(LOGERROR, "addon.xml file doesn't contain a valid add-on extensions ({})",
                 info->ID());
      return false;
    }
    if (!addonType.GetValue("provides").empty())
      addonType.SetProvides(addonType.GetValue("provides").asString());
    return true;
  }
  return false;
}

bool CAddonInfoBuilder::ParseXMLExtension(CAddonExtensions& addonExt,
                                          const tinyxml2::XMLElement* element)
{
  addonExt.m_point = StringUtils::CreateFromCString(element->Attribute("point"));

  EXT_VALUE extension;
  const auto* attribute = element->FirstAttribute();
  while (attribute)
  {
    std::string name = attribute->Name();
    if (name != "point")
    {
      const std::string value = StringUtils::CreateFromCString(attribute->Value());
      if (!value.empty())
      {
        name = "@" + name;
        extension.emplace_back(name, SExtValue(value));
      }
    }
    attribute = attribute->Next();
  }
  if (!extension.empty())
    addonExt.m_values.emplace_back(std::pair<std::string, EXT_VALUE>("", std::move(extension)));

  const auto* childElement = element->FirstChildElement();
  while (childElement)
  {
    const std::string id = StringUtils::CreateFromCString(childElement->Value());
    if (!id.empty())
    {
      EXT_VALUE childExtension;
      const auto* childAttribute = childElement->FirstAttribute();
      while (childAttribute)
      {
        std::string name = childAttribute->Name();
        if (name != "point")
        {
          const std::string value = StringUtils::CreateFromCString(childAttribute->Value());
          if (!value.empty())
          {
            name = id + "@" + name;
            childExtension.emplace_back(name, SExtValue(value));
          }
        }
        childAttribute = childAttribute->Next();
      }

      const std::string childElementText = StringUtils::CreateFromCString(childElement->GetText());

      if (!childElementText.empty())
      {
        childExtension.emplace_back(id, SExtValue(childElementText));
      }

      // an element such as <hbbtv/> tells by being there
      if (!childExtension.empty() || !childElement->FirstChildElement())
        addonExt.m_values.emplace_back(id, std::move(childExtension));

      if (childElementText.empty())
      {
        const tinyxml2::XMLElement* childSubElement = childElement->FirstChildElement();
        if (childSubElement)
        {
          CAddonExtensions subElement;
          if (ParseXMLExtension(subElement, childElement))
            addonExt.m_children.emplace_back(id, std::move(subElement));
        }
      }
    }
    childElement = childElement->NextSiblingElement();
  }

  return true;
}

bool CAddonInfoBuilder::GetTextList(const tinyxml2::XMLElement* element,
                                    const std::string& tag,
                                    LocalizedStringsMap& translatedValues,
                                    const std::string& addonId)
{
  if (!element)
    return false;

  translatedValues.clear();

  for (const auto* child = element->FirstChildElement(tag.c_str()); child != nullptr;
       child = child->NextSiblingElement(tag.c_str()))
  {
    const char* lang = child->Attribute("lang");
    const char* text = child->GetText();
    if (lang != nullptr)
    {
      if (!KODI::LANGUAGE::CLanguageTag::TryParse(lang).has_value())
        CLog::LogF(LOGWARNING, "{}: unknown {} language '{}', ignored", addonId, tag, lang);
      else if (strcmp(lang, "no") == 0)
        translatedValues.try_emplace("nb_NO", text != nullptr ? text : "");
      else
        translatedValues.try_emplace(lang, text != nullptr ? text : "");
    }
    else
      translatedValues.try_emplace(KODI_ADDON_DEFAULT_LANGUAGE_CODE, text != nullptr ? text : "");
  }

  return !translatedValues.empty();
}

const char* CAddonInfoBuilder::GetPlatformLibraryName(const tinyxml2::XMLElement* element)
{
  const char* libraryName = nullptr;
#if defined(TARGET_ANDROID)
  libraryName = element->Attribute("library_android");
#elif defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
#if defined(TARGET_FREEBSD)
  libraryName = element->Attribute("library_freebsd");
  if (libraryName == nullptr)
#endif
  libraryName = element->Attribute("library_linux");
#elif defined(TARGET_WINDOWS_DESKTOP)
  libraryName = element->Attribute("library_windx");
  if (libraryName == nullptr)
    libraryName = element->Attribute("library_windows");
#elif defined(TARGET_WINDOWS_STORE)
  libraryName = element->Attribute("library_windowsstore");
#elif defined(TARGET_WASM)
  libraryName = element->Attribute("library_wasm");
#elif defined(TARGET_DARWIN)
#if defined(TARGET_DARWIN_EMBEDDED)
  libraryName = element->Attribute("library_darwin_embedded");
#else
  libraryName = element->Attribute("library_osx");
#endif
#endif

  return libraryName;
}

bool CAddonInfoBuilder::PlatformSupportsAddon(const AddonInfoPtr& addon)
{
  if (addon->m_platforms.empty())
    return true;

  std::vector<std::string> supportedPlatforms = {
    "all",
#if defined(TARGET_ANDROID)
    "android",
#if defined(__ARM_ARCH_7A__)
    "android-armv7",
#elif defined(__aarch64__)
    "android-aarch64",
#elif defined(__i686__)
    "android-i686",
#elif defined(__x86_64__)
    "android-x86_64",
#else
    #warning no architecture dependant platform tag
#endif
#elif defined(TARGET_FREEBSD)
    "freebsd",
#elif defined(TARGET_LINUX)
    "linux",
#if defined(__ARM_ARCH_7A__)
    "linux-armv7",
#elif defined(__aarch64__)
    "linux-aarch64",
#elif defined(__ARM_ARCH_8A__)
      "linux-armv8",
#elif defined(__i686__)
    "linux-i686",
#elif defined(__x86_64__)
    "linux-x86_64",
#else
    #warning no architecture dependant platform tag
#endif
#elif defined(TARGET_WINDOWS_DESKTOP)
    "windx",
    "windows",
#if defined(_M_IX86)
    "windows-i686",
#elif defined(_M_AMD64)
    "windows-x86_64",
#elif defined(_M_ARM64)
    "windows-arm64",
#else
#error no architecture dependant platform tag
#endif
#elif defined(TARGET_WINDOWS_STORE)
    "windowsstore",
#elif defined(TARGET_DARWIN_EMBEDDED)
    "darwin_embedded",
#if defined(TARGET_DARWIN_IOS)
    "ios",
#if defined(__aarch64__)
    "ios-aarch64",
#else
#warning no architecture dependant platform tag
#endif
#elif defined(TARGET_DARWIN_TVOS)
    "tvos",
    "tvos-aarch64",
#endif
#elif defined(TARGET_WASM)
      "wasm",
#elif defined(TARGET_DARWIN_OSX)
    "osx",
#if defined(__x86_64__)
    "osx64",
    "osx-x86_64",
#elif defined(__aarch64__)
    "osxarm64",
    "osx-arm64",
#else
#warning no architecture dependant platform tag
#endif
#endif
  };

  return std::ranges::find_first_of(addon->m_platforms, supportedPlatforms) !=
         addon->m_platforms.end();
}

}
