/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileOperations.h"

#include "AudioLibrary.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "VideoLibrary.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "media/MediaLockState.h"
#include "playlists/PlayListFileItemClassify.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSourceSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/Artwork.h"
#include "utils/FileExtensionProvider.h"
#include "utils/FileUtils.h"
#include "utils/ItemProperties.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/windows/GUIWindowVideoBase.h"

#include <cstdlib>
#include <memory>
#include <set>

using namespace KODI;
using namespace KODI::REGEXP;
using namespace JSONRPC;
using namespace XFILE;
using KODI::MEDIA::MediaSection;
using KODI::MEDIA::MediaSectionFromName;

JSONRPC_STATUS CFileOperations::GetRootDirectory(const CVariant& parameterObject, CVariant& result)
{
  std::string media = parameterObject["media"].asString();
  StringUtils::ToLower(media);

  if (const std::optional<KODI::MEDIA::MediaSection> section{
          KODI::MEDIA::MediaSectionFromName(media)})
  {
    CFileItemList items;
    for (const auto& source : CMediaSourceSettings::GetInstance().GetSources(*section))
    {
      // Do not show sources which are locked
      if (source.GetLockInfo().IsLocked())
        continue;

      items.Add(std::make_shared<CFileItem>(source));
    }

    for (auto& item : items)
    {
      if (item->IsSmb())
      {
        CURL url(item->GetPath());
        item = std::make_shared<CFileItem>(*item, url.GetWithoutUserDetails());
      }
    }

    CVariant param = parameterObject;
    param["properties"] = CVariant(CVariant::VariantTypeArray);
    param["properties"].append("file");

    HandleFileItemList(NULL, true, "sources", items, param, result);
  }

  return OK;
}

JSONRPC_STATUS CFileOperations::GetDirectory(const CVariant& parameterObject, CVariant& result)
{
  std::string media = parameterObject["media"].asString();
  StringUtils::ToLower(media);

  CFileItemList items;
  std::string strPath = parameterObject["directory"].asString();

  if (!CFileUtils::RemoteAccessAllowed(strPath))
    return InvalidParams;

  const MediaSection section{MediaSectionFromName(media).value_or(MediaSection::FILES)};
  const std::vector<std::string> regexps{
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->GetExcludeFromListingRegExps(
          section)};
  const std::string extensions{
      CServiceBroker::GetFileExtensionProvider().GetMediaExtensions(section)};
  if (section == MediaSection::VIDEO)
    items.SetProperty(ITEM::PROPERTY::SET_VIDEODB_DETAILS,
                      CVideoLibrary::GetDetailsFromJsonParameters(parameterObject));

  if (CDirectory::GetDirectory(strPath, items, extensions, DIR_FLAG_DEFAULTS))
  {
    // we might need to get additional information for music items
    if (section == MediaSection::MUSIC)
    {
      JSONRPC_STATUS status = CAudioLibrary::GetAdditionalDetails(parameterObject, items);
      if (status != OK)
        return status;
    }
    else if (media == "files" && NeedsLibraryLookup(parameterObject))
    {
      CVideoDatabase videoDatabase;
      if (videoDatabase.Open())
      {
        // Matched folder paths may be rewritten according to the GUI stacking setting.
        CGUIWindowVideoBase::LoadVideoInfo(
            items, videoDatabase, false,
            CVideoLibrary::GetDetailsFromJsonParameters(parameterObject));
      }
    }

    CFileItemList filteredFiles;
    RegExpCache cache;
    for (auto& item : items)
    {
      if (CUtil::ExcludeFileOrFolder(item->GetPath(), regexps, &cache))
        continue;

      if (item->IsSmb())
      {
        CURL url(item->GetPath());
        item = std::make_shared<CFileItem>(*item, url.GetWithoutUserDetails());
      }

      if ((media == "video" && item->HasVideoInfoTag()) ||
          (media == "music" && item->HasMusicInfoTag()) ||
          (media == "pictures" && item->HasPictureInfoTag()) || media == "files" ||
          URIUtils::IsUPnP(items.GetPath()))
        filteredFiles.Add(item);
      else
      {
        CFileItemPtr fileItem(new CFileItem());
        if (FillFileItem(item, fileItem, section, parameterObject))
          filteredFiles.Add(fileItem);
        else
          filteredFiles.Add(item);
      }
    }

    // Check if the "properties" list exists
    // and make sure it contains the "file" and "filetype"
    // fields
    CVariant param = parameterObject;
    if (!param.isMember("properties"))
      param["properties"] = CVariant(CVariant::VariantTypeArray);

    bool hasFileField = false;
    for (CVariant::const_iterator_array itr = param["properties"].begin_array();
         itr != param["properties"].end_array(); ++itr)
    {
      if (itr->asString().compare("file") == 0)
      {
        hasFileField = true;
        break;
      }
    }

    if (!hasFileField)
      param["properties"].append("file");
    param["properties"].append("filetype");

    HandleFileItemList("id", true, "files", filteredFiles, param, result);

    return OK;
  }

  return InvalidParams;
}

JSONRPC_STATUS CFileOperations::GetFileDetails(const CVariant& parameterObject, CVariant& result)
{
  std::string file = parameterObject["file"].asString();
  if (!CFileUtils::Exists(file))
    return InvalidParams;

  if (!CFileUtils::RemoteAccessAllowed(file))
    return InvalidParams;

  std::string path = URIUtils::GetDirectory(file);

  CFileItemList items;
  if (path.empty())
    return InvalidParams;

  CFileItemPtr item;
  if (CDirectory::GetDirectory(path, items, "", DIR_FLAG_DEFAULTS) && items.Contains(file))
    item = items.Get(file);
  else
    item = std::make_shared<CFileItem>(file, false);

  if (!URIUtils::IsUPnP(file))
    FillFileItem(item, item, MediaSectionFromName(parameterObject["media"].asString()),
                 parameterObject);

  // Check if the "properties" list exists
  // and make sure it contains the "file"
  // field
  CVariant param = parameterObject;
  if (!param.isMember("properties"))
    param["properties"] = CVariant(CVariant::VariantTypeArray);

  bool hasFileField = false;
  for (CVariant::const_iterator_array itr = param["properties"].begin_array();
       itr != param["properties"].end_array(); ++itr)
  {
    if (itr->asString().compare("file") == 0)
    {
      hasFileField = true;
      break;
    }
  }

  if (!hasFileField)
    param["properties"].append("file");
  param["properties"].append("filetype");

  HandleFileItem("id", true, "filedetails", item, parameterObject, param["properties"], result, false);
  return OK;
}

JSONRPC_STATUS CFileOperations::SetFileDetails(const CVariant& parameterObject, CVariant& result)
{
  std::string media = parameterObject["media"].asString();
  StringUtils::ToLower(media);

  if (MediaSectionFromName(media) != MediaSection::VIDEO)
    return InvalidParams;

  std::string file = parameterObject["file"].asString();
  if (!CFileUtils::Exists(file))
    return InvalidParams;

  if (!CFileUtils::RemoteAccessAllowed(file))
    return InvalidParams;

  CVideoDatabase videodatabase;
  if (!videodatabase.Open())
    return InternalError;

  int fileId = videodatabase.AddFile(file);

  CVideoInfoTag infos;
  if (!videodatabase.GetFileInfo("", infos, fileId))
    return InvalidParams;

  CDateTime lastPlayed = infos.m_lastPlayed;
  int playcount = infos.GetPlayCount();
  if (!parameterObject["lastplayed"].isNull())
  {
    lastPlayed.Reset();
    SetFromDBDateTime(parameterObject["lastplayed"], lastPlayed);
    playcount = lastPlayed.IsValid() ? std::max(1, playcount) : 0;
  }
  if (!parameterObject["playcount"].isNull())
    playcount = parameterObject["playcount"].asInteger();
  if (playcount != infos.GetPlayCount() || lastPlayed != infos.m_lastPlayed)
    videodatabase.SetPlayCount(CFileItem(infos), playcount, lastPlayed);

  CVideoLibrary::UpdateResumePoint(parameterObject, infos, videodatabase);

  videodatabase.GetFileInfo("", infos, fileId);
  CJSONRPCUtils::NotifyItemUpdated(infos, KODI::ART::Artwork{});
  return ACK;
}

JSONRPC_STATUS CFileOperations::PrepareDownload(ITransportLayer* transport,
                                                IClient* client,
                                                const CVariant& parameterObject,
                                                CVariant& result)
{
  std::string protocol;
  if (transport->PrepareDownload(parameterObject["path"].asString().c_str(), result["details"], protocol))
  {
    result["protocol"] = protocol;

    if ((transport->GetCapabilities() & FileDownloadDirect) == FileDownloadDirect)
      result["mode"] = "direct";
    else
      result["mode"] = "redirect";

    return OK;
  }

  return InvalidParams;
}

JSONRPC_STATUS CFileOperations::Download(ITransportLayer* transport,
                                         IClient* client,
                                         const CVariant& parameterObject,
                                         CVariant& result)
{
  return transport->Download(parameterObject["path"].asString().c_str(), result) ? OK : InvalidParams;
}

bool CFileOperations::FillFileItem(
    const std::shared_ptr<CFileItem>& originalItem,
    std::shared_ptr<CFileItem>& item,
    std::optional<MediaSection> section /* = {} */,
    const CVariant& parameterObject /* = CVariant(CVariant::VariantTypeArray) */)
{
  if (originalItem.get() == NULL)
    return false;

  // copy all the available details
  *item = *originalItem;

  bool status = false;
  std::string strFilename = originalItem->GetPath();
  if (!strFilename.empty() && (CDirectory::Exists(strFilename) || CFileUtils::Exists(strFilename)))
  {
    if (section == MediaSection::VIDEO)
      status = CVideoLibrary::FillFileItem(strFilename, item, parameterObject);
    else if (section == MediaSection::MUSIC)
      status = CAudioLibrary::FillFileItem(strFilename, item, parameterObject);

    if (status && item->GetLabel().empty())
    {
      std::string label = originalItem->GetLabel();
      if (label.empty())
      {
        bool isDir = CDirectory::Exists(strFilename);
        label = CUtil::GetTitleFromPath(strFilename, isDir);
        if (label.empty())
          label = URIUtils::GetFileName(strFilename);
      }

      item->SetLabel(label);
    }
    else if (!status)
    {
      if (originalItem->GetLabel().empty())
      {
        bool isDir = CDirectory::Exists(strFilename);
        std::string label = CUtil::GetTitleFromPath(strFilename, isDir);
        if (label.empty())
          return false;

        item->SetLabel(label);
        item->SetFolder(isDir);
      }
      else
        *item = *originalItem;

      status = true;
    }
  }

  return status;
}

bool CFileOperations::FillFileItemList(const CVariant& parameterObject,
                                       CFileItemList& list,
                                       std::set<std::string>* visitedPaths)
{
  // a link to an enclosing directory can list with that directory's own path
  std::set<std::string> visited;
  if (!visitedPaths)
    visitedPaths = &visited;

  // removes what this recursion level added, so a cycle on the active chain stops but a
  // sibling alias still lists: exclusions are matched against the path an item is reached
  // through, and the first alias traversed may exclude what another does not
  struct ChainVisit
  {
    ~ChainVisit()
    {
      if (!pathKey.empty())
        visited->erase(pathKey);
      if (!inodeKey.empty())
        visited->erase(inodeKey);
    }
    std::set<std::string>* visited;
    std::string pathKey;
    std::string inodeKey;
  } chainVisit{visitedPaths, {}, {}};

  if (parameterObject.isMember("directory"))
  {
    std::string media =  parameterObject["media"].asString();
    StringUtils::ToLower(media);

    std::string strPath = parameterObject["directory"].asString();
    if (!strPath.empty())
    {
      std::string listedDirectory{strPath};
      URIUtils::RemoveSlashAtEnd(listedDirectory);
      // stripping the slash leaves nothing for the filesystem root
      if (listedDirectory.empty())
        listedDirectory = strPath;
      if (!visitedPaths->insert(listedDirectory).second)
        return true;
      chainVisit.pathKey = listedDirectory;

      // a directory link lists under its own path but resolves to the target. On POSIX,
      // local paths compare by their resolved path, as inode numbers can collide on a
      // mergerfs mount with inodecalc=passthrough; on Windows only their path text is
      // compared. NFS paths keep the device and inode numbers, except NFSv4, whose zero
      // device id collides across filesystems
      // the listing opens the substituted path, so resolve links in that and not in the
      // path the user navigates, which need not exist on the device. Translation of a
      // special path can itself produce one a substitution rule matches, and a rule can
      // name a special path again, so iterate the pair; bound the chain against a loop of
      // rules, after which the unresolved text simply yields no key, as before
      std::string openedPath{URIUtils::SubstitutePath(listedDirectory)};
      for (int depth = 0; depth < 4 && URIUtils::IsProtocol(openedPath, "special"); ++depth)
        openedPath = URIUtils::SubstitutePath(CSpecialProtocol::TranslatePath(openedPath));
#ifdef TARGET_POSIX
      if (URIUtils::IsHD(openedPath))
      {
        char* resolved{realpath(openedPath.c_str(), nullptr)};
        if (resolved)
        {
          const std::string resolvedKey{"real:" + std::string(resolved)};
          free(resolved);
          if (!visitedPaths->insert(resolvedKey).second)
            return true;
          chainVisit.inodeKey = std::move(resolvedKey);
        }
      }
#endif
      if (URIUtils::IsNfs(openedPath))
      {
        struct __stat64 statBuffer;
        if (CFile::Stat(listedDirectory, &statBuffer) == 0 && statBuffer.st_dev != 0 &&
            statBuffer.st_ino != 0)
        {
          std::string inodeKey{
              StringUtils::Format("inode:{}:{}", static_cast<unsigned long long>(statBuffer.st_dev),
                                  static_cast<unsigned long long>(statBuffer.st_ino))};
          if (!visitedPaths->insert(inodeKey).second)
            return true;
          chainVisit.inodeKey = std::move(inodeKey);
        }
      }

      CFileItemList items;
      const MediaSection section{MediaSectionFromName(media).value_or(MediaSection::FILES)};
      const std::vector<std::string> regexps{CServiceBroker::GetSettingsComponent()
                                                 ->GetAdvancedSettings()
                                                 ->GetExcludeFromListingRegExps(section)};
      const std::string extensions{
          CServiceBroker::GetFileExtensionProvider().GetMediaExtensions(section)};

      CDirectory directory;
      if (directory.GetDirectory(strPath, items, extensions, DIR_FLAG_DEFAULTS))
      {
        // Sort folders and files by filename to avoid reverse item order bug on some platforms,
        // but leave items from a playlist, smartplaylist or upnp container in order supplied
        if (!PLAYLIST::IsPlayList(items) && !PLAYLIST::IsSmartPlayList(items) &&
            !URIUtils::IsUPnP(items.GetPath()))
          items.Sort(SortBy::FILE, SortOrder::ASCENDING);

        CFileItemList filteredDirectories;
        RegExpCache cache;
        for (unsigned int i = 0; i < (unsigned int)items.Size(); i++)
        {
          if (CUtil::ExcludeFileOrFolder(items[i]->GetPath(), regexps, &cache))
            continue;

          if (items[i]->IsFolder())
            filteredDirectories.Add(items[i]);
          else if ((section == MediaSection::VIDEO && items[i]->HasVideoInfoTag()) ||
                   (section == MediaSection::MUSIC && items[i]->HasMusicInfoTag()))
            list.Add(items[i]);
          else
          {
            CFileItemPtr fileItem(new CFileItem());
            if (FillFileItem(items[i], fileItem, section, parameterObject))
              list.Add(fileItem);
            else if (section == MediaSection::FILES)
              list.Add(items[i]);
          }
        }

        const bool recursive{parameterObject["recursive"].asBoolean()};
        // an audiobook with chapters, a playlist or an archive is a file here, although it lists as a folder
        const auto isFileHere = [](const CFileItem& folder)
        {
          // a movie with versions or extras lists as a folder
          if (!VIDEO::IsBrowsableFolder(folder))
            return true;
          const CURL url{folder.GetPath()};
          // an archive lists under its own root, a folder inside it has a file name
          if (URIUtils::HasSlashAtEnd(folder.GetPath()))
            return url.GetFileName().empty() &&
                   (URIUtils::IsArchive(url) || url.IsProtocol("apk") || url.IsProtocol("xbt"));
          return folder.IsFileFolder(FileFolderType::ALWAYS);
        };

        // albums, artists or TV shows in a smart playlist are its entries, not subfolders
        const bool isSmartPlayList{
            items.GetProperty(ITEM::PROPERTY::LIBRARY_SMARTPLAYLIST).asBoolean(false)};
        for (int i = 0; i < filteredDirectories.Size(); i++)
        {
          const bool fileHere{isFileHere(*filteredDirectories[i])};
          if (!recursive && !fileHere && !isSmartPlayList)
            continue;

          CVariant val = parameterObject;
          val["directory"] = filteredDirectories[i]->GetPath();
          if (isSmartPlayList && !fileHere)
            val["recursive"] = true; // down to the songs or episodes
          FillFileItemList(val, list, visitedPaths);
        }

        return true;
      }
    }
  }

  return false;
}

bool CFileOperations::NeedsLibraryLookup(const CVariant& parameterObject)
{
  if (!parameterObject.isMember("properties") || !parameterObject["properties"].isArray())
    return false;

  static const std::set<std::string> fileProperties = {"file",     "filetype", "label",
                                                       "mimetype", "size",     "lastmodified"};

  for (CVariant::const_iterator_array property = parameterObject["properties"].begin_array();
       property != parameterObject["properties"].end_array(); ++property)
  {
    if (property->isString() && !fileProperties.contains(property->asString()))
      return true;
  }

  return false;
}
