/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoInfoScannerHandlers.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "Util.h"
#include "addons/Scraper.h"
#include "filesystem/DiscDirectoryHelper.h"
#include "filesystem/MultiPathDirectory.h"
#include "media/MediaType.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "scan/ScanLookups.h"
#include "settings/AdvancedSettings.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoDbContentType.h"
#include "video/VideoInfoScannerLookups.h"
#include "video/VideoInfoTag.h"
#include "video/VideoManagerTypes.h"
#include "video/VideoThumbLoader.h"
#include "video/VideoUtils.h"
#include "video/tags/IVideoInfoTagLoader.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{
using SCAN::CScanReadAhead;
using XFILE::CDiscDirectoryHelper;
using XFILE::CMultiPathDirectory;

bool CVideoInfoScanner::IVideoWriter::ReadPlaylist(CFileItem& item) const
{
  return CDiscDirectoryHelper::ReadResolvedPlaylist(item);
}

const std::vector<std::string>& CVideoInfoScanner::CMovieScanHandler::ExcludeFromScan() const
{
  return m_scanner.m_advancedSettings->m_moviesExcludeFromScanRegExps;
}

void CVideoInfoScanner::CMovieScanHandler::PlanFolder(ItemLookups& batch)
{
  batch.folderMovies = m_scanner.m_database.GetFolderMovies(batch.items->GetPath());
  // Read before any movie is looked up, which then only reads them
  m_scanner.LoadVideoVersionTypes();
}

bool CVideoInfoScanner::CMovieScanHandler::LooksUpAhead(const ItemLookups& batch,
                                                        const CFileItem& item) const
{
  return m_scanner.CanLookUpMovieAlongside(item) &&
         m_scanner.m_database.GetMovieId(item.GetDynPath(), batch.folderMovies) <= 0;
}

std::unique_ptr<CVideoInfoScanner::VideoLookup> CVideoInfoScanner::CMovieScanHandler::NewLookup()
    const
{
  return std::make_unique<MovieLookup>();
}

void CVideoInfoScanner::CMovieScanHandler::ReadAhead(const ItemLookups& batch)
{
  // A disc already in the library is not read, nor one a refresh looks up in turn
  for (size_t i = 0; i < batch.candidates.size(); ++i)
  {
    if (const auto& candidate{batch.candidates[i]};
        candidate && candidate->lookUpAhead && candidate->handler == this)
    {
      const CFileItem& item{*(*batch.items)[static_cast<int>(i)]};
      // Held until its look-up has read the movie's nfo, which may give all the scan needs
      if (IsDiscByName(item.GetPath()))
        m_scanner.m_discReadAhead.Queue(
            item.GetPath(), [&scanner = m_scanner, item] { scanner.ReadMovieDisc(item); }, true);
    }
  }
}

bool CVideoInfoScanner::CMovieScanHandler::LookUp(const ItemLookups& batch,
                                                  size_t i,
                                                  VideoLookup& lookup) const
{
  m_scanner.LookUpMovie(*(*batch.items)[static_cast<int>(i)], batch.bDirNames,
                        batch.candidates[i]->info2, batch.useLocal, batch.useFolderNames, {},
                        static_cast<MovieLookup&>(lookup));
  return true;
}

bool CVideoInfoScanner::CMovieScanHandler::HandBack(ItemLookups& batch,
                                                    size_t i,
                                                    VideoLookup* lookup,
                                                    const std::function<bool(InfoRet)>& settle)
{
  const CFileItemPtr pItem{(*batch.items)[static_cast<int>(i)]};
  ADDON::ScraperPtr info2{batch.candidates[i]->info2};
  auto* const movie{static_cast<MovieLookup*>(lookup)};

  // Its disc read ahead, held until its extras are added too
  const CScanReadAhead::CTaken disc{m_scanner.m_discReadAhead, pItem->GetPath()};
  // A movie already in the library had its discs read when added, or by a refresh
  const int knownId{m_scanner.m_database.GetMovieId(pItem->GetDynPath(), batch.folderMovies)};
  const bool knownMovie{knownId > 0};
  const InfoRet ret{m_scanner.RetrieveInfoForMovie(
      pItem.get(), batch.bDirNames, info2, batch.useLocal, batch.pURL, batch.pDlgProgress, movie)};
  if (movie)
  {
    movie->item = CFileItem{};
    movie->prepared.reset();
  }
  if (!settle(ret))
    return false;

  if ((ret == InfoRet::ADDED || ret == InfoRet::HAVE_ALREADY) && !m_scanner.m_ignoreVideoExtras &&
      !m_scanner.m_deferMovieExtras && !knownMovie)
    m_scanner.m_extras.AddMovieDiscExtras(*pItem);
  return true;
}

CVideoInfoScanner::ScanSummary::Type CVideoInfoScanner::CMovieScanHandler::ExistingType(
    const CFileItem& item) const
{
  // A disc without a file of its own holds its movie's default version
  const int idFile{m_scanner.m_database.GetVideoVersionInfo(item.GetDynPath()).m_idFile};
  if (idFile > -1 && !m_scanner.m_database.IsDefaultVideoVersion(idFile))
    return ScanSummary::Type::VERSION;
  return ScanSummary::Type::MOVIE;
}

void CVideoInfoScanner::CMovieScanHandler::Prepare(CFileItem& item,
                                                   const std::string& path,
                                                   bool videoFolder,
                                                   bool useLocal,
                                                   bool libraryImport,
                                                   PreparedVideo& video,
                                                   KODI::REGEXP::RegExpCache& regexps) const
{
  // find local trailer first
  std::string strTrailer = UTILS::FindTrailer(item, videoFolder, &regexps);
  if (!strTrailer.empty())
    item.GetVideoInfoTag()->m_strTrailer = strTrailer;
}

long CVideoInfoScanner::CMovieScanHandler::Write(CFileItem& item,
                                                 const PreparedVideo& video,
                                                 const CVideoInfoTag* showInfo,
                                                 bool libraryImport)
{
  CVideoDatabase& database{m_scanner.m_database};
  CVideoInfoTag& movieDetails{*item.GetVideoInfoTag()};
  KODI::ART::Artwork art{video.art};

  // Remove remote set art (if need)
  if (video.useRemoteArt == CVideoInfoScannerArt::UseRemoteArtWithLocalScraper::NO)
    std::erase_if(art,
                  [](const auto& artItem)
                  {
                    const auto& [type, url] = artItem;
                    return StringUtils::StartsWith(type, "set.") && URIUtils::IsRemote(url);
                  });

  // Art in SetInfoTag trumps set.* art in VideoInfoTag
  std::erase_if(art,
                [&item](const auto& artItem)
                {
                  const auto& [type, url] = artItem;
                  if (StringUtils::StartsWith(type, "set."))
                    // Remove set art from VideoInfoTag if same type art in SetInfoTag
                    return item.GetVideoInfoTag()->m_set.GetArt().contains(type.substr(4));
                  return false;
                });

  // Deal with 'Disc n' subdirectories
  // Unless dealing with a full nfo or a library import, in which case the title and set are
  // taken from there already. Only occurs on first addition of the movie.
  const int inPlace{m_scanner.m_movieInPlace};
  const bool newMovie{inPlace > 0 || database.GetMovieId(video.path) < 0};
  if (newMovie && !libraryImport && !item.GetProperty("from_nfo").asBoolean(false) &&
      !item.IsStack())
  {
    const std::string discNum{CUtil::GetPartNumberFromPath(movieDetails.m_strFileNameAndPath)};
    if (!discNum.empty())
    {
      if (!movieDetails.m_set.HasTitle())
      {
        const std::string setName{database.GetSetByNameLike(movieDetails.m_strTitle)};
        if (!setName.empty())
        {
          // Add movie to existing set
          movieDetails.SetSet(setName);
        }
        else
        {
          // Create set, then add movie to the set
          const int idSet{database.AddSet(movieDetails.m_strTitle)};
          database.SetArtForItem(idSet, MEDIA::TYPE::VIDEO_COLLECTION, art);
          movieDetails.SetSet(movieDetails.m_strTitle);
        }
      }

      // Add '(Disc n)' to title (in local language)
      movieDetails.m_strTitle = StringUtils::Format(
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(29995),
          movieDetails.m_strTitle, discNum);
    }
  }

  long lResult = -1;
  if (inPlace < 0 || database.DeleteDetailsForMovie(inPlace))
    lResult = database.SetDetailsForMovie(movieDetails, art, inPlace);
  // Its edition is stored along with a movie only when that is added
  if (const int idEdition{lResult > 0 ? database.AddOrValidateVideoVersionType(
                                            video.editionInPlace, VideoAssetType::VERSION)
                                      : -1};
      idEdition > 0)
    database.SetVideoVersion(database.GetFileIdByMovie(inPlace), idEdition);
  movieDetails.m_iDbId = lResult;
  movieDetails.SetMediaType(MEDIA::TYPE::MOVIE);

  // setup links to shows if the linked shows are in the db
  for (unsigned int i = 0; i < movieDetails.m_showLink.size(); ++i)
  {
    CFileItemList items;
    database.GetTvShowsByName(movieDetails.m_showLink[i], items);
    if (items.Size())
      database.LinkMovieToTvshow(lResult, items[0]->GetVideoInfoTag()->m_iDbId, false);
    else
      CLog::Log(LOGDEBUG, "VideoInfoScanner: Failed to link movie {} to show {}",
                movieDetails.m_strTitle, movieDetails.m_showLink[i]);
  }
  return lResult;
}

long CVideoInfoScanner::CMovieVersionScanHandler::Write(CFileItem& item,
                                                        const PreparedVideo& video,
                                                        const CVideoInfoTag* showInfo,
                                                        bool libraryImport)
{
  long lResult = -1;
  if (item.HasVideoInfoTag())
  {
    CVideoDatabase& database{m_scanner.m_database};
    const CVideoInfoTag* tag{item.GetVideoInfoTag()};
    const int idMovie{
        tag->m_iDbId}; // Set in AddVideo() for movies and RetrieveInfoForMovie() for versions
    if (idMovie != -1)
    {
      item.SetArt(video.art);

      // An nfo or an export records whether the asset is an extra of the movie
      const VideoAssetType assetType{tag->GetAssetInfo().GetType() == VideoAssetType::EXTRA
                                         ? VideoAssetType::EXTRA
                                         : VideoAssetType::VERSION};

      // Need to look up asset title in current table as, if importing, it may have a different id (primary key)
      const std::string assetTitle{tag->GetAssetInfo().GetTitle()};
      const int assetId{database.AddOrValidateVideoVersionType(assetTitle, assetType)};

      lResult =
          database.AddVideoAsset(VideoDbContentType::MOVIES, idMovie, assetId, assetType, item)
              ? tag->m_iFileId
              : -1;
    }
  }
  return lResult;
}

bool CVideoInfoScanner::CTvWriter::ReadPlaylist(CFileItem& item) const
{
  // An episode is matched against the disc, as its playlist may hold other episodes too
  return item.GetVideoInfoTag()->m_iEpisode > -1 ? CDiscDirectoryHelper::ReadEpisodePlaylist(item)
                                                 : CDiscDirectoryHelper::ReadResolvedPlaylist(item);
}

std::string CVideoInfoScanner::CTvWriter::AddedTitle(const CVideoInfoTag& details,
                                                     const CVideoInfoTag* showInfo) const
{
  if (!showInfo)
    return details.m_strTitle;
  return StringUtils::Format("{} - {}x{} - {}", showInfo->m_strTitle, details.m_iSeason,
                             details.m_iEpisode, details.m_strTitle);
}

CVideoInfoScanner::ScanSummary::Type CVideoInfoScanner::CTvWriter::AddedType(
    const CVideoInfoTag* showInfo) const
{
  return showInfo ? ScanSummary::Type::EPISODE : ScanSummary::Type::TV_SHOW;
}

const std::vector<std::string>& CVideoInfoScanner::CTvShowScanHandler::ExcludeFromScan() const
{
  return m_scanner.m_advancedSettings->m_tvshowExcludeFromScanRegExps;
}

bool CVideoInfoScanner::CTvShowScanHandler::LooksUpAhead(const ItemLookups& batch,
                                                         const CFileItem& item) const
{
  // Not a show folder recorded without episodes, which its record decides
  return !batch.showsInTurn && m_scanner.m_uniqueIDs.empty() && batch.fetchEpisodes &&
         item.IsFolder() && !item.IsPlugin() &&
         m_scanner.m_database.GetTvShowId(item.GetPath()) < 0 &&
         !m_scanner.m_pathTable.Record(item.GetPath());
}

std::unique_ptr<CVideoInfoScanner::VideoLookup> CVideoInfoScanner::CTvShowScanHandler::NewLookup()
    const
{
  return std::make_unique<ShowLookup>();
}

bool CVideoInfoScanner::CTvShowScanHandler::LookUp(const ItemLookups& batch,
                                                   size_t i,
                                                   VideoLookup& lookup) const
{
  // Left to its turn where a show before it was found with another scraper, before it is looked up or
  // while it waits to be
  if (batch.showOrder.HasEnded())
    return false;

  bool leftToItsTurn{false};
  auto& show{static_cast<ShowLookup&>(lookup)};
  m_scanner.LookUpShow(*(*batch.items)[static_cast<int>(i)], batch.bDirNames,
                       batch.candidates[i]->info2, batch.useLocal,
                       {.waitForDetails =
                            [this, &batch, i, &leftToItsTurn]
                        {
                          leftToItsTurn = !batch.showOrder.WaitFor(i, m_scanner.m_bStop);
                          return !leftToItsTurn;
                        }},
                       show);
  // Episodes listed with all their details need no more of the scraper, which can be asked for the
  // next show at once
  if (show.guide && std::ranges::all_of(show.guide->episodes, [](const EPISODE& episode)
                                        { return static_cast<bool>(episode.item); }))
    batch.showOrder.Done(i);
  return !leftToItsTurn;
}

bool CVideoInfoScanner::CTvShowScanHandler::HandBack(ItemLookups& batch,
                                                     size_t i,
                                                     VideoLookup* lookup,
                                                     const std::function<bool(InfoRet)>& settle)
{
  const CFileItemList& items{*batch.items};
  const CFileItemPtr pItem{items[static_cast<int>(i)]};
  ADDON::ScraperPtr info2{batch.candidates[i]->info2};
  auto* const show{static_cast<ShowLookup*>(lookup)};

  // A show looked up ahead has its discs read while it is added, and then those of the next
  // show looked up ahead, so that the readers keep ahead of the scan from show to show. A show
  // after another looked up ahead was listed already, as that one's next.
  if (show && !m_scanner.m_bStop)
  {
    if ((show->found || show->nfoResult == InfoType::FULL) &&
        !(i > 0 && batch.lookups[i - 1] && batch.lookups[i - 1]->done &&
          batch.candidates[i - 1]->handler == this))
      m_scanner.ReadEpisodeDiscsAhead(m_scanner.ShowDiscs(pItem->GetPath()));
    if (i + 1 < batch.candidates.size() && batch.candidates[i + 1] &&
        batch.candidates[i + 1]->lookUpAhead && batch.candidates[i + 1]->handler == this)
      m_scanner.ReadEpisodeDiscsAhead(
          m_scanner.ShowDiscs(items[static_cast<int>(i) + 1]->GetPath()));
  }
  const InfoRet ret{m_scanner.RetrieveInfoForTvShow(pItem.get(), batch.bDirNames, info2,
                                                    batch.useLocal, batch.pURL, batch.fetchEpisodes,
                                                    batch.pDlgProgress, show)};
  m_scanner.ForgetLookUps(pItem->GetPath());
  // Its details, the item's now, aren't held for the rest of the batch
  if (show)
  {
    show->guide.reset();
    show->item = CFileItem{};
  }
  if (m_scanner.m_progressShows.erase(pItem->GetPath()))
  {
    // A plugin's show, as plugin://plugin.video.x/?show=1, has no folders below it to pass over
    if (URIUtils::HasSlashAtEnd(pItem->GetPath()))
      m_scanner.m_progress.Finished(RemoveSubDirectories(
          m_scanner.m_pathsToScan, pItem->GetPath(),
          [this](const std::string& dir)
          {
            if (m_scanner.m_bClean)
              m_scanner.m_pathsToClean.insert(m_scanner.m_database.GetPathId(dir));
          }));
    m_scanner.FolderFinished();
  }
  return settle(ret);
}

void CVideoInfoScanner::CTvShowScanHandler::EndFolder(ItemLookups& batch)
{
  // A show left out, or not reached as the scan stopped, is finished too
  for (const auto& item : *batch.items)
  {
    if (m_scanner.m_progressShows.erase(item->GetPath()))
      m_scanner.FolderFinished();
  }

  if (batch.content == ADDON::ContentType::TVSHOWS && !batch.seenPaths.empty())
  {
    std::vector<std::pair<int, std::string>> libPaths;
    m_scanner.m_database.GetSubPaths(batch.items->GetPath(), libPaths);
    for (const auto& [idPath, path] : libPaths)
    {
      if (std::ranges::find(batch.seenPaths, idPath) == batch.seenPaths.end())
        m_scanner.m_pathsToClean.insert(idPath);
    }
  }
}

void CVideoInfoScanner::CTvShowScanHandler::Prepare(CFileItem& item,
                                                    const std::string& path,
                                                    bool videoFolder,
                                                    bool useLocal,
                                                    bool libraryImport,
                                                    PreparedVideo& video,
                                                    KODI::REGEXP::RegExpCache& regexps) const
{
  CVideoInfoTag& movieDetails{*item.GetVideoInfoTag()};
  if (!libraryImport)
  {
    CVideoInfoScannerArt::GetSeasonThumbs(
        movieDetails, video.seasonArt, CVideoThumbLoader::GetArtTypes(MEDIA::TYPE::SEASON),
        useLocal && !item.IsPlugin(), video.useRemoteArt, &regexps);
    for (const auto& seasonArtwork : video.seasonArt | std::views::values)
      m_scanner.m_art.Cache(seasonArtwork);
  }

  // A show's date added may be read from its folders, where nothing gives one
  if (!movieDetails.m_dateAdded.IsValid())
  {
    std::vector<std::string> showPaths;
    if (!URIUtils::IsMultiPath(path) || !CMultiPathDirectory::GetPaths(path, showPaths))
      showPaths.push_back(path);
    for (const std::string& showPath : showPaths)
      video.datesAdded.emplace_back(showPath, CVideoDatabase::ReadDateAdded(showPath));
  }
}

long CVideoInfoScanner::CTvShowScanHandler::Write(CFileItem& item,
                                                  const PreparedVideo& video,
                                                  const CVideoInfoTag* showInfo,
                                                  bool libraryImport)
{
  const std::string& path{video.path};
  CVideoInfoTag& movieDetails{*item.GetVideoInfoTag()};
  /*
   multipaths are not stored in the database, so in the case we have one,
   we split the paths, and compute the parent paths in each case.
   */
  std::vector<std::string> multipath;
  if (!URIUtils::IsMultiPath(path) || !CMultiPathDirectory::GetPaths(path, multipath))
    multipath.push_back(path);

  const long lResult =
      m_scanner.m_database.SetDetailsForTvShow(multipath, movieDetails, video.art, video.seasonArt);
  movieDetails.m_iDbId = lResult;
  movieDetails.SetMediaType(MEDIA::TYPE::TV_SHOW);
  return lResult;
}

long CVideoInfoScanner::CEpisodeScanHandler::Write(CFileItem& item,
                                                   const PreparedVideo& video,
                                                   const CVideoInfoTag* showInfo,
                                                   bool libraryImport)
{
  CVideoDatabase& database{m_scanner.m_database};
  CVideoInfoTag& movieDetails{*item.GetVideoInfoTag()};
  // we add episode then set details, as otherwise set details will delete the
  // episode then add, which breaks multi-episode files.
  int idShow = showInfo ? showInfo->m_iDbId : -1;
  int idEpisode = database.AddNewEpisode(idShow, movieDetails);
  const long lResult = database.SetDetailsForEpisode(movieDetails, video.art, idShow, idEpisode);
  movieDetails.m_iDbId = lResult;
  movieDetails.SetMediaType(MEDIA::TYPE::EPISODE);
  movieDetails.m_strShowTitle = showInfo ? showInfo->m_strTitle : "";
  if (movieDetails.HasEpisodeBookmark())
  {
    movieDetails.m_strFileNameAndPath = video.path;
    movieDetails.m_EpBookmark.seasonNumber = movieDetails.m_iSeason;
    movieDetails.m_EpBookmark.episodeNumber = movieDetails.m_iEpisode;
    database.AddBookMarkForEpisode(movieDetails, movieDetails.m_EpBookmark);
  }
  return lResult;
}

const std::vector<std::string>& CVideoInfoScanner::CMusicVideoScanHandler::ExcludeFromScan() const
{
  return m_scanner.m_advancedSettings->m_moviesExcludeFromScanRegExps;
}

bool CVideoInfoScanner::CMusicVideoScanHandler::HandBack(ItemLookups& batch,
                                                         size_t i,
                                                         VideoLookup* lookup,
                                                         const std::function<bool(InfoRet)>& settle)
{
  const CFileItemPtr pItem{(*batch.items)[static_cast<int>(i)]};
  ADDON::ScraperPtr info2{batch.candidates[i]->info2};
  return settle(m_scanner.RetrieveInfoForMusicVideo(
      pItem.get(), batch.bDirNames, info2, batch.useLocal, batch.pURL, batch.pDlgProgress));
}

long CVideoInfoScanner::CMusicVideoScanHandler::Write(CFileItem& item,
                                                      const PreparedVideo& video,
                                                      const CVideoInfoTag* showInfo,
                                                      bool libraryImport)
{
  CVideoInfoTag& movieDetails{*item.GetVideoInfoTag()};
  const long lResult = m_scanner.m_database.SetDetailsForMusicVideo(movieDetails, video.art);
  movieDetails.m_iDbId = lResult;
  movieDetails.SetMediaType(MEDIA::TYPE::MUSIC_VIDEO);
  return lResult;
}
} // namespace KODI::VIDEO
