/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "addons/IAddon.h"
#include "addons/addoninfo/AddonInfo.h"
#include "utils/Artwork.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

class CDateTime;

namespace tinyxml2
{
class XMLElement;
} // namespace tinyxml2

namespace ADDON
{
enum class AddonLifecycleState;
enum class AddonType;

class CAddonExtensions;
class CAddonType;

struct DependencyInfo;
struct RepositoryDirInfo;

class CAddonInfo;
using AddonInfoPtr = std::shared_ptr<CAddonInfo>;

class CAddonInfoBuilder
{
public:
  static AddonInfoPtr Generate(const std::string& id, AddonType type);
  static AddonInfoPtr Generate(const std::string& addonPath, bool platformCheck = true);
  static AddonInfoPtr Generate(const tinyxml2::XMLElement* baseElement,
                               const RepositoryDirInfo& repo,
                               bool platformCheck = true);
  static AddonInfoPtr Generate(IAddon& addon);

  /*!
   * @brief Whether the add-on at the given path provides an add-on type Kodi no longer has.
   */
  static bool HasRemovedType(const std::string& addonPath);

  /*!
    * @brief Parts used from CAddonDatabase
    */
  //@{
  static void SetInstallData(const AddonInfoPtr& addon,
                             const CDateTime& installDate,
                             const CDateTime& lastUpdated,
                             const CDateTime& lastUsed,
                             std::string_view origin);
  //@}

private:
  static bool ParseXML(const AddonInfoPtr& addon,
                       const tinyxml2::XMLElement* element,
                       const std::string& addonPath);
  static bool ParseXML(const AddonInfoPtr& addon,
                       const tinyxml2::XMLElement* element,
                       const std::string& addonPath,
                       const RepositoryDirInfo& repo);
  static bool ParseXMLTypes(CAddonType& addonType,
                            const AddonInfoPtr& info,
                            const tinyxml2::XMLElement* child);
  static bool ParseXMLExtension(CAddonExtensions& addonExt, const tinyxml2::XMLElement* element);
  static bool GetTextList(const tinyxml2::XMLElement* element,
                          const std::string& tag,
                          LocalizedStringsMap& translatedValues,
                          const std::string& addonId);
  static const char* GetPlatformLibraryName(const tinyxml2::XMLElement* element);
  static bool PlatformSupportsAddon(const AddonInfoPtr& addon);
};

class CAddonInfoBuilderFromDB
{
public:
  CAddonInfoBuilderFromDB();

  void SetId(std::string id);
  void SetName(std::string name);
  void SetSummary(std::string summary);
  void SetDescription(std::string description);
  void SetDisclaimer(std::string disclaimer);
  void SetAuthor(std::string author);
  void SetIcon(std::string icon);
  void SetArt(const std::string& type, std::string value);
  void SetArt(KODI::ART::Artwork art);
  void SetScreenshots(std::vector<std::string> screenshots);
  void SetChangelog(std::string changelog);
  void SetLifecycleState(AddonLifecycleState state, std::string description);
  void SetPath(std::string path);
  void SetLibName(std::string libname);
  void SetVersion(CAddonVersion version);
  void SetDependencies(std::vector<DependencyInfo> dependencies);
  void SetExtrainfo(InfoMap extrainfo);
  void SetInstallDate(const CDateTime& installDate);
  void SetLastUpdated(const CDateTime& lastUpdated);
  void SetLastUsed(const CDateTime& lastUsed);
  void SetOrigin(std::string origin);
  void SetPackageSize(uint64_t size);
  void SetExtensions(CAddonType addonType);

  const AddonInfoPtr& get() const { return m_addonInfo; }

private:
  AddonInfoPtr m_addonInfo;
};
}
