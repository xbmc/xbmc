/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoTagLoaderNFO.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "NfoFile.h"
#include "URL.h"
#include "filesystem/Directory.h"
#include "filesystem/StackDirectory.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoScannerWalk.h"
#include "video/VideoInfoTag.h"

#include <ranges>
#include <utility>

using namespace XFILE;

namespace
{

std::string InfoTypeToStr(CInfoScanner::InfoType infoType)
{
  using enum CInfoScanner::InfoType;
  switch (infoType)
  {
    case COMBINED:
      return "mixed";
    case FULL:
      return "full";
    case URL:
      return "URL";
    case NONE:
      return "";
    case OVERRIDE:
      return "override";
    default:
      return "malformed";
  }
}

} // Unnamed namespace

CVideoTagLoaderNFO::CVideoTagLoaderNFO(
    const CFileItem& item,
    ADDON::ScraperPtr info,
    bool lookInFolder,
    std::function<std::shared_ptr<const KODI::VIDEO::CDirectorySnapshot>(const std::string& folder)>
        snapshot)
  : IVideoInfoTagLoader(item, std::move(info), lookInFolder),
    m_snapshot(std::move(snapshot))
{
  if (m_info && m_info->Content() == ADDON::ContentType::TVSHOWS && m_item.IsFolder())
    m_path = URIUtils::AddFileToFolder(m_item.GetPath(), "tvshow.nfo");
  else
    m_path = FindNFO(m_item, lookInFolder);
}

bool CVideoTagLoaderNFO::HasInfo() const
{
  return !m_path.empty() && CFileUtils::Exists(m_path);
}

CInfoScanner::InfoType CVideoTagLoaderNFO::Load(CVideoInfoTag& tag,
                                                bool prioritise,
                                                std::vector<EmbeddedArt>*)
{
  using enum CInfoScanner::InfoType;

  CInfoScanner::InfoType result = NONE;
  if (m_info)
  {
    if (!m_nfoParsed)
    {
      m_parseResult = m_nfoReader.Create(m_path, m_info);
      m_nfoParsed = true;
    }
    result = m_parseResult;

    if (result == FULL || result == COMBINED || result == OVERRIDE)
      m_nfoReader.GetDetails(tag, nullptr, prioritise);

    if (result == URL || result == COMBINED)
    {
      m_url = m_nfoReader.ScraperUrl();
      m_info = m_nfoReader.GetScraperInfo();
    }
  }

  if (result != NONE)
    CLog::Log(LOGDEBUG, "VideoInfoScanner: Found matching {} NFO file: {}", InfoTypeToStr(result),
              CURL::GetRedacted(m_path));
  else
    CLog::Log(LOGDEBUG, "VideoInfoScanner: No NFO file found. Using title search for '{}'",
              CURL::GetRedacted(m_item.GetPath()));

  return result;
}

CInfoScanner::InfoType CVideoTagLoaderNFO::LoadVersion(int index, CVideoInfoTag& tag)
{
  using enum CInfoScanner::InfoType;

  // The document is only in memory once Load() has parsed it
  if (!m_nfoParsed)
    return NONE;

  const CInfoScanner::InfoType result{m_nfoReader.Reparse(index)};
  if (result == FULL)
  {
    m_nfoReader.GetDetails(tag, nullptr, false);
    CLog::Log(LOGDEBUG, "VideoInfoScanner: Found additional version ({}) in {} NFO file: {}", index,
              InfoTypeToStr(result), CURL::GetRedacted(m_path));
    return result;
  }

  if (result != NONE)
  {
    // An override entry needs a scrape to merge into, and versions are added without a scraper.
    // Report it so the caller can move on to the next entry rather than stop here
    CLog::Log(LOGDEBUG,
              "VideoInfoScanner: Ignoring additional {} entry ({}) in NFO file - only full entries "
              "can be added as versions: {}",
              InfoTypeToStr(result), index, CURL::GetRedacted(m_path));
    return result;
  }

  CLog::Log(LOGDEBUG, "VideoInfoScanner: No additional versions found in NFO file.");
  return NONE;
}

int CVideoTagLoaderNFO::GetBlurayPlaylist() const
{
  if (!m_nfoParsed)
    return -1;

  return m_nfoReader.GetBlurayPlaylist();
}

std::vector<XFILE::StackPartPlaylist> CVideoTagLoaderNFO::GetStackParts() const
{
  if (!m_nfoParsed)
    return {};

  std::vector<XFILE::StackPartPlaylist> parts{m_nfoReader.GetStackParts()};

  // Stored relative to the nfo, as every part of a stack lives under the folder it is written to
  const std::string base{URIUtils::GetDirectory(m_path)};
  for (XFILE::StackPartPlaylist& part : parts)
    part.file = URIUtils::AddFileToFolder(base, part.file);

  return parts;
}

std::string CVideoTagLoaderNFO::FindNFO(const CFileItem& item,
                                        bool movieFolder) const
{
  std::string nfoFile;
  // Find a matching .nfo file
  if (!KODI::VIDEO::IsBrowsableFolder(item))
  {
    if (URIUtils::IsInArchive(item.GetPath())) // check outside the archive
    {
      CFileItem item2(item);
      const CURL url(item.GetPath());
      const std::string strPath{URIUtils::GetDirectory(url.GetHostName())};
      item2.SetPath(URIUtils::AddFileToFolder(strPath,
                                            URIUtils::GetFileName(item.GetPath())));
      nfoFile = FindNFO(item2, movieFolder);
      // else named after the archive, as exported (with -SxxEyy for one of several episodes)
      if (nfoFile.empty())
      {
        item2.SetPath(url.GetHostName());
        nfoFile = FindNFO(item2, movieFolder);
      }
      return nfoFile;
    }

    // For bluray:// paths, use the real file name (either <movie>.iso or index.bdmv)
    if (URIUtils::IsBlurayPath(item.GetPath()))
    {
      CFileItem item2(item);
      const std::string path{URIUtils::GetDiscFile(item.GetPath())};
      if (!path.empty())
      {
        // as the disc's file, which a library item's playlist would otherwise remain as, or a
        // movie with versions or extras listed as a folder
        item2.SetPath(path);
        item2.SetDynPath(path);
        item2.SetFolder(false);
        nfoFile = FindNFO(item2, movieFolder);
        return nfoFile;
      }
    }

    // grab the folder path
    std::string strPath{URIUtils::GetDirectory(item.GetPath())};

    if (movieFolder && !item.IsStack())
    { // looking up by folder name - movie.nfo takes priority - but not for stacked items (handled below)
      nfoFile = URIUtils::AddFileToFolder(strPath, "movie.nfo");
      if (CFileUtils::Exists(nfoFile))
        return nfoFile;
    }

    // try looking for .nfo file for a stacked item
    if (item.IsStack())
    {
      // first try .nfo file matching first file in stack
      const std::string firstFile{CStackDirectory::GetFirstStackedFile(item.GetPath())};
      CFileItem item2;
      item2.SetPath(firstFile);
      nfoFile = FindNFO(item2, movieFolder);
      // else try .nfo file matching stacked title
      if (nfoFile.empty())
      {
        const std::string stackedTitlePath{CStackDirectory::GetStackTitlePath(item.GetPath())};
        // A folder stack's title path is no folder to look in, but when the stack is named after
        // the folder holding its parts, that is the movie's folder and its movie.nfo takes priority
        const bool isFolderStack{URIUtils::HasSlashAtEnd(stackedTitlePath)};
        if (movieFolder && isFolderStack)
        {
          std::string basePath{CStackDirectory::GetBasePath(item.GetPath())};
          std::string titlePath{stackedTitlePath};
          URIUtils::RemoveSlashAtEnd(basePath);
          URIUtils::RemoveSlashAtEnd(titlePath);
          if (URIUtils::GetFileName(titlePath) == URIUtils::GetFileName(basePath))
          {
            nfoFile = URIUtils::AddFileToFolder(basePath, "movie.nfo");
            if (CFileUtils::Exists(nfoFile))
              return nfoFile;
            nfoFile.clear();
          }
        }
        item2.SetPath(stackedTitlePath);
        nfoFile = FindNFO(item2, movieFolder && !isFolderStack);
      }
    }
    else
    {
      // already an .nfo file?
      if (URIUtils::HasExtension(item.GetPath(), ".nfo"))
        nfoFile = item.GetPath();
      // no, create .nfo file
      else
      {
        std::string file{item.GetPath()};
        URIUtils::RemoveSlashAtEnd(file);
        nfoFile = URIUtils::ReplaceExtension(file, ".nfo");

        // Look for specific SxxEyy nfo and use this if present
        if (item.HasVideoInfoTag())
        {
          const CVideoInfoTag* tag{item.GetVideoInfoTag()};
          if (tag->m_iSeason >= 0 && tag->m_iEpisode >= 0)
          {
            URIUtils::RemoveExtension(file);
            file = fmt::format("{}-S{:02}E{:02}.nfo", file, tag->m_iSeason, tag->m_iEpisode);
            if (CFileUtils::Exists(file))
              nfoFile = file;
          }
        }
      }
    }

    // test file existence
    if (!nfoFile.empty() && !CFileUtils::Exists(nfoFile))
      nfoFile.clear();

    if (nfoFile.empty()) // final attempt - strip off any cd1 folders
    {
      URIUtils::RemoveSlashAtEnd(strPath); // need no slash for the check that follows
      if (StringUtils::EndsWithNoCase(strPath, "cd1"))
      {
        CFileItem item2;
        strPath.erase(strPath.size() - 3);
        item2.SetPath(URIUtils::AddFileToFolder(strPath, URIUtils::GetFileName(item.GetPath())));
        nfoFile = FindNFO(item2, movieFolder);
        return nfoFile;
      }
    }

    if (nfoFile.empty() && item.IsOpticalMediaFile())
    {
      CFileItem parentDirectory(item.GetLocalMetadataPath(), true);
      nfoFile = FindNFO(parentDirectory, true);
    }
  }

  // folders (or stacked dvds) can take any nfo file if there's a unique one
  if (nfoFile.empty() &&
      (KODI::VIDEO::IsBrowsableFolder(item) || item.IsOpticalMediaFile() || movieFolder))
  {
    // see if there is a unique nfo file in this folder, and if so, use that
    // if we are looking for a specific episode nfo the file name must end with SxxEyy
    // (otherwise it could match the wrong episode nfo)
    const std::string strPath{KODI::VIDEO::IsBrowsableFolder(item) ? item.GetPath()
                              : item.IsStack() ? CStackDirectory::GetBasePath(item.GetPath())
                                               : URIUtils::GetDirectory(item.GetPath())};
    CFileItemList items;
    // The scan's own listing of the folder has its nfo files, where it still holds it
    bool listed{false};
    if (m_snapshot)
    {
      if (const auto snapshot{m_snapshot(strPath)}; snapshot)
      {
        snapshot->GetItems(items, ".nfo", false);
        listed = true;
      }
    }
    if (!listed)
      listed = CDirectory::GetDirectory(strPath, items, ".nfo", DIR_FLAG_DEFAULTS);
    if (listed && !items.IsEmpty())
    {
      const CVideoInfoTag* tag{item.GetVideoInfoTag()};
      auto nfoItems{items | std::views::filter(
                                [&tag](const auto& nfoItem)
                                {
                                  if (!nfoItem->IsNFO())
                                    return false;

                                  if (tag && tag->m_iSeason >= 0 && tag->m_iEpisode >= 0)
                                  {
                                    std::string path{nfoItem->GetPath()};
                                    const std::string extension{URIUtils::GetExtension(path)};
                                    if (!extension.empty())
                                      path.erase(path.size() - extension.size());
                                    return path.ends_with(fmt::format(
                                        "S{:02}E{:02}", tag->m_iSeason, tag->m_iEpisode));
                                  }

                                  return true;
                                })};
      if (std::ranges::distance(nfoItems) == 1)
      {
        nfoFile = (*nfoItems.begin())->GetPath();
        return nfoFile;
      }
    }
  }

  return nfoFile;
}
