/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/log.h"
#include "video/VideoDatabase.h"

#include <chrono>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace KODI::VIDEO::LIBRARY
{
/*!
 * \brief Run \p work on a video database connection of its own, opened for it and closed after.
 * \param caller the function a failure to open is logged under
 * \return what \p work returns, or a value-initialised one when the database cannot be opened
 */
template<typename Work>
auto WithDatabase(Work&& work, const std::source_location& caller = std::source_location::current())
    -> std::invoke_result_t<Work, CVideoDatabase&>
{
  using Result = std::invoke_result_t<Work, CVideoDatabase&>;
  CVideoDatabase db;
  if (!db.Open())
  {
    std::string_view name{caller.function_name()};
    name = name.substr(0, name.find('('));
    name = name.substr(name.rfind(':') + 1);
    CLog::Log(LOGERROR, "{}: could not open the video database", name);
    if constexpr (std::is_void_v<Result>)
      return;
    else
      return Result{};
  }
  return std::forward<Work>(work)(db);
}

void AddBookMarkForEpisode(const CVideoInfoTag& tag, const CBookmark& bookmark);

bool AddBookMarkToFile(const std::string& strFilenameAndPath,
                       const CBookmark& bookmark,
                       CBookmark::EType type);

int AddSetForMovie(const std::string& name, int idMovie);

int AddTag(const std::string& tag);

bool AddTagToItems(int idTag, const std::vector<int>& idItems, KODI::MEDIA::TYPE type);

bool ClearAllBookMarksOfFile(const std::string& strFilenameAndPath);

bool DeleteItem(VideoDbContentType type, int id);

void DeleteTag(int idTag, VideoDbContentType mediaType);

void EraseVideoSettings(const CFileItem& item);

void ExportToXML(
    const std::string& path, bool singleFile, bool images, bool actorThumbs, bool overwrite);

bool GetArtForItem(int mediaId, KODI::MEDIA::TYPE mediaType, KODI::ART::Artwork& art);

std::string GetArtForItem(int mediaId, const std::string& mediaType, const std::string& artType);

CVideoInfoTag GetDetailsByTypeAndId(VideoDbContentType type, int id);

bool GetDetailsOfItem(const CVideoInfoTag& item,
                      CVideoInfoTag& details,
                      int getDetails = VideoDbDetailsAll);

bool GetDiscResumeBookMark(const std::string& discId, CBookmark& bookmark);

bool GetEpisodeMap(int idShow, EpisodeFileMap& fileMap, int idFile = -1);

void GetEpisodesByBasePath(const std::string& path,
                           std::vector<CVideoInfoTag>& episodes,
                           int idShow);

void GetEpisodesByBlurayPath(const std::string& path, std::vector<CVideoInfoTag>& episodes);

void GetEpisodesByFile(const std::string& strFilenameAndPath, std::vector<CVideoInfoTag>& episodes);

bool GetFileInfo(const std::string& strFilenameAndPath, CVideoInfoTag& details, int idFile);

void GetFilePathById(int idMovie, std::string& filePath, VideoDbContentType iType);

bool GetGenresNav(const std::string& strBaseDir,
                  CFileItemList& items,
                  VideoDbContentType idContent);

//! -1 when the database cannot be opened
int GetMatchingMusicVideo(const std::string& strArtist,
                          const std::string& strAlbum = "",
                          const std::string& strTitle = "");

bool GetMoviesNav(const std::string& strBaseDir,
                  CFileItemList& items,
                  int idGenre = -1,
                  int idYear = -1,
                  int idActor = -1,
                  int idDirector = -1,
                  int idStudio = -1,
                  int idCountry = -1,
                  int idSet = -1,
                  int idTag = -1,
                  const SortDescription& sortDescription = SortDescription(),
                  int getDetails = VideoDbDetailsNone);

bool GetPathsForCleaning(const std::string& directory,
                         const std::string& content,
                         std::set<int>& paths);

std::vector<DiscPlaylist> GetPlaylistsByPath(const std::string& path);

std::string GetRemovableBlurayPath(const std::string& originalPath);

bool GetResumeBookMark(const std::string& strFilenameAndPath, CBookmark& bookmark);

ADDON::ScraperPtr GetScraperForPath(const std::string& strPath);

/*!
 * \brief Whether \p scraper, found for a folder with \p settings, is that of the root folder of a
 * TV show source, whose items aren't shows to look up.
 */
bool IsTvShowSourceRoot(const ADDON::ScraperPtr& scraper,
                        const SScanSettings& settings,
                        bool foundDirectly);

/*!
 * \brief Whether \p item is a library item held by its own path rather than a library path, as an
 * add-on lists it or the info dialog holds it after a refresh.
 */
bool IsLibraryItemAtItsPath(const CFileItem& item);

/*!
 * \brief The path by whose folder the scraper of a movie or music video at \p path is found.
 * The Blu-ray playlist path of a movie or music video is below its disc, so the settings are taken
 * from the disc's own path, as the scan does. A stack's settings are those of its first part, as
 * GetScraperForPath() finds them.
 */
std::string SettingsPathOf(std::string path);

/*!
 * \brief Whether a refresh of \p item would find a scraper. Without \p wait, for callers that
 * ask on every frame, the answer is remembered per folder until the content of a folder is set or
 * removed, an add-on changes or another profile is loaded. A folder not looked up yet is then
 * looked up in the background, and has none until that is done.
 */
bool HasScraperFor(const CFileItem& item, bool wait = true);

//! \brief Remember whether \p folder has a scraper, as HasScraperFor() does after a lookup.
void RememberFolderScraper(const std::string& folder, bool hasScraper);

//! \brief Forget what HasScraperFor() remembered.
void ForgetFolderScrapers();

bool GetSeasonsByWhere(const std::string& strBaseDir,
                       const CDatabase::Filter& filter,
                       CFileItemList& items,
                       bool appendFullShowPath);

std::string GetSetById(int id);

bool GetSortedVideos(KODI::MEDIA::TYPE mediaType,
                     const std::string& strBaseDir,
                     const SortDescription& sortDescription,
                     CFileItemList& items);

bool GetStackTimes(const std::string& filePath, std::vector<std::chrono::milliseconds>& times);

bool GetTagsNav(const std::string& strBaseDir, CFileItemList& items, VideoDbContentType idContent);

bool GetTvShowInfo(const std::string& strPath, CVideoInfoTag& details, int idTvShow);

bool GetTvShowsByWhere(const std::string& strBaseDir,
                       const CDatabase::Filter& filter,
                       CFileItemList& items,
                       const SortDescription& sortDescription,
                       int getDetails);

bool GetUseAllExternalAudioForVideo(const std::string& videoPath);

bool GetVideosForTag(KODI::MEDIA::TYPE type, int idTag, bool tagged, CFileItemList& items);

bool HasContent(VideoDbContentType type);

bool HasTag(const std::string& name, KODI::MEDIA::TYPE type);

bool HasVideoInfo(const CFileItem& item);

void ImportFromXML(const std::string& path);

//! true when the database cannot be opened
bool IsPathInUse(const std::string& path);

bool LoadVideoInfo(const std::string& strFilenameAndPath, CVideoInfoTag& details);

bool LookupByFolders(const std::string& path, bool shows = false);

bool RemoveVideoAsset(int idFile);

bool RemoveTagFromItems(int idTag, const std::vector<int>& idItems, KODI::MEDIA::TYPE type);

bool ScraperInUse(const std::string& scraperID);

bool SetItemTitle(const CVideoInfoTag& item, const std::string& title);

bool SetPathHash(const std::string& path, const std::string& hash);

void SetStackTimes(const std::string& filePath,
                   const std::vector<std::chrono::milliseconds>& times);

void SetTrailerForMovie(int idMovie, const std::string& trailer);

void SetVideoSettings(const CFileItem& item, const CVideoSettings& settings);

bool SetVideoUserRating(int dbId, int rating, KODI::MEDIA::TYPE mediaType);

//! Error when the database cannot be opened
CDatabase::GetResult TryGetDetailsByTypeAndId(KODI::MEDIA::TYPE type,
                                              int id,
                                              CVideoInfoTag& details,
                                              CFileItem* item,
                                              int getDetails,
                                              int idVersion,
                                              int idFile);

bool UpdateVideoSortTitle(int idDb, const std::string& strNewSortTitle, VideoDbContentType iType);
} // namespace KODI::VIDEO::LIBRARY
