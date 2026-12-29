/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BlurayStateSerializer.h"
#include "DVDInputStream.h"
#include "threads/CriticalSection.h"
#if defined(HAS_UDFREAD)
#include "filesystem/UDFContext.h"
#endif

#include <chrono>
#include <list>
#include <memory>
#include <optional>
#include <string>

extern "C"
{
#include <libbluray/bluray.h>
#include <libbluray/bluray-version.h>
#include <libbluray/keys.h>
#include <libbluray/overlay.h>
#include <libbluray/player_settings.h>
#include "DVDInputStreamFile.h"
}

#define MAX_PLAYLIST_ID 99999
#define MAX_CLIP_ID 99999
#define BD_EVENT_MENU_OVERLAY -1
#define BD_EVENT_MENU_ERROR   -2
#define BD_EVENT_ENC_ERROR    -3

#define HDMV_PID_VIDEO            0x1011
#define HDMV_PID_AUDIO_FIRST      0x1100
#define HDMV_PID_AUDIO_LAST       0x111f
#define HDMV_PID_PG_FIRST         0x1200
#define HDMV_PID_PG_LAST          0x121f
#define HDMV_PID_PG_HDR_FIRST     0x12a0
#define HDMV_PID_PG_HDR_LAST      0x12bf
#define HDMV_PID_IG_FIRST         0x1400
#define HDMV_PID_IG_LAST          0x141f

class CDVDOverlayImage;
class IVideoPlayer;

class CDVDInputStreamBluray
  : public CDVDInputStream
  , public CDVDInputStream::IDisplayTime
  , public CDVDInputStream::IChapter
  , public CDVDInputStream::IPosTime
  , public CDVDInputStream::IMenus
{
public:
  CDVDInputStreamBluray() = delete;
  CDVDInputStreamBluray(IVideoPlayer* player, const CFileItem& fileitem);
  ~CDVDInputStreamBluray() override;
  bool Open() override;
  void Close() override;
  int Read(uint8_t* buf, int buf_size) override;
  int ReadBlocks(uint8_t* buf, int lba, int num_blocks);
  int64_t Seek(int64_t offset, int whence) override;
  bool IsEOF() override;
  int64_t GetLength() override;
  int GetBlockSize() override { return 6144; }
  ENextStream NextStream() override;


  /* IMenus */
  CDVDInputStream::IMenus* GetIMenus() override { return this; }
  void ActivateButton() override { UserInput(BD_VK_ENTER); }
  void SelectButton(int iButton) override
  {
    if(iButton < 10)
      UserInput((bd_vk_key_e)(BD_VK_0 + iButton));
  }
  int  GetCurrentButton() override { return 0; }
  int  GetTotalButtons() override { return 0; }
  void OnUp() override  { UserInput(BD_VK_UP); }
  void OnDown() override  { UserInput(BD_VK_DOWN); }
  void OnLeft() override { UserInput(BD_VK_LEFT); }
  void OnRight() override { UserInput(BD_VK_RIGHT); }

  /*! \brief Open the Menu
  * \return true if the menu is successfully opened, false otherwise
  */
  bool OnMenu() override;
  void OnBack() override
  {
    if(IsInMenu())
      OnMenu();
  }
  void OnNext() override {}
  void OnPrevious() override {}

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  MenuType GetSupportedMenuType() override;

  bool IsInMenu() override;
  bool OnMouseMove(const CPoint &point) override  { return MouseMove(point); }
  bool OnMouseClick(const CPoint &point) override { return MouseClick(point); }
  void SkipStill() override;
  bool GetState(std::string& xmlstate) override;
  bool SetState(const std::string& xmlstate) override;
  bool CanSeek() override;


  void UserInput(bd_vk_key_e vk);
  bool MouseMove(const CPoint &point);
  bool MouseClick(const CPoint &point);

  int GetChapter() override;
  int GetChapterCount() override;
  void GetChapterName(std::string& name, int ch = -1) override;
  std::chrono::milliseconds GetChapterPos(int ch) override;
  bool SeekChapter(int ch) override;

  CDVDInputStream::IDisplayTime* GetIDisplayTime() override { return this; }
  int GetTotalTime() override;
  int GetTime() override;

  CDVDInputStream::IPosTime* GetIPosTime() override { return this; }
  bool PosTime(int ms) override;

  void GetStreamInfo(int pid, std::string &language);

  /*!
   * \brief Check whether a stream is the default of the playlist being played, ie. audio stream
   *        number 1 or presentation graphic stream number 1 of the current clip.
   * \param pid The packet identifier of the stream
   * \return True if the stream is the default audio or subtitle stream, false otherwise
   */
  bool IsDefaultStream(int pid) const;

  /*!
   * \brief Check whether the playlist being played presents a stream, ie. whether the stream
   *        number table of any of its play items lists it.
   * \param pid The packet identifier of the stream
   * \return False for an audio or subtitle stream the playlist does not present, true otherwise
   */
  bool IsPresentedStream(int pid) const;

  /*!
   * \brief Check whether a playlist presents a stream (see IsPresentedStream(int)). A playlist
   *        whose longest play item has no stream number table presents every stream its clip
   *        carries.
   * \param title The playlist
   * \param pid The packet identifier of the stream
   * \return False for an audio or subtitle stream the playlist does not present, true otherwise
   */
  static bool IsPresentedStream(const BLURAY_TITLE_INFO& title, int pid);

  struct ClipTime
  {
    uint64_t inTime{0};
    uint64_t startTime{0};
  };

  uint64_t GetReadPos() const { return m_readPos; }

  /*!
   * \brief Get the in time and start time (90 kHz) of the clip a byte was read from.
   * \param readPos The position of the byte in the bytes Read returned since Open
   * \return The clip time, or nothing without a clip and in navigation mode
   */
  std::optional<ClipTime> GetClipTime(uint64_t readPos) const;

  //! hand the clip start held at a join to the demuxer opened after it
  void ReleaseClipStart() { m_clipStartHeld = false; }
  bool IsClipStartHeld() const { return !m_navmode && m_clipStartHeld && !m_clipStart.empty(); }

  /*!
   * \brief Select an audio stream of the current play item in libbluray in navigation mode, so
   *        that the disc program and later play items keep it.
   * \param pid The packet identifier of the stream
   * \return True if the play item presents the stream, false otherwise or while an event is held
   */
  bool SetActiveAudioStream(int pid);

  /*!
   * \brief Select a subtitle stream of the current play item in libbluray in navigation mode, so
   *        that the disc program and later play items keep it.
   * \param pid The packet identifier of the stream
   * \param visible Whether the subtitle stream is shown
   * \return True if the play item presents the stream, false otherwise or while an event is held
   */
  bool SetActiveSubtitleStream(int pid, bool visible);

  //! show or hide the presentation graphic stream libbluray last reported, in navigation mode
  void SetSubtitleVisible(bool visible);

  void OverlayCallback(const BD_OVERLAY * const);
#ifdef HAVE_LIBBLURAY_BDJ
  void OverlayCallbackARGB(const struct bd_argb_overlay_s * const);
#endif

  BLURAY_TITLE_INFO* GetTitleFromState(const std::string& xmlstate);
  BLURAY_TITLE_INFO* GetTitleLongest();
  BLURAY_TITLE_INFO* GetTitleFile(const std::string& name);

  void ProcessEvent();
  void NotifyPlayer(void* data, int event);

  void SaveCurrentState(const CStreamDetails& details) override;
  UpdateState UpdateItemFromSavedStates(CFileItem& item, double time, bool& closed) override;
  void UpdateStack(CFileItem& item) override;

protected:
  struct SPlane;

  void OverlayFlush(int64_t pts);
  void OverlayClose();
  static void OverlayClear(SPlane& plane, int x, int y, int w, int h);
  static void OverlayInit (SPlane& plane, int w, int h);

  IVideoPlayer* m_player = nullptr;
  BLURAY* m_bd = nullptr;
  const BLURAY_TITLE* m_title = nullptr;
  BLURAY_TITLE_INFO* m_titleInfo = nullptr;
  uint32_t m_playlist = MAX_PLAYLIST_ID + 1;
  BLURAY_CLIP_INFO* m_clip = nullptr;

  //! The clip information of the play item being played, ie. every stream its m2ts carries (see
  //! GetStreamInfo). Owned, and only valid while m_clip refers to the same play item.
  struct clpi_cl* m_clipInfo = nullptr;
  uint32_t m_angle = 0;
  bool m_menu = false;
  bool m_isInMainMenu = false;
  //! The loaded menu is a pop-up menu. libbluray reports this only when it changes, also across
  //! playlists.
  bool m_popupMenu = false;
  //! The playlist counts as a menu in any title: it has shown an HDMV menu other than its pop-up,
  //! and the disc hadn't so far played a possible main title without any menu
  bool m_menuPlaylist = false;
  bool m_hasOverlay = false;
  bool m_navmode = false;
  int m_dispTimeBeforeRead = 0;

  typedef std::shared_ptr<CDVDOverlayImage> SOverlay;
  typedef std::list<SOverlay> SOverlays;

  struct SPlane
  {
    SOverlays o;
    int w = 0;
    int h = 0;
  };

  SPlane m_planes[2];
  enum EHoldState
  {
    HOLD_NONE = 0,
    HOLD_HELD,
    HOLD_DATA,
    HOLD_STILL,
    HOLD_ERROR,
  } m_hold = HOLD_NONE;
  //! Units libbluray has failed to read since it last returned data
  unsigned int m_readErrors = 0;
  bool m_seekFlushed = false;
  //! The playlist was read to its end, so a jump has nothing of it left to skip
  bool m_readToEnd = false;
  BD_EVENT m_event;
#ifdef HAVE_LIBBLURAY_BDJ
  struct bd_argb_buffer_s m_argb;
#endif

  private:
    bool OpenStream(CFileItem &item);
    void SetupPlayerSettings();
    void FreeTitleInfo();
    void FreeClipInfo();
    void HoldClipStart(const uint8_t* buf, int size);
    void DropClipStartOnJump();

    /*!
     * \brief Whether so many reads in a row have failed that the disc is taken to have gone.
     * Only a successful read clears it, so no read is attempted once it is true.
     */
    bool HasGivenUpReading() const;

    /*!
     * \brief Read the clip information of a play item of the playlist being played.
     * \param playItem The index of the play item, as BD_EVENT_PLAYITEM reports it
     */
    void UpdateClipInfo(unsigned int playItem);

    /*!
     * \brief Find the language of a stream in the stream number table of the current play item.
     * \param pid The packet identifier of the stream
     * \param language Filled in with the language of the stream, if it is found
     * \return True if the playlist presents the stream, false otherwise
     */
    bool GetPlaylistStreamLanguage(int pid, std::string& language) const;

    /*!
     * \brief Find the language of a stream in the clip information of the current play item.
     * \param pid The packet identifier of the stream
     * \param language Filled in with the language of the stream, if it is found
     * \return True if the clip carries the stream, false otherwise
     */
    bool GetClipStreamLanguage(int pid, std::string& language) const;
    void OpenClipSpan();
    bool CanSelectStream() const;
    //! Count the playlist as a menu, as it shows a menu other than its pop-up, unless the disc has
    //! so far played a possible main title and no menu
    void MarkMenuPlaylist();

    std::unique_ptr<CDVDInputStreamFile> m_pstream;
    std::string m_rootPath;

#if defined(HAS_UDFREAD)
    // Keeps a disc image's UDF volume mounted for as long as the disc is open
    std::optional<XFILE::CUDFMount> m_udfMount;
#endif

    /*! Bluray state serializer handler */
    CBlurayStateSerializer m_blurayStateSerializer;

    /* used during bd_open_stream read block*/
    CCriticalSection m_readBlocksLock;

    std::chrono::steady_clock::time_point m_startWatchTime{};
    std::vector<PlaylistInformation> m_playedPlaylists;
    CCriticalSection m_statesLock;

    struct ClipSpan
    {
      uint64_t readPos{0};
      std::optional<ClipTime> time{};
    };

    uint64_t m_readPos{0};
    std::vector<ClipSpan> m_clipSpans;
    std::vector<uint8_t> m_clipStart;
    size_t m_clipStartOffset{0};
    bool m_clipStartHeld{false};
    uint64_t m_clipStartEnd{0};
    uint32_t m_pgStreamNumber{0};
};
