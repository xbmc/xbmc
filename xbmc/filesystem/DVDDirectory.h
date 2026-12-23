/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DiscDirectory.h"

namespace XFILE
{

/*!
 \brief Lists the titles of a DVD, for a dvd:// url with the disc in its host. A dvd:// url without
 one names the first drive, which Resolve() gives.
*/
class CDVDDirectory : public CDiscDirectory
{
public:
  CDVDDirectory() = default;
  ~CDVDDirectory() override = default;
  bool GetDirectory(const CURL& url, CFileItemList& items) override;
  bool Resolve(CFileItem& item) const override;

private:
  UTILS::DISCS::DiscType GetDiscType() const override { return UTILS::DISCS::DiscType::DVD; }
  bool ReadPlaylists(std::vector<PlaylistInformation>& playlists) override;
  void SetPlaylistStreamDetails(const PlaylistInformation& playlist, CFileItem& item) override;
  //! Playing the disc from its start, as its menu is reached, needs nothing of it
  bool HasMenuSupport() override { return true; }
  std::vector<unsigned int> GetTitlePlaylists(const PlaylistMap& playlists) override;
  std::vector<unsigned int> GetVersions(const std::vector<unsigned int>& titles,
                                        const PlaylistMap& playlists,
                                        const ClipMap& clips) override;
  bool ListPath(CFileItemList& items) override;

  //! \brief Read every title of the disc's title table.
  bool ReadTitles(std::vector<PlaylistInformation>& titles) const;
};
} // namespace XFILE
