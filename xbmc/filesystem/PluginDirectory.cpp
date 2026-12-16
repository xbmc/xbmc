/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PluginDirectory.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "SortFileItem.h"
#include "URL.h"
#include "addons/AddonInstaller.h"
#include "addons/AddonManager.h"
#include "addons/IAddon.h"
#include "addons/PluginSource.h"
#include "addons/addoninfo/AddonType.h"
#include "interfaces/generic/RunningScriptObserver.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/ArtTypes.h"
#include "utils/ItemProperties.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoInfoTag.h"

#include <mutex>

using namespace XFILE;
using namespace ADDON;
using namespace KODI::MESSAGING;

namespace
{
/*!
  \brief Get the plugin path from a CFileItem.

  \param item CFileItem where to get the path.
  \return The plugin path if found otherwise an empty string.
*/
std::string GetOriginalPluginPath(const CFileItem& item)
{
  std::string currentPath = item.GetPath();
  if (URIUtils::IsPlugin(currentPath))
    return currentPath;

  currentPath = item.GetDynPath();
  if (URIUtils::IsPlugin(currentPath))
    return currentPath;

  return std::string();
}
} // unnamed namespace

CPluginDirectory::CPluginDirectory()
  : m_listItems(new CFileItemList), m_fileResult(new CFileItem), m_cancelled(false)

{
}

CPluginDirectory::~CPluginDirectory(void)
{
}

bool CPluginDirectory::StartScript(const CURL& url, bool resume)
{
  ADDON::AddonPtr addon;
  // try the plugin type first, and if not found, try an unknown type
  if (!CServiceBroker::GetAddonMgr().GetAddon(url.GetHostName(), addon, AddonType::PLUGIN,
                                              OnlyEnabled::CHOICE_YES) &&
      !CServiceBroker::GetAddonMgr().GetAddon(url.GetHostName(), addon, AddonType::UNKNOWN,
                                              OnlyEnabled::CHOICE_YES) &&
      !CAddonInstaller::GetInstance().InstallModal(url.GetHostName(), addon,
                                                   InstallModalPrompt::CHOICE_YES))
  {
    CLog::Log(LOGERROR, "Unable to find plugin {}", url.GetHostName());
    return false;
  }

  const std::string& path = url.Get();

  // clear out our status variables
  m_fileResult = std::make_unique<CFileItem>();
  m_listItems->Clear();
  m_listItems->SetPath(path);
  m_listItems->SetLabel(addon->Name());
  m_cancelled = false;
  m_success = false;
  m_totalItems = 0;

  if (path.empty())
    return false;

  // run the script
  return RunScript(this, addon, url, resume);
}

bool CPluginDirectory::GetResolvedPluginResult(CFileItem& resultItem)
{
  std::string lastResolvedPath;
  if (resultItem.HasProperty("ForceResolvePlugin") &&
      resultItem.GetProperty("ForceResolvePlugin").asBoolean())
  {
    // ensures that a plugin have the callback to resolve the paths in any case
    // also when the same items in the playlist are played more times
    lastResolvedPath = GetOriginalPluginPath(resultItem);
  }
  else
  {
    lastResolvedPath = resultItem.GetDynPath();
  }

  if (!lastResolvedPath.empty())
  {
    // we try to resolve recursively up to n. (MAX_ITEM_RESOLVE_ATTEMPTS) nested plugin paths
    // to avoid deadlocks (plugin:// paths can resolve to plugin:// paths)
    for (unsigned int i = 0; URIUtils::IsPlugin(lastResolvedPath) && i < MAX_ITEM_RESOLVE_ATTEMPTS;
         ++i)
    {
      bool resume = resultItem.GetStartOffset() == STARTOFFSET_RESUME;

      // we modify the item so that it becomes a real URL
      if (!XFILE::CPluginDirectory::GetPluginResult(lastResolvedPath, resultItem, resume) ||
          resultItem.GetDynPath() ==
              resultItem.GetPath()) // GetPluginResult resolved to an empty path
      {
        return false;
      }
      lastResolvedPath = resultItem.GetDynPath();
    }
    // if after the maximum allowed resolution attempts the item is still a plugin just return, it isn't playable
    if (URIUtils::IsPlugin(resultItem.GetDynPath()))
      return false;
  }

  return true;
}

bool CPluginDirectory::GetPluginResult(const std::string& strPath, CFileItem &resultItem, bool resume)
{
  CURL url(strPath);
  CPluginDirectory newDir;

  bool success = newDir.StartScript(url, resume);

  if (success)
  { // update the play path and metadata, saving the old one as needed
    if (!resultItem.HasProperty(KODI::ITEM::PROPERTY::ORIGINAL_LISTITEM_URL))
      resultItem.SetProperty(KODI::ITEM::PROPERTY::ORIGINAL_LISTITEM_URL, resultItem.GetPath());

    // a library item keeps its file, whatever file the add-on names
    const std::string libraryFile{URIUtils::IsVideoDb(resultItem.GetPath()) &&
                                          resultItem.HasVideoInfoTag()
                                      ? resultItem.GetVideoInfoTag()->m_strFileNameAndPath
                                      : std::string{}};

    resultItem.SetDynPath(newDir.m_fileResult->GetPath());
    resultItem.SetMimeType(newDir.m_fileResult->GetMimeType());
    resultItem.SetContentLookup(newDir.m_fileResult->ContentLookup());

    if (resultItem.HasProperty("OverrideInfotag") &&
        resultItem.GetProperty("OverrideInfotag").asBoolean())
      resultItem.UpdateInfo(*newDir.m_fileResult);
    else
      resultItem.MergeInfo(*newDir.m_fileResult);

    if (!libraryFile.empty())
      resultItem.GetVideoInfoTag()->m_strFileNameAndPath = libraryFile;

    if (newDir.m_fileResult->HasVideoInfoTag() && newDir.m_fileResult->GetVideoInfoTag()->GetResumePoint().IsSet())
      resultItem.SetStartOffset(
          STARTOFFSET_RESUME); // resume point set in the resume item, so force resume
  }

  return success;
}

bool CPluginDirectory::AddItem(int handle, const CFileItem *item, int totalItems)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (!dir)
    return false;

  CFileItemPtr pItem(new CFileItem(*item));
  dir->m_listItems->Add(pItem);
  dir->m_totalItems = totalItems;

  return !dir->m_cancelled;
}

bool CPluginDirectory::AddItems(int handle, const CFileItemList *items, int totalItems)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (!dir)
    return false;

  CFileItemList pItemList;
  pItemList.Copy(*items);
  dir->m_listItems->Append(pItemList);
  dir->m_totalItems = totalItems;

  return !dir->m_cancelled;
}

void CPluginDirectory::EndOfDirectory(int handle, bool success, bool replaceListing, bool cacheToDisc)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (!dir)
    return;

  // set cache to disc
  dir->m_listItems->SetCacheToDisc(cacheToDisc ? CFileItemList::CacheType::IF_SLOW
                                               : CFileItemList::CacheType::NEVER);

  dir->m_success = success;
  dir->m_listItems->SetReplaceListing(replaceListing);

  if (!dir->m_listItems->HasSortDetails())
    dir->m_listItems->AddSortMethod(SortBy::NONE, 552, LABEL_MASKS("%L", "%D"));

  // set the event to mark that we're done
  dir->SetDone();
}

void CPluginDirectory::AddSortMethod(int handle,
                                     SortMethod sortMethod,
                                     const std::string& labelMask,
                                     const std::string& label2Mask)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (!dir)
    return;

  //! @todo Add all sort methods and fix which labels go on the right or left
  switch(sortMethod)
  {
    case SortMethod::LABEL:
    case SortMethod::LABEL_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::LABEL, 551, LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::TITLE:
    case SortMethod::TITLE_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::TITLE, 556, LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::ARTIST:
    case SortMethod::ARTIST_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::ARTIST, 557, LABEL_MASKS(labelMask, "%A", labelMask, "%A"),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::ALBUM:
    case SortMethod::ALBUM_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::ALBUM, 558, LABEL_MASKS(labelMask, "%B", labelMask, "%B"),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::DATE:
    {
      dir->m_listItems->AddSortMethod(SortBy::DATE, 552,
                                      LABEL_MASKS(labelMask, "%J", labelMask, "%J"));
      break;
    }
    case SortMethod::BITRATE:
    {
      dir->m_listItems->AddSortMethod(SortBy::BITRATE, 623,
                                      LABEL_MASKS(labelMask, "%X", labelMask, "%X"));
      break;
    }
    case SortMethod::SIZE:
    {
      dir->m_listItems->AddSortMethod(SortBy::SIZE, 553,
                                      LABEL_MASKS(labelMask, "%I", labelMask, "%I"));
      break;
    }
    case SortMethod::FILE:
    {
      dir->m_listItems->AddSortMethod(SortBy::FILE, 561,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }
    case SortMethod::TRACKNUM:
    {
      dir->m_listItems->AddSortMethod(SortBy::TRACK_NUMBER, 554,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }
    case SortMethod::DURATION:
    case SortMethod::VIDEO_RUNTIME:
    {
      dir->m_listItems->AddSortMethod(SortBy::TIME, 180,
                                      LABEL_MASKS(labelMask, "%D", labelMask, "%D"));
      break;
    }
    case SortMethod::VIDEO_RATING:
    case SortMethod::SONG_RATING:
    {
      dir->m_listItems->AddSortMethod(SortBy::RATING, 563,
                                      LABEL_MASKS(labelMask, "%R", labelMask, "%R"));
      break;
    }
    case SortMethod::YEAR:
    {
      dir->m_listItems->AddSortMethod(SortBy::YEAR, 562,
                                      LABEL_MASKS(labelMask, "%Y", labelMask, "%Y"));
      break;
    }
    case SortMethod::GENRE:
    {
      dir->m_listItems->AddSortMethod(SortBy::GENRE, 515,
                                      LABEL_MASKS(labelMask, "%G", labelMask, "%G"));
      break;
    }
    case SortMethod::COUNTRY:
    {
      dir->m_listItems->AddSortMethod(SortBy::COUNTRY, 574,
                                      LABEL_MASKS(labelMask, "%G", labelMask, "%G"));
      break;
    }
    case SortMethod::VIDEO_TITLE:
    {
      dir->m_listItems->AddSortMethod(SortBy::TITLE, 369,
                                      LABEL_MASKS(labelMask, "%M", labelMask, "%M"));
      break;
    }
    case SortMethod::VIDEO_SORT_TITLE:
    case SortMethod::VIDEO_SORT_TITLE_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::SORT_TITLE, 556, LABEL_MASKS(labelMask, "%M", labelMask, "%M"),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::VIDEO_ORIGINAL_TITLE:
    case SortMethod::VIDEO_ORIGINAL_TITLE_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::ORIGINAL_TITLE, 20376, LABEL_MASKS(labelMask, "%M", labelMask, "%M"),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::MPAA_RATING:
    {
      dir->m_listItems->AddSortMethod(SortBy::MPAA, 20074,
                                      LABEL_MASKS(labelMask, "%O", labelMask, "%O"));
      break;
    }
    case SortMethod::STUDIO:
    case SortMethod::STUDIO_IGNORE_THE:
    {
      dir->m_listItems->AddSortMethod(
          SortBy::STUDIO, 572, LABEL_MASKS(labelMask, "%U", labelMask, "%U"),
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
              CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
              ? SortAttributeIgnoreArticle
              : SortAttributeNone);
      break;
    }
    case SortMethod::PROGRAM_COUNT:
    {
      dir->m_listItems->AddSortMethod(SortBy::PROGRAM_COUNT, 567,
                                      LABEL_MASKS(labelMask, "%C", labelMask, "%C"));
      break;
    }
    case SortMethod::UNSORTED:
    {
      dir->m_listItems->AddSortMethod(SortBy::NONE, 571,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }
    case SortMethod::NONE:
    {
      dir->m_listItems->AddSortMethod(SortBy::NONE, 552,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }
    case SortMethod::DRIVE_TYPE:
    {
      dir->m_listItems->AddSortMethod(SortBy::DRIVE_TYPE, 564, LABEL_MASKS()); // Preformatted
      break;
    }
    case SortMethod::PLAYLIST_ORDER:
    {
      std::string strTrack = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
          CSettings::SETTING_MUSICFILES_TRACKFORMAT);
      dir->m_listItems->AddSortMethod(SortBy::PLAYLIST_ORDER, 559, LABEL_MASKS(strTrack, "%D"));
      break;
    }
    case SortMethod::EPISODE:
    {
      dir->m_listItems->AddSortMethod(SortBy::EPISODE_NUMBER, 20359,
                                      LABEL_MASKS(labelMask, "%R", labelMask, "%R"));
      break;
    }
    case SortMethod::PRODUCTIONCODE:
    {
      //dir->m_listItems.AddSortMethod(SORT_METHOD_PRODUCTIONCODE,20368,LABEL_MASKS("%E. %T","%P", "%E. %T","%P"));
      dir->m_listItems->AddSortMethod(SortBy::PRODUCTION_CODE, 20368,
                                      LABEL_MASKS(labelMask, "%P", labelMask, "%P"));
      break;
    }
    case SortMethod::LISTENERS:
    {
      dir->m_listItems->AddSortMethod(SortBy::LISTENERS, 20455, LABEL_MASKS(labelMask, "%W"));
      break;
    }
    case SortMethod::DATEADDED:
    {
      dir->m_listItems->AddSortMethod(SortBy::DATE_ADDED, 570, LABEL_MASKS(labelMask, "%a"));
      break;
    }
    case SortMethod::FULLPATH:
    {
      dir->m_listItems->AddSortMethod(SortBy::PATH, 573,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }
    case SortMethod::LABEL_IGNORE_FOLDERS:
    {
      dir->m_listItems->AddSortMethod(SortBy::LABEL, SortAttributeIgnoreFolders, 551,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }
    case SortMethod::LASTPLAYED:
    {
      dir->m_listItems->AddSortMethod(SortBy::LAST_PLAYED, 568, LABEL_MASKS(labelMask, "%G"));
      break;
    }
    case SortMethod::PLAYCOUNT:
    {
      dir->m_listItems->AddSortMethod(SortBy::PLAYCOUNT, 567,
                                      LABEL_MASKS(labelMask, "%V", labelMask, "%V"));
      break;
    }
    case SortMethod::CHANNEL:
    {
      dir->m_listItems->AddSortMethod(SortBy::CHANNEL, 19029,
                                      LABEL_MASKS(labelMask, label2Mask, labelMask, label2Mask));
      break;
    }

    default:
      break;
  }
}

bool CPluginDirectory::GetDirectory(const CURL& url, CFileItemList& items)
{
  bool success = StartScript(url, false);

  // append the items to the list
  items.Assign(*m_listItems, true); // true to keep the current items
  m_listItems->Clear();
  return success;
}

bool CPluginDirectory::RunScriptWithParams(const CURL& url, bool resume)
{
  if (url.Get().empty() || url.GetHostName().empty()) // called with no script - should never happen
    return false;

  AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon(url.GetHostName(), addon, AddonType::PLUGIN,
                                              OnlyEnabled::CHOICE_YES) &&
      !CAddonInstaller::GetInstance().InstallModal(url.GetHostName(), addon,
                                                   InstallModalPrompt::CHOICE_YES))
  {
    CLog::Log(LOGERROR, "Unable to find plugin {}", url.GetHostName());
    return false;
  }

  return ExecuteScript(addon, url, resume) >= 0;
}

void CPluginDirectory::SetResolvedUrl(int handle, bool success, const CFileItem *resultItem)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (!dir)
    return;

  dir->m_success = success;
  *dir->m_fileResult = *resultItem;

  // set the event to mark that we're done
  dir->SetDone();
}

std::string CPluginDirectory::GetSetting(int handle, const std::string &strID)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (dir && dir->GetAddon())
    return dir->GetAddon()->GetSetting(strID);
  else
    return "";
}

void CPluginDirectory::SetSetting(int handle, const std::string &strID, const std::string &value)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (dir && dir->GetAddon())
    dir->GetAddon()->UpdateSetting(strID, value);
}

void CPluginDirectory::SetContent(int handle, const std::string &strContent)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (dir)
    dir->m_listItems->SetContent(strContent);
}

void CPluginDirectory::SetProperty(int handle, const std::string &strProperty, const std::string &strValue)
{
  std::unique_lock lock(GetScriptsLock());
  CPluginDirectory* dir = GetScriptFromHandle(handle);
  if (!dir)
    return;
  if (strProperty == "fanart_image")
    dir->m_listItems->SetArt(KODI::ART::TYPE::FANART, strValue);
  else
    dir->m_listItems->SetProperty(strProperty, strValue);
}

void CPluginDirectory::CancelDirectory()
{
  m_cancelled = true;
}

float CPluginDirectory::GetProgress() const
{
  if (m_totalItems > 0)
    return (m_listItems->Size() * 100.0f) / m_totalItems;
  return 0.0f;
}

bool CPluginDirectory::IsMediaLibraryScanningAllowed(const std::string& content, const std::string& strPath)
{
  if (content.empty())
    return false;

  CURL url(strPath);
  if (url.GetHostName().empty())
    return false;
  AddonPtr addon;
  if (!CServiceBroker::GetAddonMgr().GetAddon(url.GetHostName(), addon, AddonType::PLUGIN,
                                              OnlyEnabled::CHOICE_YES))
  {
    CLog::Log(LOGERROR, "Unable to find plugin {}", url.GetHostName());
    return false;
  }
  CPluginSource* plugin = dynamic_cast<CPluginSource*>(addon.get());
  if (!plugin)
    return false;

  auto& paths = plugin->MediaLibraryScanPaths();
  if (paths.empty())
    return false;
  auto it = paths.find(content);
  if (it == paths.end())
    return false;
  const std::string& path = url.GetFileName();
  for (const auto& p : it->second)
    if (p.empty() || p == "/" || URIUtils::PathHasParent(path, p))
      return true;
  return false;
}

bool CPluginDirectory::CheckExists(const std::string& content, const std::string& strPath)
{
  if (!IsMediaLibraryScanningAllowed(content, strPath))
    return false;
  // call the plugin at specified path with option "kodi_action=check_exists"
  // url exists if the plugin returns any fileitem with setResolvedUrl
  CURL url(strPath);
  url.SetOption("kodi_action", "check_exists");
  CFileItem item;
  return CPluginDirectory::GetPluginResult(url.Get(), item, false);
}

bool CPluginDirectory::Resolve(CFileItem& item) const
{
  return GetResolvedPluginResult(item);
}
