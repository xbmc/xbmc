/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RetroPlayer.h"

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "RetroPlayerAutoSave.h"
#include "RetroPlayerInput.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "cores/DataCacheCore.h"
#include "cores/IPlayerCallback.h"
#include "cores/RetroPlayer/guibridge/GUIGameMessenger.h"
#include "cores/RetroPlayer/guibridge/GUIGameRenderManager.h"
#include "cores/RetroPlayer/guiplayback/GUIPlaybackControl.h"
#include "cores/RetroPlayer/playback/IPlayback.h"
#include "cores/RetroPlayer/playback/RealtimePlayback.h"
#include "cores/RetroPlayer/playback/ReversiblePlayback.h"
#include "cores/RetroPlayer/process/RPProcessInfo.h"
#include "cores/RetroPlayer/rendering/RPRenderManager.h"
#include "cores/RetroPlayer/rendering/RenderContext.h"
#include "cores/RetroPlayer/streams/RPStreamManager.h"
#include "cores/VideoPlayer/VideoReferenceClock.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "games/GameServices.h"
#include "games/GameSettings.h"
#include "games/GameUtils.h"
#include "games/addons/GameClient.h"
#include "games/addons/cheevos/GameClientCheevos.h"
#include "games/addons/disc/GameClientDiscs.h"
#include "games/addons/input/GameClientInput.h"
#include "games/tags/GameInfoTag.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/SettingsComponent.h"
#include "utils/MemUtils.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"
#include "windowing/WinSystem.h"

#include <memory>
#include <mutex>

using namespace KODI;
using namespace GAME;
using namespace RETRO;

CRetroPlayer::CRetroPlayer(IPlayerCallback& callback)
  : IPlayer(callback),
    m_gameServices(CServiceBroker::GetGameServices())
{
  ResetPlayback();
  CServiceBroker::GetWinSystem()->RegisterRenderLoop(this);
}

CRetroPlayer::~CRetroPlayer()
{
  CServiceBroker::GetWinSystem()->UnregisterRenderLoop(this);
  CloseFile();
}

bool CRetroPlayer::OpenFile(const CFileItem& file, const CPlayerOptions& options)
{
  // A dialog shown while a game opens, such as the one reporting that it
  // failed to load, runs the message loop, which can ask this player to open
  // another game before the first has finished opening or been unloaded
  if (m_opening)
  {
    CLog::Log(LOGERROR, "RetroPlayer[PLAYER]: Can't open a game while another is opening");
    return false;
  }

  m_opening = true;
  const bool opened = Open(file, options);
  m_opening = false;

  return opened;
}

bool CRetroPlayer::Open(const CFileItem& file, const CPlayerOptions& options)
{
  CFileItem fileCopy(file);

  std::string savestatePath;

  // When playing a game, set the game client that we'll use to open the game.
  // This will prompt the user to select a savestate if there are any.
  // If there are no savestates, or the user wants to create a new savestate
  // it will prompt the user to select a game client
  if (!GAME::CGameUtils::FillInGameClient(fileCopy, savestatePath))
  {
    CLog::Log(LOGINFO,
              "RetroPlayer[PLAYER]: No compatible game client selected, aborting playback");
    return false;
  }

  // Check if we should open in standalone mode
  const bool bStandalone = fileCopy.GetDynPath().empty();

  m_processInfo = CRPProcessInfo::CreateInstance();
  if (!m_processInfo)
  {
    CLog::Log(LOGERROR, "RetroPlayer[PLAYER]: Failed to create - no process info registered");
    return false;
  }

  m_processInfo->SetDataCache(&CServiceBroker::GetDataCacheCore());
  m_processInfo->ResetInfo();
  // The screen's refresh rate follows its vblanks, whether or not videos are
  // synced to the display
  m_displayClock = std::make_unique<CVideoReferenceClock>(true);
  m_processInfo->GetDisplayPacing().SetRefreshRateSource([clock = m_displayClock.get()]
                                                         { return clock->GetRefreshRate(); });
  m_processInfo->GetDisplayPacing().SetEnabled(
      m_gameServices.GameSettings().SyncPlaybackToDisplay());
  m_processInfo->GetDisplayPacing().SetMaxRateDifference(
      m_gameServices.GameSettings().SyncToDisplayLimit());
  const float pacingMarginMs =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gamesPacingMarginMs;
  m_processInfo->GetDisplayPacing().SetMargin(
      std::chrono::duration_cast<CDisplayPacing::Clock::duration>(
          std::chrono::duration<float, std::milli>(pacingMarginMs)));

  m_guiMessenger = std::make_unique<CGUIGameMessenger>(*m_processInfo);
  m_renderManager = std::make_unique<CRPRenderManager>(*m_processInfo);

  if (!bStandalone)
    m_renderManager->SetBezel(GAME::CGameUtils::GetBezel(fileCopy));

  std::unique_lock lock(m_mutex);

  if (IsPlaying())
    CloseFile();

  PrintGameInfo(fileCopy);

  bool bSuccess = false;

  std::string gameClientId = fileCopy.GetGameInfoTag()->GetGameClient();

  ADDON::AddonPtr addon;
  if (gameClientId.empty())
  {
    CLog::Log(LOGERROR, "RetroPlayer[PLAYER]: Can't play game, no game client was passed!");
  }
  else if (!CServiceBroker::GetAddonMgr().GetAddon(gameClientId, addon, ADDON::AddonType::GAMEDLL,
                                                   ADDON::OnlyEnabled::CHOICE_YES))
  {
    CLog::Log(LOGERROR, "RetroPlayer[PLAYER]: Can't find add-on {} for game file!", gameClientId);
  }
  else
  {
    m_gameClient = std::static_pointer_cast<CGameClient>(addon);
    if (m_gameClient->Initialize())
    {
      m_streamManager = std::make_unique<CRPStreamManager>(*m_renderManager, *m_processInfo);

      // Initialize input
      m_input = std::make_unique<CRetroPlayerInput>(CServiceBroker::GetPeripherals(),
                                                    *m_processInfo, m_gameClient);
      m_input->StartAgentManager();

      if (!bStandalone)
      {
        std::string redactedPath = CURL::GetRedacted(fileCopy.GetDynPath());
        CLog::Log(LOGINFO, "RetroPlayer[PLAYER]: Opening: {}", redactedPath);
        bSuccess = m_gameClient->OpenFile(fileCopy, *m_streamManager, m_input.get());
      }
      else
      {
        CLog::Log(LOGINFO, "RetroPlayer[PLAYER]: Opening standalone");
        bSuccess = m_gameClient->OpenStandalone(*m_streamManager, m_input.get());
      }

      if (bSuccess)
        CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Using game client {}", gameClientId);
      else
        CLog::Log(LOGERROR, "RetroPlayer[PLAYER]: Failed to open file using {}", gameClientId);
    }
    else
      CLog::Log(LOGERROR, "RetroPlayer[PLAYER]: Failed to initialize {}", gameClientId);
  }

  if (bSuccess)
  {
    // Switch to fullscreen
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);

    // Initialize gameplay
    CreatePlayback(savestatePath);
    RegisterWindowCallbacks();
    m_playbackControl = std::make_unique<CGUIPlaybackControl>(*this);
    m_callback.OnPlayBackStarted(fileCopy);
    m_callback.OnAVStarted(fileCopy);
    if (!bStandalone)
      m_autoSave = std::make_unique<CRetroPlayerAutoSave>(*this, m_gameServices.GameSettings());

    // Set video framerate
    m_processInfo->SetVideoFps(static_cast<float>(m_gameClient->GetFrameRate()));
  }
  else
  {
    m_input.reset();
    if (m_gameClient)
      m_gameClient->Unload();
    m_gameClient.reset();
    m_streamManager.reset();
    if (m_processInfo)
      m_processInfo->GetDisplayPacing().SetRefreshRateSource({});
    m_displayClock.reset();
  }

  return bSuccess;
}

bool CRetroPlayer::CloseFile(bool reopen /* = false */)
{
  CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Closing file");

  CServiceBroker::GetWinSystem()->SetVariableRefresh(false);

  const bool autosaveEligible = m_autoSave && m_autoSave->HasInitialDelayElapsed();
  m_autoSave.reset();

  UnregisterWindowCallbacks();

  if (m_renderManager)
    m_renderManager->FlushRendered();

  m_playbackControl.reset();

  std::unique_lock lock(m_mutex);

  const bool unloadingClient = static_cast<bool>(m_gameClient);

  if (m_playback)
    m_playback->Quiesce();

  if (autosaveEligible && m_gameClient && m_playback &&
      m_gameServices.GameSettings().AutosaveEnabled())
  {
    std::string savePath = m_playback->CreateSavestate(true);
    const bool saved = m_playback->WaitForSavestates();
    if (!savePath.empty() && saved)
      CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Saved state to {}", CURL::GetRedacted(savePath));
    else
      CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Failed to save state at close");
  }

  ResetPlayback();

  if (m_input)
    m_input->StopAgentManager();

  if (m_gameClient)
    m_gameClient->CloseFile();

  m_input.reset();

  m_streamManager.reset();

  if (m_gameClient)
    m_gameClient->Unload();
  m_gameClient.reset();

  // A game client that renders on the GPU shares it with Kodi and releases its
  // resources as it unloads, without restoring the state Kodi left set up. The
  // global vertex array object matters most: every GUI draw is rejected while
  // it is unbound, so the screen stays black after the game ends. Put Kodi's
  // state back now that the client is gone, the same way Kodi does after a
  // visualisation or screensaver add-on has had the context.
  if (m_processInfo)
    m_processInfo->GetRenderContext().ApplyStateBlock();

  m_renderManager.reset();
  if (m_processInfo)
  {
    m_processInfo->ResetInfo();
  }
  m_processInfo.reset();
  m_displayClock.reset();

  CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Playback stopped");
  m_callback.OnPlayBackStopped();

  // The game client freed most of its memory as it unloaded, and the allocator
  // can keep freed memory instead of returning it to the system
  if (unloadingClient)
    KODI::MEMORY::TrimHeap();

  return true;
}

bool CRetroPlayer::IsPlaying() const
{
  if (m_gameClient)
    return m_gameClient->IsPlaying();
  return false;
}

bool CRetroPlayer::CanPause() const
{
  return m_playback->CanPause();
}

void CRetroPlayer::Pause()
{
  if (!CanPause())
    return;

  float speed;

  if (m_playback->GetSpeed() == 0.0)
    speed = 1.0f;
  else
    speed = 0.0f;

  SetSpeed(speed);
}

bool CRetroPlayer::CanSeek() const
{
  return m_playback->CanSeek();
}

void CRetroPlayer::Seek(bool bPlus /* = true */,
                        bool bLargeStep /* = false */,
                        bool bChapterOverride /* = false */)
{
  if (!CanSeek())
    return;

  if (m_gameClient)
  {
    //! @todo
    /*
    if (bPlus)
    {
      if (bLargeStep)
        m_playback->BigSkipForward();
      else
        m_playback->SmallSkipForward();
    }
    else
    {
      if (bLargeStep)
        m_playback->BigSkipBackward();
      else
        m_playback->SmallSkipBackward();
    }
    */
  }
}

void CRetroPlayer::SeekPercentage(float fPercent /* = 0 */)
{
  if (!CanSeek())
    return;

  if (fPercent < 0.0f)
    fPercent = 0.0f;
  else if (fPercent > 100.0f)
    fPercent = 100.0f;

  uint64_t totalTime = GetTotalTime();
  if (totalTime != 0)
    SeekTime(static_cast<int64_t>(totalTime * fPercent / 100.0f));
}

float CRetroPlayer::GetCachePercentage() const
{
  const float cacheMs = static_cast<float>(m_playback->GetCacheTimeMs());
  const float totalMs = static_cast<float>(m_playback->GetTotalTimeMs());

  if (totalMs != 0.0f)
    return cacheMs / totalMs * 100.0f;

  return 0.0f;
}

void CRetroPlayer::SetMute(bool bOnOff)
{
  if (m_streamManager)
    m_streamManager->EnableAudio(!bOnOff);
}

void CRetroPlayer::SeekTime(int64_t iTime /* = 0 */)
{
  if (!CanSeek())
    return;

  m_playback->SeekTimeMs(static_cast<unsigned int>(iTime));
}

bool CRetroPlayer::SeekTimeRelative(int64_t iTime)
{
  if (!CanSeek())
    return false;

  SeekTime(GetTime() + iTime);

  return true;
}

uint64_t CRetroPlayer::GetTime()
{
  return m_playback->GetTimeMs();
}

uint64_t CRetroPlayer::GetTotalTime()
{
  return m_playback->GetTotalTimeMs();
}

void CRetroPlayer::SetSpeed(float speed)
{
  if (RefuseSpeedInHardcore(static_cast<double>(speed)))
    return;

  if (m_playback->GetSpeed() != static_cast<double>(speed))
  {
    if (speed == 1.0f)
      m_callback.OnPlayBackResumed();
    else if (speed == 0.0f)
      m_callback.OnPlayBackPaused();

    SetSpeedInternal(static_cast<double>(speed));

    if (speed == 0.0f)
    {
      const int dialogId = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindowOrDialog();
      if (dialogId == WINDOW_FULLSCREEN_GAME)
      {
        CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Opening OSD via speed change ({:f})", speed);
        OpenOSD();
      }
    }
    else
    {
      CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Closing OSD via speed change ({:f})", speed);
      CloseOSD();
    }
  }
}

bool CRetroPlayer::OnAction(const CAction& action)
{
  switch (action.GetID())
  {
    case ACTION_PLAYER_RESET:
    {
      std::unique_lock lock(m_mutex);
      if (m_gameClient && m_playback)
      {
        float speed = static_cast<float>(m_playback->GetSpeed());

        m_playback->SetSpeed(0.0);

        CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Sending reset command via ACTION_PLAYER_RESET");
        m_gameClient->Input().HardwareReset();

        // If rewinding or paused, begin playback
        if (speed <= 0.0f)
          speed = 1.0f;

        SetSpeed(speed);
      }
      return true;
    }
    case ACTION_SHOW_OSD:
    {
      if (m_gameClient)
      {
        CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Closing OSD via ACTION_SHOW_OSD");
        CloseOSD();
        return true;
      }
      break;
    }
    default:
      break;
  }

  return false;
}

void CRetroPlayer::FrameMove()
{
  if (m_processInfo)
  {
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    winSystem->SetVariableRefresh(m_gameServices.GameSettings().VariableRefreshRate());
    const auto range = winSystem->GetVariableRefreshRange();
    CDisplayPacing& displayPacing = m_processInfo->GetDisplayPacing();
    displayPacing.SetVariableRefreshRange(range ? range->first : 0.0, range ? range->second : 0.0);

    // A display that follows the game refreshes when a frame is drawn, so
    // drawing waits for the game's next one
    displayPacing.WaitForNextFrame();
  }

  if (m_renderManager)
    m_renderManager->FrameMove();

  if (m_playbackControl)
    m_playbackControl->FrameMove();

  LeaveSpeedRefusedInHardcore();

  if (m_processInfo)
    m_processInfo->SetPlayTimes(0, GetTime(), 0, GetTotalTime());

  // Another game opened in the same window, or the game changed its timing
  if (m_gameClient && m_gameClient->GetFrameRate() != m_displayModeFps)
    TriggerUpdateResolution();
}

void CRetroPlayer::Render(bool clear, uint32_t alpha /* = 255 */, bool gui /* = true */)
{
  // Performed by callbacks
}

bool CRetroPlayer::IsRenderingVideo() const
{
  return true;
}

void CRetroPlayer::TriggerUpdateResolution()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (!gfx.IsFullScreenRoot() || !gfx.IsFullScreenVideo())
    return;

  const double fps = m_gameClient ? m_gameClient->GetFrameRate() : 0.0;
  m_displayModeFps = fps;
  if (fps <= 0.0)
    return;

  // The display follows a game only up to its mode's rate, so a film rate left by a
  // video gives way to the GUI's mode
  if (m_gameServices.GameSettings().VariableRefreshRate())
  {
    gfx.SetVideoResolution(CDisplaySettings::GetInstance().GetCurrentResolution(), false);
    return;
  }

  if (m_gameServices.GameSettings().AdjustRefreshRate() == ADJUST_REFRESHRATE_OFF)
    return;

  // The mode closest to the game's own rate, as long as the game can be kept in step
  // with it. Failing that, don't stay in a mode that a video left behind.
  RESOLUTION res = CResolutionUtils::FindClosestRefreshRate(
      static_cast<float>(fps),
      static_cast<float>(m_gameServices.GameSettings().SyncToDisplayLimit()));
  if (res == RES_INVALID)
    res = CDisplaySettings::GetInstance().GetCurrentResolution();

  // A game can change its frame rate often, mostly without needing another mode
  if (res != gfx.GetVideoResolution())
    CLog::Log(LOGINFO, "RetroPlayer[PLAYER]: Display mode for a {:.3f} fps game: {}", fps,
              gfx.GetResInfo(res).strMode);

  gfx.SetVideoResolution(res, false);
}

bool CRetroPlayer::HasGameAgent() const
{
  if (m_gameClient)
    return m_gameClient->Input().HasAgent();

  return false;
}

bool CRetroPlayer::SupportsDiscControl() const
{
  if (m_gameClient)
    return m_gameClient->Discs().SupportsDiscControl();

  return false;
}

bool CRetroPlayer::HasBezel() const
{
  return m_renderManager && m_renderManager->HasBezel();
}

bool CRetroPlayer::IsDiscEjected() const
{
  if (m_gameClient)
    return m_gameClient->Discs().IsEjected();

  return false;
}

std::string CRetroPlayer::DiscLabel() const
{
  if (m_gameClient)
    return m_gameClient->Discs().GetDiscLabel();

  return "";
}

bool CRetroPlayer::IsTrayEmpty() const
{
  if (m_gameClient)
    return m_gameClient->Discs().IsTrayEmpty();

  return false;
}

std::string CRetroPlayer::GameClientID() const
{
  if (m_gameClient)
    return m_gameClient->ID();

  return "";
}

std::string CRetroPlayer::GetPlayingGame() const
{
  if (m_gameClient)
    return m_gameClient->GetGamePath();

  return "";
}

std::string CRetroPlayer::CreateSavestate(bool autosave)
{
  if (m_playback)
    return m_playback->CreateSavestate(autosave);

  return "";
}

bool CRetroPlayer::UpdateSavestate(const std::string& savestatePath)
{
  if (m_playback)
    return !m_playback->CreateSavestate(false, savestatePath).empty();

  return false;
}

bool CRetroPlayer::LoadSavestate(const std::string& savestatePath)
{
  if (m_playback)
    return m_playback->LoadSavestate(savestatePath);

  return false;
}

void CRetroPlayer::CloseOSDCallback()
{
  CloseOSD();
}

void CRetroPlayer::SetPlaybackSpeed(double speed)
{
  if (RefuseSpeedInHardcore(speed))
    return;

  if (m_playback)
  {
    if (m_playback->GetSpeed() != speed)
    {
      if (speed == 1.0)
      {
        IPlayerCallback* callback = &m_callback;
        CServiceBroker::GetJobManager()->Submit([callback]() { callback->OnPlayBackResumed(); },
                                                CJob::PRIORITY_NORMAL);
      }
      else if (speed == 0.0)
      {
        IPlayerCallback* callback = &m_callback;
        CServiceBroker::GetJobManager()->Submit([callback]() { callback->OnPlayBackPaused(); },
                                                CJob::PRIORITY_NORMAL);
      }
    }
  }

  SetSpeedInternal(speed);
}

void CRetroPlayer::EnableInput(bool bEnable)
{
  if (m_input)
    m_input->EnableInput(bEnable);
}

bool CRetroPlayer::IsAutoSaveEnabled() const
{
  return m_playback->GetSpeed() > 0.0;
}

void CRetroPlayer::RequestAutosave()
{
  m_playback->RequestAutosave();
}

bool CRetroPlayer::RefuseSpeedInHardcore(double speed) const
{
  if (!m_gameClient || !m_gameClient->Cheevos().IsHardcoreActive())
    return false;

  // Rewind runs the game backwards, so it arrives here as a negative speed
  if (speed < 0.0)
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Refusing to rewind in hardcore mode");
    GAME::CGameUtils::NotifyBlockedByHardcore(35309); // "Rewind"
    return true;
  }

  if (speed > 0.0 && speed < 1.0)
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Refusing to slow down in hardcore mode");
    GAME::CGameUtils::NotifyBlockedByHardcore(35701); // "Slow motion"
    return true;
  }

  return false;
}

void CRetroPlayer::LeaveSpeedRefusedInHardcore()
{
  if (!m_playback || !m_gameClient || !m_gameClient->Cheevos().IsHardcoreActive())
    return;

  const double speed = m_playback->GetSpeed();
  if (speed < 0.0 || (speed > 0.0 && speed < 1.0))
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Hardcore mode started, returning to normal speed");
    SetPlaybackSpeed(1.0);
  }
}

void CRetroPlayer::SetSpeedInternal(double speed)
{
  OnSpeedChange(speed);

  if (speed == 0.0)
    m_playback->PauseAsync();
  else
  {
    m_playback->SetSpeed(speed);

    // Rewinding runs the game loop slower than the speed shown
    if (speed < 0.0 && m_gameClient && m_gameClient->RequiresGameLoop())
      m_renderManager->SetSpeed(m_playback->GetSpeed());
  }
}

void CRetroPlayer::OnSpeedChange(double newSpeed)
{
  m_streamManager->EnableAudio(newSpeed == 1.0);
  m_input->SetSpeed(newSpeed);
  m_renderManager->SetSpeed(newSpeed);
  m_processInfo->SetSpeed(static_cast<float>(newSpeed));

  // Told rather than asked, because a client can ask for this from any thread
  // and at any point inside a call of its own, where reaching back into the
  // player would mean locking against the thread that is driving it.
  if (m_gameClient)
    m_gameClient->SetPlaybackSpeed(newSpeed);
}

void CRetroPlayer::CreatePlayback(const std::string& savestatePath)
{
  if (m_gameClient->RequiresGameLoop())
  {
    m_playback->Deinitialize();
    m_playback = std::make_unique<CReversiblePlayback>(
        m_gameClient.get(), *m_renderManager, *m_streamManager, *m_guiMessenger,
        m_processInfo->GetDisplayPacing(), m_gameClient->GetFrameRate(),
        m_gameClient->GetSerializeSize());
  }
  else
    ResetPlayback();

  if (!savestatePath.empty())
  {
    const bool bStandalone = m_gameClient->GetGamePath().empty();
    if (!bStandalone)
    {
      CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Loading savestate");

      // RetroAchievements requires a resumed session to drop to casual: the
      // player did not reach the state being resumed from in this session.
      // Done before the load, which is otherwise refused while hardcore is on.
      // Only this session: the next game starts in hardcore again.
      if (m_gameClient->Cheevos().IsHardcoreActive())
      {
        CLog::Log(LOGINFO, "RetroPlayer[SAVE]: Resuming from a savestate, dropping to casual mode");
        m_gameClient->Cheevos().LeaveHardcore();

        // "RetroAchievements", "Hardcore mode turned off. Achievements will be..."
        const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
        CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(35264),
                                              strings.Get(35306));
      }

      if (!LoadSavestate(savestatePath))
        CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Failed to load savestate");
    }
  }

  m_playback->Initialize();
}

void CRetroPlayer::ResetPlayback()
{
  // Called from the constructor, m_playback might not be initialized
  if (m_playback)
    m_playback->Deinitialize();

  m_playback = std::make_unique<CRealtimePlayback>();
}

void CRetroPlayer::OpenOSD()
{
  // Posted, as the OSD is modal and a pause can come in a message its sender waits on
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTIVATE_WINDOW, WINDOW_DIALOG_GAME_OSD, 0);
}

void CRetroPlayer::CloseOSD()
{
  CServiceBroker::GetGUI()->GetWindowManager().CloseDialogs(true);
}

void CRetroPlayer::RegisterWindowCallbacks()
{
  m_gameServices.GameRenderManager().RegisterPlayer(m_renderManager->GetGUIRenderTargetFactory(),
                                                    m_renderManager.get(), this);
}

void CRetroPlayer::UnregisterWindowCallbacks()
{
  m_gameServices.GameRenderManager().UnregisterPlayer();
}

void CRetroPlayer::PrintGameInfo(const CFileItem& file) const
{
  const CGameInfoTag* tag = file.GetGameInfoTag();
  if (tag)
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: ---------------------------------------");
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Game tag loaded");
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: URL: {}", tag->GetURL());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Title: {}", tag->GetTitle());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Platform: {}", tag->GetPlatform());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Genres: {}",
              StringUtils::Join(tag->GetGenres(), ", "));
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Developer: {}", tag->GetDeveloper());
    if (tag->GetYear() > 0)
      CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Year: {}", tag->GetYear());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Game Code: {}", tag->GetID());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Region: {}", tag->GetRegion());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Publisher: {}", tag->GetPublisher());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Format: {}", tag->GetFormat());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Cartridge type: {}", tag->GetCartridgeType());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: Game client: {}", tag->GetGameClient());
    CLog::Log(LOGDEBUG, "RetroPlayer[PLAYER]: ---------------------------------------");
  }
}
