/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebApp.h"

#include "ServiceBroker.h"
#include "addons/addoninfo/AddonInfo.h"
#include "application/ApplicationComponents.h"
#include "filesystem/File.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "web/WebApp.h"
#include "web/WebViewManager.h"

#include <set>
#include <string>

using namespace ADDON;

namespace
{
constexpr const char* KODI_SETTINGS_FILE = "special://xbmc/system/settings/webapp.xml";

TiXmlElement* SectionOf(CXBMCTinyXML& doc)
{
  TiXmlElement* root = doc.RootElement();
  return root ? root->FirstChildElement("section") : nullptr;
}

void AddSettingIds(const TiXmlElement* category, std::set<std::string>& ids)
{
  for (const TiXmlElement* group = category->FirstChildElement("group"); group;
       group = group->NextSiblingElement("group"))
  {
    for (const TiXmlElement* setting = group->FirstChildElement("setting"); setting;
         setting = setting->NextSiblingElement("setting"))
      ids.insert("setting " + XMLUtils::GetAttribute(setting, "id"));
  }
}

std::set<std::string> IdsOf(const TiXmlElement* section)
{
  std::set<std::string> ids;
  for (const TiXmlElement* category = section->FirstChildElement("category"); category;
       category = category->NextSiblingElement("category"))
  {
    ids.insert("category " + XMLUtils::GetAttribute(category, "id"));
    AddSettingIds(category, ids);
  }
  return ids;
}

void DropSetting(TiXmlElement& category, const std::string& id)
{
  for (TiXmlElement* group = category.FirstChildElement("group"); group;
       group = group->NextSiblingElement("group"))
  {
    for (TiXmlElement* setting = group->FirstChildElement("setting"); setting;)
    {
      TiXmlElement* next = setting->NextSiblingElement("setting");
      if (XMLUtils::GetAttribute(setting, "id") == id)
        group->RemoveChild(setting);
      setting = next;
    }
  }
}

void DropEmptyGroups(TiXmlElement& category)
{
  for (TiXmlElement* group = category.FirstChildElement("group"); group;)
  {
    TiXmlElement* next = group->NextSiblingElement("group");
    if (!group->FirstChildElement("setting"))
      category.RemoveChild(group);
    group = next;
  }
}
} // namespace

void CWebApp::OnPostUnInstall(bool removeData)
{
  if (!removeData)
    return;

  const auto views = CServiceBroker::GetAppComponents().GetComponent<KODI::WEB::CWebViewManager>();
  if (views)
    views->ClearStorage(ID());
}

// the encrypted media setting is for apps whose manifest says they can do without it, the red
// button setting for those that name its query parameters, and apps of HbbTV pages have a software
// decoding setting of their own
void CWebApp::DropUnusedKodiSettings(TiXmlElement& section) const
{
  const CAddonType* type = Type(AddonType::WEBAPP);
  const bool encryptedMedia = type && KODI::WEB::WebAppEncryptedMediaOptional(*type);
  const bool redButton = type && KODI::WEB::WebAppHasRedButton(*type);
  const bool hbbtv = type && KODI::WEB::WebAppIsHbbTVApplication(*type);

  for (TiXmlElement* category = section.FirstChildElement("category"); category;)
  {
    TiXmlElement* next = category->NextSiblingElement("category");
    if (!encryptedMedia)
      DropSetting(*category, KODI::WEB::SETTING_ENCRYPTED_MEDIA);
    if (!redButton)
      DropSetting(*category, KODI::WEB::SETTING_RED_BUTTON_HIDES);
    DropSetting(*category, hbbtv ? KODI::WEB::SETTING_SOFTWARE_VIDEO_DECODING
                                 : KODI::WEB::SETTING_HBBTV_SOFTWARE_VIDEO_DECODING);
    DropEmptyGroups(*category);
    if (!category->FirstChildElement("group"))
      section.RemoveChild(category);
    category = next;
  }
}

bool CWebApp::LoadSettingsDefinition(const std::string& path, CXBMCTinyXML& doc, AddonInstanceId id)
{
  if (id != ADDON_SETTINGS_ID)
    return CAddon::LoadSettingsDefinition(path, doc, id);

  CXBMCTinyXML kodiDoc;
  TiXmlElement* kodiSection = kodiDoc.LoadFile(KODI_SETTINGS_FILE) ? SectionOf(kodiDoc) : nullptr;
  if (!kodiSection)
  {
    CLog::Log(LOGERROR, "CWebApp[{}]: unable to load {}", ID(), KODI_SETTINGS_FILE);
    return false;
  }
  DropUnusedKodiSettings(*kodiSection);

  if (!XFILE::CFile::Exists(path))
  {
    if (!kodiSection->FirstChildElement("category"))
      return false;

    doc.Clear();
    doc.InsertEndChild(*kodiDoc.RootElement());
    SectionOf(doc)->SetAttribute("id", ID());
    return true;
  }

  if (!CAddon::LoadSettingsDefinition(path, doc, id))
    return false;

  TiXmlElement* section = SectionOf(doc);
  if (!section)
  {
    CLog::Log(LOGERROR, "CWebApp[{}]: {} has no settings section", ID(), path);
    return false;
  }

  const std::set<std::string> ids = IdsOf(section);
  for (const std::string& kodiId : IdsOf(kodiSection))
  {
    if (ids.contains(kodiId))
    {
      CLog::Log(LOGERROR, "CWebApp[{}]: {} defines the {}, which Kodi defines for web apps", ID(),
                path, kodiId);
      return false;
    }
  }

  for (const TiXmlElement* category = kodiSection->FirstChildElement("category"); category;
       category = category->NextSiblingElement("category"))
    section->InsertEndChild(*category);
  return true;
}
