/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationPlayer.h"

#include "HDRStatus.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "cores/DataCacheCore.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#if defined(HAS_WEB_BACKEND)
#include "cores/WebPlayer/WebPlayer.h"
#endif
#include "cores/playercorefactory/PlayerCoreFactory.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/MessengerPayload.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/PlayerUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "web/WebTypes.h"
#include "windowing/WinSystem.h"

#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <utility>

using namespace KODI;
using namespace std::chrono_literals;
using KODI::MESSAGING::TransferToMessenger;

std::shared_ptr<const IPlayer> CApplicationPlayer::GetInternal() const
{
  std::unique_lock lock(m_playerLock);
  return m_pPlayer;
}

std::shared_ptr<IPlayer> CApplicationPlayer::GetInternal()
{
  std::unique_lock lock(m_playerLock);
  return m_pPlayer;
}

void CApplicationPlayer::ClosePlayer()
{
  m_seekHandler.ResetAndClearSeekStepValue();
  m_nextItem.pItem.reset();
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    CloseFile();
    ResetPlayer();
  }
}

void CApplicationPlayer::ResetPlayer()
{
  // we need to do this directly on the member
  std::unique_lock lock(m_playerLock);
  m_pPlayer.reset();

  // the cached stream indices describe the player that has just gone away
  m_iAudioStream = -1;
  m_iVideoStream = -1;
  m_iSubtitleStream = -1;
  m_audioStreamUpdate.SetExpired();
  m_videoStreamUpdate.SetExpired();
  m_subtitleStreamUpdate.SetExpired();
}

void CApplicationPlayer::CloseFile(bool reopen)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->CloseFile(reopen);
  }
}

void CApplicationPlayer::CreatePlayer(const CPlayerCoreFactory &factory, const std::string &player, IPlayerCallback& callback)
{
  std::unique_lock lock(m_playerLock);
  if (!m_pPlayer)
  {
    CDataCacheCore::GetInstance().Reset();
    m_pPlayer = factory.CreatePlayer(player, callback);
  }
}

std::string CApplicationPlayer::GetCurrentPlayer() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return player->m_name;
  }
  return "";
}

bool CApplicationPlayer::OpenFile(const CFileItem& item, const CPlayerOptions& options,
                                  const CPlayerCoreFactory &factory,
                                  const std::string &playerName, IPlayerCallback& callback)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  // get player type
  std::string newPlayer;
  if (!playerName.empty())
    newPlayer = playerName;
  else
    newPlayer = factory.GetDefaultPlayer(item);

  // check if we need to close current player
  // VideoPlayer can open a new file while playing
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player && player->IsPlaying())
  {
    bool needToClose = false;

    if (item.IsDiscImage() || VIDEO::IsDVDFile(item))
      needToClose = true;

    if (player->m_name != newPlayer)
      needToClose = true;

    if (player->m_type != "video" && player->m_type != "remote")
      needToClose = true;

    if (needToClose)
    {
      m_nextItem.pItem = std::make_shared<CFileItem>(item);
      m_nextItem.options = options;
      m_nextItem.playerName = newPlayer;
      m_nextItem.callback = &callback;

      CloseFile();
      if (player->m_name != newPlayer)
        ResetPlayer();
      return true;
    }
  }
  else if (player && player->m_name != newPlayer)
  {
    CloseFile();
    ResetPlayer();
    player.reset();
  }

  if (!player)
  {
    CreatePlayer(factory, newPlayer, callback);
    player = GetInternal();
    if (!player)
      return false;
  }

  bool ret = player->OpenFile(item, options);

  m_nextItem.pItem.reset();

  // reset caching timers
  m_audioStreamUpdate.SetExpired();
  m_videoStreamUpdate.SetExpired();
  m_subtitleStreamUpdate.SetExpired();

  return ret;
}

void CApplicationPlayer::OpenNext(const CPlayerCoreFactory &factory)
{
  // Taken out first, as a stop or another file can clear or replace it while it is opened
  const SNextItem next{std::exchange(m_nextItem, {})};
  if (next.pItem)
    OpenFile(*next.pItem, next.options, factory, next.playerName, *next.callback);
}

bool CApplicationPlayer::HasNextVideo() const
{
  return m_nextItem.pItem && VIDEO::IsVideo(*m_nextItem.pItem);
}

bool CApplicationPlayer::HasPlayer() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return player != nullptr;
}

int CApplicationPlayer::GetChapter() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetChapter();
  else
    return -1;
}

int CApplicationPlayer::GetChapterCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetChapterCount();
  else
    return 0;
}

void CApplicationPlayer::GetChapterName(std::string& strChapterName, int chapterIdx) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetChapterName(strChapterName, chapterIdx);
}

int64_t CApplicationPlayer::GetChapterPos(int chapterIdx) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetChapterPos(chapterIdx);

  return -1;
}

std::vector<std::chrono::milliseconds> CApplicationPlayer::GetBookmarks() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetBookmarks();
  return {};
}

void CApplicationPlayer::SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
{
  const std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetBookmarks(bookmarks);
}

bool CApplicationPlayer::HasAudio() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasAudio());
}

bool CApplicationPlayer::HasVideo() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasVideo());
}

bool CApplicationPlayer::HasGame() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasGame());
}

PLAYLIST::Id CApplicationPlayer::GetPreferredPlaylist() const
{
  return PreferredPlaylistOf(IsPlayingVideo(), IsPlayingAudio());
}

PLAYLIST::Id CApplicationPlayer::PreferredPlaylistOf(bool video, bool audio)
{
  if (video)
    return PLAYLIST::Id::TYPE_VIDEO;

  if (audio)
    return PLAYLIST::Id::TYPE_MUSIC;

  return PLAYLIST::Id::TYPE_NONE;
}

bool CApplicationPlayer::HasRDS() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->HasRDS());
}

bool CApplicationPlayer::IsPaused() const
{
  return (GetPlaySpeed() == 0);
}

bool CApplicationPlayer::IsPlaying() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsPlaying());
}

bool CApplicationPlayer::IsPausedPlayback() const
{
  return (IsPlaying() && (GetPlaySpeed() == 0));
}

bool CApplicationPlayer::IsPlayingAudio() const
{
  return (IsPlaying() && !HasVideo() && HasAudio());
}

bool CApplicationPlayer::IsPlayingVideo() const
{
  return (IsPlaying() && HasVideo());
}

bool CApplicationPlayer::IsPlayingGame() const
{
  return (IsPlaying() && HasGame());
}

bool CApplicationPlayer::IsPlayingRDS() const
{
  return (IsPlaying() && HasRDS());
}

bool CApplicationPlayer::IsLiveStream() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsLiveStream();

  return false;
}

bool CApplicationPlayer::IsStreaming() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsStreaming();

  return false;
}

void CApplicationPlayer::Pause()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->Pause();
  }
}

void CApplicationPlayer::SetDecodersReleased(bool released)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetDecodersReleased(released);
}

void CApplicationPlayer::SetMute(bool bOnOff)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetMute(bOnOff);
}

void CApplicationPlayer::SetVolume(float volume)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetVolume(volume);
}

void CApplicationPlayer::Seek(bool bPlus, bool bLargeStep, bool bChapterOverride)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->Seek(bPlus, bLargeStep, bChapterOverride);
}

void CApplicationPlayer::SeekPercentage(float fPercent)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SeekPercentage(fPercent);
}

bool CApplicationPlayer::IsPassthrough() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsPassthrough());
}

bool CApplicationPlayer::CanSeek() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->CanSeek());
}

bool CApplicationPlayer::SeekScene(Direction seekDirection)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->SeekScene(seekDirection));
}

void CApplicationPlayer::SeekChapterOrSceneOrBigStep(Direction direction)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SeekChapterOrSceneOrBigStep(direction);
}

void CApplicationPlayer::SeekTime(int64_t iTime)
{
  m_seekHandler.ResetAndClearSeekStepValue();

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SeekTime(iTime);
}

void CApplicationPlayer::SeekTimeRelative(int64_t iTime)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    // use relative seeking if implemented by player
    if (!player->SeekTimeRelative(iTime))
    {
      int64_t abstime = GetTime() + iTime;
      player->SeekTime(abstime);
    }
  }
}

int64_t CApplicationPlayer::GetTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetPlayTime();
  else
    return 0;
}

int64_t CApplicationPlayer::GetMinTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetMinTime();
  else
    return 0;
}

int64_t CApplicationPlayer::GetMaxTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetMaxTime();
  else
    return 0;
}

time_t CApplicationPlayer::GetStartTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CDataCacheCore::GetInstance().GetStartTime();
  else
    return 0;
}

int64_t CApplicationPlayer::GetTotalTime() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    int64_t total = CDataCacheCore::GetInstance().GetMaxTime() - CDataCacheCore::GetInstance().GetMinTime();
    return total;
  }
  else
    return 0;
}

bool CApplicationPlayer::IsCaching() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsCaching());
}

bool CApplicationPlayer::IsWaitingForAudio() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsWaitingForAudio());
}

int CApplicationPlayer::GetWaitingForAudioRemaining() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return player ? player->GetWaitingForAudioRemaining() : 0;
}

bool CApplicationPlayer::IsInMenu() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->IsInMenu());
}

MenuType CApplicationPlayer::GetSupportedMenuType() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (!player)
  {
    return MenuType::NONE;
  }
  return player->GetSupportedMenuType();
}

int CApplicationPlayer::GetCacheLevel() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetCacheLevel();
  else
    return 0;
}

int CApplicationPlayer::GetSubtitleCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetSubtitleCount();
  else
    return 0;
}

int CApplicationPlayer::GetAudioStream()
{
  if (!m_audioStreamUpdate.IsTimePast())
    return m_iAudioStream;

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    m_iAudioStream = player->GetAudioStream();
    m_audioStreamUpdate.Set(1000ms);
    return m_iAudioStream;
  }
  else
    return -1;
}

int CApplicationPlayer::GetSubtitle()
{
  if (!m_subtitleStreamUpdate.IsTimePast())
    return m_iSubtitleStream;

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    m_iSubtitleStream = player->GetSubtitle();
    m_subtitleStreamUpdate.Set(1000ms);
    return m_iSubtitleStream;
  }
  else
    return -1;
}

bool CApplicationPlayer::GetSubtitleVisible() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  return player && player->GetSubtitleVisible();
}

bool CApplicationPlayer::CanPause() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  return (player && player->CanPause());
}

bool CApplicationPlayer::HasTeletextCache() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasTeletextCache();
  else
    return false;
}

std::shared_ptr<TextCacheStruct_t> CApplicationPlayer::GetTeletextCache()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->GetTeletextCache();
  else
    return {};
}

float CApplicationPlayer::GetPercentage() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    float fPercent = CDataCacheCore::GetInstance().GetPlayPercentage();
    return std::max(0.0f, std::min(fPercent, 100.0f));
  }
  else
    return 0.0;
}

float CApplicationPlayer::GetCachePercentage() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetCachePercentage();
  else
    return 0.0;
}

void CApplicationPlayer::SetSpeed(float speed)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetSpeed(speed);
}

void CApplicationPlayer::SetTempo(float tempo)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetTempo(tempo);
}

void CApplicationPlayer::FrameAdvance(int frames)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->FrameAdvance(frames);
}

std::string CApplicationPlayer::GetPlayerState()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->GetPlayerState();
  else
    return "";
}

bool CApplicationPlayer::QueueNextFile(const CFileItem &file)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->QueueNextFile(file));
}

bool CApplicationPlayer::SetPlayerState(const std::string& state)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->SetPlayerState(state));
}

void CApplicationPlayer::OnNothingToQueueNotify()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->OnNothingToQueueNotify();
}

void CApplicationPlayer::GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetVideoStreamInfo(streamId, info);
}

void CApplicationPlayer::GetAudioStreamInfo(int index, AudioStreamInfo& info) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetAudioStreamInfo(index, info);
}

int CApplicationPlayer::GetPrograms(std::vector<ProgramInfo> &programs)
{
  int ret = 0;
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    ret = player->GetPrograms(programs);
  return ret;
}

void CApplicationPlayer::SetProgram(int progId)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetProgram(progId);
}

int CApplicationPlayer::GetProgramsCount() const
{
  int ret = 0;
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    ret = player->GetProgramsCount();
  return ret;
}

bool CApplicationPlayer::OnAction(const CAction &action)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  return (player && player->OnAction(action));
}

bool CApplicationPlayer::OnPlaybackAction(const CAction& action)
{
  if (!IsPlaying())
    return false;

  switch (action.GetID())
  {
    // the player knows what a channel switch means
    case ACTION_CHANNEL_UP:
    case ACTION_CHANNEL_DOWN:
      OnAction(action);
      return true;

    case ACTION_PAUSE:
    {
      Pause();
      // go back to normal play speed on unpause
      if (!IsPaused() && GetPlaySpeed() != 1)
        SetPlaySpeed(1);

      CGUIComponent* gui = CServiceBroker::GetGUI();
      if (gui)
        gui->GetAudioManager().Enable(IsPaused());
      return true;
    }

    // play while playing (not paused) ends a fast forward or rewind
    case ACTION_PLAYER_PLAY:
      if (GetPlaySpeed() != 1)
        SetPlaySpeed(1);
      return true;

    default:
      break;
  }

  const bool wasPaused = IsPaused();
  // FF/RW while paused is only supported for video outside of menus
  if (wasPaused && (!IsPlayingVideo() || IsPlayingGame() || IsInMenu()))
    return false;

  switch (action.GetID())
  {
    case ACTION_PLAYER_FORWARD:
    case ACTION_PLAYER_REWIND:
    {
      const bool rewind = action.GetID() == ACTION_PLAYER_REWIND;
      float playSpeed = GetPlaySpeed();
      if (playSpeed == 0)
        playSpeed = 1;

      if (rewind && playSpeed == 1) // Enables Rewinding
        playSpeed *= -2;
      else if (rewind && playSpeed > 1) // goes down a notch if you're FFing
        playSpeed /= 2;
      else if (!rewind && playSpeed < 1) // goes up a notch if you're RWing
        playSpeed /= 2;
      else
        playSpeed *= 2;

      if (!rewind && playSpeed == -1) // sets the speed back to 1 if -1 (didn't plan for a -1)
        playSpeed = 1;
      if (playSpeed > 32 || playSpeed < -32)
        playSpeed = 1;

      SetPlaySpeed(playSpeed);

      CGUIComponent* gui = CServiceBroker::GetGUI();
      if (wasPaused && gui)
        gui->GetAudioManager().Enable(IsPaused());
      return true;
    }

    case ACTION_ANALOG_REWIND:
    case ACTION_ANALOG_FORWARD:
    {
      if (!action.GetAmount() && GetPlaySpeed() == 1)
        return false;

      // calculate the speed based on the amount the button is held down
      constexpr int MAX_FFWD_SPEED = 5;
      // amount can be negative, for example rewind and forward share the same axis
      const int power = std::abs(static_cast<int>(action.GetAmount() * MAX_FFWD_SPEED + 0.5f));
      // 1 -> 2^MAX_FFWD_SPEED
      int speed = 1 << power;
      // speed 1 would unpause
      if (speed == 1 && wasPaused)
        return false;
      if (speed != 1 && action.GetID() == ACTION_ANALOG_REWIND)
        speed = -speed;
      SetPlaySpeed(static_cast<float>(speed));
      if (speed == 1)
        CLog::Log(LOGDEBUG, "Resetting playspeed");

      CGUIComponent* gui = CServiceBroker::GetGUI();
      if (wasPaused && gui)
        gui->GetAudioManager().Enable(IsPaused());
      return true;
    }

    case ACTION_PLAYER_INCREASE_TEMPO:
      if (wasPaused)
        return false;
      CPlayerUtils::AdvanceTempoStep(*this, TempoStepChange::INCREASE);
      return true;

    case ACTION_PLAYER_DECREASE_TEMPO:
      if (wasPaused)
        return false;
      CPlayerUtils::AdvanceTempoStep(*this, TempoStepChange::DECREASE);
      return true;

    default:
      return false;
  }
}

bool CApplicationPlayer::OnVideoDisplayAction(const CAction& action)
{
  if (action.GetID() != ACTION_HDR_TOGGLE && action.GetID() != ACTION_CYCLE_TONEMAP_METHOD)
    return false;

  CWinSystemBase* const winSystem{CServiceBroker::GetWinSystem()};
  auto& localizeStrings{CServiceBroker::GetResourcesComponent().GetLocalizeStrings()};

  if (action.GetID() == ACTION_HDR_TOGGLE)
  {
    // Only enables manual HDR toggle if no video is playing or auto HDR switch is disabled
    if (IsPlayingVideo() && winSystem->IsHDRDisplaySettingEnabled())
      return true;

    const HDR_STATUS hdrStatus = winSystem->ToggleHDR();
    if (hdrStatus == HDR_STATUS::HDR_OFF || hdrStatus == HDR_STATUS::HDR_ON)
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Info, localizeStrings.Get(34220),
          localizeStrings.Get(hdrStatus == HDR_STATUS::HDR_OFF ? 34221 : 34222));
    return true;
  }

  // Only enables tone mapping switch if display is not HDR capable or HDR is not enabled
  if (winSystem->IsHDRDisplaySettingEnabled() || !IsPlayingVideo())
    return true;

  CVideoSettings vs = GetVideoSettings();
  vs.m_ToneMapMethod = static_cast<ETONEMAPMETHOD>(static_cast<int>(vs.m_ToneMapMethod) + 1);
  if (vs.m_ToneMapMethod >= VS_TONEMAPMETHOD_MAX)
    vs.m_ToneMapMethod = static_cast<ETONEMAPMETHOD>(static_cast<int>(VS_TONEMAPMETHOD_OFF) + 1);

  SetVideoSettings(vs);

  int code = 0;
  switch (vs.m_ToneMapMethod)
  {
    case VS_TONEMAPMETHOD_REINHARD:
      code = 36555;
      break;
    case VS_TONEMAPMETHOD_ACES:
      code = 36557;
      break;
    case VS_TONEMAPMETHOD_HABLE:
      code = 36558;
      break;
    default:
      throw std::logic_error("Tonemapping method not found. Did you forget to add a mapping?");
  }
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, localizeStrings.Get(34224),
                                        localizeStrings.Get(code), 1000, false, 500);
  return true;
}

int CApplicationPlayer::GetAudioStreamCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetAudioStreamCount();
  else
    return 0;
}

int CApplicationPlayer::GetVideoStream()
{
  if (!m_videoStreamUpdate.IsTimePast())
    return m_iVideoStream;

  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    m_iVideoStream = player->GetVideoStream();
    m_videoStreamUpdate.Set(1000ms);
    return m_iVideoStream;
  }
  else
    return -1;
}

int CApplicationPlayer::GetVideoStreamCount() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetVideoStreamCount();
  else
    return 0;
}

void CApplicationPlayer::SetAudioStream(int iStream)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetAudioStream(iStream);
    m_iAudioStream = iStream;
    m_audioStreamUpdate.Set(1000ms);
  }
}

void CApplicationPlayer::GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetSubtitleStreamInfo(index, info);
}

void CApplicationPlayer::SetSubtitle(int iStream)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetSubtitle(iStream);
    m_iSubtitleStream = iStream;
    m_subtitleStreamUpdate.Set(1000ms);
  }
}

void CApplicationPlayer::SetSubtitleVisible(bool bVisible)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetSubtitleVisible(bVisible);
    // hiding a subtitle can close its stream, which changes the reported index
    m_subtitleStreamUpdate.SetExpired();
  }
}

void CApplicationPlayer::SetSubtitleVerticalPosition(int value, bool save)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetSubtitleVerticalPosition(value, save);
  }
}

void CApplicationPlayer::SetTime(int64_t time)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->SetTime(time);
}

void CApplicationPlayer::SetTotalTime(int64_t time)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetTotalTime(time);
}

void CApplicationPlayer::SetVideoStream(int iStream)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetVideoStream(iStream);
    m_iVideoStream = iStream;
    m_videoStreamUpdate.Set(1000ms);
  }
}

void CApplicationPlayer::AddSubtitle(const std::string& strSubPath)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->AddSubtitle(strSubPath);
}

void CApplicationPlayer::SetSubTitleDelay(float fValue)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetSubTitleDelay(fValue);
}

void CApplicationPlayer::SetAVDelay(float fValue)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetAVDelay(fValue);
}

void CApplicationPlayer::SetDynamicRangeCompression(long drc)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetDynamicRangeCompression(drc);
}

void CApplicationPlayer::NotifyAudioChainReady()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->NotifyAudioChainReady();
}

void CApplicationPlayer::LoadPage(int p, int sp, unsigned char* buffer)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->LoadPage(p, sp, buffer);
}

void CApplicationPlayer::GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetAudioCapabilities(caps);
}

void CApplicationPlayer::GetSubtitleCapabilities(std::vector<IPlayerSubtitleCaps>& caps) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    player->GetSubtitleCapabilities(caps);
}

int  CApplicationPlayer::SeekChapter(int iChapter)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    return player->SeekChapter(iChapter);
  else
    return 0;
}

void CApplicationPlayer::SetPlaySpeed(float speed)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (!player)
    return;

  if (!IsPlayingAudio() && !IsPlayingVideo())
    return ;

  SetSpeed(speed);
}

float CApplicationPlayer::GetPlaySpeed() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return CDataCacheCore::GetInstance().GetSpeed();
  }
  else
    return 0;
}

float CApplicationPlayer::GetPlayTempo() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return CDataCacheCore::GetInstance().GetTempo();
  }
  else
    return 0;
}

bool CApplicationPlayer::SupportsTempo() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->SupportsTempo();
  else
    return false;
}

void CApplicationPlayer::FrameMove()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    if (CDataCacheCore::GetInstance().IsPlayerStateChanged())
      // CApplicationMessenger would be overhead because we are already in gui thread
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_STATE_CHANGED);
  }
}

void CApplicationPlayer::Render(bool clear, uint32_t alpha, bool gui)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->Render(clear, alpha, gui);
}

bool CApplicationPlayer::CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  const std::shared_ptr<IPlayer> player = GetInternal();
  return !player || player->CompositeVideoCapture(result);
}

void CApplicationPlayer::FlushRenderer()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->FlushRenderer();
}

void CApplicationPlayer::SetRenderViewMode(int mode, float par, float shift, bool stretch)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->SetRenderViewMode(mode, par, shift, stretch);
}

float CApplicationPlayer::GetRenderAspectRatio() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetRenderAspectRatio();
  else
    return 1.0;
}

bool CApplicationPlayer::GetRects(CRect& source, CRect& dest, CRect& view) const
{
  const std::shared_ptr<const IPlayer> player{GetInternal()};
  if (player)
  {
    player->GetRects(source, dest, view);
    return true;
  }
  else
    return false;
}

unsigned int CApplicationPlayer::GetOrientation() const
{
  const std::shared_ptr<const IPlayer> player{GetInternal()};
  if (player)
    return player->GetOrientation();
  else
    return 0;
}

void CApplicationPlayer::TriggerUpdateResolution()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
    player->TriggerUpdateResolution();
}

bool CApplicationPlayer::IsRenderingVideo() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsRenderingVideo();
  else
    return false;
}

bool CApplicationPlayer::IsRenderingGuiLayer() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CServiceBroker::GetDataCacheCore().GetGuiRender();
  else
    return false;
}

bool CApplicationPlayer::IsRenderingVideoLayer() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return CServiceBroker::GetDataCacheCore().GetVideoRender();
  else
    return false;
}

bool CApplicationPlayer::HasVisibleOverlay() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasVisibleOverlay();
  else
    return false;
}

bool CApplicationPlayer::Supports(EINTERLACEMETHOD method) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->Supports(method);
  else
    return false;
}

EINTERLACEMETHOD CApplicationPlayer::GetDeinterlacingMethodDefault() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->GetDeinterlacingMethodDefault();
  else
    return EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
}

bool CApplicationPlayer::Supports(ESCALINGMETHOD method) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->Supports(method);
  else
    return false;
}

bool CApplicationPlayer::Supports(ERENDERFEATURE feature) const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->Supports(feature);
  else
    return false;
}

bool CApplicationPlayer::IsExternalPlaying() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    if (player->IsPlaying() && player->m_type == "external")
      return true;
  }
  return false;
}

bool CApplicationPlayer::IsRemotePlaying() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    if (player->IsPlaying() && player->m_type == "remote")
      return true;
  }
  return false;
}

bool CApplicationPlayer::IsWebPlaying() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    if (player->IsPlaying() && player->m_type == "web")
      return true;
  }
  return false;
}

std::optional<WEB::WebMediaState> CApplicationPlayer::GetWebPageMedia() const
{
#if defined(HAS_WEB_BACKEND)
  const std::shared_ptr<const IPlayer> player = GetInternal();
  const auto* web = dynamic_cast<const WEB::CWebPlayer*>(player.get());
  if (web && web->IsPlaying())
    return web->GetPageMedia();
#endif
  return {};
}

bool CApplicationPlayer::IsShowingWebPageVideo() const
{
#if defined(HAS_WEB_BACKEND)
  const std::shared_ptr<const IPlayer> player = GetInternal();
  const auto* web = dynamic_cast<const WEB::CWebPlayer*>(player.get());
  if (web && web->IsPlaying())
    return web->ShowsPageVideo();
#endif
  return false;
}

bool CApplicationPlayer::RequestWebPagePaused(bool paused)
{
#if defined(HAS_WEB_BACKEND)
  const std::shared_ptr<IPlayer> player = GetInternal();
  auto* web = dynamic_cast<WEB::CWebPlayer*>(player.get());
  if (web && web->IsPlaying())
    return web->RequestPageMediaPaused(paused);
#endif
  return false;
}

// to the web window: CApplication::OnAction() turns PLAYPAUSE into Kodi's own unmarked PLAY or PAUSE
void CApplicationPlayer::SendWebPagePlayPause()
{
  auto action = std::make_unique<CAction>(ACTION_PLAYER_PLAYPAUSE);
  action->SetFromInput(true);
  CServiceBroker::GetAppMessenger()->SendMsg(TMSG_GUI_ACTION, WINDOW_FULLSCREEN_WEB, -1,
                                             TransferToMessenger(std::move(action)));
}

CApplicationPlayer::WebPageKey CApplicationPlayer::WebPageKeyFor(
    const std::optional<WEB::WebMediaState>& page, bool playing)
{
  if (!page)
    return WebPageKey::NONE;
  return page->playing != playing ? WebPageKey::SENT : WebPageKey::KEPT;
}

CApplicationPlayer::WebPageKey CApplicationPlayer::SetWebPagePlaying(bool playing)
{
  const WebPageKey key = WebPageKeyFor(GetWebPageMedia(), playing);
  if (key == WebPageKey::SENT)
    SendWebPagePlayPause();
  return key;
}

std::string CApplicationPlayer::GetName() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return player->m_name;
  }
  return {};
}

CVideoSettings CApplicationPlayer::GetVideoSettings() const
{
  std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
  {
    return player->GetVideoSettings();
  }
  return CVideoSettings();
}

void CApplicationPlayer::SetVideoSettings(CVideoSettings& settings)
{
  std::shared_ptr<IPlayer> player = GetInternal();
  if (player)
  {
    player->SetVideoSettings(settings);
    CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>()->Refresh();
  }
}

CSeekHandler& CApplicationPlayer::GetSeekHandler()
{
  return m_seekHandler;
}

const CSeekHandler& CApplicationPlayer::GetSeekHandler() const
{
  return m_seekHandler;
}

void CApplicationPlayer::SetUpdateStreamDetails()
{
  std::shared_ptr<IPlayer> player = GetInternal();
  CVideoPlayer* vp = dynamic_cast<CVideoPlayer*>(player.get());
  if (vp)
    vp->SetUpdateStreamDetails();
}

bool CApplicationPlayer::HasGameAgent() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasGameAgent();

  return false;
}

bool CApplicationPlayer::SupportsDiscControl() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->SupportsDiscControl();

  return false;
}

bool CApplicationPlayer::IsDiscEjected() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsDiscEjected();

  return false;
}

std::string CApplicationPlayer::DiscLabel() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->DiscLabel();

  return "";
}

bool CApplicationPlayer::IsTrayEmpty() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->IsTrayEmpty();

  return false;
}

bool CApplicationPlayer::HasBezel() const
{
  const std::shared_ptr<const IPlayer> player = GetInternal();
  if (player)
    return player->HasBezel();

  return false;
}

int CApplicationPlayer::GetSubtitleDelay() const
{
  // converts subtitle delay to a percentage
  const auto& advSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const auto delay = this->GetVideoSettings().m_SubtitleDelay;
  const auto range = advSettings->m_videoSubsDelayRange;
  return static_cast<int>(0.5f + (delay + range) / (2.f * range) * 100.0f);
}

int CApplicationPlayer::GetAudioDelay() const
{
  // converts audio delay to a percentage
  const auto& advSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const auto delay = this->GetVideoSettings().m_AudioDelay;
  const auto range = advSettings->m_videoAudioDelayRange;
  return static_cast<int>(0.5f + (delay + range) / (2.f * range) * 100.0f);
}
