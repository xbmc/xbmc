/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IVideoInfoTagLoader.h"
#include "NfoFile.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace KODI::VIDEO
{
class CDirectorySnapshot;
}

//! \brief Video tag loader using nfo files.
class CVideoTagLoaderNFO : public KODI::VIDEO::IVideoInfoTagLoader
{
public:
  //! \param snapshot The listing a scan took of a folder itself, where it still holds it: a listing
  //! left in the directory cache by anything else may be older than an nfo
  CVideoTagLoaderNFO(const CFileItem& item,
                     ADDON::ScraperPtr info,
                     bool lookInFolder,
                     std::function<std::shared_ptr<const KODI::VIDEO::CDirectorySnapshot>(
                         const std::string& folder)> snapshot = {});

  ~CVideoTagLoaderNFO() override = default;

  //! \brief Returns whether or not read has info.
  bool HasInfo() const override;

  //! \brief Load "tag" from nfo file.
  //! \param tag Tag to load info into
  CInfoScanner::InfoType Load(CVideoInfoTag& tag,
                              bool prioritise,
                              std::vector<EmbeddedArt>* = nullptr) override;

  //! \brief Load an additional <movie> entry from the nfo file as a version.
  //! \param index 1-based index of the entry to load (2 is the first additional version)
  //! \param tag Tag to load info into, only populated when the result is FULL
  //! The nfo file is already in memory after Load()
  CInfoScanner::InfoType LoadVersion(int index, CVideoInfoTag& tag) override;

  //! \brief Returns the bluray playlist from a <playlist> nfo element, -1 if there isn't one.
  int GetBlurayPlaylist() const override;

  //! \brief Returns the parts from a <stack> nfo element, empty if there isn't one.
  std::vector<XFILE::StackPartPlaylist> GetStackParts() const override;

  //! \brief Returns the path of the nfo file, empty if none was found.
  const std::string& GetNFOPath() const { return m_path; }

protected:
  //! \brief Find nfo file for item
  //! \param item The item to find NFO file for
  //! \param movieFolder If true, look for movie.nfo
  std::string FindNFO(const CFileItem& item, bool movieFolder) const;

  std::string m_path; //!< Path to nfo file
  std::function<std::shared_ptr<const KODI::VIDEO::CDirectorySnapshot>(const std::string& folder)>
      m_snapshot;

private:
  // Cache of the parsed nfo file, populated on the first call to Load()
  CNfoFile m_nfoReader;
  bool m_nfoParsed = false;
  CInfoScanner::InfoType m_parseResult = CInfoScanner::InfoType::NONE;
};
