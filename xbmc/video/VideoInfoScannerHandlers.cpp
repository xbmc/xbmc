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
#include "addons/Scraper.h"
#include "scan/ScanLookups.h"
#include "settings/AdvancedSettings.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoScannerLookups.h"
#include "video/tags/IVideoInfoTagLoader.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace KODI::VIDEO
{
using SCAN::CScanReadAhead;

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
} // namespace KODI::VIDEO
