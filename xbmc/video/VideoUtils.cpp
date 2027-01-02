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
#include "GUIPassword.h"
#include "InfoScanner.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/StackDirectory.h"
#include "filesystem/VideoDatabaseDirectory.h"
#include "filesystem/VideoDatabaseDirectory/QueryParams.h"
#include "media/MediaType.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListFileItemClassify.h"
#include "profiles/ProfileManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/ArtUtils.h"
#include "utils/Digest.h"
#include "utils/FileExtensionProvider.h"
#include "utils/FileUtils.h"
#include "utils/ItemProperties.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoScanner.h"
#include "video/VideoInfoTag.h"
#include "video/VideoLibrary.h"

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
  // A library item's path is videodb://; the file it points to is the dynamic path
  std::string strFile = item.GetDynPath();
  if (item.IsStack())
  {
    std::string strPath;
    URIUtils::GetParentPath(item.GetDynPath(), strPath);
    XFILE::CStackDirectory dir;
    std::string strPath2;
    strPath2 = dir.GetStackTitlePath(strFile);
    strFile = URIUtils::AddFileToFolder(strPath, URIUtils::GetFileName(strPath2));
    CFileItem sitem(dir.GetFirstStackedFile(item.GetDynPath()), false);
    std::string strTBNFile(URIUtils::ReplaceExtension(ART::GetTBNFile(sitem), "-trailer"));
    strFile2 = URIUtils::AddFileToFolder(strPath, URIUtils::GetFileName(strTBNFile));
  }
  if (URIUtils::IsInRAR(strFile) || URIUtils::IsInZIP(strFile))
  {
    std::string strPath = URIUtils::GetDirectory(strFile);
    std::string strParent;
    URIUtils::GetParentPath(strPath, strParent);
    strFile = URIUtils::AddFileToFolder(strParent, URIUtils::GetFileName(strFile));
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
      URIUtils::IsLiveTV(item.GetDynPath()) || URIUtils::HasPluginPath(item) || item.IsDVD() ||
      URIUtils::IsDVD(item.GetDynPath()))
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
  // A library movie's cached scan listing may pre-date a trailer added later; the defaults
  // do not force the cache hit, and the re-read listing replaces it for later readers
  const int cacheFlag{IsVideoDb(item) ? XFILE::DIR_FLAG_DEFAULTS : XFILE::DIR_FLAG_READ_CACHE};
  const auto findTrailerFor =
      [&strFile2, &matchRegExps, hasMovieTrailer, cacheFlag](std::string strFile)
  {
    std::string strDir = URIUtils::GetDirectory(strFile);
    CFileItemList items;
    XFILE::CDirectory::GetDirectory(
        strDir, items, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
        cacheFlag | XFILE::DIR_FLAG_NO_FILE_INFO | XFILE::DIR_FLAG_NO_FILE_DIRS);
    URIUtils::RemoveExtension(strFile);
    strFile += "-trailer";
    const std::string strFile3{hasMovieTrailer ? URIUtils::AddFileToFolder(strDir, "movie-trailer")
                                               : ""};

    std::string strTrailer;
    for (int i = 0; i < items.Size(); i++)
    {
      // Kodi opens these as folders, so the Trailer button cannot play them
      if (URIUtils::HasExtension(items[i]->GetPath(),
                                 ".xsp|.rss|" + CServiceBroker::GetSettingsComponent()
                                                    ->GetAdvancedSettings()
                                                    ->m_archiveExtensions))
        continue;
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

void EnumerateVideoExtras(const std::string& folder,
                          const std::function<void(const std::shared_ptr<CFileItem>&)>& callback)
{
  if (const std::string disc{GetOpticalMediaPath(CFileItem{folder, true})}; !disc.empty())
  {
    callback(std::make_shared<CFileItem>(disc, false));
    return;
  }

  CFileItemList items;
  if (!XFILE::CDirectory::GetDirectory(
          folder, items, CServiceBroker::GetFileExtensionProvider().GetVideoExtensions(),
          XFILE::DIR_FLAG_DEFAULTS))
    return;

  for (const auto& item : items)
  {
    if (!item->IsFolder())
      callback(item);
  }

  for (const auto& item : items)
  {
    if (item->IsFolder() && !CInfoScanner::HasNoMedia(item->GetPath()))
      EnumerateVideoExtras(item->GetPath(), callback);
  }
}

std::string GetFastHash(const std::string& directory, const std::vector<std::string>& excludes)
{
  struct __stat64 buffer;
  if (XFILE::CFile::Stat(directory, &buffer) == 0)
  {
    int64_t time = buffer.st_mtime;
    if (!time)
      time = buffer.st_ctime;
    if (time)
      return GetFastHash(excludes, time);
  }
  return "";
}

std::string GetFastHash(const std::vector<std::string>& excludes, int64_t time)
{
  KODI::UTILITY::CDigest digest{KODI::UTILITY::CDigest::Type::MD5};

  if (!excludes.empty())
    digest.Update(StringUtils::Join(excludes, "|"));

  digest.Update((unsigned char*)&time, sizeof(time));
  return digest.Finalize();
}

int GetPathHash(const CFileItemList& items, std::string& hash)
{
  // Create a hash based on the filenames, filesize and filedate.  Also count the number of files
  if (0 == items.Size())
    return 0;
  KODI::UTILITY::CDigest digest{KODI::UTILITY::CDigest::Type::MD5};
  int count = 0;
  for (int i = 0; i < items.Size(); ++i)
  {
    const CFileItemPtr pItem = items[i];
    digest.Update(pItem->GetPath());
    if (pItem->IsPlugin())
    {
      // allow plugin to calculate hash itself using strings rather than binary data for size and date
      // according to ListItem.setInfo() documentation date format should be "d.m.Y"
      const int64_t size{pItem->GetSize()};
      if (size)
        digest.Update(std::to_string(size));

      const CDateTime& dateTime{pItem->GetDateTime()};
      if (dateTime.IsValid())
      {
        digest.Update(StringUtils::Format("{:02}.{:02}.{:04}", dateTime.GetDay(),
                                          dateTime.GetMonth(), dateTime.GetYear()));
      }
    }
    else
    {
      // linux and windows platform don't follow the same output format
      // (linux return a zero value for milliseconds member).
      // for consistency, use less precise format instead which discard
      // milliseconds value.
      // Unless a modification occur during the 1 second window when
      // kodi hash and update this particular file, we are safe.
      if (const std::string stackParts{pItem->GetProperty(PROPERTY_STACK_DIGEST).asString()};
          !stackParts.empty())
      {
        // add a digest of every part (calculated in Stack())
        digest.Update(stackParts);
      }
      else
      {
        const int64_t size{pItem->GetSize()};
        digest.Update(&size, sizeof(size));

        time_t tt{};
        pItem->GetDateTime().GetAsTime(tt);
        digest.Update(&tt, sizeof(tt));
      }
    }
    if (IsVideo(*pItem) && !PLAYLIST::IsPlayList(*pItem) && !pItem->IsNFO())
      count++;
  }
  hash = digest.Finalize();
  return count;
}

bool IsAutoPlayNextItem(const CFileItem& item)
{
  if (!item.HasVideoInfoTag())
    return false;

  return IsAutoPlayNextItem(item.GetVideoInfoTag()->m_type);
}

bool IsAutoPlayNextItem(const std::string& content)
{
  const auto isA = [&content](MEDIA::TYPE type)
  { return content == NameOf(type) || content == PluralNameOf(type); };

  int settingValue = CSettings::SETTING_AUTOPLAYNEXT_UNCATEGORIZED;
  if (isA(MEDIA::TYPE::MOVIE) || content == PluralNameOf(MEDIA::TYPE::VIDEO_COLLECTION))
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_MOVIES;
  else if (isA(MEDIA::TYPE::EPISODE) || content == PluralNameOf(MEDIA::TYPE::SEASON))
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_EPISODES;
  else if (isA(MEDIA::TYPE::MUSIC_VIDEO))
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_MUSICVIDEOS;
  else if (isA(MEDIA::TYPE::TV_SHOW))
    settingValue = CSettings::SETTING_AUTOPLAYNEXT_TVSHOWS;

  const auto setting = std::dynamic_pointer_cast<CSettingList>(
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
          CSettings::SETTING_VIDEOPLAYER_AUTOPLAYNEXTITEM));

  return setting && CSettingUtils::FindIntInList(setting, settingValue);
}

bool IsPlotHidden(const CVideoInfoTag& tag)
{
  if (tag.GetPlayCount() != 0)
    return false;

  const auto setting = std::dynamic_pointer_cast<CSettingList>(
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
          CSettings::SETTING_VIDEOLIBRARY_SHOWUNWATCHEDPLOTS));
  if (!setting)
    return false;

  switch (tag.GetMediaType())
  {
    case MEDIA::TYPE::MOVIE:
      return !CSettingUtils::FindIntInList(setting,
                                           CSettings::VIDEOLIBRARY_PLOTS_SHOW_UNWATCHED_MOVIES);
    case MEDIA::TYPE::EPISODE:
      return !CSettingUtils::FindIntInList(
          setting, CSettings::VIDEOLIBRARY_PLOTS_SHOW_UNWATCHED_TVSHOWEPISODES);
    default:
      return false;
  }
}

namespace
{
bool IsSupported(const CFileItem& item, const char* property)
{
  return !item.HasProperty(property) || item.GetProperty(property).asBoolean();
}
} // unnamed namespace

bool CanMarkWatched(const CFileItem& item, bool watched)
{
  return IsSupported(item, watched ? ITEM::PROPERTY::SUPPORTS_MARK_WATCHED
                                   : ITEM::PROPERTY::SUPPORTS_MARK_UNWATCHED);
}

bool CanResetResumePoint(const CFileItem& item)
{
  return IsSupported(item, ITEM::PROPERTY::SUPPORTS_RESET_RESUME_POINT);
}

void SetEpisodeCounts(CFileItem& item, int total, int watched)
{
  item.SetProperty(ITEM::PROPERTY::TOTAL_EPISODES, total);
  item.SetProperty(ITEM::PROPERTY::NUM_EPISODES, total);
  item.SetProperty(ITEM::PROPERTY::WATCHED_EPISODES, watched);
  item.SetProperty(ITEM::PROPERTY::UNWATCHED_EPISODES, total - watched);
  item.SetProperty(ITEM::PROPERTY::WATCHED_EPISODE_PERCENT, total > 0 ? watched * 100 / total : 0);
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
      if (LIBRARY::GetStackTimes(path, times))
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
      if (LIBRARY::GetStackTimes(path, times) && partNumber <= times.size())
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
      if (LIBRARY::GetStackTimes(path, times) && partNumber <= times.size())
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
  CFileItemList items;
  XFILE::CDirectory::GetDirectory(folder.GetDynPath(), items, "", XFILE::DIR_FLAG_DEFAULTS);

  if (!LIBRARY::WithDatabase(
          [&items](CVideoDatabase& db)
          {
            db.GetPlayCounts(items.GetPath(), items);
            return true;
          }))
    return {};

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

std::shared_ptr<CFileItem> UpdateMediaId(const std::shared_ptr<CFileItem>& item,
                                         int oldDbId,
                                         int oldShowId /* = -1 */)
{
  if (!IsVideoDb(*item) || !item->HasVideoInfoTag())
    return item;

  const CVideoInfoTag& tag{*item->GetVideoInfoTag()};
  // the path of a season holds the id of its show and its number
  const bool isSeason{tag.GetMediaType() == MEDIA::TYPE::SEASON};
  const int oldId{isSeason ? oldShowId : oldDbId};
  const int newId{isSeason ? tag.m_iIdShow : tag.m_iDbId};
  if (oldId <= 0 || newId <= 0 || newId == oldId)
    return item;

  const auto idOf{[type = tag.GetMediaType()](const std::string& path) -> long
                  {
                    XFILE::VIDEODATABASEDIRECTORY::CQueryParams params;
                    XFILE::CVideoDatabaseDirectory::GetQueryParams(path, params);
                    if (type == MEDIA::TYPE::MOVIE)
                      return params.GetMovieId();
                    if (type == MEDIA::TYPE::TV_SHOW || type == MEDIA::TYPE::SEASON)
                      return params.GetTvShowId();
                    if (type == MEDIA::TYPE::EPISODE)
                      return params.GetEpisodeId();
                    if (type == MEDIA::TYPE::MUSIC_VIDEO)
                      return params.GetMVideoId();
                    return -1;
                  }};

  // the id's segment is the first whose path carries it, and may carry the file's extension
  CURL url{item->GetPath()};
  std::vector<std::string> segments{StringUtils::Split(url.GetFileName(), '/')};
  std::string path{url.GetWithoutFilename()};
  for (auto& segment : segments)
  {
    path += segment + "/";
    if (idOf(path) != oldId)
      continue;

    segment.replace(0, segment.find_first_not_of("0123456789"), std::to_string(newId));
    url.SetFileName(StringUtils::Join(segments, "/"));
    return std::make_shared<CFileItem>(*item, url.Get());
  }
  return item;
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

bool CanSaveDiscPlaylist(const CFileItem& item)
{
  if (!item.HasVideoInfoTag())
    return false;

  const auto profileManager{CServiceBroker::GetSettingsComponent()->GetProfileManager()};
  if (!profileManager->GetCurrentProfile().canWriteDatabases() && !g_passwordManager.bMasterUser)
    return false;

  // The path is not a guide, as an item listed in Videos > Files carries the library's tag
  // (see CGUIWindowVideoBase::LoadVideoInfo) but keeps its file path
  const CVideoInfoTag* tag{item.GetVideoInfoTag()};
  return (tag->GetMediaType() == MEDIA::TYPE::MOVIE ||
          tag->GetMediaType() == MEDIA::TYPE::EPISODE) &&
         tag->m_iDbId > 0 && tag->m_iFileId > 0;
}

void DropStreamDetailsForDiscMenu(CFileItem& item)
{
  if (!item.HasVideoInfoTag())
    return;

  // Those from before their source was stored are LEGACY, so CVideoInfoTag::HasNFOStreamDetails()
  // is true for them too
  CStreamDetails& details{item.GetVideoInfoTag()->m_streamDetails};
  if (details.GetSources() != CStreamDetail::NFO)
    details.Reset();
}

bool IsDiscMenuPlayable(const CFileItem& item, const std::string& player)
{
  const CPlayerCoreFactory& players{CServiceBroker::GetPlayerCoreFactory()};
  std::string menuPlayer{player};
  if (menuPlayer.empty())
  {
    // The rules that choose the player can go by the path and the stream details
    CFileItem menuItem{item};
    menuItem.SetDynPath(URIUtils::GetBlurayMenuPath(item.GetDynPath()));
    DropStreamDetailsForDiscMenu(menuItem);
    menuPlayer = players.GetDefaultPlayer(menuItem);
  }
  return !players.IsExternalPlayer(menuPlayer) && !players.IsRemotePlayer(menuPlayer);
}

int SaveDiscPlaylistToLibrary(const CFileItem& item, CVideoDatabase& db)
{
  return SaveDiscPlaylistToLibrary(item, item.GetVideoContentType(),
                                   item.GetVideoInfoTag()->m_iDbId, db);
}

int SaveDiscPlaylistToLibrary(const CFileItem& item,
                              VideoDbContentType type,
                              int mediaId,
                              CVideoDatabase& db)
{
  const CVideoInfoTag* tag{item.GetVideoInfoTag()};
  const int idFile{db.SetFileForMedia(item.GetDynPath(), type, mediaId,
                                      CVideoDatabase::FileRecord{.m_idFile = tag->m_iFileId,
                                                                 .m_playCount = tag->GetPlayCount(),
                                                                 .m_lastPlayed = tag->m_lastPlayed,
                                                                 .m_dateAdded = tag->m_dateAdded})};
  if (idFile <= 0)
  {
    CLog::LogF(LOGERROR, "Unable to save playlist {}", CURL::GetRedacted(item.GetDynPath()));
    return -1;
  }

  if (!db.SetStreamDetailsForFileId(tag->m_streamDetails, idFile))
    return -1;

  return idFile;
}

bool SaveDiscPlaylist(CFileItem& item)
{
  CVideoDatabase db;
  if (!db.Open())
  {
    CLog::LogF(LOGERROR, "Failed to open video database");
    return false;
  }

  db.BeginTransaction();
  const int idFile{SaveDiscPlaylistToLibrary(item, db)};
  if (idFile < 0)
  {
    db.RollbackTransaction();
    return false;
  }
  if (!db.CommitTransaction())
  {
    CLog::LogF(LOGERROR, "Failed to commit playlist {}", CURL::GetRedacted(item.GetDynPath()));
    db.RollbackTransaction();
    return false;
  }

  // Cached library listings still hold the old path, and widgets reload on the announcement
  CUtil::DeleteVideoDatabaseDirectoryCache();
  CVideoDatabase::AnnounceUpdate(item.GetVideoInfoTag()->GetMediaType(),
                                 item.GetVideoInfoTag()->m_iDbId);

  item.GetVideoInfoTag()->m_iFileId = idFile;
  return true;
}

bool FlagMainTitleToSave(CFileItem& item, const std::string& pathBeforePick)
{
  // An item already stored as a playlist keeps it, as the user may have chosen it
  if (URIUtils::IsBlurayPath(pathBeforePick) || !URIUtils::IsBlurayPath(item.GetDynPath()) ||
      !CanSaveDiscPlaylist(item))
    return false;

  item.SetProperty(ITEM::PROPERTY::NEW_PLAYLIST_PATH, true);
  return true;
}
} // namespace KODI::VIDEO::UTILS
