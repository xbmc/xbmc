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
 up by its ids, and a disc of one looked up ahead is read ahead of its look-up.
 */
class CVideoInfoScanner::CMovieScanHandler final : public IScanHandler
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

private:
  CVideoInfoScanner& m_scanner;
};

/*!
 \brief TV shows. A show folder new to the library is looked up ahead, with its episode guide, and
 the discs of its episodes are read as it is added. The progress moves as each show is finished.
 */
class CVideoInfoScanner::CTvShowScanHandler final : public IScanHandler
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

private:
  CVideoInfoScanner& m_scanner;
};

//! \brief Music videos, each looked up in its turn
class CVideoInfoScanner::CMusicVideoScanHandler final : public IScanHandler
{
public:
  explicit CMusicVideoScanHandler(CVideoInfoScanner& scanner) : m_scanner(scanner) {}

  ScanSummary::Type SummaryType() const override { return ScanSummary::Type::MUSIC_VIDEO; }
  const std::vector<std::string>& ExcludeFromScan() const override;
  bool HandBack(ItemLookups& batch,
                size_t i,
                VideoLookup* lookup,
                const std::function<bool(InfoRet)>& settle) override;

private:
  CVideoInfoScanner& m_scanner;
};

//! \brief One handler of each kind, for a scanner
struct CVideoInfoScanner::ScanHandlers
{
  explicit ScanHandlers(CVideoInfoScanner& scanner)
    : movies(scanner),
      shows(scanner),
      musicVideos(scanner)
  {
  }

  CMovieScanHandler movies;
  CTvShowScanHandler shows;
  CMusicVideoScanHandler musicVideos;
};
} // namespace KODI::VIDEO
