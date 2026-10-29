/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GameClient.h"

#include "FileItem.h"
#include "GameClientCallbacks.h"
#include "GameClientExtractor.h"
#include "GameClientFastForward.h"
#include "GameClientInGameSaves.h"
#include "GameClientProperties.h"
#include "GameClientTranslator.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "addons/AddonManager.h"
#include "addons/BinaryAddonCache.h"
#include "addons/addoninfo/AddonInfo.h"
#include "addons/addoninfo/AddonType.h"
#include "filesystem/Directory.h"
#include "filesystem/SpecialProtocol.h"
#include "games/GameServices.h"
#include "games/addons/cheats/GameClientCheats.h"
#include "games/addons/cheevos/GameClientCheevos.h"
#include "games/addons/disc/GameClientDiscModel.h"
#include "games/addons/disc/GameClientDiscs.h"
#include "games/addons/input/GameClientInput.h"
#include "games/addons/streams/GameClientStreams.h"
#include "games/addons/streams/IGameClientStream.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <utility>

using namespace KODI;
using namespace GAME;

#define EXTENSION_SEPARATOR "|"
#define EXTENSION_WILDCARD "*"

#define GAME_PROPERTY_EXTENSIONS "extensions"
#define GAME_PROPERTY_SUPPORTS_VFS "supports_vfs"
#define GAME_PROPERTY_SUPPORTS_STANDALONE "supports_standalone"

// --- NormalizeExtension ------------------------------------------------------

namespace
{
constexpr const char* GAME_PROPERTY_SUPPORTS_DISC_CONTROL = "supports_disc_control";
constexpr const char* GAME_PROPERTY_PLATFORMS = "platforms";
constexpr const char* GAME_PROPERTY_LIBRETRO_CORE = "libretro_core";
constexpr const char* GAME_PROPERTY_SAVESTATE_FEATURES = "savestate_features";

// Any other value is unknown, which RetroArch treats as deterministic
CGameClient::SavestateFeatures ParseSavestateFeatures(const std::string& features)
{
  using SavestateFeatures = CGameClient::SavestateFeatures;
  // libretro's core info rates a core without savestates "null"
  if (features == "null" || features == "disabled")
    return SavestateFeatures::DISABLED;
  if (features == "basic")
    return SavestateFeatures::BASIC;
  if (features == "serialized")
    return SavestateFeatures::SERIALIZED;
  if (features == "deterministic")
    return SavestateFeatures::DETERMINISTIC;
  return SavestateFeatures::UNKNOWN;
}

/*!
 * \brief Holds a hardware-rendering client's context current for a call into it
 *
 * A client may make rendering calls anywhere inside a call, so its context has
 * to be current for the whole of it, on whichever thread the call runs on. It
 * must not be left current afterwards: that thread is often Kodi's own
 * rendering thread, which needs its binding back to present.
 */
class CClientFrameScope
{
public:
  explicit CClientFrameScope(KODI::GAME::CGameClientStreams& streams) : m_streams(streams)
  {
    m_bBound = m_streams.BeginClientFrame();
  }

  ~CClientFrameScope()
  {
    if (m_bBound)
      m_streams.EndClientFrame();
  }

  //! \brief True if the client's context is current, or it needs none
  bool IsBound() const { return m_bBound; }

  CClientFrameScope(const CClientFrameScope&) = delete;
  CClientFrameScope& operator=(const CClientFrameScope&) = delete;

private:
  KODI::GAME::CGameClientStreams& m_streams;
  bool m_bBound{false};
};

/*
 * \brief Convert to lower case and canonicalize with a leading "."
 */
std::string NormalizeExtension(const std::string& strExtension)
{
  std::string ext = strExtension;

  if (!ext.empty() && ext != EXTENSION_WILDCARD)
  {
    StringUtils::ToLower(ext);

    if (ext[0] != '.')
      ext.insert(0, ".");
  }

  return ext;
}
} // namespace

// --- CGameClient -------------------------------------------------------------

CGameClient::CGameClient(const ADDON::AddonInfoPtr& addonInfo)
  : CAddonDll(addonInfo, ADDON::AddonType::GAMEDLL),
    m_subsystems(CGameClientSubsystem::CreateSubsystems(*this, *m_ifc.game, m_critSection)),
    m_bIsPlaying(false),
    m_fastForward(std::make_unique<CGameClientFastForward>())
{
  using namespace ADDON;

  std::vector<std::string> extensions = StringUtils::Split(
      Type(AddonType::GAMEDLL)->GetValue(GAME_PROPERTY_EXTENSIONS).asString(), EXTENSION_SEPARATOR);
  std::ranges::transform(extensions, std::inserter(m_extensions, m_extensions.begin()),
                         NormalizeExtension);

  // Check for wildcard extension
  if (m_extensions.contains(EXTENSION_WILDCARD))
  {
    m_bSupportsAllExtensions = true;
    m_extensions.clear();
  }

  m_bSupportsVFS =
      addonInfo->Type(AddonType::GAMEDLL)->GetValue(GAME_PROPERTY_SUPPORTS_VFS).asBoolean();
  m_bSupportsStandalone =
      addonInfo->Type(AddonType::GAMEDLL)->GetValue(GAME_PROPERTY_SUPPORTS_STANDALONE).asBoolean();
  m_supportsDiscControl = addonInfo->Type(AddonType::GAMEDLL)
                              ->GetValue(GAME_PROPERTY_SUPPORTS_DISC_CONTROL)
                              .asBoolean();

  std::tie(m_emulatorName, m_platforms) = ParseLibretroName(Name());

  const std::string platforms =
      addonInfo->Type(AddonType::GAMEDLL)->GetValue(GAME_PROPERTY_PLATFORMS).asString();
  if (!platforms.empty())
    m_platforms = platforms;

  m_libretroCore =
      addonInfo->Type(AddonType::GAMEDLL)->GetValue(GAME_PROPERTY_LIBRETRO_CORE).asString();
  m_savestateFeatures = ParseSavestateFeatures(
      addonInfo->Type(AddonType::GAMEDLL)->GetValue(GAME_PROPERTY_SAVESTATE_FEATURES).asString());
}

CGameClient::~CGameClient(void)
{
  CloseFile();
  CGameClientSubsystem::DestroySubsystems(m_subsystems);
}

std::string CGameClient::LibPath() const
{
  // If the game client requires a proxy, load its DLL instead
  if (m_ifc.game->props->proxy_dll_count > 0)
    return GetDllPath(m_ifc.game->props->proxy_dll_paths[0]);

  return CAddonDll::LibPath();
}

ADDON::AddonPtr CGameClient::GetRunningInstance() const
{
  using namespace ADDON;

  CBinaryAddonCache& addonCache = CServiceBroker::GetBinaryAddonCache();
  return addonCache.GetAddonInstance(ID(), Type());
}

bool CGameClient::SupportsPath() const
{
  return !m_extensions.empty() || m_bSupportsAllExtensions;
}

bool CGameClient::IsExtensionValid(const std::string& strExtension) const
{
  if (strExtension.empty())
    return false;

  if (SupportsAllExtensions())
    return true;

  return m_extensions.contains(NormalizeExtension(strExtension));
}

bool CGameClient::SupportsFolders() const
{
  // Libretro's mark for an emulator that boots a whole folder
  return m_extensions.contains(NormalizeExtension("/"));
}

bool CGameClient::Initialize(void)
{
  using namespace XFILE;

  // Ensure user profile directory exists for add-on
  if (!CDirectory::Exists(Profile()))
    CDirectory::Create(Profile());

  if (!AddonProperties().InitializeProperties())
    return false;

  m_ifc.game->toKodi->kodiInstance = this;
  m_ifc.game->toKodi->EnableHardwareRendering = cb_enable_hardware_rendering;
  m_ifc.game->toKodi->CloseGame = cb_close_game;
  m_ifc.game->toKodi->ReportMissingFile = cb_report_missing_file;
  m_ifc.game->toKodi->GetPlaybackSpeed = cb_get_playback_speed;
  m_ifc.game->toKodi->SetFastForwarding = cb_set_fast_forwarding;
  m_ifc.game->toKodi->SetSerializationQuirks = cb_set_serialization_quirks;
  m_ifc.game->toKodi->SetGameTiming = cb_set_game_timing;
  m_ifc.game->toKodi->OpenStream = cb_open_stream;
  m_ifc.game->toKodi->StartStream = cb_start_stream;
  m_ifc.game->toKodi->GetStreamBuffer = cb_get_stream_buffer;
  m_ifc.game->toKodi->AddStreamData = cb_add_stream_data;
  m_ifc.game->toKodi->ReleaseStreamBuffer = cb_release_stream_buffer;
  m_ifc.game->toKodi->CloseStream = cb_close_stream;
  m_ifc.game->toKodi->HwGetProcAddress = cb_hw_get_proc_address;
  m_ifc.game->toKodi->InputEvent = cb_input_event;
  m_ifc.game->toKodi->RCOnGameLoaded = cb_rc_on_game_loaded;
  m_ifc.game->toKodi->RCOnAchievementTriggered = cb_rc_on_achievement_triggered;
  m_ifc.game->toKodi->RCOnGameCompleted = cb_rc_on_game_completed;
  m_ifc.game->toKodi->RCOnRichPresenceUpdated = cb_rc_on_rich_presence_updated;
  m_ifc.game->toKodi->RCOnLoginResult = cb_rc_on_login_result;
  m_ifc.game->toKodi->RCOnAchievementProgress = cb_rc_on_achievement_progress;
  m_ifc.game->toKodi->RCOnServerError = cb_rc_on_server_error;
  m_ifc.game->toKodi->RCOnConnectionChanged = cb_rc_on_connection_changed;
  m_ifc.game->toKodi->RCOnChallengeIndicator = cb_rc_on_challenge_indicator;
  m_ifc.game->toKodi->RCOnAchievementProgressShow = cb_rc_on_achievement_progress_show;
  m_ifc.game->toKodi->RCOnAchievementProgressUpdate = cb_rc_on_achievement_progress_update;
  m_ifc.game->toKodi->RCOnAchievementProgressHide = cb_rc_on_achievement_progress_hide;
  m_ifc.game->toKodi->RCOnLeaderboardStarted = cb_rc_on_leaderboard_started;
  m_ifc.game->toKodi->RCOnLeaderboardFailed = cb_rc_on_leaderboard_failed;
  m_ifc.game->toKodi->RCOnLeaderboardSubmitted = cb_rc_on_leaderboard_submitted;
  m_ifc.game->toKodi->RCOnLeaderboardTrackerShow = cb_rc_on_leaderboard_tracker_show;
  m_ifc.game->toKodi->RCOnLeaderboardTrackerUpdate = cb_rc_on_leaderboard_tracker_update;
  m_ifc.game->toKodi->RCOnLeaderboardTrackerHide = cb_rc_on_leaderboard_tracker_hide;
  m_ifc.game->toKodi->RCOnLeaderboardScoreboard = cb_rc_on_leaderboard_scoreboard;
  m_ifc.game->toKodi->RCOnReset = cb_rc_on_reset;
  m_ifc.game->toKodi->RCOnSubsetCompleted = cb_rc_on_subset_completed;
  m_ifc.game->toKodi->RCOnAchievementSets = cb_rc_on_achievement_sets;

  memset(m_ifc.game->toAddon, 0, sizeof(KodiToAddonFuncTable_Game));

  // The client can set it while the instance is created
  m_serializeSizeVariable = false;

  if (CreateInstance(&m_ifc) == ADDON_STATUS_OK)
  {
    Input().Initialize();
    Cheevos().ObserveSettings();
    LogAddonProperties();
    return true;
  }

  NotifyError(GAME_ERROR_UNKNOWN);

  return false;
}

void CGameClient::Unload()
{
  Cheevos().StopObservingSettings();
  CloseFile();
  Streams().Deinitialize();
  Input().Deinitialize();

  DestroyInstance(&m_ifc);
}

bool CGameClient::OpenFile(const CFileItem& file,
                           RETRO::IStreamManager& streamManager,
                           IGameInputCallback* input)
{
  // Check if we should open in standalone mode
  if (file.GetDynPath().empty())
    return false;

  // Some cores "succeed" to load the file even if it doesn't exist
  if (!CFileUtils::Exists(file.GetDynPath()))
  {
    // Failed to play game
    // The required files can't be found.
    MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{35210},
        CVariant{CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35219)});
    return false;
  }

  // Resolve special:// URLs
  CURL translatedUrl(CSpecialProtocol::TranslatePath(file.GetDynPath()));

  // Remove file:// from URLs if add-on doesn't support VFS
  if (!m_bSupportsVFS)
  {
    if (translatedUrl.GetProtocol() == "file")
      translatedUrl.SetProtocol("");
  }

  std::string path = translatedUrl.Get();
  CLog::Log(LOGDEBUG, "GameClient: Loading {}", CURL::GetRedacted(path));

  std::unique_lock lock(m_critSection);

  if (!Initialized())
    return false;

  CloseFile();

  // Saves stay with the game, not with a copy taken out of its archive
  const std::string gamePath = path;

  if (!m_bSupportsVFS && URIUtils::IsInArchive(file.GetDynPath()))
  {
    path = CGameClientExtractor(SupportsFolders(), IsExtensionValid(".m3u"))
               .Extract(file.GetDynPath());
    if (path.empty())
    {
      // "Failed to play game"
      // "This game can only be played directly from a hard drive or partition. Compressed files must be extracted."
      MESSAGING::HELPERS::ShowOKDialogText(CVariant{35210}, CVariant{35214});
      return false;
    }
  }

  GAME_ERROR error = GAME_ERROR_FAILED;

  // Loading the game might require the stream subsystem to be initialized
  Streams().Initialize(streamManager);

  // Initialize disc control subsystem, if supported
  if (SupportsDiscControl())
    Discs().Initialize(path);

  // Before the game loads: the client signs in as part of identifying it
  Cheevos().SendCredentials();

  const auto loadGame = [this, &path]()
  {
    m_missingFile.clear();

    GAME_ERROR loadError = GAME_ERROR_FAILED;
    try
    {
      CClientFrameScope hwScope(Streams());
      if (!hwScope.IsBound())
      {
        CLog::Log(LOGERROR, "GameClient: Failed to make the client's context current");
        return GAME_ERROR_FAILED;
      }

      LogError(loadError = m_ifc.game->toAddon->LoadGame(m_ifc.game, path.c_str()), "LoadGame()");
    }
    catch (...)
    {
      LogException("LoadGame()");
    }
    return loadError;
  };

  error = loadGame();

  if (error != GAME_ERROR_NO_ERROR)
  {
    NotifyError(error);
    Streams().Deinitialize();
    return false;
  }

  if (!InitializeGameplay(gamePath, path, streamManager, input))
  {
    NotifyError(GAME_ERROR_UNKNOWN);
    Streams().Deinitialize();
    return false;
  }

  // After the game is up, so a cheat is applied to something that can take it
  Cheats().Load(gamePath);

  return true;
}

bool CGameClient::OpenStandalone(RETRO::IStreamManager& streamManager, IGameInputCallback* input)
{
  CLog::Log(LOGDEBUG, "GameClient: Loading {} in standalone mode", ID());

  std::unique_lock lock(m_critSection);

  if (!Initialized())
    return false;

  CloseFile();

  GAME_ERROR error = GAME_ERROR_FAILED;

  // Loading the game might require the stream subsystem to be initialized
  Streams().Initialize(streamManager);

  // As for a game loaded from a file. Standalone clients can support
  // achievements too, and sending nothing is how a session left over from a
  // player who has since signed out gets dropped
  Cheevos().SendCredentials();

  try
  {
    {
      CClientFrameScope hwScope(Streams());
      if (!hwScope.IsBound())
      {
        CLog::Log(LOGERROR, "GameClient: Failed to make the client's context current");
        error = GAME_ERROR_FAILED;
      }
      else
        LogError(error = m_ifc.game->toAddon->LoadStandalone(m_ifc.game), "LoadStandalone()");
    }
  }
  catch (...)
  {
    LogException("LoadStandalone()");
  }

  if (error != GAME_ERROR_NO_ERROR)
  {
    NotifyError(error);
    Streams().Deinitialize();
    return false;
  }

  if (!InitializeGameplay("", "", streamManager, input))
  {
    NotifyError(GAME_ERROR_UNKNOWN);
    Streams().Deinitialize();
    return false;
  }

  return true;
}

bool CGameClient::InitializeGameplay(const std::string& gamePath,
                                     const std::string& mediaPath,
                                     RETRO::IStreamManager& streamManager,
                                     IGameInputCallback* input)
{
  // Whether frames can be run ahead is a property of the game as well as the
  // client: a core may refuse for one game and not the next
  m_speculativeSupported = true;

  const bool gameInfoLoaded = LoadGameInfo();
  if (!gameInfoLoaded)
  {
    UnloadGame();
    return false;
  }
  if (SupportsDiscControl())
    Discs().RefreshDiscState();

  Input().Start(input);

  m_bIsPlaying = true;
  m_hasFrameRun = false;
  m_framesRun = 0;
  m_noSerializeSize = false;
  m_gamePath = gamePath;
  m_mediaPath = mediaPath;
  m_input = input;

  m_inGameSaves = std::make_unique<CGameClientInGameSaves>(this, m_ifc.game);
  m_inGameSaves->Load();

  return true;
}

bool CGameClient::LoadGameInfo()
{
  CClientFrameScope hwScope(Streams());
  if (!hwScope.IsBound())
    return false;

  bool bRequiresGameLoop;
  try
  {
    bRequiresGameLoop = m_ifc.game->toAddon->RequiresGameLoop(m_ifc.game);
  }
  catch (...)
  {
    LogException("RequiresGameLoop()");
    return false;
  }

  // Get information about system timings
  // Can be called only after retro_load_game()
  game_system_timing timingInfo = {};

  bool bSuccess = false;
  try
  {
    bSuccess =
        LogError(m_ifc.game->toAddon->GetGameTiming(m_ifc.game, &timingInfo), "GetGameTiming()");
  }
  catch (...)
  {
    LogException("GetGameTiming()");
  }

  if (!bSuccess)
  {
    CLog::Log(LOGERROR, "GameClient: Failed to get timing info");
    return false;
  }

  // A client declaring no frame rate leaves the loop with nothing to pace
  // against, so it runs as fast as the machine allows; one declaring no sample
  // rate gets no audio stream and plays silently.
  CLog::Log(LOGINFO, "GameClient: {} declares {:.3f} fps, {:.0f} Hz audio", ID(), timingInfo.fps,
            timingInfo.sample_rate);

  if (timingInfo.fps <= 0.0)
    CLog::Log(LOGERROR, "GameClient: {} declared no frame rate, the game will not be paced", ID());
  if (timingInfo.sample_rate <= 0.0)
    CLog::Log(LOGERROR, "GameClient: {} declared no sample rate, the game will be silent", ID());

  GAME_REGION region;
  try
  {
    region = m_ifc.game->toAddon->GetRegion(m_ifc.game);
  }
  catch (...)
  {
    LogException("GetRegion()");
    return false;
  }

  // Deliberately does not ask the client how large a savestate is. A client
  // serializes the machine it emulates, and some clients build that machine
  // while booting the game, so there is nothing to measure until a frame has
  // run. Nothing needs the answer this early: it is asked for on first use.

  CLog::Log(LOGINFO, "GAME: ---------------------------------------");
  CLog::Log(LOGINFO, "GAME: Game loop:      {}", bRequiresGameLoop ? "true" : "false");
  CLog::Log(LOGINFO, "GAME: FPS:            {:f}", timingInfo.fps);
  CLog::Log(LOGINFO, "GAME: Sample Rate:    {:f}", timingInfo.sample_rate);
  CLog::Log(LOGINFO, "GAME: Region:         {}", CGameClientTranslator::TranslateRegion(region));
  CLog::Log(LOGINFO, "GAME: ---------------------------------------");

  m_bRequiresGameLoop = bRequiresGameLoop;
  m_framerate = timingInfo.fps;
  m_samplerate = timingInfo.sample_rate;
  m_region = region;

  return true;
}

void CGameClient::NotifyError(GAME_ERROR error)
{
  std::string missingResource;

  if (error == GAME_ERROR_RESTRICTED)
    missingResource = GetMissingResource();

  if (Streams().HardwareRenderingRefused())
  {
    const std::string& wanted = Streams().HardwareRenderingRefusedWanted();
    const std::string& available = Streams().HardwareRenderingRefusedAvailable();

    if (!available.empty())
    {
      // Failed to play game
      MESSAGING::HELPERS::ShowOKDialogText(
          CVariant{35210},
          CVariant{StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35300), wanted,
              available)});
    }
    else
    {
      // Failed to play game
      MESSAGING::HELPERS::ShowOKDialogText(
          CVariant{35210},
          CVariant{StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35301), wanted)});
    }
  }
  else if (!missingResource.empty())
  {
    // Failed to play game
    // This game requires the following add-on: %s
    MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{35210},
        CVariant{StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35211),
            missingResource)});
  }
  else if (error == GAME_ERROR_MISSING_FILES)
  {
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    // Failed to play game
    // The emulator "%s" couldn't find %s, a file it needs.
    // The emulator "%s" couldn't find files it needs, such as BIOS files.
    MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{35210},
        CVariant{m_missingFile.empty()
                     ? StringUtils::Format(strings.Get(35241), Name())
                     : StringUtils::Format(strings.Get(35240), Name(), m_missingFile)});
  }
  else
  {
    // Failed to play game
    // The emulator "%s" had an internal error.
    MESSAGING::HELPERS::ShowOKDialogText(
        CVariant{35210},
        CVariant{StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(35213), Name())});
  }
}

std::string CGameClient::GetMissingResource()
{
  using namespace ADDON;

  std::string strAddonId;

  const auto& dependencies = GetDependencies();
  for (auto it = dependencies.begin(); it != dependencies.end(); ++it)
  {
    const std::string& strDependencyId = it->id;
    if (StringUtils::StartsWith(strDependencyId, "resource.games"))
    {
      AddonPtr addon;
      const bool bInstalled =
          CServiceBroker::GetAddonMgr().GetAddon(strDependencyId, addon, OnlyEnabled::CHOICE_YES);
      if (!bInstalled)
      {
        strAddonId = strDependencyId;
        break;
      }
    }
  }

  return strAddonId;
}

void CGameClient::Reset()
{
  std::unique_lock lock(m_critSection);

  if (m_bIsPlaying)
  {
    try
    {
      {
        CClientFrameScope hwScope(Streams());
        if (!hwScope.IsBound())
          CLog::Log(LOGERROR, "GameClient: Failed to make the client's context current");
        else
          LogError(m_ifc.game->toAddon->Reset(m_ifc.game), "Reset()");
      }
    }
    catch (...)
    {
      LogException("Reset()");
    }
  }
}

void CGameClient::CloseFile()
{
  std::unique_lock lock(m_critSection);

  m_missingFile.clear();

  if (m_bIsPlaying)
  {
    // While the client is still up, so the cheats can be switched off on it
    Cheats().Clear();

    m_inGameSaves->Save();
    m_inGameSaves.reset();

    m_bIsPlaying = false;
    m_hasFrameRun = false;
    m_framesRun = 0;
    m_gamePath.clear();
    m_mediaPath.clear();
    m_serializeSize = 0;
    m_noSerializeSize = false;
    m_input = nullptr;
    m_fastForward->Reset();

    Input().Stop();

    if (SupportsDiscControl())
      Discs().Deinitialize();

    UnloadGame();

    Cheevos().OnGameClosed();

    Streams().Deinitialize();
  }
}

bool CGameClient::UnloadGame()
{
  try
  {
    CClientFrameScope hwScope(Streams());
    if (hwScope.IsBound())
      Streams().DestroyHwContext();
    else
    {
      CLog::Log(LOGERROR, "GameClient: Client context unavailable; skipping HwContextDestroy() and "
                          "attempting UnloadGame() without a bound client context");
      Streams().AbandonHwContext();
    }

    return LogError(m_ifc.game->toAddon->UnloadGame(m_ifc.game), "UnloadGame()");
  }
  catch (...)
  {
    LogException("UnloadGame()");
  }
  return false;
}

void CGameClient::PollInput()
{
  IGameInputCallback* input;

  {
    std::unique_lock lock(m_critSection);
    input = m_input;
  }

  // The event scanner calls back into the client on another thread while this waits.
  if (input)
    input->PollInput();
}

bool CGameClient::SupportsSpeculativeFrames() const
{
  return m_ifc.game->toAddon->RunFrameSpeculative != nullptr && m_speculativeSupported;
}

bool CGameClient::RunFrameSpeculative()
{
  if (!SupportsSpeculativeFrames())
    return false;

  std::unique_lock lock(m_critSection);

  if (!m_bIsPlaying)
    return false;

  try
  {
    CClientFrameScope hwScope(Streams());
    if (!hwScope.IsBound())
      return false;

    const GAME_ERROR error = m_ifc.game->toAddon->RunFrameSpeculative(m_ifc.game);
    if (error == GAME_ERROR_NOT_IMPLEMENTED)
    {
      CLog::Log(LOGINFO, "GAME: {} can't run speculative frames", ID());
      m_speculativeSupported = false;
      return false;
    }
    if (!LogError(error, "RunFrameSpeculative()"))
      return false;

    const GAME_ERROR audioError = m_ifc.game->toAddon->AudioAvailable(m_ifc.game);
    if (audioError != GAME_ERROR_NO_ERROR && audioError != GAME_ERROR_NOT_IMPLEMENTED)
      LogError(audioError, "AudioAvailable()");

    return true;
  }
  catch (...)
  {
    LogException("RunFrameSpeculative()");
  }

  return false;
}

void CGameClient::RunFrame(bool pollInput)
{
  if (pollInput)
    PollInput();

  std::unique_lock lock(m_critSection);

  if (m_bIsPlaying)
  {
    try
    {
      {
        CClientFrameScope hwScope(Streams());
        if (!hwScope.IsBound() ||
            !LogError(m_ifc.game->toAddon->RunFrame(m_ifc.game), "RunFrame()"))
          return;
        m_hasFrameRun = true;
        if (m_framesRun < SAVESTATE_SIZE_FRAMES)
          ++m_framesRun;

        // A client using the asynchronous audio interface produces no audio of
        // its own accord: it waits to be asked, once per frame, and writes what
        // it has from this thread. One that is never asked is silent, and since
        // the frame rate is paced against the audio it delivers, it also runs as
        // fast as the machine allows. Clients on the ordinary synchronous path
        // answer this with GAME_ERROR_NOT_IMPLEMENTED and are unaffected.
        const GAME_ERROR audioError = m_ifc.game->toAddon->AudioAvailable(m_ifc.game);
        if (audioError != GAME_ERROR_NO_ERROR && audioError != GAME_ERROR_NOT_IMPLEMENTED)
          LogError(audioError, "AudioAvailable()");
      }
    }
    catch (...)
    {
      LogException("RunFrame()");
    }
  }
}

size_t CGameClient::GetSerializeSize(SerializeSizeMode mode) const
{
  std::unique_lock lock(m_critSection);

  // A zero size during boot may become usable after another frame.
  const bool fresh = mode == SerializeSizeMode::Fresh && m_serializeSizeVariable;
  if ((m_serializeSize == 0 || fresh) && m_bIsPlaying &&
      (m_hasFrameRun || mode == SerializeSizeMode::Restore))
  {
    try
    {
      // Some clients serialize their video state along with the rest, so this
      // reaches into GPU resources and needs the client's context
      CClientFrameScope hwScope(const_cast<CGameClient*>(this)->Streams());
      if (!hwScope.IsBound())
        return 0;

      const size_t size = m_ifc.game->toAddon->SerializeSize(m_ifc.game);
      // Rewind and run-ahead buffers keep the size they were made with
      if (fresh && m_serializeSize != 0)
        return size;

      m_serializeSize = size;
      m_noSerializeSize = m_serializeSize == 0 && m_framesRun >= SAVESTATE_SIZE_FRAMES;

      if (m_serializeSize > 0)
        CLog::Log(LOGINFO, "GAME: Savestate size: {}", m_serializeSize);
    }
    catch (...)
    {
      const_cast<CGameClient*>(this)->LogException("SerializeSize()");
    }
  }

  return m_serializeSize;
}

bool CGameClient::Serialize(uint8_t* data, size_t size)
{
  if (data == nullptr || size == 0)
    return false;

  std::unique_lock lock(m_critSection);

  bool bSuccess = false;
  if (m_bIsPlaying)
  {
    try
    {
      CClientFrameScope hwScope(Streams());
      if (hwScope.IsBound())
        bSuccess = LogError(m_ifc.game->toAddon->Serialize(m_ifc.game, data, size), "Serialize()");
    }
    catch (...)
    {
      LogException("Serialize()");
    }
  }

  return bSuccess;
}

RestoreResult CGameClient::Deserialize(const uint8_t* data,
                                       size_t size,
                                       const CGameClientDiscModel* discState)
{
  if (data == nullptr || size == 0)
    return RestoreResult::Rejected;

  std::unique_lock lock(m_critSection);
  if (!m_bIsPlaying || (discState && !SupportsDiscControl()))
    return RestoreResult::Rejected;

  CClientFrameScope hwScope(Streams());
  if (!hwScope.IsBound())
    return RestoreResult::Rejected;

  std::optional<CGameClientDiscModel> previousDiscs;
  const auto restorePreviousDiscs = [&]()
  {
    if (previousDiscs)
      Discs().SetDiscModel(*previousDiscs);
    if (!Discs().RestoreDiscList())
    {
      CLog::Log(LOGERROR,
                "RetroPlayer[DISC]: Failed to roll back disc state after restore failure");
      return false;
    }
    return true;
  };

  if (discState)
  {
    if (!(Discs().GetDiscsForSnapshot() == *discState))
      previousDiscs = Discs().GetDiscsForSnapshot();
    Discs().SetDiscModel(*discState);

    // Cores can validate saved media against their current image list.
    if (!Discs().RestoreDiscList() || (!discState->IsEjected() && !Discs().PrepareForDeserialize()))
    {
      CLog::Log(LOGERROR, "RetroPlayer[DISC]: Failed to prepare media before deserializing");
      return restorePreviousDiscs() ? RestoreResult::Rejected : RestoreResult::StateUncertain;
    }
  }
  else if (SupportsDiscControl())
  {
    Discs().SetEjected(false);
  }

  const auto deserialize = [&]()
  {
    // The core may rebuild its image list while loading machine state.
    if (SupportsDiscControl())
      Discs().InvalidateRestoreCache();

    try
    {
      return LogError(m_ifc.game->toAddon->Deserialize(m_ifc.game, data, size), "Deserialize()");
    }
    catch (...)
    {
      LogException("Deserialize()");
      return false;
    }
  };

  bool bSuccess = deserialize();
  // Some disc cores only accept machine states with the tray closed. Preserve the target model.
  if (!bSuccess && discState && Discs().PrepareForDeserialize())
    bSuccess = deserialize();

  // Some cores initialize on their first frame.
  if (!bSuccess && !m_hasFrameRun)
  {
    RunFrame(false);
    bSuccess = deserialize();
  }

  if (bSuccess && SupportsDiscControl())
  {
    bSuccess = Discs().RestoreDiscList();
    if (bSuccess && !discState)
      Discs().RefreshDiscState();
  }

  if (!bSuccess && discState)
    restorePreviousDiscs();
  // Media rollback cannot undo machine memory changed by a failed deserialize.
  return bSuccess ? RestoreResult::Restored : RestoreResult::StateUncertain;
}

bool CGameClient::HasSpeculativeStates() const
{
  return m_ifc.game->toAddon->SerializeSpeculative != nullptr;
}

bool CGameClient::SerializeSpeculative(uint8_t* data, size_t size)
{
  if (m_ifc.game->toAddon->SerializeSpeculative == nullptr)
    return Serialize(data, size);

  if (data == nullptr || size == 0)
    return false;

  std::unique_lock lock(m_critSection);
  if (!m_bIsPlaying)
    return false;

  try
  {
    // Refusing a state is expected while the client couldn't load it back, so
    // it isn't logged as an error
    CClientFrameScope hwScope(Streams());
    if (hwScope.IsBound())
      return m_ifc.game->toAddon->SerializeSpeculative(m_ifc.game, data, size) ==
             GAME_ERROR_NO_ERROR;
  }
  catch (...)
  {
    LogException("SerializeSpeculative()");
  }

  return false;
}

bool CGameClient::RestoreState(const uint8_t* data, size_t size)
{
  if (data == nullptr || size == 0)
    return false;

  std::unique_lock lock(m_critSection);
  if (!m_bIsPlaying)
    return false;

  try
  {
    CClientFrameScope hwScope(Streams());
    if (hwScope.IsBound())
    {
      if (m_ifc.game->toAddon->DeserializeSpeculative != nullptr)
        return LogError(m_ifc.game->toAddon->DeserializeSpeculative(m_ifc.game, data, size),
                        "DeserializeSpeculative()");
      return LogError(m_ifc.game->toAddon->Deserialize(m_ifc.game, data, size), "Deserialize()");
    }
  }
  catch (...)
  {
    LogException("Deserialize()");
  }

  return false;
}

bool CGameClient::SerializeAchievementState(std::vector<uint8_t>& data)
{
  data.clear();

  if (!m_bIsPlaying)
    return false;

  // One lock for both calls: the size is only valid for as long as the client
  // hasn't run another frame, so querying and serializing separately can size
  // the buffer from one frame and fill it from another
  std::unique_lock lock(m_critSection);

  size_t size = 0;
  try
  {
    size = m_ifc.game->toAddon->AchievementStateSize(m_ifc.game);
  }
  catch (...)
  {
    LogException("AchievementStateSize()");
    return false;
  }

  if (size == 0)
    return false;

  data.resize(size);

  try
  {
    if (LogError(m_ifc.game->toAddon->SerializeAchievements(m_ifc.game, data.data(), size),
                 "SerializeAchievements()"))
      return true;
  }
  catch (...)
  {
    LogException("SerializeAchievements()");
  }

  data.clear();

  return false;
}

bool CGameClient::DeserializeAchievements(const uint8_t* data, size_t size)
{
  // An empty payload is forwarded, not refused: it tells the client the
  // machine state jumped without carrying anything to restore. See the caller
  // in CReversiblePlayback::LoadSavestate().
  if (!m_bIsPlaying)
    return false;

  std::unique_lock lock(m_critSection);

  try
  {
    return LogError(m_ifc.game->toAddon->DeserializeAchievements(m_ifc.game, data, size),
                    "DeserializeAchievements()");
  }
  catch (...)
  {
    LogException("DeserializeAchievements()");
  }

  return false;
}

void CGameClient::LogAddonProperties(void) const
{
  CLog::Log(LOGINFO, "GAME: ------------------------------------");
  CLog::Log(LOGINFO, "GAME: Loaded DLL for {}", ID());
  CLog::Log(LOGINFO, "GAME: Client:              {}", Name());
  CLog::Log(LOGINFO, "GAME: Version:             {}", Version().asString());
  CLog::Log(LOGINFO, "GAME: Valid extensions:    {}", StringUtils::Join(m_extensions, " "));
  CLog::Log(LOGINFO, "GAME: Supports VFS:        {}", m_bSupportsVFS);
  CLog::Log(LOGINFO, "GAME: Supports standalone: {}", m_bSupportsStandalone);
  CLog::Log(LOGINFO, "GAME: Disc control:        {}", m_supportsDiscControl);
  CLog::Log(LOGINFO, "GAME: Libretro core:       {}", m_libretroCore);
  CLog::Log(LOGINFO, "GAME: ------------------------------------");
}

bool CGameClient::LogError(GAME_ERROR error, const char* strMethod) const
{
  if (error != GAME_ERROR_NO_ERROR)
  {
    // Optional parts of the API are declined rather than failed, so don't
    // report them as errors.
    const int level = (error == GAME_ERROR_NOT_IMPLEMENTED) ? LOGDEBUG : LOGERROR;

    CLog::Log(level, "GAME - {} - addon '{}' returned: {}", strMethod, ID(),
              CGameClientTranslator::ToString(error));
    return false;
  }
  return true;
}

void CGameClient::LogException(const char* strFunctionName) const
{
  CLog::Log(LOGERROR, "GAME: exception caught while trying to call '{}' on add-on {}",
            strFunctionName, ID());
  CLog::Log(LOGERROR, "Please contact the developer of this add-on: {}", Author());
}

bool CGameClient::HardwareContextReset()
{
  std::unique_lock lock(m_critSection);
  try
  {
    {
      CClientFrameScope hwScope(Streams());
      if (hwScope.IsBound())
        return LogError(m_ifc.game->toAddon->HwContextReset(m_ifc.game), "HwContextReset()");
    }
  }
  catch (...)
  {
    LogException("HwContextReset()");
  }
  return false;
}

void CGameClient::HardwareContextDestroy()
{
  std::unique_lock lock(m_critSection);
  try
  {
    {
      CClientFrameScope hwScope(Streams());
      if (hwScope.IsBound())
        LogError(m_ifc.game->toAddon->HwContextDestroy(m_ifc.game), "HwContextDestroy()");
    }
  }
  catch (...)
  {
    LogException("HwContextDestroy()");
  }
}

bool CGameClient::cb_enable_hardware_rendering(KODI_HANDLE kodiInstance,
                                               const game_hw_rendering_properties* properties)
{
  if (properties == nullptr)
    return false;

  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return false;

  return gameClient->Streams().EnableHardwareRendering(*properties);
}

void CGameClient::cb_close_game(KODI_HANDLE kodiInstance)
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                                             static_cast<void*>(new CAction(ACTION_STOP)));
}

void CGameClient::cb_report_missing_file(KODI_HANDLE kodiInstance, const char* path)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || path == nullptr)
    return;

  CLog::Log(LOGWARNING, "GameClient: {} couldn't find {}", gameClient->ID(), path);

  // The first file is the one to name, as clients often look for a file under several names
  std::unique_lock lock(gameClient->m_critSection);
  if (gameClient->m_missingFile.empty())
    gameClient->m_missingFile = path;
}

double CGameClient::cb_get_playback_speed(KODI_HANDLE kodiInstance)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (!gameClient)
    return 0.0;

  return gameClient->m_fastForward->ClientSpeed(gameClient->m_playbackSpeed);
}

void CGameClient::cb_set_fast_forwarding(KODI_HANDLE kodiInstance, bool fastForward, double ratio)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (!gameClient)
    return;

  gameClient->m_fastForward->Request(fastForward, ratio, gameClient->m_playbackSpeed);
}

void CGameClient::cb_set_serialization_quirks(KODI_HANDLE kodiInstance, uint64_t quirks)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (!gameClient)
    return;

  CLog::Log(LOGDEBUG, "GAME: Savestate quirks {:#x}", quirks);
  gameClient->m_serializeSizeVariable = (quirks & GAME_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE) != 0;
}

void CGameClient::cb_set_game_timing(KODI_HANDLE kodiInstance, const game_system_timing* timingInfo)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || timingInfo == nullptr)
    return;

  if (!std::isfinite(timingInfo->fps) || timingInfo->fps <= 0.0 ||
      !std::isfinite(timingInfo->sample_rate) || timingInfo->sample_rate <= 0.0)
  {
    CLog::Log(LOGERROR, "GAME: Invalid timing info: FPS = {:f}, sample rate = {:f}",
              timingInfo->fps, timingInfo->sample_rate);
    return;
  }

  gameClient->m_framerate = timingInfo->fps;
  gameClient->m_samplerate = timingInfo->sample_rate;
  gameClient->Streams().SetGameTiming(*timingInfo);
}

KODI_GAME_STREAM_HANDLE CGameClient::cb_open_stream(KODI_HANDLE kodiInstance,
                                                    const game_stream_properties* properties)
{
  if (properties == nullptr)
    return nullptr;

  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return nullptr;

  return gameClient->Streams().OpenStream(*properties);
}

bool CGameClient::cb_start_stream(KODI_HANDLE kodiInstance, KODI_GAME_STREAM_HANDLE stream)
{
  auto* gameClient = static_cast<CGameClient*>(kodiInstance);
  return gameClient != nullptr &&
         gameClient->Streams().StartStream(static_cast<IGameClientStream*>(stream));
}

bool CGameClient::cb_get_stream_buffer(KODI_HANDLE kodiInstance,
                                       KODI_GAME_STREAM_HANDLE stream,
                                       unsigned int width,
                                       unsigned int height,
                                       game_stream_buffer* buffer)
{
  if (buffer == nullptr)
    return false;

  IGameClientStream* gameClientStream = static_cast<IGameClientStream*>(stream);
  if (gameClientStream == nullptr)
    return false;

  return gameClientStream->GetBuffer(width, height, *buffer);
}

void CGameClient::cb_add_stream_data(KODI_HANDLE kodiInstance,
                                     KODI_GAME_STREAM_HANDLE stream,
                                     const game_stream_packet* packet)
{
  if (packet == nullptr)
    return;

  IGameClientStream* gameClientStream = static_cast<IGameClientStream*>(stream);
  if (gameClientStream == nullptr)
    return;

  gameClientStream->AddData(*packet);
}

void CGameClient::cb_release_stream_buffer(KODI_HANDLE kodiInstance,
                                           KODI_GAME_STREAM_HANDLE stream,
                                           game_stream_buffer* buffer)
{
  if (buffer == nullptr)
    return;

  IGameClientStream* gameClientStream = static_cast<IGameClientStream*>(stream);
  if (gameClientStream == nullptr)
    return;

  gameClientStream->ReleaseBuffer(*buffer);
}

void CGameClient::cb_close_stream(KODI_HANDLE kodiInstance, KODI_GAME_STREAM_HANDLE stream)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  IGameClientStream* gameClientStream = static_cast<IGameClientStream*>(stream);
  if (gameClientStream == nullptr)
    return;

  gameClient->Streams().CloseStream(gameClientStream);
}

game_proc_address_t CGameClient::cb_hw_get_proc_address(KODI_HANDLE kodiInstance, const char* sym)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (!gameClient)
    return nullptr;

  return gameClient->Streams().GetHwProcedureAddress(sym);
}

bool CGameClient::cb_input_event(KODI_HANDLE kodiInstance, const game_input_event* event)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (!gameClient)
    return false;

  if (event == nullptr)
    return false;

  return gameClient->Input().ReceiveInputEvent(*event);
}

void CGameClient::cb_rc_on_game_loaded(KODI_HANDLE kodiInstance, const game_rc_game_loaded* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnGameLoaded(*data);
}

void CGameClient::cb_rc_on_achievement_triggered(KODI_HANDLE kodiInstance,
                                                 const game_rc_achievement_triggered* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnAchievementTriggered(*data);
}

void CGameClient::cb_rc_on_game_completed(KODI_HANDLE kodiInstance,
                                          const char* title,
                                          bool hardcore)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  gameClient->Cheevos().OnGameCompleted(title != nullptr ? title : "", hardcore);
}

void CGameClient::cb_rc_on_rich_presence_updated(KODI_HANDLE kodiInstance, const char* evaluation)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  gameClient->Cheevos().OnRichPresenceUpdated(evaluation != nullptr ? evaluation : "");
}

void CGameClient::cb_rc_on_login_result(KODI_HANDLE kodiInstance, const game_rc_login_result* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLoginResult(*data);
}

void CGameClient::cb_rc_on_achievement_progress(KODI_HANDLE kodiInstance,
                                                const game_rc_achievement_progress* progress,
                                                unsigned int count)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  // A null array with a non-zero count would be the add-on misbehaving
  if (progress == nullptr)
    count = 0;

  gameClient->Cheevos().OnAchievementProgress(progress, count);
}

void CGameClient::cb_rc_on_server_error(KODI_HANDLE kodiInstance,
                                        const char* message,
                                        const char* api)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  gameClient->Cheevos().OnServerError(message != nullptr ? message : "", api != nullptr ? api : "");
}

void CGameClient::cb_rc_on_connection_changed(KODI_HANDLE kodiInstance, bool connected)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  gameClient->Cheevos().OnConnectionChanged(connected);
}

void CGameClient::cb_rc_on_challenge_indicator(KODI_HANDLE kodiInstance,
                                               const game_rc_achievement_challenge* data,
                                               bool show)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnChallengeIndicator(*data, show);
}

void CGameClient::cb_rc_on_achievement_progress_show(
    KODI_HANDLE kodiInstance, const game_rc_achievement_progress_indicator* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnAchievementProgressIndicator(*data, true);
}

void CGameClient::cb_rc_on_achievement_progress_update(
    KODI_HANDLE kodiInstance, const game_rc_achievement_progress_indicator* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  // An update to an indicator that was never shown is still one to show
  gameClient->Cheevos().OnAchievementProgressIndicator(*data, true);
}

void CGameClient::cb_rc_on_achievement_progress_hide(
    KODI_HANDLE kodiInstance, const game_rc_achievement_progress_indicator* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnAchievementProgressIndicator(*data, false);
}

void CGameClient::cb_rc_on_leaderboard_started(KODI_HANDLE kodiInstance,
                                               const game_rc_leaderboard* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLeaderboardStarted(*data);
}

void CGameClient::cb_rc_on_leaderboard_failed(KODI_HANDLE kodiInstance,
                                              const game_rc_leaderboard* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLeaderboardFailed(*data);
}

void CGameClient::cb_rc_on_leaderboard_submitted(KODI_HANDLE kodiInstance,
                                                 const game_rc_leaderboard* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLeaderboardSubmitted(*data);
}

void CGameClient::cb_rc_on_leaderboard_tracker_show(KODI_HANDLE kodiInstance,
                                                    const game_rc_leaderboard_tracker* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLeaderboardTracker(*data, true);
}

void CGameClient::cb_rc_on_leaderboard_tracker_update(KODI_HANDLE kodiInstance,
                                                      const game_rc_leaderboard_tracker* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  // An update to a tracker that was never shown is still a tracker to show
  gameClient->Cheevos().OnLeaderboardTracker(*data, true);
}

void CGameClient::cb_rc_on_leaderboard_tracker_hide(KODI_HANDLE kodiInstance,
                                                    const game_rc_leaderboard_tracker* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLeaderboardTracker(*data, false);
}

void CGameClient::cb_rc_on_leaderboard_scoreboard(KODI_HANDLE kodiInstance,
                                                  const game_rc_leaderboard_scoreboard* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnLeaderboardScoreboard(*data);
}

void CGameClient::cb_rc_on_reset(KODI_HANDLE kodiInstance)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  gameClient->Cheevos().OnReset();
}

void CGameClient::cb_rc_on_subset_completed(KODI_HANDLE kodiInstance, const char* title)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr)
    return;

  gameClient->Cheevos().OnSubsetCompleted(title != nullptr ? title : "");
}

void CGameClient::cb_rc_on_achievement_sets(KODI_HANDLE kodiInstance,
                                            const game_rc_achievement_sets* data)
{
  CGameClient* gameClient = static_cast<CGameClient*>(kodiInstance);
  if (gameClient == nullptr || data == nullptr)
    return;

  gameClient->Cheevos().OnAchievementSets(*data);
}

std::pair<std::string, std::string> CGameClient::ParseLibretroName(const std::string& addonName)
{
  std::string emulatorName;
  std::string platforms;

  // libretro has a de-facto standard for naming their cores. If the
  // core emulates one or more platforms, then the format is:
  //
  //   "Platforms (Emulator name)"
  //
  // Otherwise, the format is just the name with no platforms:
  //
  //   "Emulator name"
  //
  // The has been observed for all 130 cores we package.
  //
  size_t beginPos = addonName.find('(');
  size_t endPos = addonName.find(')');

  if (beginPos != std::string::npos && endPos != std::string::npos && beginPos < endPos)
  {
    emulatorName = addonName.substr(beginPos + 1, endPos - beginPos - 1);
    platforms = addonName.substr(0, beginPos);
    StringUtils::TrimRight(platforms);
  }
  else
  {
    emulatorName = addonName;
    platforms.clear();
  }

  return std::make_pair(emulatorName, platforms);
}
