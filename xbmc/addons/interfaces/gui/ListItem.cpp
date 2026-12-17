/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ListItem.h"

#include "FileItem.h"
#include "General.h"
#include "addons/binary-addons/AddonDll.h"
#include "addons/kodi-dev-kit/include/kodi/gui/ListItem.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

namespace ADDON
{

void Interface_GUIListItem::Init(AddonGlobalInterface* addonInterface)
{
  addonInterface->toKodi->kodi_gui->listItem = new AddonToKodiFuncTable_kodi_gui_listItem();

  addonInterface->toKodi->kodi_gui->listItem->create = create;
  addonInterface->toKodi->kodi_gui->listItem->destroy = destroy;
  addonInterface->toKodi->kodi_gui->listItem->get_label = get_label;
  addonInterface->toKodi->kodi_gui->listItem->set_label = set_label;
  addonInterface->toKodi->kodi_gui->listItem->get_label2 = get_label2;
  addonInterface->toKodi->kodi_gui->listItem->set_label2 = set_label2;
  addonInterface->toKodi->kodi_gui->listItem->get_art = get_art;
  addonInterface->toKodi->kodi_gui->listItem->set_art = set_art;
  addonInterface->toKodi->kodi_gui->listItem->get_path = get_path;
  addonInterface->toKodi->kodi_gui->listItem->set_path = set_path;
  addonInterface->toKodi->kodi_gui->listItem->get_property = get_property;
  addonInterface->toKodi->kodi_gui->listItem->set_property = set_property;
  addonInterface->toKodi->kodi_gui->listItem->select = select;
  addonInterface->toKodi->kodi_gui->listItem->is_selected = is_selected;
}

void Interface_GUIListItem::DeInit(AddonGlobalInterface* addonInterface)
{
  delete addonInterface->toKodi->kodi_gui->listItem;
}

KODI_GUI_LISTITEM_HANDLE Interface_GUIListItem::create(KODI_HANDLE kodiBase,
                                                       const char* label,
                                                       const char* label2,
                                                       const char* path)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  if (!addon)
  {
    CLog::LogF(LOGERROR, "Invalid data");
    return nullptr;
  }

  auto* fileItem{new CFileItem()};
  auto* item{new std::shared_ptr<CFileItem>(fileItem)};
  if (label)
    item->get()->SetLabel(label);
  if (label2)
    item->get()->SetLabel2(label2);
  if (path)
    **item = CFileItem{**item, path};

  return item;
}

void Interface_GUIListItem::destroy(KODI_HANDLE kodiBase, KODI_GUI_LISTITEM_HANDLE handle)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  if (!addon)
  {
    CLog::LogF(LOGERROR, "Invalid data");
    return;
  }

  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (item)
    delete item;
}

char* Interface_GUIListItem::get_label(KODI_HANDLE kodiBase, KODI_GUI_LISTITEM_HANDLE handle)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}') on "
               "addon '{}'",
               kodiBase, handle, addon ? addon->ID() : "unknown");
    return nullptr;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return nullptr;
  }

  Interface_GUIGeneral::lock();
  char* ret = strdup(item->get()->GetLabel().c_str());
  Interface_GUIGeneral::unlock();
  return ret;
}

void Interface_GUIListItem::set_label(KODI_HANDLE kodiBase,
                                      KODI_GUI_LISTITEM_HANDLE handle,
                                      const char* label)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !label)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}', "
               "label='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(label), addon ? addon->ID() : "unknown");
    return;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return;
  }

  Interface_GUIGeneral::lock();
  item->get()->SetLabel(label);
  Interface_GUIGeneral::unlock();
}

char* Interface_GUIListItem::get_label2(KODI_HANDLE kodiBase, KODI_GUI_LISTITEM_HANDLE handle)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}') on "
               "addon '{}'",
               kodiBase, handle, addon ? addon->ID() : "unknown");
    return nullptr;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return nullptr;
  }

  Interface_GUIGeneral::lock();
  char* ret = strdup(item->get()->GetLabel2().c_str());
  Interface_GUIGeneral::unlock();
  return ret;
}

void Interface_GUIListItem::set_label2(KODI_HANDLE kodiBase,
                                       KODI_GUI_LISTITEM_HANDLE handle,
                                       const char* label)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !label)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}', "
               "label='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(label), addon ? addon->ID() : "unknown");
    return;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return;
  }

  Interface_GUIGeneral::lock();
  item->get()->SetLabel2(label);
  Interface_GUIGeneral::unlock();
}

char* Interface_GUIListItem::get_art(KODI_HANDLE kodiBase,
                                     KODI_GUI_LISTITEM_HANDLE handle,
                                     const char* type)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !type)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', type='{}', "
               "handle='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(type), addon ? addon->ID() : "unknown");
    return nullptr;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return nullptr;
  }

  Interface_GUIGeneral::lock();
  char* ret = strdup(item->get()->GetArt(type).c_str());
  Interface_GUIGeneral::unlock();
  return ret;
}

void Interface_GUIListItem::set_art(KODI_HANDLE kodiBase,
                                    KODI_GUI_LISTITEM_HANDLE handle,
                                    const char* type,
                                    const char* label)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !type || !label)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}', type= "
               "'{}', label='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(type), static_cast<const void*>(label),
               addon ? addon->ID() : "unknown");
    return;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return;
  }

  Interface_GUIGeneral::lock();
  item->get()->SetArt(type, label);
  Interface_GUIGeneral::unlock();
}

char* Interface_GUIListItem::get_path(KODI_HANDLE kodiBase, KODI_GUI_LISTITEM_HANDLE handle)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}') on "
               "addon '{}'",
               kodiBase, handle, addon ? addon->ID() : "unknown");
    return nullptr;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return nullptr;
  }

  Interface_GUIGeneral::lock();
  char* ret = strdup(item->get()->GetPath().c_str());
  Interface_GUIGeneral::unlock();
  return ret;
}


void Interface_GUIListItem::set_path(KODI_HANDLE kodiBase,
                                     KODI_GUI_LISTITEM_HANDLE handle,
                                     const char* path)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !path)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', path='{}', "
               "handle='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(path), addon ? addon->ID() : "unknown");
    return;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return;
  }

  Interface_GUIGeneral::lock();
  // In place: the GUI may hold on to this item
  **item = CFileItem{**item, path};
  Interface_GUIGeneral::unlock();
}

void Interface_GUIListItem::set_property(KODI_HANDLE kodiBase,
                                         KODI_GUI_LISTITEM_HANDLE handle,
                                         const char* key,
                                         const char* value)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !key || !value)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}', "
               "key='{}', value='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(key), static_cast<const void*>(value),
               addon ? addon->ID() : "unknown");
    return;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return;
  }

  std::string lowerKey = key;
  StringUtils::ToLower(lowerKey);

  Interface_GUIGeneral::lock();
  item->get()->SetProperty(lowerKey, CVariant(value));
  Interface_GUIGeneral::unlock();
}

char* Interface_GUIListItem::get_property(KODI_HANDLE kodiBase,
                                          KODI_GUI_LISTITEM_HANDLE handle,
                                          const char* key)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item || !key)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}', "
               "key='{}') on addon '{}'",
               kodiBase, handle, static_cast<const void*>(key), addon ? addon->ID() : "unknown");
    return nullptr;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return nullptr;
  }

  std::string lowerKey = key;
  StringUtils::ToLower(lowerKey);

  Interface_GUIGeneral::lock();
  char* ret = strdup(item->get()->GetProperty(lowerKey).asString().c_str());
  Interface_GUIGeneral::unlock();

  return ret;
}

void Interface_GUIListItem::select(KODI_HANDLE kodiBase,
                                   KODI_GUI_LISTITEM_HANDLE handle,
                                   bool select)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}') on "
               "addon '{}'",
               kodiBase, handle, addon ? addon->ID() : "unknown");
    return;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return;
  }

  Interface_GUIGeneral::lock();
  item->get()->Select(select);
  Interface_GUIGeneral::unlock();
}

bool Interface_GUIListItem::is_selected(KODI_HANDLE kodiBase, KODI_GUI_LISTITEM_HANDLE handle)
{
  const auto* addon = static_cast<const CAddonDll*>(kodiBase);
  const auto* item = static_cast<const std::shared_ptr<CFileItem>*>(handle);
  if (!addon || !item)
  {
    CLog::LogF(LOGERROR,
               "Invalid handler data (kodiBase='{}', handle='{}') on "
               "addon '{}'",
               kodiBase, handle, addon ? addon->ID() : "unknown");
    return false;
  }

  if (!item->get())
  {
    CLog::LogF(LOGERROR, "Empty list item called on addon '{}'", addon->ID());
    return false;
  }

  Interface_GUIGeneral::lock();
  const bool ret = item->get()->IsSelected();
  Interface_GUIGeneral::unlock();

  return ret;
}

} /* namespace ADDON */
