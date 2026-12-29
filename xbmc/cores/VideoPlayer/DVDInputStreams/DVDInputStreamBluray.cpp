/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDInputStreamBluray.h"

#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Overlay/DVDOverlayImage.h"
#include "DVDInputStreams/BlurayDiscImage.h"
#include "IVideoPlayer.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/SpecialProtocol.h"
#include "language/LangInfo.h"
#include "language/Language.h"
#include "language/LanguageTag.h"
#include "media/MediaType.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Geometry.h"
#include "utils/ItemProperties.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <libbluray/bluray-version.h>
#include <libbluray/bluray.h>
#include <libbluray/clpi_data.h>

#define LIBBLURAY_BYTESEEK 0

using namespace KODI;
using namespace std::chrono_literals;

namespace
{
/*! libbluray skips an aligned unit (6144 bytes) it cannot read and reports each one. This many in
    a row, about 6 MB, is a disc that has gone rather than a damaged patch to play past */
constexpr unsigned int MAX_CONSECUTIVE_READ_ERRORS{1000};
} // namespace

static int read_blocks(void* handle, void* buf, int lba, int num_blocks)
{
  CDVDInputStreamBluray* blurayStream = reinterpret_cast<CDVDInputStreamBluray*>(handle);
  if (!blurayStream)
    return -1;
  return blurayStream->ReadBlocks(reinterpret_cast<uint8_t*>(buf), lba, num_blocks);
}

static void bluray_overlay_cb(void *this_gen, const BD_OVERLAY * ov)
{
  static_cast<CDVDInputStreamBluray*>(this_gen)->OverlayCallback(ov);
}

#ifdef HAVE_LIBBLURAY_BDJ
void  bluray_overlay_argb_cb(void *this_gen, const struct bd_argb_overlay_s * const ov)
{
  static_cast<CDVDInputStreamBluray*>(this_gen)->OverlayCallbackARGB(ov);
}
#endif

CDVDInputStreamBluray::CDVDInputStreamBluray(IVideoPlayer* player, const CFileItem& fileitem) :
  CDVDInputStream(DVDSTREAM_TYPE_BLURAY, fileitem), m_player(player)
{
  m_content = "video/x-mpegts";
  memset(&m_event, 0, sizeof(m_event));
#ifdef HAVE_LIBBLURAY_BDJ
  memset(&m_argb,  0, sizeof(m_argb));
#endif
}

CDVDInputStreamBluray::~CDVDInputStreamBluray()
{
  Close();
}

bool CDVDInputStreamBluray::IsEOF()
{
  return false;
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleFromState(const std::string& xmlstate)
{
  BlurayState blurayState;
  if (!m_blurayStateSerializer.XMLToBlurayState(blurayState, xmlstate))
  {
    CLog::LogF(LOGWARNING, "Failed to deserialize Bluray state");
    return nullptr;
  }
  return bd_get_playlist_info(m_bd, blurayState.playlistId, 0);
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleLongest()
{
  int titles = bd_get_titles(m_bd, TITLES_RELEVANT, 0);

  BLURAY_TITLE_INFO *s = nullptr;
  for(int i=0; i < titles; i++)
  {
    BLURAY_TITLE_INFO *t = bd_get_title_info(m_bd, i, 0);
    if(!t)
    {
      CLog::Log(LOGDEBUG, "get_main_title - unable to get title {}", i);
      continue;
    }
    if(!s || s->duration < t->duration)
      std::swap(s, t);

    if(t)
      bd_free_title_info(t);
  }
  return s;
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleFile(const std::string& filename)
{
  unsigned int playlist;
  if(sscanf(filename.c_str(), "%05u.mpls", &playlist) != 1)
  {
    CLog::Log(LOGERROR, "get_playlist_title - unsupported playlist file selected {}",
              CURL::GetRedacted(filename));
    return nullptr;
  }

  return bd_get_playlist_info(m_bd, playlist, 0);
}


bool CDVDInputStreamBluray::Open()
{
  std::string strPath(m_item.GetDynPath());
  std::string filename;
  std::string root;

  bool openStream = false;
  bool openDisc = false;
  bool resumable = true;

  // The item was selected via the simple menu
  if (URIUtils::IsProtocol(strPath, "bluray"))
  {
    CURL url(strPath);
    root = url.GetHostName();
    filename = URIUtils::GetFileName(url.GetFileName());

    // Check whether disc is AACS protected
    CURL url2(root);
    CFileItem item(url2, false);
    openDisc = VIDEO::IsProtectedBlurayDisc(item);

    // A disc image is opened by libbluray as a stream
    const std::string imageRoot{KODI::VIDEO::BLURAY::GetDiscImageRoot(strPath)};
    if (!imageRoot.empty())
    {
      CFileItem image(imageRoot, false);
      if (!OpenStream(image))
        return false;

      openStream = true;
    }

    if (StringUtils::EqualsNoCase(filename, "menu") &&
        !(m_item.GetStartOffset() == STARTOFFSET_RESUME && m_item.IsResumable()))
      resumable = false;
  }
  else if (m_item.IsDiscImage())
  {
    if (!OpenStream(m_item))
      return false;

    openStream = true;
  }
  else if (VIDEO::IsProtectedBlurayDisc(m_item))
  {
    openDisc = true;
  }
  else
  {
    strPath = URIUtils::GetDirectory(strPath);
    URIUtils::RemoveSlashAtEnd(strPath);

    if(URIUtils::GetFileName(strPath) == "PLAYLIST")
    {
      strPath = URIUtils::GetDirectory(strPath);
      URIUtils::RemoveSlashAtEnd(strPath);
    }

    if(URIUtils::GetFileName(strPath) == "BDMV")
    {
      strPath = URIUtils::GetDirectory(strPath);
      URIUtils::RemoveSlashAtEnd(strPath);
    }
    root = strPath;
    // Use the resolved (dynamic) path so playlist selectors survive plugin
    // resolution and library .strm playback. m_item.GetPath() returns the
    // original library reference (e.g. .strm file) which has no .mpls
    // extension, causing the MPLS title selector to be lost and playback
    // to fall through to navigation/main-feature mode.
    filename = URIUtils::GetFileName(m_item.GetDynPath());
  }

  // root should not have trailing slash
  URIUtils::RemoveSlashAtEnd(root);

  m_bd = CBlurayCallback::Init();

  if (!m_bd)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to initialize libbluray");
    return false;
  }

  SetupPlayerSettings();

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - opening {}", CURL::GetRedacted(root));

  std::unique_lock opening(CBlurayCallback::OpenLock());
  if (openStream)
  {
    if (!bd_open_stream(m_bd, this, read_blocks))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in stream mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  else if (openDisc)
  {
    // This special case is required for opening original AACS protected Blu-ray discs. Otherwise
    // things like Bus Encryption might not be handled properly and playback will fail.
    m_rootPath = root;
    if (!bd_open_disc(m_bd, root.c_str(), nullptr))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in disc mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  else
  {
    m_rootPath = root;

#if defined(HAS_UDFREAD)
    // Only in files mode does libbluray reach the disc through Kodi's filesystem, opening a dozen
    // or so files and directories on it, and then the clips as they play. On a disc image each of
    // those opens would otherwise re-mount the image's UDF volume, so keep it mounted for as long
    // as the disc is open. (Stream mode reads the image itself, disc mode is a physical disc.)
    m_udfMount.emplace(root);
#endif

    if (!bd_open_files(m_bd, &m_rootPath, CBlurayCallback::dir_open, CBlurayCallback::file_open))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in files mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  // A disc without an index has its metadata parsed by the first title info otherwise
  bd_get_meta(m_bd);
  opening.unlock();

  bd_get_event(m_bd, nullptr);

  const BLURAY_DISC_INFO *disc_info = bd_get_disc_info(m_bd);

  if (!disc_info)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - bd_get_disc_info() failed");
    return false;
  }

  if (disc_info->bluray_detected)
  {
#if (BLURAY_VERSION > BLURAY_VERSION_CODE(1,0,0))
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - Disc name           : {}",
              disc_info->disc_name ? disc_info->disc_name : "");
#endif
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - First Play supported: {}",
              disc_info->first_play_supported);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - Top menu supported  : {}",
              disc_info->top_menu_supported);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - HDMV titles         : {}",
              disc_info->num_hdmv_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD-J titles         : {}",
              disc_info->num_bdj_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD-J handled        : {}",
              disc_info->bdj_handled);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - UNSUPPORTED titles  : {}",
              disc_info->num_unsupported_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - AACS detected       : {}",
              disc_info->aacs_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - libaacs detected    : {}",
              disc_info->libaacs_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - AACS handled        : {}",
              disc_info->aacs_handled);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD+ detected        : {}",
              disc_info->bdplus_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - libbdplus detected  : {}",
              disc_info->libbdplus_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD+ handled         : {}",
              disc_info->bdplus_handled);
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1,0,0))
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - no menus (libmmbd, or profile 6 bdj)  : {}",
              disc_info->no_menu_support);
#endif
  }
  else
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - BluRay not detected");

  if (disc_info->aacs_detected && !disc_info->aacs_handled)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Media stream scrambled/encrypted with AACS");
    NotifyPlayer(nullptr, BD_EVENT_ENC_ERROR);
    return false;
  }

  if (disc_info->bdplus_detected && !disc_info->bdplus_handled)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Media stream scrambled/encrypted with BD+");
    NotifyPlayer(nullptr, BD_EVENT_ENC_ERROR);
    return false;
  }

  if (URIUtils::HasExtension(filename, ".mpls"))
  {
    m_navmode = false;
    m_titleInfo = GetTitleFile(filename);
  }
  else if (resumable && m_item.GetStartOffset() == STARTOFFSET_RESUME && m_item.IsResumable())
  {
    m_navmode = false;
    m_titleInfo = GetTitleFromState(m_item.GetVideoInfoTag()->GetResumePoint().playerState);
  }
  else
  {
    // Menus are driven by a player; without one the main title is read directly.
    m_navmode = m_player != nullptr;
    if (m_navmode && !disc_info->first_play_supported)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Can't play disc in HDMV navigation mode - First Play title not supported");
      m_navmode = false;
    }

    if (m_navmode && disc_info->num_unsupported_titles > 0) {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Unsupported titles found - Some titles can't be played in navigation mode");
    }

    if(!m_navmode)
      m_titleInfo = GetTitleLongest();
  }

  if (m_navmode)
  {

    bd_register_overlay_proc (m_bd, this, bluray_overlay_cb);
#ifdef HAVE_LIBBLURAY_BDJ
    bd_register_argb_overlay_proc (m_bd, this, bluray_overlay_argb_cb, nullptr);
#endif

    if(bd_play(m_bd) <= 0)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed play disk {}",
                CURL::GetRedacted(strPath));
      return false;
    }
    m_hold = HOLD_DATA;
  }
  else
  {
    if(!m_titleInfo)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to get title info");
      return false;
    }

    if(!bd_select_playlist(m_bd, m_titleInfo->playlist))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to select playlist {}",
                m_titleInfo->idx);
      return false;
    }
    m_clip = nullptr;
  }

  // For playlist/chapter watch time
  m_startWatchTime = std::chrono::steady_clock::now();

  // Process any events that occurred during opening
  while (bd_get_event(m_bd, &m_event))
    ProcessEvent();

  return true;
}

void CDVDInputStreamBluray::NotifyPlayer(void* data, int event)
{
  if (m_player)
    m_player->OnDiscNavResult(data, event);
}

// close file and reset everything
void CDVDInputStreamBluray::Close()
{
  FreeTitleInfo();

  if(m_bd)
  {
    bd_register_overlay_proc(m_bd, nullptr, nullptr);
    bd_close(m_bd);
  }

  m_bd = nullptr;
  m_pstream.reset();
  m_rootPath.clear();
  m_readPos = 0;
  m_clipSpans.clear();
  m_clipStart.clear();

#if defined(HAS_UDFREAD)
  // Released last, as the files opened from the volume are closed above
  m_udfMount.reset();
#endif
}

void CDVDInputStreamBluray::FreeTitleInfo()
{
  if (m_titleInfo)
    bd_free_title_info(m_titleInfo);

  m_titleInfo = nullptr;
  m_clip = nullptr;
  FreeClipInfo();
}

void CDVDInputStreamBluray::FreeClipInfo()
{
  if (m_clipInfo)
    bd_free_clpi(m_clipInfo);

  m_clipInfo = nullptr;
}

void CDVDInputStreamBluray::UpdateClipInfo(unsigned int playItem)
{
  FreeClipInfo();

  // A copy of the .clpi libbluray read when it opened the title, so this costs no disc access.
  // The play items of the playlist being played and the clips of the open title are both in the
  // order the .mpls lists them, so the index of one is the index of the other.
  m_clipInfo = bd_get_clpi(m_bd, playItem);
  if (!m_clipInfo)
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::UpdateClipInfo - no clip information for play item {} - the "
              "streams the playlist does not present will have no language",
              playItem);
}

void CDVDInputStreamBluray::MarkMenuPlaylist()
{
  // BD-J doesn't report its pop-up menus, so only an HDMV title's menus count
  if (!m_title || m_title->bdj)
    return;

  // The menu can open after its playlist was recorded
  std::unique_lock lock(m_statesLock);
  const bool playlistRecorded{m_titleInfo && !m_playedPlaylists.empty() &&
                              m_playedPlaylists.back().playlist ==
                                  static_cast<int>(m_titleInfo->playlist)};

  // Playlists played before the first menu are taken as warnings and trailers, so once a possible
  // main title has played without a menu, later menus aren't counted
  const auto before{playlistRecorded ? std::prev(m_playedPlaylists.end())
                                     : m_playedPlaylists.end()};
  if (std::none_of(m_playedPlaylists.begin(), before,
                   [](const PlaylistInformation& p) { return p.inMenu; }) &&
      std::any_of(m_playedPlaylists.begin(), before,
                  [](const PlaylistInformation& p) { return p.duration > MIN_PLAYLIST_DURATION; }))
    return;

  m_menuPlaylist = true;
  if (playlistRecorded)
    m_playedPlaylists.back().inMenu = true;
}

void CDVDInputStreamBluray::ProcessEvent() {

  int pid = -1;
  switch (m_event.event) {

   /* errors */

  case BD_EVENT_ERROR:
    switch (m_event.param)
    {
    case BD_ERROR_HDMV:
    case BD_ERROR_BDJ:
      NotifyPlayer(nullptr, BD_EVENT_MENU_ERROR);
      break;
    default:
      break;
    }
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_ERROR: Fatal error. Playback can't be continued.");
    m_hold = HOLD_ERROR;
    break;

  case BD_EVENT_READ_ERROR:
    ++m_readErrors;
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_READ_ERROR ({} in a row)", m_readErrors);
    if (m_readErrors == MAX_CONSECUTIVE_READ_ERRORS)
      CLog::Log(LOGERROR,
                "CDVDInputStreamBluray - Giving up after {} read errors in a row, the disc may "
                "have been removed. Playback can't be continued.",
                m_readErrors);
    break;

  case BD_EVENT_ENCRYPTED:
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_ENCRYPTED");
    switch (m_event.param)
    {
    case BD_ERROR_AACS:
      CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_ERROR_AACS");
      break;
    case BD_ERROR_BDPLUS:
      CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_ERROR_BDPLUS");
      break;
    default:
      break;
    }
    m_hold = HOLD_ERROR;
    NotifyPlayer(nullptr, BD_EVENT_ENC_ERROR);
    break;

  /* playback control */

  case BD_EVENT_SEEK:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SEEK");
    //m_player->OnDVDNavResult(nullptr, 1);
    //bd_read_skip_still(m_bd);
    //m_hold = HOLD_HELD;
    break;

  case BD_EVENT_STILL_TIME:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_STILL_TIME {}", m_event.param);
    pid = m_event.param;
    NotifyPlayer(static_cast<void*>(&pid), BD_EVENT_STILL_TIME);
    m_hold = HOLD_STILL;
    break;

  case BD_EVENT_STILL:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_STILL {}", m_event.param);

    pid = m_event.param;

    if (pid == 0)
      NotifyPlayer(static_cast<void*>(&pid), BD_EVENT_STILL);
    break;

  case BD_EVENT_DISCONTINUITY:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_DISCONTINUITY");
    NotifyPlayer(&m_event.param, BD_EVENT_DISCONTINUITY);
    m_hold = HOLD_NONE;
    break;

    /* playback position */

  case BD_EVENT_ANGLE:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_ANGLE {}", m_event.param);
    m_angle = m_event.param;

    if (m_playlist <= MAX_PLAYLIST_ID)
    {
      FreeTitleInfo();
      m_titleInfo = bd_get_playlist_info(m_bd, m_playlist, m_angle);
    }
    break;

  case BD_EVENT_END_OF_TITLE:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_END_OF_TITLE {}", m_event.param);
    /* when a title ends, playlist WILL eventually change */
    if (m_navmode)
      FreeTitleInfo();
    m_readToEnd = true;
    break;

  case BD_EVENT_TITLE:
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_TITLE {}", m_event.param);
    const BLURAY_DISC_INFO* disc_info = bd_get_disc_info(m_bd);

    m_menu = false;
    m_isInMainMenu = false;

    if (m_event.param == BLURAY_TITLE_TOP_MENU)
    {
      m_title = disc_info->top_menu;
      m_menu = true;
      m_isInMainMenu = true;
    }
    else if (m_event.param == BLURAY_TITLE_FIRST_PLAY)
      m_title = disc_info->first_play;
    else if (m_event.param <= disc_info->num_titles)
      m_title = disc_info->titles[m_event.param];
    else
      m_title = nullptr;

    break;
  }
  case BD_EVENT_PLAYLIST:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYLIST {}", m_event.param);
    m_playlist = m_event.param;
    m_menuPlaylist = false;
    m_readToEnd = false;
    FreeTitleInfo();
    m_titleInfo = bd_get_playlist_info(m_bd, m_playlist, m_angle);
    break;

  case BD_EVENT_PLAYITEM:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYITEM {}", m_event.param);
    if (m_titleInfo && m_event.param < m_titleInfo->clip_count)
    {
      m_clip = &m_titleInfo->clips[m_event.param];
      UpdateClipInfo(m_event.param);
      OpenClipSpan();
    }
    break;

  case BD_EVENT_CHAPTER:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_CHAPTER {}", m_event.param);
    break;

    /* stream selection */

  case BD_EVENT_AUDIO_STREAM:
    pid = -1;
    if (m_titleInfo && m_clip && static_cast<uint32_t>(m_clip->audio_stream_count) > (m_event.param - 1))
      pid = m_clip->audio_streams[m_event.param - 1].pid;
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_AUDIO_STREAM {} {}", m_event.param, pid);
    NotifyPlayer(static_cast<void*>(&pid), BD_EVENT_AUDIO_STREAM);
    break;

  case BD_EVENT_PG_TEXTST:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PG_TEXTST {}", m_event.param);
    pid = m_event.param;
    NotifyPlayer(static_cast<void*>(&pid), BD_EVENT_PG_TEXTST);
    break;

  case BD_EVENT_PG_TEXTST_STREAM:
    pid = -1;
    if (m_titleInfo && m_clip && static_cast<uint32_t>(m_clip->pg_stream_count) > (m_event.param - 1))
      pid = m_clip->pg_streams[m_event.param - 1].pid;
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PG_TEXTST_STREAM {}, {}", m_event.param,
              pid);
    m_pgStreamNumber = m_event.param;
    NotifyPlayer(static_cast<void*>(&pid), BD_EVENT_PG_TEXTST_STREAM);
    break;

  case BD_EVENT_MENU:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_MENU {}", m_event.param);
    m_menu = (m_event.param != 0);
    if (!m_menu)
      m_isInMainMenu = false;
    else if (!m_popupMenu)
      MarkMenuPlaylist();
    NotifyPlayer(&m_event.param, BD_EVENT_MENU);
    break;

  case BD_EVENT_POPUP:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_POPUP {}", m_event.param);
    m_popupMenu = (m_event.param != 0);
    // A menu that replaces a pop-up menu is reported open before the pop-up menu ends
    if (!m_popupMenu && m_menu)
      MarkMenuPlaylist();
    break;

  case BD_EVENT_IDLE:
    KODI::TIME::Sleep(100ms);
    break;

  case BD_EVENT_SOUND_EFFECT:
  {
    BLURAY_SOUND_EFFECT effect;
    if (bd_get_sound_effect(m_bd, m_event.param, &effect) <= 0)
    {
      CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SOUND_EFFECT {} not valid",
                m_event.param);
    }
    else
    {
      CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SOUND_EFFECT {}", m_event.param);
    }
  }

  case BD_EVENT_IG_STREAM:
  case BD_EVENT_SECONDARY_AUDIO:
  case BD_EVENT_SECONDARY_AUDIO_STREAM:
  case BD_EVENT_SECONDARY_VIDEO:
  case BD_EVENT_SECONDARY_VIDEO_SIZE:
  case BD_EVENT_SECONDARY_VIDEO_STREAM:
  case BD_EVENT_PLAYMARK:
  case BD_EVENT_KEY_INTEREST_TABLE:
  case BD_EVENT_UO_MASK_CHANGED:
    break;

  case BD_EVENT_PLAYLIST_STOP:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYLIST_STOP: flush buffers");
    NotifyPlayer(nullptr, BD_EVENT_PLAYLIST_STOP);
    break;
  case BD_EVENT_NONE:
    break;

  default:
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - unhandled libbluray event {} [param {}]",
              m_event.event, m_event.param);
    break;
  }

  /* event has been consumed */
  m_event.event = BD_EVENT_NONE;
}

int CDVDInputStreamBluray::Read(uint8_t* buf, int buf_size)
{
  int result = 0;
  if (m_navmode && !m_clipStart.empty() && !m_clipStartHeld && m_clipStartOffset == 0)
    DropClipStartOnJump();
  if (!m_clipStart.empty())
  {
    if (m_clipStartHeld)
      return 0;

    result = std::min(buf_size, static_cast<int>(m_clipStart.size() - m_clipStartOffset));
    std::copy_n(m_clipStart.data() + m_clipStartOffset, result, buf);
    m_clipStartOffset += result;
    m_readPos += result;
    if (m_clipStartOffset == m_clipStart.size())
      m_clipStart.clear();
    return result;
  }
  m_dispTimeBeforeRead = static_cast<int>((bd_tell_time(m_bd) / 90));
  if(m_navmode)
  {
    do {

      if (m_hold == HOLD_HELD)
         return 0;

      if (m_hold == HOLD_ERROR || m_aborted || HasGivenUpReading())
        return -1;

      result = bd_read_ext (m_bd, buf, buf_size, &m_event);

      if(result < 0)
      {
        m_hold = HOLD_ERROR;
        return result;
      }

      // Before the holding events, as a read crossing a clip boundary returns data with one
      if (result > 0)
        m_readErrors = 0;

      /* Check for holding events */
      switch(m_event.event) {
        case BD_EVENT_SEEK:
          // Kodi's own seeks consume this event in PosTime() / SeekChapter(), so this is a jump
          // by the disc program. Drop the data queued from the old position instead of playing
          // it out while the demuxer is reopened. If the playlist was already read to its end,
          // the queued data is its last part, e.g. of a menu background looped by a seek to its
          // start, so it is played out.
          if (m_hold != HOLD_DATA && !m_readToEnd)
          {
            m_player->OnDiscNavResult(nullptr, BD_EVENT_SEEK);
            m_seekFlushed = true;
          }
          [[fallthrough]];
        case BD_EVENT_TITLE:
        case BD_EVENT_ANGLE:
        case BD_EVENT_PLAYLIST:
        case BD_EVENT_PLAYITEM:
          if(m_hold != HOLD_DATA)
          {
            m_hold = HOLD_HELD;
            if (m_event.event == BD_EVENT_PLAYITEM && result > 0)
            {
              HoldClipStart(buf, result);
              return 0;
            }
            return result;
          }
          break;

        case BD_EVENT_STILL_TIME:
          if(m_hold == HOLD_STILL)
            m_event.event = 0; /* Consume duplicate still event */
          else
            m_hold = HOLD_HELD;
          return result;

        default:
          break;
      }

      const bool queued = m_event.event != BD_EVENT_NONE && m_hold != HOLD_DATA;
      if(result > 0)
      {
        m_hold = HOLD_NONE;
        m_readToEnd = false;
      }

      ProcessEvent();

      // a clip open can queue its play item behind other events of the same read
      while (result > 0 && queued && m_hold == HOLD_NONE && bd_get_event(m_bd, &m_event))
      {
        switch (m_event.event)
        {
          case BD_EVENT_PLAYITEM:
            m_hold = HOLD_HELD;
            HoldClipStart(buf, result);
            return 0;
          case BD_EVENT_SEEK:
          case BD_EVENT_TITLE:
          case BD_EVENT_ANGLE:
          case BD_EVENT_PLAYLIST:
          case BD_EVENT_STILL_TIME:
            m_hold = HOLD_HELD;
            return result;

          default:
            break;
        }
        ProcessEvent();
      }

    } while(result == 0);

  }
  else
  {
    unsigned int readErrors{0};
    bool discontinuity = false;
    do
    {
      if (m_aborted || HasGivenUpReading())
        return -1;
      readErrors = m_readErrors;
      result = bd_read(m_bd, buf, buf_size);
      if (result > 0)
        m_readErrors = 0;
      while (bd_get_event(m_bd, &m_event))
      {
        if (m_event.event == BD_EVENT_DISCONTINUITY)
          discontinuity = true;
        ProcessEvent();
      }
      // A unit libbluray skips as broken is reported and read as nothing, which the demuxer would
      // take for the end of the title
    } while (result == 0 && m_readErrors > readErrors);
    // the read starts the new clip, which the demuxer being reset must not consume
    if (discontinuity && result > 0 && m_player)
    {
      HoldClipStart(buf, result);
      return 0;
    }
    if (result > 0)
      m_readPos += result;
  }
  return result;
}

bool CDVDInputStreamBluray::HasGivenUpReading() const
{
  return m_readErrors >= MAX_CONSECUTIVE_READ_ERRORS;
}

void CDVDInputStreamBluray::HoldClipStart(const uint8_t* buf, int size)
{
  m_clipStart.assign(buf, buf + size);
  m_clipStartOffset = 0;
  m_clipStartHeld = true;
  m_clipStartEnd = bd_tell(m_bd);
  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - holding {} bytes of the new clip", size);
}

// a menu action or a disc program can move away from the held play item during the hold; an HDMV
// jump is reported only when the VM runs again, a BD-J reposition shows only in the read position
void CDVDInputStreamBluray::DropClipStartOnJump()
{
  while (true)
  {
    if (bd_read_ext(m_bd, nullptr, 0, &m_event) < 0)
    {
      m_hold = HOLD_ERROR;
      break;
    }
    if (m_event.event == BD_EVENT_NONE)
      break;

    switch (m_event.event)
    {
      case BD_EVENT_SEEK:
      case BD_EVENT_TITLE:
      case BD_EVENT_ANGLE:
      case BD_EVENT_PLAYLIST:
      case BD_EVENT_PLAYLIST_STOP:
        m_clipStart.clear();
        break;
      default:
        break;
    }
    ProcessEvent();
    if (m_hold == HOLD_ERROR || m_aborted)
      break;
  }

  if (m_hold == HOLD_ERROR || m_aborted || bd_tell(m_bd) != m_clipStartEnd)
    m_clipStart.clear();
  else if (!m_clipStart.empty() && m_hold == HOLD_DATA)
    m_hold = HOLD_NONE;
}

int CDVDInputStreamBluray::ReadBlocks(uint8_t* buf, int lba, int num_blocks)
{
  CDVDInputStreamFile* lpstream = m_pstream.get();
  if (!lpstream)
    return -1;
  const int64_t size = static_cast<int64_t>(num_blocks) * 2048;
  if (size > std::numeric_limits<int>::max())
    return -1;
  std::unique_lock lock(m_readBlocksLock);
  if (m_aborted || lpstream->Seek(static_cast<int64_t>(lba) * 2048, SEEK_SET) < 0)
    return -1;

  // The image is opened with READ_TRUNCATED, so one read may return less than was asked for, as a
  // network stream does with what has arrived. libbluray takes a short count as a read error.
  int done = 0;
  while (done < size && !m_aborted)
  {
    const int read = lpstream->Read(buf + done, static_cast<int>(size) - done);
    if (read <= 0)
      break;
    done += read;
  }
  return done / 2048;
}

static uint8_t  clamp(double v)
{
  return (v) > 255.0 ? 255 : ((v) < 0.0 ? 0 : static_cast<uint32_t>((v + 0.5)));
}

static uint32_t build_rgba(const BD_PG_PALETTE_ENTRY &e)
{
  double r = 1.164 * (e.Y - 16)                        + 1.596 * (e.Cr - 128);
  double g = 1.164 * (e.Y - 16) - 0.391 * (e.Cb - 128) - 0.813 * (e.Cr - 128);
  double b = 1.164 * (e.Y - 16) + 2.018 * (e.Cb - 128);
  return static_cast<uint32_t>(e.T)      << PIXEL_ASHIFT
       | static_cast<uint32_t>(clamp(r)) << PIXEL_RSHIFT
       | static_cast<uint32_t>(clamp(g)) << PIXEL_GSHIFT
       | static_cast<uint32_t>(clamp(b)) << PIXEL_BSHIFT;
}

void CDVDInputStreamBluray::OverlayClose()
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  for(SPlane& plane : m_planes)
    plane.o.clear();
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->bForced = true;
  group->SetDiscMenu(true);
  group->SetOverlayContainerFlushable(false);
  NotifyPlayer(static_cast<void*>(&group), BD_EVENT_MENU_OVERLAY);
  m_hasOverlay = false;
#endif
}

void CDVDInputStreamBluray::OverlayInit(SPlane& plane, int w, int h)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  plane.o.clear();
  plane.w = w;
  plane.h = h;
#endif
}

void CDVDInputStreamBluray::OverlayClear(SPlane& plane, int x, int y, int w, int h)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  CRectInt ovr(x
          , y
          , x + w
          , y + h);

  /* fixup existing overlays */
  for(SOverlays::iterator it = plane.o.begin(); it != plane.o.end();)
  {
    CRectInt old((*it)->x
            , (*it)->y
            , (*it)->x + (*it)->width
            , (*it)->y + (*it)->height);

    std::vector<CRectInt> rem = old.SubtractRect(ovr);

    /* if no overlap we are done */
    if(rem.size() == 1 && !(rem[0] != old))
    {
      ++it;
      continue;
    }

    SOverlays add;
    for(std::vector<CRectInt>::iterator itr = rem.begin(); itr != rem.end(); ++itr)
    {
      SOverlay overlay =
          std::make_shared<CDVDOverlayImage>(*(*it), itr->x1, itr->y1, itr->Width(), itr->Height());
      add.push_back(overlay);
    }

    it = plane.o.erase(it);
    plane.o.insert(it, add.begin(), add.end());
  }
#endif
}

void CDVDInputStreamBluray::OverlayFlush(int64_t pts)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->bForced       = true;
  group->iPTSStartTime = static_cast<double>(pts);
  group->iPTSStopTime  = 0;
  group->SetDiscMenu(true);
  group->SetOverlayContainerFlushable(false);

  for(SPlane& plane : m_planes)
  {
    for(SOverlays::iterator it = plane.o.begin(); it != plane.o.end(); ++it)
      group->m_overlays.push_back(*it);
  }

  NotifyPlayer(static_cast<void*>(&group), BD_EVENT_MENU_OVERLAY);
  m_hasOverlay = true;
#endif
}

void CDVDInputStreamBluray::OverlayCallback(const BD_OVERLAY * const ov)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  if(ov == nullptr || ov->cmd == BD_OVERLAY_CLOSE)
  {
    OverlayClose();
    return;
  }

  if (ov->plane > 1)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - Ignoring overlay with multiple planes");
    return;
  }

  SPlane& plane(m_planes[ov->plane]);

  if (ov->cmd == BD_OVERLAY_CLEAR)
  {
    plane.o.clear();
    return;
  }

  if (ov->cmd == BD_OVERLAY_INIT)
  {
    OverlayInit(plane, ov->w, ov->h);
    return;
  }

  if (ov->cmd == BD_OVERLAY_DRAW || ov->cmd == BD_OVERLAY_WIPE)
    OverlayClear(plane, ov->x, ov->y, ov->w, ov->h);

  /* uncompress and draw bitmap */
  if (ov->img && ov->cmd == BD_OVERLAY_DRAW)
  {
    SOverlay overlay = std::make_shared<CDVDOverlayImage>();

    if (ov->palette)
    {
      overlay->palette.resize(256);

      for(unsigned i = 0; i < 256; i++)
        overlay->palette[i] = build_rgba(ov->palette[i]);
    }
    else
      overlay->palette.clear();

    const BD_PG_RLE_ELEM *rlep = ov->img;
    size_t bytes = ov->w * ov->h;
    overlay->pixels.resize(bytes);

    for (size_t i = 0; i < bytes; i += rlep->len, rlep++)
      memset(overlay->pixels.data() + i, rlep->color, rlep->len);

    overlay->linesize = ov->w;
    overlay->x = ov->x;
    overlay->y = ov->y;
    overlay->height = ov->h;
    overlay->width = ov->w;
    overlay->source_height = plane.h;
    overlay->source_width = plane.w;
    plane.o.push_back(overlay);
  }

  if (ov->cmd == BD_OVERLAY_FLUSH)
    OverlayFlush(ov->pts);
#endif
}

#ifdef HAVE_LIBBLURAY_BDJ
void CDVDInputStreamBluray::OverlayCallbackARGB(const struct bd_argb_overlay_s * const ov)
{
  if(ov == nullptr || ov->cmd == BD_ARGB_OVERLAY_CLOSE)
  {
    OverlayClose();
    return;
  }

  if (ov->plane > 1)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - Ignoring overlay with multiple planes");
    return;
  }

  SPlane& plane(m_planes[ov->plane]);

  if (ov->cmd == BD_ARGB_OVERLAY_INIT)
  {
    OverlayInit(plane, ov->w, ov->h);
    return;
  }

  if (ov->cmd == BD_ARGB_OVERLAY_DRAW)
    OverlayClear(plane, ov->x, ov->y, ov->w, ov->h);

  /* uncompress and draw bitmap */
  if (ov->argb && ov->cmd == BD_ARGB_OVERLAY_DRAW)
  {
    SOverlay overlay = std::make_shared<CDVDOverlayImage>();

    overlay->palette.clear();
    overlay->linesize = ov->w * 4;
    overlay->pixels.resize(static_cast<size_t>(overlay->linesize) * ov->h);

    // argb points into libbluray's full width image, so the last line's stride runs past its end
    for (int row = 0; row < ov->h; ++row)
      memcpy(overlay->pixels.data() + static_cast<size_t>(row) * overlay->linesize,
             ov->argb + static_cast<size_t>(row) * ov->stride, overlay->linesize);

    overlay->x = ov->x;
    overlay->y = ov->y;
    overlay->height = ov->h;
    overlay->width = ov->w;
    overlay->source_height = plane.h;
    overlay->source_width = plane.w;
    plane.o.push_back(overlay);
  }

  if(ov->cmd == BD_ARGB_OVERLAY_FLUSH)
    OverlayFlush(ov->pts);
}
#endif


int CDVDInputStreamBluray::GetTotalTime()
{
  if(m_titleInfo)
    return static_cast<int>(m_titleInfo->duration / 90);
  else
    return 0;
}

int CDVDInputStreamBluray::GetTime()
{
  return m_dispTimeBeforeRead;
}

bool CDVDInputStreamBluray::PosTime(int ms)
{
  if(bd_seek_time(m_bd, ms * 90) < 0)
    return false;

  m_clipStart.clear();
  // a held still belongs to the position the seek left
  if (m_event.event != BD_EVENT_NONE && m_event.event != BD_EVENT_STILL_TIME)
    ProcessEvent();
  while (bd_get_event(m_bd, &m_event))
    ProcessEvent();
  OpenClipSpan();

  return true;
}

int CDVDInputStreamBluray::GetChapterCount()
{
  if(m_titleInfo)
    return static_cast<int>(m_titleInfo->chapter_count);
  else
    return 0;
}

int CDVDInputStreamBluray::GetChapter()
{
  if(m_titleInfo)
    return static_cast<int>(bd_get_current_chapter(m_bd) + 1);
  else
    return 0;
}

void CDVDInputStreamBluray::GetChapterName(std::string& name, int ch)
{
  name.clear();

#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 5, 0))
  if (ch == -1 || ch > GetChapterCount())
    ch = GetChapter();
  if (ch < 1 || ch > GetChapterCount())
    return;

  if (m_titleInfo && m_titleInfo->chapters && m_titleInfo->chapters[ch - 1].chapter_name)
    name = m_titleInfo->chapters[ch - 1].chapter_name;
#endif
}

bool CDVDInputStreamBluray::SeekChapter(int ch)
{
  if(m_titleInfo && bd_seek_chapter(m_bd, ch-1) < 0)
    return false;

  m_clipStart.clear();
  // a held still belongs to the position the seek left
  if (m_event.event != BD_EVENT_NONE && m_event.event != BD_EVENT_STILL_TIME)
    ProcessEvent();
  while (bd_get_event(m_bd, &m_event))
    ProcessEvent();
  OpenClipSpan();

  return true;
}

std::chrono::milliseconds CDVDInputStreamBluray::GetChapterPos(int ch)
{
  if (ch == -1 || ch > GetChapterCount())
    ch = GetChapter();

  if (m_titleInfo && m_titleInfo->chapters)
    return std::chrono::milliseconds{m_titleInfo->chapters[ch - 1].start / 90};
  else
    return std::chrono::milliseconds{0};
}

int64_t CDVDInputStreamBluray::Seek(int64_t offset, int whence)
{
#if LIBBLURAY_BYTESEEK
  if(whence == SEEK_POSSIBLE)
    return 1;
  else if(whence == SEEK_CUR)
  {
    if(offset == 0)
      return bd_tell(m_bd);
    else
      offset += bd_tell(m_bd);
  }
  else if(whence == SEEK_END)
    offset += bd_get_title_size(m_bd);
  else if(whence != SEEK_SET)
    return -1;

  int64_t pos = bd_seek(m_bd, offset);
  if(pos < 0)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Seek - seek to {}, failed with {}", offset, pos);
    return -1;
  }

  if(pos != offset)
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray::Seek - seek to {}, ended at {}", offset, pos);

  return offset;
#else
  if (whence == DVDSTREAM_SEEK_POSSIBLE)
    return 0;
  return -1;
#endif
}

int64_t CDVDInputStreamBluray::GetLength()
{
  return static_cast<int64_t>(bd_get_title_size(m_bd));
}

static bool find_stream(int pid, BLURAY_STREAM_INFO *info, int count, std::string &language)
{
  int i=0;
  for(;i<count;i++,info++)
  {
    if(info->pid == static_cast<uint16_t>(pid))
      break;
  }
  if(i==count)
    return false;
  language = reinterpret_cast<char*>(info->lang);
  return true;
}

static bool is_first_stream(int pid, const BLURAY_STREAM_INFO* info, int count)
{
  return count > 0 && info[0].pid == static_cast<uint16_t>(pid);
}

bool CDVDInputStreamBluray::GetPlaylistStreamLanguage(int pid, std::string& language) const
{
  if (pid == HDMV_PID_VIDEO)
    return find_stream(pid, m_clip->video_streams, m_clip->video_stream_count, language);
  if (HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST)
    return find_stream(pid, m_clip->audio_streams, m_clip->audio_stream_count, language);
  if ((HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
      (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST))
    return find_stream(pid, m_clip->pg_streams, m_clip->pg_stream_count, language);
  if (HDMV_PID_IG_FIRST <= pid && pid <= HDMV_PID_IG_LAST)
    return find_stream(pid, m_clip->ig_streams, m_clip->ig_stream_count, language);

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::GetStreamInfo - unhandled pid {}", pid);
  return false;
}

bool CDVDInputStreamBluray::GetClipStreamLanguage(int pid, std::string& language) const
{
  if (!m_clipInfo)
    return false;

  const CLPI_PROG_INFO& programs{m_clipInfo->program};
  for (unsigned int i = 0; i < programs.num_prog; ++i)
  {
    const CLPI_PROG& program{programs.progs[i]};
    for (unsigned int j = 0; j < program.num_streams; ++j)
    {
      const CLPI_PROG_STREAM& stream{program.streams[j]};
      if (stream.pid != static_cast<uint16_t>(pid))
        continue;

      // The language is three characters, and absent for a stream that has none (video)
      if (stream.lang[0] == 0)
        return false;

      language = std::string(stream.lang, strnlen(stream.lang, sizeof(stream.lang)));
      return true;
    }
  }

  return false;
}

void CDVDInputStreamBluray::GetStreamInfo(int pid, std::string &language)
{
  if(!m_titleInfo || !m_clip)
    return;

  if (GetPlaylistStreamLanguage(pid, language))
    return;

  // The demuxer drops the audio and subtitle streams the playlist does not present (see
  // IsPresentedStream), so this names the others its clip carries, eg. secondary audio or a stream
  // only another play item presents.
  if (!GetClipStreamLanguage(pid, language))
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::GetStreamInfo - no language for pid {} in the playlist or "
              "its clip",
              pid);
}

bool CDVDInputStreamBluray::IsDefaultStream(int pid) const
{
  if (!m_titleInfo || !m_clip)
    return false;

  // The clip's stream number table lists the primary streams in stream number order, and a player
  // starts with audio stream number 1 (PSR1) and presentation graphic stream number 1 (PSR2), so
  // the first entry of each is the disc's default.
  if (HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST)
    return is_first_stream(pid, m_clip->audio_streams, m_clip->audio_stream_count);
  if ((HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
      (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST))
    return is_first_stream(pid, m_clip->pg_streams, m_clip->pg_stream_count);

  return false;
}

std::optional<CDVDInputStreamBluray::ClipTime> CDVDInputStreamBluray::GetClipTime(
    uint64_t readPos) const
{
  const auto it = std::ranges::upper_bound(m_clipSpans, readPos, {}, &ClipSpan::readPos);
  if (it == m_clipSpans.begin())
    return {};

  return std::prev(it)->time;
}

void CDVDInputStreamBluray::OpenClipSpan()
{
  if (m_navmode)
    return;

  ClipSpan span{m_readPos};
  if (m_clip)
    span.time = ClipTime{m_clip->in_time, m_clip->start_time};
  m_clipSpans.push_back(span);
}

static unsigned int stream_number(int pid, const BLURAY_STREAM_INFO* info, int count)
{
  for (int i = 0; i < count; ++i)
  {
    if (info[i].pid == static_cast<uint16_t>(pid))
      return i + 1;
  }
  return 0;
}

bool CDVDInputStreamBluray::IsPresentedStream(int pid) const
{
  return !m_titleInfo || IsPresentedStream(*m_titleInfo, pid);
}

bool CDVDInputStreamBluray::IsPresentedStream(const BLURAY_TITLE_INFO& title, int pid)
{
  const bool audio{HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST};
  const bool pg{(HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
                (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST)};
  // Not secondary audio, commonly the commentary of a picture-in-picture playlist sharing the clip,
  // which the library does not offer beside a feature, nor text subtitles, played from a sub path
  if (!audio && !pg)
    return true;

  // As in the library, a playlist whose longest play item has no stream number table presents what
  // its clip carries (see CStreamParser), the play item times read as the library reads them, each
  // truncated to milliseconds (see CMPLSParser)
  const std::span<const BLURAY_CLIP_INFO> clips{title.clips, title.clip_count};
  const auto longest{std::ranges::max_element(clips, {}, [](const BLURAY_CLIP_INFO& clip)
                                              { return clip.out_time / 90 - clip.in_time / 90; })};
  if (longest == clips.end() || (longest->video_stream_count == 0 &&
                                 longest->audio_stream_count == 0 && longest->pg_stream_count == 0))
    return true;

  // Any play item of the playlist, as a seamless connection to the next does not reopen the
  // demuxer, and as the library records the streams the playlist presents
  return std::ranges::any_of(
      clips,
      [audio, pid](const BLURAY_CLIP_INFO& clip)
      {
        return audio ? stream_number(pid, clip.audio_streams, clip.audio_stream_count) != 0
                     : stream_number(pid, clip.pg_streams, clip.pg_stream_count) != 0;
      });
}

bool CDVDInputStreamBluray::CanSelectStream() const
{
  // libbluray already plays the play item of a held event, which m_clip does not describe yet
  return m_bd && m_navmode && m_titleInfo && m_clip && m_hold != HOLD_HELD &&
         m_event.event == BD_EVENT_NONE;
}

bool CDVDInputStreamBluray::SetActiveAudioStream(int pid)
{
  if (!CanSelectStream())
    return false;

  const unsigned int number{stream_number(pid, m_clip->audio_streams, m_clip->audio_stream_count)};
  if (number == 0)
    return false;

  // returns an int only since libbluray 1.4.1, and 0 also when nothing changed
  bd_select_stream(m_bd, BLURAY_AUDIO_STREAM, number, 1);
  return true;
}

bool CDVDInputStreamBluray::SetActiveSubtitleStream(int pid, bool visible)
{
  if (!CanSelectStream())
    return false;

  const unsigned int number{stream_number(pid, m_clip->pg_streams, m_clip->pg_stream_count)};
  if (number == 0)
    return false;

  bd_select_stream(m_bd, BLURAY_PG_TEXTST_STREAM, number, visible);
  m_pgStreamNumber = number;
  return true;
}

void CDVDInputStreamBluray::SetSubtitleVisible(bool visible)
{
  if (!CanSelectStream() || m_pgStreamNumber == 0 ||
      m_pgStreamNumber > static_cast<uint32_t>(m_clip->pg_stream_count))
    return;

  bd_select_stream(m_bd, BLURAY_PG_TEXTST_STREAM, m_pgStreamNumber, visible);
}

CDVDInputStream::ENextStream CDVDInputStreamBluray::NextStream()
{
  if (!m_navmode || m_aborted || m_hold == HOLD_ERROR || HasGivenUpReading())
    return NEXTSTREAM_NONE;

  /* process any current event */
  bool seek = m_event.event == BD_EVENT_SEEK;
  bool playlist = m_event.event == BD_EVENT_PLAYLIST;
  ProcessEvent();

  /* process all queued up events */
  while(bd_get_event(m_bd, &m_event))
  {
    seek |= m_event.event == BD_EVENT_SEEK;
    playlist |= m_event.event == BD_EVENT_PLAYLIST;
    ProcessEvent();
  }

  // A jump within the playlist can be reported behind the event that held the stream, e.g. a
  // play item change. A new playlist also starts with a seek, and a jump to another playlist
  // is left as before.
  if (seek && !playlist && !m_seekFlushed && !m_readToEnd)
    m_player->OnDiscNavResult(nullptr, BD_EVENT_SEEK);
  m_seekFlushed = false;
  if (seek)
    m_readToEnd = false;

  // The last read error can be queued with the events of a clip boundary
  if (HasGivenUpReading())
    return NEXTSTREAM_NONE;

  if(m_hold == HOLD_STILL)
    return NEXTSTREAM_RETRY;

  m_hold = HOLD_DATA;
  return NEXTSTREAM_OPEN;
}

void CDVDInputStreamBluray::UserInput(bd_vk_key_e vk)
{
  if(m_bd == nullptr || !m_navmode)
    return;

  int ret = bd_user_input(m_bd, -1, vk);
  if (ret < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::UserInput - user input failed");
  }
  else
  {
    // an event the input stream still holds for the player came first
    if (m_event.event != BD_EVENT_NONE)
      ProcessEvent();
    /* process all queued up events */
    while (bd_get_event(m_bd, &m_event))
      ProcessEvent();
  }
}

bool CDVDInputStreamBluray::MouseMove(const CPoint &point)
{
  if (m_bd == nullptr || !m_navmode)
    return false;

  // Disable mouse selection for BD-J menus, since it's not implemented in libbluray as of version 1.0.2
  if (m_title && m_title->bdj == 1)
    return false;

  if (bd_mouse_select(m_bd, -1, static_cast<uint16_t>(point.x), static_cast<uint16_t>(point.y)) < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseMove - mouse select failed");
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::MouseClick(const CPoint &point)
{
  if (m_bd == nullptr || !m_navmode)
    return false;

  // Disable mouse selection for BD-J menus, since it's not implemented in libbluray as of version 1.0.2
  if (m_title && m_title->bdj == 1)
    return false;

  if (bd_mouse_select(m_bd, -1, static_cast<uint16_t>(point.x), static_cast<uint16_t>(point.y)) < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseClick - mouse select failed");
    return false;
  }

  if (bd_user_input(m_bd, -1, BD_VK_MOUSE_ACTIVATE) >= 0)
    return true;

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseClick - mouse click (user input) failed");
  return false;
}

bool CDVDInputStreamBluray::OnMenu()
{
  if(m_bd == nullptr || !m_navmode)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - navigation mode not enabled");
    return false;
  }

  // we can not use this event to track a possible popup menu state since bd-j blu-rays can
  // toggle the popup menu on their own without firing this event, and if they do this, our
  // internal tracking state would be wrong. So just process and return.
  if(bd_user_input(m_bd, -1, BD_VK_POPUP) >= 0)
  {
    return true;
  }

  // A disc that lists no titles, such as a copy of the movie alone, has no menu to show, and
  // calling its top menu can end playback
  const BLURAY_DISC_INFO* discInfo{bd_get_disc_info(m_bd)};
  if (discInfo && discInfo->num_titles == 0)
  {
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::OnMenu - popup failed, and the disc lists no titles");
    return false;
  }

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - popup failed, trying root");

  if (bd_user_input(m_bd, -1, BD_VK_ROOT_MENU) >= 0)
  {
    return true;
  }

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - root failed, trying explicit");
  if (bd_menu_call(m_bd, -1) <= 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::OnMenu - root failed");
    return false;
  }
  return true;
}

bool CDVDInputStreamBluray::IsInMenu()
{
  if(m_bd == nullptr || !m_navmode)
    return false;

  // since there is no way to tell in a BD-J blu-ray when a popup menu actually is visible,
  // we have to assume that the blu-ray is in menu/navigation mode when there is an overlay
  // on screen, even if it might be invisible (which is impossible to detect)
  if(m_menu || m_hasOverlay)
    return true;
  return false;
}

void CDVDInputStreamBluray::SkipStill()
{
  if(m_bd == nullptr || !m_navmode)
    return;

  if ( m_hold == HOLD_STILL)
  {
    m_hold = HOLD_HELD;
    bd_read_skip_still(m_bd);

    /* process all queued up events */
    while (bd_get_event(m_bd, &m_event))
      ProcessEvent();
  }
}

bool CDVDInputStreamBluray::CanSeek()
{
  return !IsInMenu() || !m_isInMainMenu;
}

MenuType CDVDInputStreamBluray::GetSupportedMenuType()
{
  if (m_navmode)
  {
    return MenuType::NATIVE;
  }
  return MenuType::NONE;
}

void CDVDInputStreamBluray::SetupPlayerSettings()
{
  int region = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_BLURAY_PLAYERREGION);
  if ( region != BLURAY_REGION_A
    && region != BLURAY_REGION_B
    && region != BLURAY_REGION_C)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray::Open - Blu-ray region must be set in setting, assuming region A");
    region = BLURAY_REGION_A;
  }
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_REGION_CODE, static_cast<uint32_t>(region));
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PARENTAL, 99);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_3D_CAP, 0xffffffff);
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 0, 2)) && \
    (BLURAY_VERSION < BLURAY_VERSION_CODE(1, 1, 0))
  // libbluray 1.0.2 does not switch a UHD disc to the UHD profile itself
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_6_v3_1);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_UHD_CAP, 0xffffffff);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_UHD_DISPLAY_CAP, 0xffffffff);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_HDR_PREFERENCE, 0xffffffff);
#else
  // A 3D player, whose display is left 2D, so that a 3D disc plays in 2D. From 1.1.0 libbluray
  // switches a UHD disc to the UHD profile itself.
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_5_v2_4);
#endif

  const std::string audioLang{KODI::LANGUAGE::CLanguage::GetInstance().Audio().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_AUDIO_LANG, audioLang.c_str());

  const std::string subtitleLang{KODI::LANGUAGE::CLanguage::GetInstance().Subtitle().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_PG_LANG, subtitleLang.c_str());

  const std::string menuLang{KODI::LANGUAGE::CLanguage::GetInstance().UI().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_MENU_LANG, menuLang.c_str());

  const std::string countryCode{CServiceBroker::GetResourcesComponent()
                                    .GetLangInfo()
                                    .GetRegionTerritory()
                                    .AsIso3166_1Alpha2()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_COUNTRY_CODE, countryCode.c_str());

#ifdef HAVE_LIBBLURAY_BDJ
  std::string cacheDir = CSpecialProtocol::TranslatePath("special://userdata/cache/bluray/cache");
  std::string persistentDir = CSpecialProtocol::TranslatePath("special://userdata/cache/bluray/persistent");
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_PERSISTENT_ROOT, persistentDir.c_str());
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_CACHE_ROOT, cacheDir.c_str());
#endif
}

bool CDVDInputStreamBluray::OpenStream(CFileItem &item)
{
  m_pstream = std::make_unique<CDVDInputStreamFile>(
      item, XFILE::READ_TRUNCATED | XFILE::READ_BITRATE | XFILE::READ_NO_CACHE);

  if (!m_pstream->Open())
  {
    CLog::Log(LOGERROR, "Error opening image file {}", CURL::GetRedacted(item.GetPath()));
    Close();
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::GetState(std::string& xmlstate)
{
  if (!m_bd || !m_titleInfo)
  {
    return false;
  }

  BlurayState blurayState;
  blurayState.playlistId = m_titleInfo->playlist;

  if (!m_blurayStateSerializer.BlurayStateToXML(xmlstate, blurayState))
  {
    CLog::LogF(LOGWARNING, "Failed to serialize Bluray state");
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::SetState(const std::string& xmlstate)
{
  if (!m_bd)
    return false;

  BlurayState blurayState;
  if (!m_blurayStateSerializer.XMLToBlurayState(blurayState, xmlstate))
  {
    CLog::LogF(LOGWARNING, "Failed to deserialize Bluray state");
    return false;
  }

  m_titleInfo = bd_get_playlist_info(m_bd, blurayState.playlistId, 0);
  if (!m_titleInfo)
  {
    CLog::LogF(LOGERROR, "Open - failed to get title info");
    return false;
  }

  if (!bd_select_playlist(m_bd, m_titleInfo->playlist))
  {
    CLog::LogF(LOGERROR, "Open - failed to select playlist {}", m_titleInfo->idx);
    return false;
  }

  return true;
}

void CDVDInputStreamBluray::SaveCurrentState(const CStreamDetails& details)
{
  std::unique_lock lock(m_statesLock);

  if (!m_titleInfo)
    return;

  // libbluray reports a menu only when it opens or closes, so a playlist that follows one with a
  // menu open, and loads its own menu graphics at once, reports nothing
  if (m_menu && !m_popupMenu && !m_menuPlaylist)
    MarkMenuPlaylist();

  // Details for this playlist
  SavePlaylistDetails(m_playedPlaylists, m_startWatchTime,
                      {.playlist = static_cast<int>(m_titleInfo->playlist),
                       .inMenu = m_isInMainMenu || m_menuPlaylist,
                       .duration = std::chrono::milliseconds(GetTotalTime()),
                       .details = details});

  // Reset watch timer for next playlist
  m_startWatchTime = std::chrono::steady_clock::now();
}

CDVDInputStream::UpdateState CDVDInputStreamBluray::UpdateItemFromSavedStates(CFileItem& item,
                                                                              double time,
                                                                              bool& closed)
{
  std::unique_lock lock(m_statesLock);

  // First add current state to the list of playlist states
  if (item.HasVideoInfoTag())
    SaveCurrentState(item.GetVideoInfoTag()->m_streamDetails);

  // Without a menu to have gone back to, nothing has played at the start (eg. stopped while opening)
  if (!m_navmode && time < 1.0)
    return UpdateState::NOT_PLAYED;

  // A playlist that is the item itself (eg. a short episode or extra) is what played, however short.
  // One picked from the disc for the item is not, as it could be a trailer picked for a movie. That
  // is saved as the movie's file, so a library movie is not either.
  const std::string path{item.GetDynPath()};
  const bool isMovie{item.HasVideoInfoTag() &&
                     item.GetVideoInfoTag()->GetMediaType() == MEDIA::TYPE::MOVIE};
  const bool isOwnPlaylist{!isMovie && URIUtils::HasExtension(path, ".mpls") &&
                           item.GetProperty(ITEM::PROPERTY::UNRESOLVED_PATH).asString(path) ==
                               path};

  return UpdateItemFromPlaylistDetails(DVDSTREAM_TYPE_BLURAY, m_playedPlaylists, item, time, closed,
                                       isOwnPlaylist ? 0min : MIN_PLAYLIST_DURATION);
}

void CDVDInputStreamBluray::UpdateStack(CFileItem& item)
{
  return UpdateStackItem(item,
                         m_titleInfo ? std::chrono::milliseconds(m_titleInfo->duration / 90) : 0ms);
}
