/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DiscDirectory.h"
#include "bluray/MPLSParser.h"
#include "bluray/ProjectParser.h"
#include "utils/DiscsUtils.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <libbluray/bluray.h>

class CFileItem;
class CFileItemList;

class TestBlurayDirectory;

namespace XFILE
{
using namespace std::chrono_literals;

class CBlurayDirectory : public CDiscDirectory
{
public:
  CBlurayDirectory();
  ~CBlurayDirectory() override;
  CBlurayDirectory(const CBlurayDirectory&) = delete;
  CBlurayDirectory& operator=(const CBlurayDirectory&) = delete;
  //! Not moved either, as a moved directory and the one moved from would both close the disc
  CBlurayDirectory(CBlurayDirectory&&) = delete;
  CBlurayDirectory& operator=(CBlurayDirectory&&) = delete;

  bool GetDirectory(const CURL& url, CFileItemList& items) override;
  bool Resolve(CFileItem& item) const override;

  /*!
   \brief Get the disc title, opening the disc only if it is not already known
   \return the title, empty when blank; null at all if the disc could not be opened
   */
  std::optional<std::string> GetBlurayTitle();

  /*!
   \brief The disc's identifier, opening the disc only if it is not already known
   \return the identifier; null if the disc could not be opened, ie. this is not a bluray
   */
  std::optional<std::string> GetBlurayID();

  /*!
   \brief Details from disc, read from the disc only if not already known.
   \return type, name and identifier; empty if the disc could not be opened, ie. is not a bluray
   */
  static UTILS::DISCS::DiscInfo ProbeDisc(const std::string& mediaPath);

private:
  friend class ::TestBlurayDirectory;

  UTILS::DISCS::DiscType GetDiscType() const override { return UTILS::DISCS::DiscType::BLURAY; }
  bool ReadPlaylists(std::vector<PlaylistInformation>& playlists) override;
  void SetPlaylistStreamDetails(const PlaylistInformation& playlist, CFileItem& item) override;
  std::shared_ptr<const IPlaylistHints> GetPlaylistHints(const PlaylistMap& playlists) override;
  std::vector<unsigned int> GetTitlePlaylists(const PlaylistMap& playlists) override;
  bool ListPath(CFileItemList& items) override;

  /*!
   \brief Get one of the disc's playlists, with its stream details.
   \return true if it could be read
   */
  bool GetPlaylist(unsigned int playlist, CFileItemList& items);

  enum class DiscInfo : uint8_t
  {
    TITLE,
    ID
  };

  /*!
   \brief Open the disc with libbluray, unless already open.
   Opening costs a dozen round trips to the disc (index.bdmv, the BDMV/META localisations,
   CERTIFICATE/id.bdmv and the AACS probe), which is why it is deferred until a caller needs
   something only libbluray can answer. SetRealPath must have been called first.
   \return true if libbluray has the disc open
   */
  bool EnsureBlurayOpen();

  /*!
   \brief Get whether this disc supports menus, opening it only on the first call per disc.
   */
  bool HasMenuSupport() override;

  /*!
   \brief Get the main playlist named in the disc's disc.inf, reading it only once per disc.
   \return the playlist number, or -1 if the disc names none
   */
  int GetMainPlaylist() override;

  /*!
   \brief Get what the disc's authoring project named, where it left one behind.
   */
  bool GetProjectInformation(const PlaylistMap& playlists, ProjectInformation& information) const;

  void Dispose();
  std::string GetDiscInfoString(DiscInfo info);
  const BLURAY_DISC_INFO* GetDiscInfo() const;

  BLURAY* m_bd{nullptr};
  bool m_blurayInitialized{false};

  std::map<unsigned int, ClipInformation> m_clipCache;
};
} // namespace XFILE
