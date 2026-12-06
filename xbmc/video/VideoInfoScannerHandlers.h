/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// The handlers of the kinds of video CVideoInfoScanner adds, which only it uses

#include "video/VideoInfoScanner.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace KODI::VIDEO
{
/*!
 \brief Movies. A movie is looked up ahead unless the library has it already or a refresh looks it
 up by its ids, and a disc of one looked up ahead is read ahead of its look-up. A movie is written
 with its trailer, and in a set where its folder names its disc.
 */
class CVideoInfoScanner::CMovieScanHandler final : public IScanHandler, public IVideoWriter
{
public:
  explicit CMovieScanHandler(CVideoInfoScanner& scanner) : m_scanner(scanner) {}

  ScanSummary::Type SummaryType() const override { return ScanSummary::Type::MOVIE; }
  const std::vector<std::string>& ExcludeFromScan() const override;
  void PlanFolder(ItemLookups& batch) override;
  bool LooksUpAhead(const ItemLookups& batch, const CFileItem& item) const override;
  std::unique_ptr<VideoLookup> NewLookup() const override;
  void ReadAhead(const ItemLookups& batch) override;
  void LookUp(const ItemLookups& batch, size_t i, VideoLookup& lookup) const override;
  bool HandBack(ItemLookups& batch,
                size_t i,
                VideoLookup* lookup,
                const std::function<bool(InfoRet)>& settle) override;
  ScanSummary::Type ExistingType(const CFileItem& item) const override;

  void Prepare(CFileItem& item,
               const std::string& path,
               bool videoFolder,
               bool useLocal,
               bool libraryImport,
               PreparedVideo& video,
               KODI::REGEXP::RegExpCache& regexps) const override;
  long Write(CFileItem& item,
             const PreparedVideo& video,
             const CVideoInfoTag* showInfo,
             bool libraryImport) override;
  ScanSummary::Type AddedType(const CVideoInfoTag* showInfo) const override
  {
    return ScanSummary::Type::MOVIE;
  }

private:
  CVideoInfoScanner& m_scanner;
};

//! \brief The versions and extras of a movie, as its nfo or an export records them: only written
class CVideoInfoScanner::CMovieVersionScanHandler final : public IVideoWriter
{
public:
  explicit CMovieVersionScanHandler(CVideoInfoScanner& scanner) : m_scanner(scanner) {}

  long Write(CFileItem& item,
             const PreparedVideo& video,
             const CVideoInfoTag* showInfo,
             bool libraryImport) override;
  ScanSummary::Type AddedType(const CVideoInfoTag* showInfo) const override
  {
    return ScanSummary::Type::VERSION;
  }

private:
  CVideoInfoScanner& m_scanner;
};

/*!
 \brief What a show's folder and its episodes are written with alike. These go by their content, a
 show's, rather than by whether the video is the show's folder.
 */
class CVideoInfoScanner::CTvWriter : public IVideoWriter
{
public:
  //! An episode's playlist is matched against the disc
  bool ReadPlaylist(CFileItem& item) const override;
  //! A video given its show is counted by the show's title, and its season and episode
  std::string AddedTitle(const CVideoInfoTag& details,
                         const CVideoInfoTag* showInfo) const override;
  //! A video given its show is an episode
  ScanSummary::Type AddedType(const CVideoInfoTag* showInfo) const override;
};

/*!
 \brief TV shows. A show folder new to the library is looked up ahead, with its episode guide, and
 the discs of its episodes are read as it is added. The progress moves as each show is finished.
 */
class CVideoInfoScanner::CTvShowScanHandler final : public IScanHandler, public CTvWriter
{
public:
  explicit CTvShowScanHandler(CVideoInfoScanner& scanner) : m_scanner(scanner) {}

  ScanSummary::Type SummaryType() const override { return ScanSummary::Type::TV_SHOW; }
  const std::vector<std::string>& ExcludeFromScan() const override;
  bool LooksUpAhead(const ItemLookups& batch, const CFileItem& item) const override;
  std::unique_ptr<VideoLookup> NewLookup() const override;
  void LookUp(const ItemLookups& batch, size_t i, VideoLookup& lookup) const override;
  bool HandBack(ItemLookups& batch,
                size_t i,
                VideoLookup* lookup,
                const std::function<bool(InfoRet)>& settle) override;
  bool ReportsProgressByItem() const override { return false; }
  void EndFolder(ItemLookups& batch) override;

  //! A show is written as its folder
  bool Writes(const CFileItem& item) const override { return item.IsFolder(); }
  void Prepare(CFileItem& item,
               const std::string& path,
               bool videoFolder,
               bool useLocal,
               bool libraryImport,
               PreparedVideo& video,
               KODI::REGEXP::RegExpCache& regexps) const override;
  long Write(CFileItem& item,
             const PreparedVideo& video,
             const CVideoInfoTag* showInfo,
             bool libraryImport) override;

private:
  CVideoInfoScanner& m_scanner;
};

//! \brief A show's episodes, its videos other than its folder: only written, as the show adds them
class CVideoInfoScanner::CEpisodeScanHandler final : public CTvWriter
{
public:
  explicit CEpisodeScanHandler(CVideoInfoScanner& scanner) : m_scanner(scanner) {}

  bool Writes(const CFileItem& item) const override { return !item.IsFolder(); }
  long Write(CFileItem& item,
             const PreparedVideo& video,
             const CVideoInfoTag* showInfo,
             bool libraryImport) override;

private:
  CVideoInfoScanner& m_scanner;
};

//! \brief Music videos, each looked up in its turn
class CVideoInfoScanner::CMusicVideoScanHandler final : public IScanHandler, public IVideoWriter
{
public:
  explicit CMusicVideoScanHandler(CVideoInfoScanner& scanner) : m_scanner(scanner) {}

  ScanSummary::Type SummaryType() const override { return ScanSummary::Type::MUSIC_VIDEO; }
  const std::vector<std::string>& ExcludeFromScan() const override;
  bool HandBack(ItemLookups& batch,
                size_t i,
                VideoLookup* lookup,
                const std::function<bool(InfoRet)>& settle) override;

  long Write(CFileItem& item,
             const PreparedVideo& video,
             const CVideoInfoTag* showInfo,
             bool libraryImport) override;
  ScanSummary::Type AddedType(const CVideoInfoTag* showInfo) const override
  {
    return ScanSummary::Type::MUSIC_VIDEO;
  }

private:
  CVideoInfoScanner& m_scanner;
};

//! \brief One handler of each kind, for a scanner
struct CVideoInfoScanner::ScanHandlers
{
  explicit ScanHandlers(CVideoInfoScanner& scanner)
    : movies(scanner),
      versions(scanner),
      shows(scanner),
      episodes(scanner),
      musicVideos(scanner)
  {
  }

  CMovieScanHandler movies;
  CMovieVersionScanHandler versions;
  CTvShowScanHandler shows;
  CEpisodeScanHandler episodes;
  CMusicVideoScanHandler musicVideos;
};
} // namespace KODI::VIDEO
