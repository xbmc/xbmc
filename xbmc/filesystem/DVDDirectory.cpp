/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDDirectory.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dvd/IFOReader.h"
#include "dvd/TitleConverter.h"
#include "storage/MediaManager.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <ranges>
#include <string>
#include <vector>

using namespace XFILE;

bool CDVDDirectory::GetDirectory(const CURL& url, CFileItemList& items)
{
  // The drive has nothing to list
  return url.IsDiscUrl() && CDiscDirectory::GetDirectory(url, items);
}

bool CDVDDirectory::ReadTitles(std::vector<PlaylistInformation>& titles) const
{
  const std::string image{URIUtils::GetDiscImageRoot(m_url.Get())};
  DVD::DiscInformation disc;
  if (!DVD::CIFOReader::ReadDisc(image.empty() ? m_realPath : image, disc))
    return false;

  titles = DVD::ConvertTitles(disc);
  return !titles.empty();
}

bool CDVDDirectory::ReadPlaylists(std::vector<PlaylistInformation>& playlists)
{
  if (!ReadTitles(playlists))
    return false;

  DVD::RemoveAspectCopies(playlists);
  return true;
}

void CDVDDirectory::SetPlaylistStreamDetails(const PlaylistInformation& playlist, CFileItem& item)
{
  SetStreamDetails(playlist, item.GetVideoInfoTag()->m_streamDetails);
}

std::vector<unsigned int> CDVDDirectory::GetTitlePlaylists(const PlaylistMap& playlists)
{
  const auto titles{playlists | std::views::keys};
  return {titles.begin(), titles.end()};
}

std::vector<unsigned int> CDVDDirectory::GetVersions(const std::vector<unsigned int>& titles,
                                                     const PlaylistMap& playlists,
                                                     const ClipMap& clips)
{
  return DVD::GetVersions(titles, playlists, clips);
}

bool CDVDDirectory::ListPath(CFileItemList& items)
{
  const int number{URIUtils::GetDiscTitleFromPath(m_url.Get())};
  if (number < 1)
    return false;

  const auto add = [this, &items](const PlaylistInformation& title)
  {
    const auto item{CreatePlaylistItem(m_url, title)};
    SetPlaylistStreamDetails(title, *item);
    items.Add(item);
    return true;
  };

  CFileItemList allTitles;
  ClipMap clips;
  PlaylistMap playlists;
  GetPlaylistsInformation(allTitles, clips, playlists);
  if (const auto title{playlists.find(static_cast<unsigned int>(number))}; title != playlists.end())
    return add(title->second);

  // One that isn't among those that may be a movie or episode, such as a copy of another
  std::vector<PlaylistInformation> titles;
  if (!ReadTitles(titles))
    return false;
  const auto title{
      std::ranges::find(titles, static_cast<unsigned int>(number), &PlaylistInformation::playlist)};
  return title != titles.end() && add(*title);
}

bool CDVDDirectory::Resolve(CFileItem& item) const
{
  const CURL url{item.GetDynPath()};
  if (url.GetProtocol() != "dvd")
  {
    return false;
  }

  // A disc in the host is played by its url. Without one the url names the drive.
  if (url.IsDiscUrl())
    return true;

  item.SetDynPath(CServiceBroker::GetMediaManager().TranslateDevicePath(""));
  return true;
}
