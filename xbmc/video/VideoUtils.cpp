/*
 *  Copyright (C) 2022-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoUtils.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "filesystem/Directory.h"
#include "filesystem/StackDirectory.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListFileItemClassify.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/ArtUtils.h"
#include "utils/FileExtensionProvider.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ranges>
#include <vector>

namespace KODI::VIDEO::UTILS
{

std::string FindTrailer(const CFileItem& item,
                        bool movieFolder,
                        KODI::REGEXP::RegExpCache* cache /* = nullptr */)
{
  std::string strFile2;
  std::string strFile = item.GetPath();
  if (item.IsStack())
  {
    std::string strPath;
    URIUtils::GetParentPath(item.GetPath(), strPath);
    XFILE::CStackDirectory dir;
    std::string strPath2;
    strPath2 = dir.GetStackTitlePath(strFile);
    strFile = URIUtils::AddFileToFolder(strPath, URIUtils::GetFileName(strPath2));
    CFileItem sitem(dir.GetFirstStackedFile(item.GetPath()), false);
    std::string strTBNFile(URIUtils::ReplaceExtension(ART::GetTBNFile(sitem), "-trailer"));
    strFile2 = URIUtils::AddFileToFolder(strPath, URIUtils::GetFileName(strTBNFile));
  }
  if (URIUtils::IsInRAR(strFile) || URIUtils::IsInZIP(strFile))
  {
    std::string strPath = URIUtils::GetDirectory(strFile);
    std::string strParent;
    URIUtils::GetParentPath(strPath, strParent);
    strFile = URIUtils::AddFileToFolder(strParent, URIUtils::GetFileName(item.GetPath()));
  }

  if (URIUtils::IsBlurayPath(strFile))
    strFile = URIUtils::GetDiscFile(strFile);

  // A disc folder rip's trailer is beside BDMV/VIDEO_TS, named after the movie as its subtitles
  // are, which skips a folder of the disc's own (disc 1)
  std::string discFile;
  if (URIUtils::IsOpticalMediaFile(strFile))
  {
    discFile = strFile;
    std::string folder;
    std::string name;
    CUtil::GetVideoBasePathAndFileName(strFile, folder, name);
    // The disc file's extension stands in for the name's, so a name with dots keeps them all
    strFile = URIUtils::AddFileToFolder(folder, name + URIUtils::GetExtension(strFile));
  }

  // no local trailer available for these
  if (NETWORK::IsInternetStream(item) || URIUtils::IsUPnP(strFile) || item.IsLiveTV() ||
      item.IsPlugin() || item.IsDVD())
    return "";

  // Precompile our REs
  std::vector<std::shared_ptr<CRegExp>> matchRegExps;
  const std::vector<std::string>& strMatchRegExps =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_trailerMatchRegExps;

  for (const auto& strRegExp : strMatchRegExps)
  {
    if (std::shared_ptr<CRegExp> r =
            KODI::REGEXP::GetRegExp(strRegExp, cache, true, CRegExp::autoUtf8);
        r != nullptr)
      matchRegExps.push_back(r);
  }

  // movie-trailer is no particular video's, so only a movie with a folder of its own has it
  const bool hasMovieTrailer{movieFolder || !discFile.empty()};
  const auto findTrailerFor = [&strFile2, &matchRegExps, hasMovieTrailer](std::string strFile)
  {
    std::string strDir = URIUtils::GetDirectory(strFile);
    CFileItemList items;
    XFILE::CDirectory::GetDirectory(
        strDir, items, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
        XFILE::DIR_FLAG_READ_CACHE | XFILE::DIR_FLAG_NO_FILE_INFO | XFILE::DIR_FLAG_NO_FILE_DIRS);
    URIUtils::RemoveExtension(strFile);
    strFile += "-trailer";
    const std::string strFile3{hasMovieTrailer ? URIUtils::AddFileToFolder(strDir, "movie-trailer")
                                               : ""};

    std::string strTrailer;
    for (int i = 0; i < items.Size(); i++)
    {
      std::string strCandidate = items[i]->GetPath();
      URIUtils::RemoveExtension(strCandidate);
      // Not even through a trailer expression matching it
      if (!hasMovieTrailer &&
          StringUtils::EqualsNoCase(URIUtils::GetFileName(strCandidate), "movie-trailer"))
        continue;
      if (StringUtils::EqualsNoCase(strCandidate, strFile) ||
          StringUtils::EqualsNoCase(strCandidate, strFile2) ||
          StringUtils::EqualsNoCase(strCandidate, strFile3))
      {
        strTrailer = items[i]->GetPath();
        break;
      }
      else
      {
        for (auto& expr : matchRegExps)
        {
          if (expr->RegFind(strCandidate) != -1)
          {
            strTrailer = items[i]->GetPath();
            i = items.Size();
            break;
          }
        }
      }
    }
    return strTrailer;
  };

  std::string strTrailer{findTrailerFor(strFile)};

  //! @todo Up to v21 a disc folder rip's trailer was looked for inside BDMV/VIDEO_TS, as
  //! index-trailer or movie-trailer. Deprecate in v23.
  if (strTrailer.empty() && !discFile.empty())
    strTrailer = findTrailerFor(discFile);

  return strTrailer;
}

bool HasMovieFolder(CVideoDatabase& database, const std::string& videoPath)
{
  // A playlist's path (bluray://.../BDMV/PLAYLIST/) is deeper than its disc's, so would be taken
  // for a folder below the source's root
  const std::string path{URIUtils::IsBlurayPath(videoPath) ? URIUtils::GetDiscFile(videoPath)
                                                           : videoPath};
  SScanSettings settings;
  bool foundDirectly{false};
  return database.GetScraperForPath(path, settings, foundDirectly) && settings.parent_name_root;
}

std::string GetOpticalMediaPath(const CFileItem& item)
{
  using namespace std::string_literals;
  const auto files{std::array{
      "VIDEO_TS.IFO"s,
      "VIDEO_TS/VIDEO_TS.IFO"s,
#ifdef HAVE_LIBBLURAY
      "index.bdmv"s,
      "INDEX.BDM"s,
      "BDMV/index.bdmv"s,
      "BDMV/INDEX.BDM"s,
#endif
  }};

  const std::string& dynPath{item.GetDynPath()};
  for (const auto& file : files)
  {
    // See if already pointing to a playable bluray/dvd file
    if (URIUtils::GetFileName(dynPath) == file)
      return dynPath;

    // See if one exists in the directory
    if (const std::string path{URIUtils::AddFileToFolder(dynPath, file)}; CFileUtils::Exists(path))
      return path;

    // If disc image, then see if one exists in image
    if (item.IsDiscImage())
    {
      CURL url("udf://");
      url.SetHostName(dynPath);
      url.SetFileName(file);
      if (const std::string path{url.Get()}; CFileUtils::Exists(path))
        return path;
    }
  }
  return std::string{};
}

bool IsAutoPlayNextItem(const CFileItem& item)
{
  if (!item.HasVideoInfoTag())
    return false;

  return IsAutoPlayNextItem(item.GetVideoInfoTag()->m_type);
}

bool IsAutoPlayNextItem(const std::string& content)
{
  int settingValue = CSettings::SETTING_AUTOPLAYNEXT_UNCATEGORIZED;
  if (content == MediaTypeMovie || content == MediaTypeMovies ||
      content == MediaTypeVideoCollections)
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_MOVIES;
  else if (content == MediaTypeEpisode || content == MediaTypeSeasons ||
           content == MediaTypeEpisodes)
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_EPISODES;
  else if (content == MediaTypeMusicVideo || content == MediaTypeMusicVideos)
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_MUSICVIDEOS;
  else if (content == MediaTypeTvShow || content == MediaTypeTvShows)
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_TVSHOWS;

  const auto setting = std::dynamic_pointer_cast<CSettingList>(
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
          CSettings::SETTING_VIDEOPLAYER_AUTOPLAYNEXTITEM));

  return setting && CSettingUtils::FindIntInList(setting, settingValue);
}

std::optional<int> GetNextPartFromBookmark(const CBookmark& bookmark)
{
  if (!bookmark.HasSavedPlayerState())
    return std::nullopt;

  CXBMCTinyXML2 xmlDoc;
  if (!xmlDoc.Parse(bookmark.playerState))
    return std::nullopt;

  tinyxml2::XMLHandle hRoot(xmlDoc.RootElement());
  if (!hRoot.ToElement() || !StringUtils::EqualsNoCase(hRoot.ToElement()->Value(), "nextpart"))
    return std::nullopt;

  return std::stoi(hRoot.ToElement()->GetText());
}

std::string MakeNextPartPlayerState(int part, const std::string& playerState)
{
  CXBMCTinyXML2 xmlDoc;
  auto* eRoot{xmlDoc.NewElement("nextpart")};
  eRoot->SetText(part);
  if (!playerState.empty())
    eRoot->SetAttribute("state", playerState.c_str());
  xmlDoc.InsertEndChild(eRoot);

  tinyxml2::XMLPrinter printer(nullptr, true);
  xmlDoc.Accept(&printer);
  return printer.CStr();
}

std::optional<std::string> GetNextPartPlayerStateFromBookmark(const CBookmark& bookmark)
{
  if (!bookmark.HasSavedPlayerState())
    return std::nullopt;

  CXBMCTinyXML2 xmlDoc;
  if (!xmlDoc.Parse(bookmark.playerState))
    return std::nullopt;

  const auto* eRoot{xmlDoc.RootElement()};
  if (!eRoot || !StringUtils::EqualsNoCase(eRoot->Value(), "nextpart"))
    return std::nullopt;

  const char* state{eRoot->Attribute("state")};
  if (!state)
    return std::nullopt;

  return std::string{state};
}

namespace
{
bool GetStackTimes(const std::string& path, std::vector<std::chrono::milliseconds>& times)
{
  CVideoDatabase db;
  if (!db.Open())
  {
    CLog::LogF(LOGERROR, "Cannot open VideoDatabase");
    return false;
  }
  return db.GetStackTimes(path, times);
}
} // namespace

std::optional<std::tuple<int64_t, unsigned int>> GetStackResumeOffsetAndPartNumber(
    const CFileItem& item)
{
  if (item.IsStack() && item.HasVideoInfoTag())
  {
    const std::string& path{item.GetDynPath()};
    const CBookmark bookmark{item.GetVideoInfoTag()->GetResumePoint()};
    if (bookmark.IsPartWay())
    {
      if (std::optional<int> nextPart{GetNextPartFromBookmark(bookmark)}; nextPart)
      {
        // Resumes within the part (time relative to it) or from its start
        const int64_t offset{GetNextPartPlayerStateFromBookmark(bookmark)
                                 ? CUtil::ConvertSecsToMilliSecs(bookmark.timeInSeconds)
                                 : 0};
        return std::make_optional(
            std::make_tuple(offset, static_cast<unsigned int>(*nextPart + 1)));
      }

      int64_t offset{CUtil::ConvertSecsToMilliSecs(bookmark.timeInSeconds)};
      unsigned int partNumber{1};
      std::vector<std::chrono::milliseconds> times;
      if (GetStackTimes(path, times))
      {
        // Look backwards through the parts to find the part we are in
        const auto index{std::ranges::distance(
            std::ranges::find_if(times | std::views::reverse, [offset](auto t)
                                 { return t <= std::chrono::milliseconds(offset); }),
            times.rend())};
        if (index >= 0 && index < static_cast<int>(times.size()))
          partNumber = static_cast<unsigned int>(index + 1);
      }
      return std::make_optional(std::make_tuple(offset, partNumber));
    }
  }
  return std::nullopt;
}

int64_t GetStackPartResumeOffset(const CFileItem& item, unsigned int partNumber)
{
  int64_t offset{-1};
  if (item.IsStack() && item.HasVideoInfoTag() && partNumber > 0)
  {
    const std::string& path{item.GetDynPath()};
    const CBookmark bookmark{item.GetVideoInfoTag()->GetResumePoint()};
    if (bookmark.IsPartWay())
    {
      // A next part bookmark names its part, and its time (if any) is relative to that part
      if (const std::optional<int> nextPart{GetNextPartFromBookmark(bookmark)}; nextPart)
      {
        if (static_cast<unsigned int>(*nextPart + 1) != partNumber)
          return 0;

        return GetNextPartPlayerStateFromBookmark(bookmark)
                   ? CUtil::ConvertSecsToMilliSecs(bookmark.timeInSeconds)
                   : 0;
      }

      std::vector<std::chrono::milliseconds> times;
      if (GetStackTimes(path, times) && partNumber <= times.size())
      {
        offset = 0;
        const int64_t offsetToCheck{CUtil::ConvertSecsToMilliSecs(bookmark.timeInSeconds)};
        const uint64_t partBegin{
            partNumber == 1 ? 0 : static_cast<uint64_t>(times[partNumber - 2].count())};
        const uint64_t partEnd{static_cast<uint64_t>(times[partNumber - 1].count())};
        if (static_cast<uint64_t>(offsetToCheck) <= partEnd &&
            static_cast<uint64_t>(offsetToCheck) > partBegin)
        {
          offset = offsetToCheck;
        }
      }
    }
  }
  return offset;
}

int64_t GetStackPartStartOffset(const CFileItem& item, unsigned int partNumber)
{
  int64_t offset{-1};
  if (item.IsStack() && partNumber > 0)
  {
    const std::string& path{item.GetDynPath()};
    if (partNumber == 1)
      offset = 0;
    else
    {
      std::vector<std::chrono::milliseconds> times;
      if (GetStackTimes(path, times) && partNumber <= times.size())
        offset = times[partNumber - 2].count();
    }
  }
  return offset;
}

ResumeInformation GetItemResumeInformation(const CFileItem& item)
{
  // do not resume nfo files
  if (item.IsNFO())
    return {};

  // do not resume playlists, except strm files
  if (!item.IsType(".strm") && PLAYLIST::IsPlayList(item))
    return {};

  // do not resume Live TV and 'deleted' items (e.g. trashed pvr recordings)
  if (item.IsLiveTV() || item.IsDeleted())
    return {};

  int64_t startOffset{0};
  int partNumber{0};
  if (item.GetCurrentResumeTimeAndPartNumber(startOffset, partNumber) && startOffset > 0)
  {
    ResumeInformation resumeInfo;
    // Take a stack's part from its stack times (or next part bookmark) as the resume choice does
    if (const auto stackResume{item.IsStack() ? GetStackResumeOffsetAndPartNumber(item)
                                              : std::nullopt};
        stackResume)
    {
      const auto& [offset, part] = *stackResume;
      resumeInfo.startOffset = offset;
      resumeInfo.partNumber = static_cast<int>(part);
    }
    else
    {
      resumeInfo.startOffset = CUtil::ConvertSecsToMilliSecs(startOffset);
      resumeInfo.partNumber = partNumber;
    }
    resumeInfo.isResumable = true;
    return resumeInfo;
  }

  if (item.IsFolder() && item.IsResumable())
  {
    ResumeInformation resumeInfo;
    resumeInfo.isResumable = true;
    return resumeInfo;
  }

  return {};
}

std::shared_ptr<CFileItem> LoadVideoFilesFolderInfo(const CFileItem& folder)
{
  CVideoDatabase db;
  if (!db.Open())
  {
    CLog::LogF(LOGERROR, "Cannot open VideoDatabase");
    return {};
  }

  CFileItemList items;
  XFILE::CDirectory::GetDirectory(folder.GetDynPath(), items, "", XFILE::DIR_FLAG_DEFAULTS);

  db.GetPlayCounts(items.GetPath(), items);

  std::shared_ptr<CFileItem> loadedItem{std::make_shared<CFileItem>(folder)};
  loadedItem->SetProperty("total", 0);
  loadedItem->SetProperty("watched", 0);
  loadedItem->SetProperty("unwatched", 0);
  loadedItem->SetProperty("inprogress", 0);

  for (const auto& item : items)
  {
    if (item->HasVideoInfoTag())
    {
      loadedItem->IncrementProperty("total", 1);
      if (item->GetVideoInfoTag()->GetPlayCount() == 0)
      {
        loadedItem->IncrementProperty("unwatched", 1);
      }
      else
      {
        loadedItem->IncrementProperty("watched", 1);
      }
      if (item->GetVideoInfoTag()->GetResumePoint().IsPartWay())
      {
        loadedItem->IncrementProperty("inprogress", 1);
      }
    }
  }
  return loadedItem;
}

std::string NormaliseEditionName(const std::string& name)
{
  std::string apostropheless{name};
  StringUtils::Replace(apostropheless, "\xE2\x80\x99", ""); // Right single quotation mark

  std::string result{" "};
  result.reserve(apostropheless.size() + 2);
  for (const char c : apostropheless)
  {
    if (StringUtils::isasciialphanum(c) || static_cast<unsigned char>(c) >= 0x80)
      result.push_back(c);
    else if (c != '\'' && result.back() != ' ')
      result.push_back(' ');
  }
  if (result.back() != ' ')
    result.push_back(' ');

  StringUtils::ToLower(result);
  return result;
}

std::string FindEditionInName(const std::string& name, const std::vector<std::string>& editions)
{
  const std::string normalisedName{NormaliseEditionName(name)};

  std::string match;
  size_t matchLength{0};
  for (const std::string& edition : editions)
  {
    const std::string normalisedEdition{NormaliseEditionName(edition)};

    // A name that starts with an edition belongs to a movie whose title happens to be one, not to a
    // version of some other movie. Longer matches win, so the shorter ones they contain are ignored
    if (const size_t pos{normalisedName.find(normalisedEdition)};
        pos != std::string::npos && pos > 0 && normalisedEdition.size() > matchLength)
    {
      match = edition;
      matchLength = normalisedEdition.size();
    }
  }
  return match;
}

bool FlagMainTitleToSave(CFileItem& item, const std::string& pathBeforePick)
{
  // An item already stored as a playlist keeps it, as the user may have chosen it
  if (URIUtils::IsBlurayPath(pathBeforePick) || !URIUtils::IsBlurayPath(item.GetDynPath()) ||
      !item.HasVideoInfoTag())
    return false;

  // Only a movie or episode in the library has a record to store as the playlist
  const CVideoInfoTag* tag{item.GetVideoInfoTag()};
  if ((tag->m_type != MediaTypeMovie && tag->m_type != MediaTypeEpisode) || tag->m_iDbId <= 0 ||
      tag->m_iFileId <= 0)
    return false;

  item.SetProperty("new_playlist_path", true);
  return true;
}
} // namespace KODI::VIDEO::UTILS
