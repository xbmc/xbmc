/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

class CFileItem;
class CDVDInputStream;
class IVideoPlayer;

class CDVDFactoryInputStream
{
public:
  //! \param fileFlags added to the flags (XFILE::READ_*) a plain file is opened with
  static std::shared_ptr<CDVDInputStream> CreateInputStream(IVideoPlayer* pPlayer,
                                                            const CFileItem& fileitem,
                                                            bool scanforextaudio = false,
                                                            unsigned int fileFlags = 0);
  static std::shared_ptr<CDVDInputStream> CreateInputStream(IVideoPlayer* pPlayer, const CFileItem &fileitem, const std::vector<std::string>& filenames);

  /*! \brief The item's file followed by the external audio to play with it: the audio files found
   *  beside a local video, then, with \p withNamedAudio, those the item names itself
   *  (ListItem.setExternalAudio()), which may be internet streams.
   */
  static std::vector<std::string> GetFileAndExternalAudio(const CFileItem& fileitem,
                                                          bool withNamedAudio = true);
};
