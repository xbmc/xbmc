/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "SeekHandler.h"
#include "application/IApplicationComponent.h"
#include "cores/IPlayer.h"
#include "cores/MenuType.h"
#include "playlists/PlayListTypes.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CAction;
class CPlayerCoreFactory;
class CPlayerOptions;
class CStreamDetails;

struct AudioStreamInfo;
struct VideoStreamInfo;
struct SubtitleStreamInfo;
struct TextCacheStruct_t;

namespace KODI::WEB
{
struct WebMediaState;
}

class CApplicationPlayer : public IApplicationComponent
{
public:
  CApplicationPlayer() = default;

  // player management
  void ClosePlayer();
  void ResetPlayer();
  std::string GetCurrentPlayer() const;
  float GetPlaySpeed() const;
  float GetPlayTempo() const;
  bool HasPlayer() const;
  bool OpenFile(const CFileItem& item, const CPlayerOptions& options,
                const CPlayerCoreFactory &factory,
                const std::string &playerName, IPlayerCallback& callback);
  void OpenNext(const CPlayerCoreFactory &factory);
  /*!
   \brief Whether a file waits to be opened once the playing one is closed.
   */
  bool HasNextItem() const { return m_nextItem.pItem != nullptr; }
  bool HasNextVideo() const;
  void SetPlaySpeed(float speed);
  void SetTempo(float tempo);
  void FrameAdvance(int frames);

  void FrameMove();
  void Render(bool clear, uint32_t alpha = 255, bool gui = true);
  bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result);
  void FlushRenderer();
  void SetRenderViewMode(int mode, float par, float shift, bool stretch);
  float GetRenderAspectRatio() const;
  bool GetRects(CRect& source, CRect& dest, CRect& view) const;
  unsigned int GetOrientation() const;
  void TriggerUpdateResolution();
  bool IsRenderingVideo() const;
  bool IsRenderingGuiLayer() const;
  bool IsRenderingVideoLayer() const;
  bool HasVisibleOverlay() const;
  bool Supports(EINTERLACEMETHOD method) const;
  EINTERLACEMETHOD GetDeinterlacingMethodDefault() const;
  bool Supports(ESCALINGMETHOD method) const;
  bool Supports(ERENDERFEATURE feature) const;
  bool IsExternalPlaying() const;
  bool IsRemotePlaying() const;
  bool IsWebPlaying() const;

  //! What the media of the web player's page hold, for the features that present a web app by its
  //! page; nothing while no web player plays.
  std::optional<KODI::WEB::WebMediaState> GetWebPageMedia() const;

  //! The web player's page shows its video on Kodi's video layer, where video controls show it.
  bool IsShowingWebPageVideo() const;

  //! Sends the web player's page its play/pause key, as JSON-RPC's Player.PlayPause does.
  static void SendWebPagePlayPause();

  //! What SetWebPagePlaying() did.
  enum class WebPageKey
  {
    NONE, //!< no web player plays
    SENT, //!< the key went, as the page's media play other than asked
    KEPT, //!< no key went, as the page's media play as asked
  };

  //! What SetWebPagePlaying() does for the web player's \p page and the request \p playing.
  static WebPageKey WebPageKeyFor(const std::optional<KODI::WEB::WebMediaState>& page,
                                  bool playing);

  //! Sends the web player's page its play/pause key if the page's media play other than
  //! \p playing asks; runs on the application thread.
  WebPageKey SetWebPagePlaying(bool playing);

  //! Ask the engine of the web player's page to pause or resume its media, on the application
  //! thread; false while no web player plays or if its engine has no such request. Advisory: the
  //! effect shows only in GetWebPageMedia().
  bool RequestWebPagePaused(bool paused);

  /*!
   * \brief Get the name of the player in use
   * \return the player name if a player is active, otherwise it returns an empty string
   */
  std::string GetName() const;

  // proxy calls
  void AddSubtitle(const std::string& strSubPath);
  bool CanPause() const;
  bool CanSeek() const;
  int GetAudioDelay() const;
  void GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const;
  int GetAudioStream();
  int GetAudioStreamCount() const;
  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const;
  std::vector<std::chrono::milliseconds> GetBookmarks() const;
  int GetCacheLevel() const;
  float GetCachePercentage() const;
  int GetChapterCount() const;
  int GetChapter() const;
  void GetChapterName(std::string& strChapterName, int chapterIdx = -1) const;
  int64_t GetChapterPos(int chapterIdx = -1) const;
  float GetPercentage() const;
  std::string GetPlayerState();
  KODI::PLAYLIST::Id GetPreferredPlaylist() const;
  //! The playlist of a player that plays video, or else audio, as GetPreferredPlaylist() names it
  static KODI::PLAYLIST::Id PreferredPlaylistOf(bool video, bool audio);
  int GetSubtitleDelay() const;
  int GetSubtitle();
  void GetSubtitleCapabilities(std::vector<IPlayerSubtitleCaps>& caps) const;
  int GetSubtitleCount() const;
  void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const;
  bool GetSubtitleVisible() const;
  bool HasTeletextCache() const;
  std::shared_ptr<TextCacheStruct_t> GetTeletextCache();
  int64_t GetTime() const;
  int64_t GetMinTime() const;
  int64_t GetMaxTime() const;
  time_t GetStartTime() const;
  int64_t GetTotalTime() const;
  int GetVideoStream();
  int GetVideoStreamCount() const;
  void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const;
  int GetWaitingForAudioRemaining() const;
  int GetPrograms(std::vector<ProgramInfo>& programs);
  void SetProgram(int progId);
  int GetProgramsCount() const;
  bool HasAudio() const;

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  MenuType GetSupportedMenuType() const;

  bool HasVideo() const;
  bool HasGame() const;
  bool HasRDS() const;
  bool IsCaching() const;
  bool IsInMenu() const;
  bool IsPaused() const;
  bool IsPausedPlayback() const;
  bool IsPassthrough() const;
  bool IsPlaying() const;
  bool IsPlayingAudio() const;
  bool IsPlayingVideo() const;
  bool IsPlayingGame() const;
  bool IsPlayingRDS() const;
  bool IsLiveStream() const;
  bool IsStreaming() const;
  bool IsWaitingForAudio() const;
  void LoadPage(int p, int sp, unsigned char* buffer);
  bool OnAction(const CAction &action);

  /*!
   \brief Handle the pause, play, speed, tempo and channel actions for what is playing.
   \return true if \p action was one of them and has been handled
   */
  bool OnPlaybackAction(const CAction& action);

  /*!
   \brief Handle the HDR toggle and tone map cycling, which depend on whether video is playing.
   \return true if \p action was one of them and has been handled
   */
  bool OnVideoDisplayAction(const CAction& action);
  void OnNothingToQueueNotify();
  void Pause();
  bool QueueNextFile(const CFileItem &file);
  void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false);
  int SeekChapter(int iChapter);
  void SeekPercentage(float fPercent = 0);
  bool SeekScene(Direction seekDirection);
  void SeekChapterOrSceneOrBigStep(Direction direction);
  void SeekTime(int64_t iTime = 0);
  void SeekTimeRelative(int64_t iTime = 0);
  void SetAudioStream(int iStream);
  void SetAVDelay(float fValue = 0.0f);
  void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks);
  void SetDecodersReleased(bool released);
  void SetDynamicRangeCompression(long drc);
  void NotifyAudioChainReady();
  void SetMute(bool bOnOff);
  bool SetPlayerState(const std::string& state);
  void SetSubtitle(int iStream);
  void SetSubTitleDelay(float fValue = 0.0f);
  void SetSubtitleVisible(bool bVisible);

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save);

  void SetTime(int64_t time);
  void SetTotalTime(int64_t time);
  void SetVideoStream(int iStream);
  void SetVolume(float volume);
  void SetSpeed(float speed);
  bool SupportsTempo() const;

  CVideoSettings GetVideoSettings() const;
  void SetVideoSettings(CVideoSettings& settings);

  CSeekHandler& GetSeekHandler();
  const CSeekHandler& GetSeekHandler() const;

  void SetUpdateStreamDetails();

  /*!
   * \copydoc IPlayer::HasGameAgent
   */
  bool HasGameAgent() const;

  /*!
   * \copydoc IPlayer::SupportsDiscControl
   */
  bool SupportsDiscControl() const;

  /*!
   * \copydoc IPlayer::IsDiscEjected
   */
  bool IsDiscEjected() const;

  /*!
   * \copydoc IPlayer::DiscLabel
   */
  std::string DiscLabel() const;

  /*!
   * \copydoc IPlayer::IsTrayEmpty
   */
  bool IsTrayEmpty() const;

  /*!
   * \copydoc IPlayer::HasBezel
   */
  bool HasBezel() const;

private:
  std::shared_ptr<const IPlayer> GetInternal() const;
  std::shared_ptr<IPlayer> GetInternal();
  void CreatePlayer(const CPlayerCoreFactory &factory, const std::string &player, IPlayerCallback& callback);
  void CloseFile(bool reopen = false);

  std::shared_ptr<IPlayer> m_pPlayer;
  mutable CCriticalSection m_playerLock;
  CSeekHandler m_seekHandler;

  // cache player state
  XbmcThreads::EndTime<> m_audioStreamUpdate;
  int m_iAudioStream{-1};
  XbmcThreads::EndTime<> m_videoStreamUpdate;
  int m_iVideoStream{-1};
  XbmcThreads::EndTime<> m_subtitleStreamUpdate;
  int m_iSubtitleStream{-1};

  struct SNextItem
  {
    std::shared_ptr<CFileItem> pItem;
    CPlayerOptions options = {};
    std::string playerName;
    IPlayerCallback *callback = nullptr;
  } m_nextItem;
};
