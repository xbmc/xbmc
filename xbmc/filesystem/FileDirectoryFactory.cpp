/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileDirectoryFactory.h"

#include "AudioBookFileDirectory.h"
#include "Directory.h"
#include "EpisodesDirectory.h"
#include "FileItem.h"
#if defined(HAS_ISO9660PP)
#include "ISO9660Directory.h"
#endif
#include "PlaylistFileDirectory.h"
#include "RSSDirectory.h"
#include "ServiceBroker.h"
#include "SmartPlaylistDirectory.h"
#if defined(HAS_UDFREAD)
#include "UDFDirectory.h"
#endif
#include "URL.h"
#include "Util.h"
#include "XbtDirectory.h"
#include "ZipDirectory.h"
#include "addons/AudioDecoder.h"
#include "addons/ExtsMimeSupportList.h"
#include "addons/VFSEntry.h"
#include "addons/addoninfo/AddonInfo.h"
#include "music/MusicDatabase.h"
#include "music/MusicFileItemClassify.h"
#if defined(TARGET_ANDROID)
#include "platform/android/filesystem/APKDirectory.h"
#endif
#include "media/LibraryQuery.h"
#include "playlists/PlayListFactory.h"
#include "settings/MediaSourceSettings.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

using namespace ADDON;
using namespace KODI;
using namespace KODI::ADDONS;
using namespace XFILE;
using namespace PLAYLIST;
using KODI::MEDIA::MediaSection;

namespace
{
bool IsUnderMusicSource(const std::string& path)
{
  bool isSourceName = false;
  return CUtil::GetMatchingSource(
             path, CMediaSourceSettings::GetInstance().GetSources(MediaSection::MUSIC),
             isSourceName) > -1;
}

/*!
 * Return true if the file already has multiple chapter/song rows in the music DB
 * (i.e. has been scanned by CAudioBookFileDirectory previously). Used to skip the
 * FFmpeg probe in ContainsFiles() that otherwise stalls Play() for several seconds,
 * especially over SMB/NFS.
 */
bool HasChaptersInMusicDb(const CURL& url)
{
  CMusicDatabase db;
  if (!db.Open())
    return false;

  const std::string strPath = URIUtils::GetDirectory(url.Get());
  const std::string strFileName = URIUtils::GetFileName(url.Get());

  // PrepareSQL uses mprintf-style %s substitution that escapes single quotes
  // (and other SQL metacharacters) safely, so apostrophes in paths or filenames
  // are handled and there is no SQL injection surface here.
  const std::string sql = db.PrepareSQL("SELECT COUNT(*) FROM song "
                                        "JOIN path ON song.idPath = path.idPath "
                                        "WHERE path.strPath = '%s' AND song.strFileName = '%s'",
                                        strPath.c_str(), strFileName.c_str());

  const int count = db.GetSingleValueInt(sql);
  db.Close();
  return count > 1;
}

//! A folder without a directory, which the listing drops
std::shared_ptr<CFileItem> FolderToRemove(const CFileItem& item)
{
  auto folder{std::make_shared<CFileItem>(item)};
  folder->SetFolder(true);
  return folder;
}
} // namespace

CFileDirectoryFactory::CFileDirectoryFactory(void) = default;

CFileDirectoryFactory::~CFileDirectoryFactory(void) = default;

CFileDirectoryFactory::FileDirectory CFileDirectoryFactory::Create(const CURL& url,
                                                                   const CFileItem& item,
                                                                   const std::string& strMask)
{
  if (url.IsProtocol("stack")) // disqualify stack as we need to work with each of the parts instead
    return {};

  /**
   * Check available binary addons which can contain files with underlaid
   * folders / files.
   * Currently in vfs and audiodecoder addons.
   *
   * @note The file extensions are absolutely necessary for these in order to
   * identify the associated add-on.
   */
  /**@{*/

  // Get file extensions to find addon related to it.
  std::string strExtension = URIUtils::GetExtension(url);
  StringUtils::ToLower(strExtension);

  if (!strExtension.empty() && CServiceBroker::IsAddonInterfaceUp())
  {
    /*!
     * Scan here about audiodecoder addons.
     *
     * @note: Do not check audio decoder files that are already open, they cannot
     * contain any further sub-folders.
     */
    if (!StringUtils::EndsWith(strExtension, KODI_ADDON_AUDIODECODER_TRACK_EXT))
    {
      auto addonInfos = CServiceBroker::GetExtsMimeSupportList().GetExtensionSupportedAddonInfos(
          strExtension, CExtsMimeSupportList::FilterSelect::hasTracks);
      for (const auto& addonInfo : addonInfos)
      {
        std::unique_ptr<CAudioDecoder> result = std::make_unique<CAudioDecoder>(addonInfo.second);
        if (!result->CreateDecoder() || !result->ContainsFiles(url))
        {
          CLog::LogF(LOGWARNING,
                     "Addon '{}' support extension '{}' but creation failed (seems not supported), "
                     "trying other addons and Kodi",
                     addonInfo.second->ID(), strExtension);
          continue;
        }
        return {std::move(result), nullptr};
      }
    }

    /*!
     * Scan here about VFS addons.
     */
    for (const auto& vfsAddon : CServiceBroker::GetVFSAddonCache().GetAddonInstances())
    {
      if (vfsAddon->HasFileDirectories())
      {
        auto exts = StringUtils::Split(vfsAddon->GetExtensions(), "|");
        if (std::ranges::find(exts, strExtension) != exts.end())
        {
          auto wrap{std::make_unique<CVFSEntryIFileDirectoryWrapper>(vfsAddon)};
          if (wrap->ContainsFiles(url))
          {
            // Paths returned may contain encoded urls but with capitals (eg. %2A rather than %2a)
            // CURL will always use lower case for encoded chars, so we need to normalize here
            // Otherwise there may be file/path mismatches later on
            for (auto& wrapItem : wrap->GetItems())
            {
              CURL itemUrl{wrapItem->GetPath()};
              if (URIUtils::HasParentInHostname(itemUrl))
                wrapItem = std::make_shared<CFileItem>(*wrapItem, itemUrl.Get());
            }

            std::shared_ptr<CFileItem> newItem;
            if (wrap->GetItems().Size() == 1)
            {
              // one STORED file - collapse it down
              newItem = std::make_shared<CFileItem>(*wrap->GetItems()[0]);
            }
            else
            {
              // compressed or more than one file -> create a dir
              newItem = std::make_shared<CFileItem>(item, wrap->GetItems().GetPath());
            }

            // Check for folder, if yes return also wrap.
            // Needed to fix for e.g. RAR files with only one file inside
            newItem->SetFolder(URIUtils::HasSlashAtEnd(newItem->GetPath()));
            if (newItem->IsFolder())
              return {std::move(wrap), std::move(newItem)};

            return {nullptr, std::move(newItem)};
          }

          return {nullptr, FolderToRemove(item)};
        }
      }
    }
  }
  /**@}*/

  if (item.IsRSS())
    return {std::make_unique<CRSSDirectory>(), nullptr};

  if (url.IsProtocol("episodes"))
    return {std::make_unique<CEpisodesDirectory>(), nullptr};

  if (item.IsDiscImage())
  {
#if defined(HAS_ISO9660PP)
    if (auto iso{std::make_unique<CISO9660Directory>()}; iso->Exists(item.GetURL()))
      return {std::move(iso), nullptr};
#endif

#if defined(HAS_UDFREAD)
    return {std::make_unique<CUDFDirectory>(), nullptr};
#endif

    return {};
  }

#if defined(TARGET_ANDROID)
  if (url.IsFileType("apk"))
  {
    CURL zipURL = URIUtils::CreateArchivePath("apk", url);

    CFileItemList items;
    CDirectory::GetDirectory(zipURL, items, strMask, DIR_FLAG_DEFAULTS);
    if (items.Size() == 0) // no files
      return {nullptr, FolderToRemove(item)};
    if (items.Size() == 1 && items[0]->GetDepth() == 0 && !items[0]->IsFolder())
    {
      // one STORED file - collapse it down
      return {nullptr, std::make_shared<CFileItem>(*items[0])};
    }
    // compressed or more than one file -> create a apk dir
    return {std::make_unique<CAPKDirectory>(), std::make_shared<CFileItem>(item, zipURL.Get())};
  }
#endif
  if (url.IsFileType("zip"))
  {
    CURL zipURL = URIUtils::CreateArchivePath("zip", url);

    CFileItemList items;
    CDirectory::GetDirectory(zipURL, items, strMask, DIR_FLAG_DEFAULTS);
    if (items.Size() == 0) // no files
      return {nullptr, FolderToRemove(item)};
    if (items.Size() == 1 && items[0]->GetDepth() == 0 && !items[0]->IsFolder())
    {
      // one STORED file - collapse it down
      return {nullptr, std::make_shared<CFileItem>(*items[0])};
    }
    // compressed or more than one file -> create a zip dir
    return {std::make_unique<CZipDirectory>(), std::make_shared<CFileItem>(item, zipURL.Get())};
  }
  if (url.IsFileType("xbt"))
  {
    CURL xbtUrl = URIUtils::CreateArchivePath("xbt", url);
    return {std::make_unique<CXbtDirectory>(), std::make_shared<CFileItem>(item, xbtUrl.Get())};
  }
  if (url.IsFileType("xsp"))
  { // XBMC Smart playlist - just XML renamed to XSP
    // read the name of the playlist in
    MEDIA::CLibraryQuery playlist;
    std::shared_ptr<CFileItem> newItem;
    if (playlist.OpenAndReadName(url))
    {
      newItem = std::make_shared<CFileItem>(item);
      newItem->SetLabel(playlist.GetName());
      newItem->SetLabelPreformatted(true);
    }
    return {std::make_unique<CSmartPlaylistDirectory>(), std::move(newItem)}; // treat as directory
  }
  if (CPlayListFactory::IsPlaylist(url))
  { // Playlist file
    // currently we only return the directory if it contains
    // more than one file.  Reason is that .pls and .m3u may be used
    // for links to http streams etc.
    auto pDir{std::make_unique<CPlaylistFileDirectory>()};
    CFileItemList items;
    if (pDir->GetDirectory(url, items))
    {
      if (items.Size() > 1)
        return {std::move(pDir), nullptr};
    }
    return {};
  }

  if (MUSIC::IsAudioBook(item))
  {
    // .mkv doubles as a video container — only treat a chaptered .mkv as an
    // audiobook when browsed from a Music source, or a chaptered movie in a
    // Video source would be expanded into chapter items.
    if (strExtension == ".mkv" && !IsUnderMusicSource(url.Get()))
      return {};

    // Already-expanded chapter rows (have a music tag and a play range of their
    // own) are going to return nullptr regardless, so skip the music-DB open for
    // them and only consult the DB on the not-yet-expanded path where it gates
    // the expensive FFmpeg ContainsFiles() probe.
    //
    // A last chapter nothing could close carries no end offset, so a positive end
    // alone does not spot every expanded row: such a row is never the first, and
    // so always carries a start.
    const bool expandedRow =
        item.HasMusicInfoTag() && (item.GetEndOffset() > 0 || item.GetStartOffset() > 0);
    if (!expandedRow)
    {
      if (HasChaptersInMusicDb(url))
        return {};
      auto pDir = std::make_unique<CAudioBookFileDirectory>();
      if (pDir->ContainsFiles(url))
        return {std::move(pDir), nullptr};
    }
    return {};
  }
  return {};
}

