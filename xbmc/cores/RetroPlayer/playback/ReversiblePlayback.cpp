/*
 *  Copyright (C) 2016-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ReversiblePlayback.h"

#include "SavestateCapture.h"
#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "addons/AddonVersion.h"
#include "cores/RetroPlayer/guibridge/GUIGameMessenger.h"
#include "cores/RetroPlayer/rendering/RPRenderManager.h"
#include "cores/RetroPlayer/savestates/ISavestate.h"
#include "cores/RetroPlayer/savestates/SavestateDatabase.h"
#include "cores/RetroPlayer/streams/RPStreamManager.h"
#include "cores/RetroPlayer/streams/memory/DeltaPairMemoryStream.h"
#include "filesystem/File.h"
#include "games/AchievementRuntime.h"
#include "games/GameServices.h"
#include "games/GameSettings.h"
#include "games/GameUtils.h"
#include "games/addons/GameClient.h"
#include "games/addons/cheevos/GameClientCheevos.h"
#include "games/addons/disc/GameClientDiscModel.h"
#include "games/addons/disc/GameClientDiscs.h"
#include "games/addons/input/GameClientInput.h"
#include "utils/MathUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

using namespace KODI;
using namespace RETRO;
using GAME::RestoreResult;

#define REWIND_FACTOR 0.25 // Rewind at 25% of gameplay speed

namespace
{
/*!
 * \brief Whether hardcore mode is currently withholding gameplay assistance
 *
 * RetroAchievements requires save state loading, rewind, slow motion and
 * cheats to be unavailable while hardcore is on. Saving a state is still
 * allowed, and so is fast forward.
 */
bool HardcoreRestrictionsApply(GAME::CGameClient& gameClient)
{
  return gameClient.Cheevos().IsHardcoreActive();
}
} // namespace

CReversiblePlayback::CReversiblePlayback(GAME::CGameClient* gameClient,
                                         CRPRenderManager& renderManager,
                                         CRPStreamManager& streamManager,
                                         CGUIGameMessenger& guiMessenger,
                                         CDisplayPacing& displayPacing,
                                         double fps,
                                         size_t serializeSize)
  : m_gameClient(gameClient),
    m_renderManager(renderManager),
    m_streamManager(streamManager),
    m_guiMessenger(guiMessenger),
    m_gameLoop(this, fps, &displayPacing),
    m_savestateDatabase(new CSavestateDatabase),
    m_memorySize(serializeSize),
    m_gamePath(gameClient->GetGamePath()),
    m_gameClientId(gameClient->ID()),
    m_gameClientVersion(gameClient->Version().asString())
{
  InitializeSaveWorker();
  UpdateMemoryStream();
  UpdateRunahead();

  GAME::CGameSettings& gameSettings = CServiceBroker::GetGameServices().GameSettings();
  gameSettings.RegisterObserver(this);
}

CReversiblePlayback::~CReversiblePlayback()
{
  GAME::CGameSettings& gameSettings = CServiceBroker::GetGameServices().GameSettings();
  gameSettings.UnregisterObserver(this);

  Deinitialize();
  m_saveWorker.reset();
}

void CReversiblePlayback::InitializeSaveWorker()
{
  if (m_saveWorker)
    return;
  if (m_memorySize == 0)
    m_memorySize = m_gameClient->GetSerializeSize();
  if (m_memorySize != 0 && !m_gamePath.empty())
  {
    auto snapshot = std::make_unique<Snapshot>();
    snapshot->Reserve(m_memorySize);
    m_saveWorker = std::make_unique<CSavestateWorker<Snapshot>>(
        std::move(snapshot),
        [this](Snapshot& captured)
        {
          try
          {
            if (!captured.discarded)
            {
              m_saveSucceeded.store(false);
              m_saveSucceeded.store(CommitSavestate(captured));
            }
          }
          catch (const std::exception& e)
          {
            CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Save failed: {}", e.what());
          }
          catch (...)
          {
            CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Save failed");
          }
          captured.video.clear();
        });
  }
}

void CReversiblePlayback::Initialize()
{
  UpdateMemoryStream();
  m_gameLoop.Start();
}

void CReversiblePlayback::Quiesce()
{
  m_gameLoop.Quiesce();

  std::unique_lock lock(m_mutex);
  CancelAutosave();
  m_autosaveCapture.Reset();
  if (m_saveWorker)
    m_saveWorker->Drain();
}

void CReversiblePlayback::Deinitialize()
{
  Quiesce();
  m_gameLoop.Stop();

  std::unique_lock lock(m_mutex);
  m_memoryStream.reset();
  m_discStateHistory.Clear();
}

void CReversiblePlayback::SeekTimeMs(unsigned int timeMs)
{
  std::unique_lock lock(m_mutex);
  if (m_restoreFailed)
    return;

  const double previousSpeed = m_gameLoop.GetSpeed();
  const int offsetTimeMs = timeMs - GetTimeMs();
  const int offsetFrames = MathUtils::round_int(offsetTimeMs / 1000.0 * m_gameLoop.FPS());

  if (offsetFrames > 0)
  {
    const uint64_t frames = std::min(static_cast<uint64_t>(offsetFrames), m_futureFrameCount);
    if (frames > 0)
    {
      m_gameLoop.SetSpeed(0.0);
      if (AdvanceFrames(frames) != RestoreResult::StateUncertain)
        m_gameLoop.SetSpeed(previousSpeed);
    }
  }
  else if (offsetFrames < 0)
  {
    // Seeking backwards is a rewind by another name, and it reaches
    // RewindFrames() without passing through SetSpeed(). Reachable from
    // JSON-RPC and the Python player API, so it is guarded in its own right
    // rather than relying on the buffer being empty.
    if (HardcoreRestrictionsApply(*m_gameClient))
    {
      CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Refusing to seek backwards in hardcore mode");
      GAME::CGameUtils::NotifyBlockedByHardcore(35309); // "Rewind"
      return;
    }

    const uint64_t frames = std::min(static_cast<uint64_t>(-offsetFrames), m_pastFrameCount);
    if (frames > 0)
    {
      m_gameLoop.SetSpeed(0.0);
      if (RewindFrames(frames) != RestoreResult::StateUncertain)
        m_gameLoop.SetSpeed(previousSpeed);
    }
  }
}

double CReversiblePlayback::GetSpeed() const
{
  return m_gameLoop.GetSpeed();
}

void CReversiblePlayback::SetSpeed(double speedFactor)
{
  std::unique_lock lock(m_mutex);
  if (speedFactor != 0.0)
  {
    if (m_restoreFailed)
      return;
  }

  if (speedFactor >= 0.0)
    m_gameLoop.SetSpeed(speedFactor);
  else
    m_gameLoop.SetSpeed(speedFactor * REWIND_FACTOR);
}

void CReversiblePlayback::PauseAsync()
{
  m_gameLoop.PauseAsync();
}

std::string CReversiblePlayback::GetSavestatePath(bool autosave,
                                                  const std::string& path,
                                                  const CDateTime& created)
{
  std::unique_lock lock(m_savestateMutex);
  std::string savePath = path;
  if (autosave && savePath.empty())
    savePath = m_autosavePath;
  if (!autosave && savePath == m_autosavePath)
    m_autosavePath.clear();
  if (savePath.empty())
    savePath = CSavestateDatabase::MakeSavestatePath(m_gamePath, created);
  if (autosave)
    m_autosavePath = savePath;
  return savePath;
}

std::string CReversiblePlayback::CreateSavestate(bool autosave, const std::string& savestatePath)
{
  std::unique_lock lock(m_mutex);
  m_saveSucceeded.store(false);
  if (m_restoreFailed)
    return "";
  InitializeSaveWorker();
  if (!m_saveWorker)
    return "";

  // Explicit saves may wait for storage; the periodic path only uses try-locks.
  CancelAutosave();
  std::unique_ptr<Snapshot> snapshot;
  if (m_rewindFrameRendered)
  {
    snapshot = m_saveWorker->Acquire();
    m_saveSucceeded.store(false);
    auto clientLock = m_gameClient->LockForSnapshot();
    const auto* discModel =
        m_memoryStream ? m_discStateHistory.Get(m_memoryStream->GetDiscStateID()) : nullptr;
    if (!m_memoryStream || !m_memoryStream->CurrentFrame() ||
        m_memoryStream->FrameSize() != m_memorySize ||
        (m_memoryStream->GetDiscStateID() != 0 && !discModel) ||
        (discModel && !(m_gameClient->Discs().GetDiscsForSnapshot() == *discModel)))
    {
      m_saveWorker->Release(snapshot);
      return "";
    }
    // The preview ran ahead of the rewind cursor; persist the cursor's machine and media.
    snapshot->Reserve(m_memorySize);
    std::memcpy(snapshot->memory.get(), m_memoryStream->CurrentFrame(), m_memorySize);
    CaptureMetadata(*snapshot);
    snapshot->frames = m_memoryStream->GetFrameCounter();
    snapshot->wallClock = snapshot->frames / m_gameLoop.FPS();
    snapshot->discState = discModel ? std::make_optional(discModel->GetState()) : std::nullopt;
    snapshot->achievements.clear();
  }
  else
  {
    snapshot = CaptureSavestate(
        *m_saveWorker, *m_gameClient, [this]
        { return m_gameClient->GetSerializeSize(GAME::CGameClient::SerializeSizeMode::Fresh); },
        [this](Snapshot& captured) { CaptureMetadata(captured); });
  }
  m_saveSucceeded.store(false);
  if (!snapshot)
    return "";
  snapshot->autosave = autosave;
  snapshot->rewind = m_rewindFrameRendered;
  snapshot->serializeUs = 0;
  snapshot->captureUs = 0;
  snapshot->path = GetSavestatePath(autosave, savestatePath, snapshot->created);
  const std::string savePath = snapshot->path;
  m_saveWorker->Submit(snapshot);
  return savePath;
}

void CReversiblePlayback::CaptureMetadata(Snapshot& snapshot)
{
  snapshot.created = CDateTime::GetUTCDateTime();
  snapshot.frames = m_totalFrameCount;
  snapshot.wallClock = snapshot.frames / m_gameLoop.FPS();
  snapshot.path.clear();
  snapshot.autosave = true;
  snapshot.discarded = false;
  snapshot.discState.reset();
  snapshot.achievements.clear();
  if (!m_rewindFrameRendered)
  {
    if (m_gameClient->SupportsDiscControl())
    {
      m_gameClient->Discs().RefreshDiscState();
      snapshot.discState = m_gameClient->Discs().GetDiscsForSnapshot().GetState();
    }
    m_gameClient->SerializeAchievementState(snapshot.achievements);
  }
  m_renderManager.TryCaptureVideoFrame(snapshot.video);
}

void CReversiblePlayback::InvalidateAutosave()
{
  m_autosaveCapture.Cancel(m_pendingSnapshot, m_snapshotReady);
}

void CReversiblePlayback::CancelAutosave()
{
  InvalidateAutosave();
  if (m_pendingSnapshot)
    m_saveWorker->Submit(m_pendingSnapshot);
  m_snapshotReady = false;
}

bool CReversiblePlayback::WaitForSavestates()
{
  std::unique_lock lock(m_mutex);
  CancelAutosave();
  if (m_saveWorker && m_saveWorker->Drain())
  {
    m_saveSucceeded.store(false);
    CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Save worker failed");
    return false;
  }
  return m_saveSucceeded.load();
}

bool CReversiblePlayback::CommitSavestate(const Snapshot& snapshot)
{
  const auto started = std::chrono::steady_clock::now();
  const std::string savePath = snapshot.path.empty()
                                   ? GetSavestatePath(snapshot.autosave, "", snapshot.created)
                                   : snapshot.path;
  auto savestate = CSavestateDatabase::AllocateSavestate();
  std::unique_ptr<ISavestate> loadedSavestate;
  if (snapshot.discState)
    savestate->SetDiscState(*snapshot.discState);
  uint8_t* memoryData = savestate->GetMemoryBuffer(snapshot.memorySize);
  std::memcpy(memoryData, snapshot.memory.get(), snapshot.memorySize);
  if (!snapshot.achievements.empty())
  {
    if (uint8_t* data = savestate->GetAchievementBuffer(snapshot.achievements.size()))
      std::memcpy(data, snapshot.achievements.data(), snapshot.achievements.size());
  }

  {
    std::unique_lock lock(m_savestateMutex);
    if (XFILE::CFile::Exists(savePath))
    {
      loadedSavestate = CSavestateDatabase::AllocateSavestate();
      if (!m_savestateDatabase->GetSavestate(savePath, *loadedSavestate))
        loadedSavestate.reset();
    }
  }
  savestate->SetType(snapshot.autosave ? SAVE_TYPE::AUTO : SAVE_TYPE::MANUAL);
  savestate->SetLabel(loadedSavestate ? loadedSavestate->Label() : "");
  savestate->SetCaption(CServiceBroker::GetGameServices().AchievementRuntime().GetRichPresence());
  savestate->SetCreated(snapshot.created);
  savestate->SetGameFileName(URIUtils::GetFileName(m_gamePath));
  savestate->SetTimestampFrames(snapshot.frames);
  savestate->SetTimestampWallClock(snapshot.wallClock);
  savestate->SetGameClientID(m_gameClientId);
  savestate->SetGameClientVersion(m_gameClientVersion);

  savestate->Finalize();
  bool success;
  {
    std::unique_lock lock(m_savestateMutex);
    success = m_savestateDatabase->AddSavestate(savePath, m_gamePath, *savestate);
  }
  if (success)
    m_renderManager.SaveThumbnail(CSavestateDatabase::MakeThumbnailPath(savePath), snapshot.video);
  else
    CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Failed to write savestate");
  m_guiMessenger.RefreshSavestates(savePath, savestate.get());
  CLog::Log(LOGDEBUG,
            "RetroPlayer[SAVE]: Frame {}: reused rewind {}, core {} us, capture/handoff {} us, "
            "background commit {} ms, success {}",
            snapshot.frames, snapshot.rewind, snapshot.serializeUs, snapshot.captureUs,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  started)
                .count(),
            success);
  return success;
}

bool CReversiblePlayback::LoadSavestate(const std::string& savestatePath)
{
  // Every route that loads a state comes through here - the in-game dialog,
  // JSON-RPC, the Python player API - so hardcore is answered once, rather
  // than at each caller. Creating a state is still allowed.
  if (HardcoreRestrictionsApply(*m_gameClient))
  {
    CLog::Log(LOGINFO, "RetroPlayer[SAVE]: Refusing to load a savestate in hardcore mode");
    GAME::CGameUtils::NotifyBlockedByHardcore(35308); // "Loading save states"
    return false;
  }

  const size_t memorySize =
      m_gameClient->GetSerializeSize(GAME::CGameClient::SerializeSizeMode::Restore);

  // Game client must support serialization
  if (memorySize == 0)
    return false;

  std::unique_lock playbackLock(m_mutex);
  CancelAutosave();
  if (m_saveWorker)
    m_saveWorker->Drain();
  auto clientLock = m_gameClient->LockForSnapshot();
  bool bSuccess = false;

  std::unique_ptr<ISavestate> savestate = CSavestateDatabase::AllocateSavestate();
  if (m_savestateDatabase->GetSavestate(savestatePath, *savestate))
  {
    // The size a client reports can change as it runs, so a savestate is
    // restored at its own size and the client decides whether it fits
    const size_t savedSize = savestate->GetMemorySize();

    if (!savestate->PrepareMemoryData(savedSize))
    {
      CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Failed to prepare memory data");
    }
    else
    {
      if (savedSize != memorySize)
        CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Savestate size is {}, client reports {}", savedSize,
                  memorySize);

      std::optional<GAME::CGameClientDiscModel> discModel;
      if (const auto discState = savestate->GetDiscState())
      {
        discModel.emplace();
        if (!m_gameClient->SupportsDiscControl() ||
            !m_gameClient->Discs().GetDiscsForSnapshot().ResolveState(*discState, *discModel))
        {
          CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Failed to resolve saved disc state");
          return false;
        }
        if (!m_gameClient->Discs().IsMediaSupported(*discModel))
        {
          CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Saved media is unsupported by the active core");
          return false;
        }
        CLog::Log(LOGDEBUG,
                  "RetroPlayer[SAVE]: Restoring disc state: slots={} selected={} ejected={}",
                  discState->slots.size(), discState->selectedSlot, discState->trayEjected);
      }

      const RestoreResult result = m_gameClient->Deserialize(savestate->GetMemoryData(), savedSize,
                                                             discModel ? &*discModel : nullptr);
      if (result == RestoreResult::Restored)
      {
        // After the emulator, so the runtime matches its machine state, and
        // unconditionally: a savestate written before this existed, or while
        // signed out, carries none, but the client still has to be told the
        // machine state jumped. Left untold, the progress it holds for the
        // timeline being abandoned would survive the restore.
        const uint8_t* const achievementData = savestate->GetAchievementData();
        const size_t achievementSize = savestate->GetAchievementSize();

        if (!m_gameClient->DeserializeAchievements(achievementData, achievementSize) &&
            achievementData != nullptr && achievementSize != 0)
        {
          // State the runtime would not take, from another runtime version or
          // a damaged file. Ask for a reset rather than leaving it: what it
          // still holds describes the timeline just abandoned, and carrying
          // that forward is how an achievement gets awarded unearned. The
          // savestate itself is fine, so the load is not failed for it.
          CLog::Log(LOGWARNING, "RetroPlayer[SAVE]: Achievement state refused, resetting runtime");

          m_gameClient->DeserializeAchievements(nullptr, 0);
        }

        if (m_memoryStream)
        {
          const uint64_t maxFrames = m_memoryStream->MaxFrameCount();
          m_memoryStream->Init(memorySize, maxFrames);
          m_discStateHistory.Clear();
          // Rewind frames are the client's current size
          if (savedSize == memorySize)
          {
            std::memcpy(m_memoryStream->BeginFrame(), savestate->GetMemoryData(), memorySize);
            const uint32_t discStateId =
                m_gameClient->SupportsDiscControl()
                    ? m_discStateHistory.Intern(m_gameClient->Discs().GetDiscsForSnapshot())
                    : 0;
            m_memoryStream->SubmitFrame(discStateId, savestate->TimestampFrames());
          }
          UpdatePlaybackStats();
        }
        m_totalFrameCount = savestate->TimestampFrames();
        m_restoreFailed = false;
        m_rewindFrameRendered = false;
        bSuccess = true;
        if (savestate->Type() == SAVE_TYPE::AUTO)
        {
          std::unique_lock savestateLock(m_savestateMutex);
          m_autosavePath = savestatePath;
        }
      }
      else if (result == RestoreResult::StateUncertain)
      {
        LatchRestoreFailure();
      }
    }
  }

  return bSuccess;
}

void CReversiblePlayback::FrameEvent()
{
  std::unique_lock lock(m_mutex);
  const auto frameStart = std::chrono::steady_clock::now();
  if (!m_restoreFailed && !m_rewindFrameRendered)
  {
    // Input scanning calls back into the client from another thread.
    lock.unlock();
    m_gameClient->PollInput();
    lock.lock();
  }
  std::unique_lock clientLock = m_gameClient->LockForSnapshot();

  if (m_restoreFailed)
    return;

  const uint8_t* runaheadState = nullptr;

  // The rewind preview has already run and updated the frame rate.
  if (!m_rewindFrameRendered)
  {
    if (const unsigned int runaheadFrames = PrepareRunahead(); runaheadFrames > 0)
    {
      if (m_runaheadHeld)
        RunHeldFrame();
      else
        runaheadState = RunaheadFrame(runaheadFrames);
      if (m_restoreFailed)
        return;
    }
    else
      m_gameClient->RunFrame(false);
    UpdateFrameRate();

    if (!m_memoryStreamSized)
      UpdateMemoryStream();
  }

  InitializeSaveWorker();
  AddFrame(runaheadState);

  // Rewind's copy of the state is part of what the frame costs
  if (runaheadState != nullptr)
    CheckRunaheadSpeed(std::chrono::steady_clock::now() - frameStart);
}

unsigned int CReversiblePlayback::PrepareRunahead()
{
  if (m_runaheadReset.exchange(false))
  {
    m_runaheadStatus = RunaheadStatus::Ready;
    m_runaheadRestoreChecked = false;
    m_runaheadHeld = false;
    m_runaheadCost = {};
    m_runaheadCostFrames = 0;
    m_runaheadSlowChecks = 0;
    m_runaheadFramesLimit = 0;
  }

  const unsigned int frames = RunaheadFramesToRun();
  if (frames == 0 || m_runaheadStatus == RunaheadStatus::Failed ||
      m_runaheadStatus == RunaheadStatus::TooSlow || m_gameLoop.GetSpeed() != 1.0)
  {
    if (frames == 0 && !m_runaheadState.empty())
      m_runaheadState = {};
    return 0;
  }

  // An ordinary frame can't stand in for one: it has effects outside the
  // emulator's state, such as evaluating achievements, that a restore doesn't
  // undo
  if (!m_gameClient->SupportsSpeculativeFrames())
  {
    if (m_runaheadStatus != RunaheadStatus::Unsupported)
    {
      m_runaheadStatus = RunaheadStatus::Unsupported;
      CLog::Log(LOGINFO, "RetroPlayer[SAVE]: Run-ahead held off: {} can't run speculative frames",
                m_gameClient->ID());
    }
    return 0;
  }

  // Run-ahead restores a state every frame, which only works if running on
  // from a restored state gives the same frames. libretro's core info says
  // which cores do, and RetroArch holds run-ahead off for the rest.
  using SavestateFeatures = GAME::CGameClient::SavestateFeatures;
  const SavestateFeatures savestateFeatures = m_gameClient->GetSavestateFeatures();
  if (savestateFeatures != SavestateFeatures::UNKNOWN &&
      savestateFeatures != SavestateFeatures::DETERMINISTIC)
  {
    if (m_runaheadStatus != RunaheadStatus::NotDeterministic)
    {
      m_runaheadStatus = RunaheadStatus::NotDeterministic;
      CLog::Log(LOGINFO,
                "RetroPlayer[SAVE]: Run-ahead held off: {} rates its states below deterministic",
                m_gameClient->ID());
    }
    return 0;
  }

  // Sound the client sends from its own thread can't be matched to a frame, so
  // the sound of frames that are rolled back would be heard
  if (m_streamManager.AudioSentOffFrameThread())
  {
    if (m_runaheadStatus != RunaheadStatus::AudioOffFrameThread)
    {
      m_runaheadStatus = RunaheadStatus::AudioOffFrameThread;
      CLog::Log(LOGINFO,
                "RetroPlayer[SAVE]: Run-ahead held off: {} sends sound from its own thread",
                m_gameClient->ID());
    }
    return 0;
  }

  if (m_gameClient->GetSerializeSize() == 0)
    return 0;

  return frames;
}

const uint8_t* CReversiblePlayback::RunaheadFrame(unsigned int frames)
{
  const size_t memorySize = m_gameClient->GetSerializeSize();

  // The real frame is hidden; only the last speculative frame is presented, so
  // exactly one frame of audio and video is produced per frame of real time.
  // The client sets its motors on every frame it runs, and only the last state
  // reaches the controller.
  m_gameClient->Input().HoldRumble();
  m_streamManager.SuppressAudio(true);
  m_streamManager.EnableVideo(false);
  m_gameClient->RunFrame(false);

  m_runaheadState.resize(memorySize);
  const bool serialized = m_gameClient->SerializeSpeculative(m_runaheadState.data(), memorySize);
  bool ranAhead = serialized;
  bool restored = true;

  // A client that can't load back the state it saved would only find out after
  // the frames ahead, past the real frame. Asked now, nothing has moved yet.
  bool restoresState = true;
  if (serialized && !m_runaheadRestoreChecked)
  {
    restoresState = m_gameClient->RestoreState(m_runaheadState.data(), memorySize);
    m_runaheadRestoreChecked = restoresState;
    ranAhead = restoresState;
  }

  if (serialized && restoresState)
  {
    unsigned int ran = 0;

    // Speculative frames don't poll, so they repeat the input of the real frame
    for (unsigned int frame = 1; frame <= frames && ranAhead; ++frame)
    {
      const bool lastFrame = (frame == frames);
      m_streamManager.SuppressAudio(!lastFrame);
      m_streamManager.EnableVideo(lastFrame);
      ranAhead = m_gameClient->RunFrameSpeculative();
      if (ranAhead)
        ++ran;
    }

    // A client that refuses its first speculative frame is still at the real
    // frame, and loading a state can upset one that is starting up, such as a
    // C64 typing the command that loads its tape
    const bool refused = !ranAhead && !m_gameClient->SupportsSpeculativeFrames();
    if (ran > 0 || !refused)
      restored = m_gameClient->RestoreState(m_runaheadState.data(), memorySize);
  }

  m_streamManager.SuppressAudio(false);
  m_streamManager.EnableVideo(true);
  // A failed restore leaves the client past the real frame and pauses the
  // game, so its rumble would be left running
  m_gameClient->Input().ReleaseRumble(restored);

  // The client is left somewhere past the real frame
  if (!restored)
  {
    m_runaheadStatus = RunaheadStatus::Failed;
    LatchRestoreFailure();
    return nullptr;
  }

  // A client may refuse a state it couldn't load back yet, such as while a tape
  // is loading. This frame's picture is lost, and the next ones run as they are
  // until it gives one.
  if (!serialized)
  {
    CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Run-ahead held off: the client refused a state");
    m_runaheadHeld = true;
    return nullptr;
  }

  if (!ranAhead)
  {
    // A client that turned out not to support them is held off instead
    if (m_gameClient->SupportsSpeculativeFrames())
    {
      CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Run-ahead disabled: client failed to {}",
                !restoresState ? "restore its state" : "run a speculative frame");
      m_runaheadStatus = RunaheadStatus::Failed;
    }
    return nullptr;
  }

  return m_runaheadState.data();
}

void CReversiblePlayback::CheckRunaheadSpeed(std::chrono::steady_clock::duration cost)
{
  // Frames are held to the frame rate they ran at
  const double frameRate = m_gameClient->GetFrameRate();
  if (frameRate != m_runaheadCostFrameRate)
  {
    m_runaheadCost = {};
    m_runaheadCostFrames = 0;
    m_runaheadSlowChecks = 0;
    m_runaheadCostFrameRate = frameRate;
  }

  m_runaheadCost += cost;
  ++m_runaheadCostFrames;
  if (m_runaheadCost < std::chrono::seconds(1))
    return;

  const double averageMs =
      std::chrono::duration<double, std::milli>(m_runaheadCost).count() / m_runaheadCostFrames;
  m_runaheadCost = {};
  m_runaheadCostFrames = 0;

  // A client that can't run the frames ahead in the time a frame lasts runs the
  // game below full speed, which is worse than the lag run-ahead removes
  if (frameRate <= 0.0 || averageMs <= 1000.0 / frameRate)
  {
    m_runaheadSlowChecks = 0;
    return;
  }

  // A single stall, such as a shader compile, can fill a whole check on its own
  if (++m_runaheadSlowChecks < 2)
    return;

  m_runaheadSlowChecks = 0;
  if (const unsigned int frames = RunaheadFramesToRun(); frames > 1)
  {
    m_runaheadFramesLimit = frames - 1;
    CLog::Log(
        LOGINFO,
        "RetroPlayer[SAVE]: Run-ahead lowered to {} frame(s): {} takes {:.1f} ms a frame with "
        "{}, more than the {:.1f} ms a frame lasts",
        m_runaheadFramesLimit, m_gameClient->ID(), averageMs, frames, 1000.0 / frameRate);
    return;
  }

  m_runaheadStatus = RunaheadStatus::TooSlow;
  CLog::Log(LOGINFO,
            "RetroPlayer[SAVE]: Run-ahead held off: {} takes {:.1f} ms a frame with it, more than "
            "the {:.1f} ms a frame lasts",
            m_gameClient->ID(), averageMs, 1000.0 / frameRate);
}

unsigned int CReversiblePlayback::RunaheadFramesToRun() const
{
  const unsigned int frames = m_runaheadFrames;
  return m_runaheadFramesLimit > 0 ? std::min(frames, m_runaheadFramesLimit) : frames;
}

void CReversiblePlayback::RunHeldFrame()
{
  m_gameClient->RunFrame(false);

  const size_t memorySize = m_gameClient->GetSerializeSize();
  m_runaheadState.resize(memorySize);
  m_runaheadHeld = !m_gameClient->SerializeSpeculative(m_runaheadState.data(), memorySize);
  if (!m_runaheadHeld)
    CLog::Log(LOGDEBUG, "RetroPlayer[SAVE]: Run-ahead resumed");
}

void CReversiblePlayback::UpdateRunahead()
{
  const GAME::CGameSettings& gameSettings = CServiceBroker::GetGameServices().GameSettings();

  const unsigned int frames = gameSettings.RunaheadEnabled() ? gameSettings.RunaheadFrames() : 0;
  if (frames == m_runaheadFrames.exchange(frames))
    return;

  m_runaheadReset = true;

  if (frames == 0)
    CLog::Log(LOGINFO, "RetroPlayer[SAVE]: Run-ahead disabled");
  else
    CLog::Log(LOGINFO, "RetroPlayer[SAVE]: Run-ahead: {} frame(s) ahead, {} client runs per frame",
              frames, frames + 1);
}

void CReversiblePlayback::RewindEvent()
{
  m_gameClient->PollInput();

  std::unique_lock lock(m_mutex);
  std::unique_lock clientLock = m_gameClient->LockForSnapshot();

  if (m_restoreFailed || RewindFrames(1) != RestoreResult::Restored)
    return;

  m_gameClient->RunFrame(false);
  m_rewindFrameRendered = true;
  UpdateFrameRate();
}

void CReversiblePlayback::EndEvent()
{
  // Deliberately does not destroy the rendering context.
  //
  // The game loop ends before the client is unloaded, and a hardware-rendering
  // client releases its GPU resources as it unloads. Destroying the context
  // here leaves those calls to land on whatever context is current by then --
  // Kodi's own -- where they unbind the vertex array object every one of its
  // draws depends on, and the GUI renders nothing from that point on.
  //
  // The context is destroyed when the rendering stream closes, which happens
  // while the client is unloading and its context is still current.
}

void CReversiblePlayback::AddFrame(const uint8_t* runaheadState /* = nullptr */)
{
  // Playback lock precedes the client lock for every snapshot and timeline change.
  auto clientLock = m_gameClient->LockForSnapshot();
  int64_t serializeUs = 0;
  bool serialized = false;
  if (m_memoryStream)
  {
    const bool measure = m_autosaveCapture.IsPending();
    const auto started =
        measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

    // A state saved for run-ahead may only be one the client can load back
    // that way, and rewind loads its states as ordinary ones
    if (runaheadState != nullptr && m_runaheadState.size() == m_memoryStream->FrameSize() &&
        !m_gameClient->HasSpeculativeStates())
    {
      std::memcpy(m_memoryStream->BeginFrame(), runaheadState, m_runaheadState.size());
      serialized = true;
    }
    else
    {
      serialized =
          m_gameClient->Serialize(m_memoryStream->BeginFrame(), m_memoryStream->FrameSize());
    }

    if (measure)
      serializeUs = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - started)
                        .count();
    if (serialized)
    {
      uint32_t discStateId = 0;
      if (m_gameClient->SupportsDiscControl())
      {
        m_gameClient->Discs().RefreshDiscState();
        discStateId = m_discStateHistory.Intern(m_gameClient->Discs().GetDiscsForSnapshot());
      }
      m_memoryStream->SubmitFrame(discStateId, m_totalFrameCount + 1);
      UpdatePlaybackStats();
    }
  }
  ++m_totalFrameCount;
  m_rewindFrameRendered = false;
  ProcessAutosave(serialized, serializeUs);
}

void CReversiblePlayback::ProcessAutosave(bool serialized, int64_t serializeUs)
{
  if (!m_saveWorker)
    return;

  if (m_snapshotReady)
  {
    if (m_saveWorker->TrySubmit(m_pendingSnapshot))
      m_snapshotReady = false;
    return;
  }
  if (!m_autosaveCapture.IsPending())
    return;
  if (!m_pendingSnapshot)
    m_pendingSnapshot = m_saveWorker->TryAcquire();
  if (!m_pendingSnapshot)
    return;

  auto& snapshot = *m_pendingSnapshot;
  const auto started = std::chrono::steady_clock::now();
  m_snapshotReady = m_autosaveCapture.CaptureFrame(
      m_memoryStream.get(), serialized, snapshot.memory,
      [this, &snapshot]
      {
        const auto coreStarted = std::chrono::steady_clock::now();
        snapshot.Reserve(
            m_gameClient->GetSerializeSize(GAME::CGameClient::SerializeSizeMode::Fresh));
        const bool success = m_gameClient->Serialize(
            reinterpret_cast<uint8_t*>(snapshot.memory.get()), snapshot.memorySize);
        snapshot.serializeUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now() - coreStarted)
                                   .count();
        return success;
      },
      [this, &snapshot, serialized, serializeUs]
      {
        CaptureMetadata(snapshot);
        snapshot.rewind = serialized;
        if (serialized)
        {
          snapshot.serializeUs = serializeUs;
          // The rewind frame that replaces the buffer has the stream's size
          snapshot.memorySize = m_memoryStream->FrameSize();
          snapshot.memoryCapacity = snapshot.memorySize;
        }
        snapshot.captureUs = 0;
      });
  snapshot.captureUs += std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - started)
                            .count();
  if (m_snapshotReady)
  {
    if (m_saveWorker->TrySubmit(m_pendingSnapshot))
      m_snapshotReady = false;
  }
}

void CReversiblePlayback::UpdateFrameRate()
{
  const double previousFrameRate = m_gameLoop.FPS();
  m_gameLoop.SetFrameRate(m_gameClient->GetFrameRate());

  if (m_gameLoop.FPS() != previousFrameRate)
    UpdateMemoryStream();
}

RestoreResult CReversiblePlayback::RewindFrames(uint64_t frames)
{
  std::unique_lock lock(m_mutex);
  InvalidateAutosave();
  std::unique_lock clientLock = m_gameClient->LockForSnapshot();

  RestoreResult result = RestoreResult::Rejected;
  if (m_memoryStream)
  {
    const uint64_t rewound = m_memoryStream->RewindFrames(frames);
    if (rewound > 0)
    {
      const RestoreResult targetResult = RestoreFrame();
      if (targetResult == RestoreResult::Restored)
      {
        m_totalFrameCount = m_memoryStream->GetFrameCounter();
        UpdatePlaybackStats();
        return RestoreResult::Restored;
      }
      else
      {
        const uint64_t rolledBack = m_memoryStream->AdvanceFrames(rewound);
        if (rolledBack != rewound || (targetResult == RestoreResult::StateUncertain &&
                                      RestoreFrame() != RestoreResult::Restored))
        {
          result = RestoreResult::StateUncertain;
          LatchRestoreFailure();
        }
      }
    }
    UpdatePlaybackStats();
  }

  return result;
}

RestoreResult CReversiblePlayback::AdvanceFrames(uint64_t frames)
{
  std::unique_lock lock(m_mutex);
  InvalidateAutosave();
  std::unique_lock clientLock = m_gameClient->LockForSnapshot();

  RestoreResult result = RestoreResult::Rejected;
  if (m_memoryStream)
  {
    const uint64_t advanced = m_memoryStream->AdvanceFrames(frames);
    if (advanced > 0)
    {
      const RestoreResult targetResult = RestoreFrame();
      if (targetResult == RestoreResult::Restored)
      {
        m_totalFrameCount = m_memoryStream->GetFrameCounter();
        UpdatePlaybackStats();
        return RestoreResult::Restored;
      }
      else
      {
        const uint64_t rolledBack = m_memoryStream->RewindFrames(advanced);
        if (rolledBack != advanced || (targetResult == RestoreResult::StateUncertain &&
                                       RestoreFrame() != RestoreResult::Restored))
        {
          result = RestoreResult::StateUncertain;
          LatchRestoreFailure();
        }
      }
    }
    UpdatePlaybackStats();
  }

  return result;
}

RestoreResult CReversiblePlayback::RestoreFrame()
{
  const uint32_t discStateId = m_memoryStream->GetDiscStateID();
  const auto* discModel = m_discStateHistory.Get(discStateId);
  if (discStateId != 0 && !discModel)
  {
    CLog::Log(LOGERROR, "RetroPlayer[DISC]: Missing rewind disc state {}", discStateId);
    return RestoreResult::Rejected;
  }
  if (discModel && !(m_gameClient->Discs().GetDiscsForSnapshot() == *discModel))
  {
    const auto selected = discModel->GetSelectedDiscIndex();
    CLog::Log(LOGDEBUG,
              "RetroPlayer[DISC]: Restoring rewind disc state {}: slots={} selected={} ejected={}",
              discStateId, discModel->Size(), selected ? static_cast<int64_t>(*selected) : -1,
              discModel->IsEjected());
  }
  const RestoreResult result = m_gameClient->Deserialize(m_memoryStream->CurrentFrame(),
                                                         m_memoryStream->FrameSize(), discModel);
  if (result == RestoreResult::Restored)
    m_rewindFrameRendered = false;
  return result;
}

void CReversiblePlayback::LatchRestoreFailure()
{
  InvalidateAutosave();
  if (!m_restoreFailed)
    CLog::Log(LOGERROR, "RetroPlayer[SAVE]: Machine state restore failed, pausing playback");
  m_restoreFailed = true;
  m_gameLoop.PauseAsync();
}

void CReversiblePlayback::UpdatePlaybackStats()
{
  m_pastFrameCount = m_memoryStream->PastFramesAvailable();
  m_futureFrameCount = m_memoryStream->FutureFramesAvailable();

  const uint64_t played = m_pastFrameCount + (m_memoryStream->CurrentFrame() ? 1 : 0);
  const uint64_t total = m_memoryStream->MaxFrameCount();
  const uint64_t cached = m_futureFrameCount;

  m_playTimeMs = MathUtils::round_int(1000.0 * played / m_gameLoop.FPS());
  m_totalTimeMs = MathUtils::round_int(1000.0 * total / m_gameLoop.FPS());
  m_cacheTimeMs = MathUtils::round_int(1000.0 * cached / m_gameLoop.FPS());
}

void CReversiblePlayback::Notify(const Observable& obs, const ObservableMessage msg)
{
  switch (msg)
  {
    case ObservableMessageSettingsChanged:
      UpdateMemoryStream();
      UpdateRunahead();
      break;
    default:
      break;
  }
}

void CReversiblePlayback::UpdateMemoryStream()
{
  std::unique_lock lock(m_mutex);

  GAME::CGameSettings& gameSettings = CServiceBroker::GetGameServices().GameSettings();

  // Hardcore forbids rewind, so the buffer isn't allocated at all. It costs a
  // fraction of the savestate size for every frame of the rewind window.
  const bool rewindEnabled =
      gameSettings.RewindEnabled() && !HardcoreRestrictionsApply(*m_gameClient);
  const size_t memorySize = rewindEnabled ? m_gameClient->GetSerializeSize() : 0;

  if (rewindEnabled && memorySize > 0)
  {
    unsigned int rewindBufferSec = gameSettings.MaxRewindTimeSec();
    if (rewindBufferSec < 10)
      rewindBufferSec = 10; // Sanity check

    unsigned int frameCount = MathUtils::round_int(rewindBufferSec * m_gameLoop.FPS());

    if (!m_memoryStream)
    {
      // Ceiling, not the real cost: the buffer keeps xor deltas of changed
      // words only. Worth logging because a large state and a long window put
      // that ceiling in the gigabytes.
      CLog::Log(LOGINFO,
                "RetroPlayer[SAVE]: Rewind buffer: {} frames of up to {} bytes ({:.1f} MB "
                "worst case) for {} seconds at {:.2f} fps",
                frameCount, memorySize,
                static_cast<double>(memorySize) * frameCount / (1024.0 * 1024.0), rewindBufferSec,
                m_gameLoop.FPS());

      m_memoryStream = std::make_unique<CDeltaPairMemoryStream>();
      m_memoryStream->Init(memorySize, frameCount);
    }

    if (m_memoryStream->MaxFrameCount() != frameCount)
    {
      m_memoryStream->SetMaxFrameCount(frameCount);
    }
  }
  else
  {
    InvalidateAutosave();
    m_memoryStream.reset();
    m_discStateHistory.Clear();

    // Reset playback stats
    m_pastFrameCount = 0;
    m_futureFrameCount = 0;
    m_playTimeMs = 0;
    m_totalTimeMs = 0;
    m_cacheTimeMs = 0;
  }

  m_memoryStreamSized = !rewindEnabled || m_memoryStream != nullptr;
}
