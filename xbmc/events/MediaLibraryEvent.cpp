/*
 *  Copyright (C) 2015-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MediaLibraryEvent.h"

#include "ServiceBroker.h"
#include "filesystem/SourcesDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "music/MusicDbPaths.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/URIUtils.h"
#include "video/VideoDbPaths.h"

#include <optional>
#include <string>
#include <vector>

namespace
{
struct Destination
{
  int window;
  std::string root;
  bool namesFile{false}; //!< whether an event's path is a file rather than a folder
};

std::optional<Destination> DestinationFor(KODI::MEDIA::TYPE type)
{
  switch (type)
  {
    case KODI::MEDIA::TYPE::VIDEO:
      return Destination{WINDOW_VIDEO_NAV,
                         XFILE::CSourcesDirectory::PathOf(KODI::MEDIA::MediaSection::VIDEO)};
    case KODI::MEDIA::TYPE::MOVIE:
      return Destination{WINDOW_VIDEO_NAV, KODI::VIDEO::DB_PATH::MOVIE_TITLES, true};
    case KODI::MEDIA::TYPE::VIDEO_COLLECTION:
      return Destination{WINDOW_VIDEO_NAV, KODI::VIDEO::DB_PATH::MOVIE_SETS};
    case KODI::MEDIA::TYPE::MUSIC_VIDEO:
      return Destination{WINDOW_VIDEO_NAV, KODI::VIDEO::DB_PATH::MUSICVIDEO_TITLES, true};
    case KODI::MEDIA::TYPE::TV_SHOW:
    case KODI::MEDIA::TYPE::SEASON:
      return Destination{WINDOW_VIDEO_NAV, KODI::VIDEO::DB_PATH::TVSHOW_TITLES};
    case KODI::MEDIA::TYPE::EPISODE:
      return Destination{WINDOW_VIDEO_NAV, KODI::VIDEO::DB_PATH::TVSHOW_TITLES, true};
    case KODI::MEDIA::TYPE::MUSIC:
      return Destination{WINDOW_MUSIC_NAV,
                         XFILE::CSourcesDirectory::PathOf(KODI::MEDIA::MediaSection::MUSIC)};
    case KODI::MEDIA::TYPE::ARTIST:
      return Destination{WINDOW_MUSIC_NAV, KODI::MUSIC::DB_PATH::ARTISTS};
    case KODI::MEDIA::TYPE::ALBUM:
      return Destination{WINDOW_MUSIC_NAV, KODI::MUSIC::DB_PATH::ALBUMS};
    case KODI::MEDIA::TYPE::SONG:
      return Destination{WINDOW_MUSIC_NAV, KODI::MUSIC::DB_PATH::SONGS, true};
    case KODI::MEDIA::TYPE::NONE:
    case KODI::MEDIA::TYPE::VIDEO_VERSION:
    case KODI::MEDIA::TYPE::GENRE:
    case KODI::MEDIA::TYPE::COUNTRY:
    case KODI::MEDIA::TYPE::STUDIO:
    case KODI::MEDIA::TYPE::TAG:
    case KODI::MEDIA::TYPE::ACTOR:
    case KODI::MEDIA::TYPE::DIRECTOR:
    case KODI::MEDIA::TYPE::WRITER:
      break;
  }
  return {};
}
} // namespace

CMediaLibraryEvent::CMediaLibraryEvent(KODI::MEDIA::TYPE mediaType, const std::string& mediaPath, const CVariant& label, const CVariant& description, EventLevel level /* = EventLevel::Information */)
  : CUniqueEvent(label, description, level),
    m_mediaType(mediaType),
    m_mediaPath(mediaPath)
{ }

CMediaLibraryEvent::CMediaLibraryEvent(KODI::MEDIA::TYPE mediaType, const std::string& mediaPath, const CVariant& label, const CVariant& description, const std::string& icon, const CVariant& details, EventLevel level /* = EventLevel::Information */)
  : CUniqueEvent(label, description, icon, details, level),
    m_mediaType(mediaType),
    m_mediaPath(mediaPath)
{ }

std::string CMediaLibraryEvent::GetExecutionLabel() const
{
  std::string executionLabel = CUniqueEvent::GetExecutionLabel();
  if (!executionLabel.empty())
    return executionLabel;

  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24140);
}

bool CMediaLibraryEvent::Execute() const
{
  if (!CanExecute())
    return false;

  const std::optional<Destination> destination{DestinationFor(m_mediaType)};
  if (!destination)
    return false;

  std::vector<std::string> params{m_mediaPath.empty() ? destination->root : m_mediaPath, "return"};
  if (destination->namesFile && !m_mediaPath.empty())
  {
    params[0] = URIUtils::GetDirectory(m_mediaPath);
    params.push_back(m_mediaPath);
  }
  CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(destination->window, params);
  return true;
}
