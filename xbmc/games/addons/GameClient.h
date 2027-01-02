/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GameClientRestoreResult.h"
#include "GameClientSubsystem.h"
#include "addons/binary-addons/AddonDll.h"
#include "addons/kodi-dev-kit/include/kodi/addon-instance/Game.h"
#include "games/GameTypes.h"
#include "games/addons/streams/GameClientStreamHwFramebuffer.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <memory>
#include <set>
#include <stdint.h>
#include <string>
#include <utility>

class CFileItem;

namespace KODI
{
namespace RETRO
{
class IStreamManager;
}

namespace GAME
{
class CGameClientDiscModel;

class CGameClientCheats;
class CGameClientCheevos;
class CGameClientFastForward;
class CGameClientInGameSaves;
class CGameClientInput;
class CGameClientProperties;
class IGameInputCallback;

/*!
 * \ingroup games
 *
 * \brief Helper class to have "C" struct created before other parts becomes his pointer.
 */
class CGameClientStruct
{
public:
  CGameClientStruct()
  {
    // Create "C" interface structures, used as own parts to prevent API problems on update
    KODI_ADDON_INSTANCE_INFO* info = new KODI_ADDON_INSTANCE_INFO();
    info->id = "";
    info->version = kodi::addon::GetTypeVersion(ADDON_INSTANCE_GAME);
    info->type = ADDON_INSTANCE_GAME;
    info->kodi = this;
    info->parent = nullptr;
    info->first_instance = true;
    info->functions = new KODI_ADDON_INSTANCE_FUNC_CB();
    m_ifc.info = info;
    m_ifc.functions = new KODI_ADDON_INSTANCE_FUNC();

    m_ifc.game = new AddonInstance_Game;
    m_ifc.game->props = new AddonProps_Game();
    m_ifc.game->toKodi = new AddonToKodiFuncTable_Game();
    m_ifc.game->toAddon = new KodiToAddonFuncTable_Game();
  }

  ~CGameClientStruct()
  {
    delete m_ifc.functions;
    if (m_ifc.info)
      delete m_ifc.info->functions;
    delete m_ifc.info;
    if (m_ifc.game)
    {
      delete m_ifc.game->toAddon;
      delete m_ifc.game->toKodi;
      delete m_ifc.game->props;
      delete m_ifc.game;
    }
  }

  KODI_ADDON_INSTANCE_STRUCT m_ifc;
};

/*!
 * \ingroup games
 * \brief Interface between Kodi and Game add-ons.
 *
 * The game add-on system is extremely large. To make the code more manageable,
 * a subsystem pattern has been put in place. This pattern takes functionality
 * that would normally be placed in this class, and puts it in another class
 * (a "subsystem").
 *
 * The architecture is relatively simple. Subsystems are placed in a flat
 * struct and accessed by calling the subsystem name. For example,
 * historically, OpenJoystick() was a member of this class. Now, the function
 * is called like Input().OpenJoystick().
 *
 * Although this pattern adds a layer of complexity, it enforces modularity and
 * separation of concerns by making it very clear when one subsystem becomes
 * dependent on another. Subsystems are all given access to each other by the
 * calling mechanism. However, calling a subsystem creates a dependency on it,
 * and an engineering decision must be made to justify the dependency.
 *
 * CONTRIBUTING
 *
 * If you wish to contribute, a beneficial task would be to refactor anything
 * in this class into a new subsystem:
 *
 * Using line count as a heuristic, the subsystem pattern has shrunk the .cpp
 * from 1,200 lines to just over 600. Reducing this further is the challenge.
 * You must now choose whether to accept.
 */
class CGameClient : public ADDON::CAddonDll,
                    public IHwFramebufferCallback,
                    private CGameClientStruct
{
public:
  explicit CGameClient(const ADDON::AddonInfoPtr& addonInfo);

  ~CGameClient() override;

  // Game subsystems (const)
  const CGameClientCheats& Cheats() const { return *m_subsystems.Cheats; }
  const CGameClientCheevos& Cheevos() const { return *m_subsystems.Cheevos; }
  const CGameClientDiscs& Discs() const { return *m_subsystems.Discs; }
  const CGameClientInput& Input() const { return *m_subsystems.Input; }
  const CGameClientProperties& AddonProperties() const { return *m_subsystems.AddonProperties; }
  const CGameClientStreams& Streams() const { return *m_subsystems.Streams; }

  // Game subsystems (mutable)
  CGameClientCheats& Cheats() { return *m_subsystems.Cheats; }
  CGameClientCheevos& Cheevos() { return *m_subsystems.Cheevos; }
  CGameClientDiscs& Discs() { return *m_subsystems.Discs; }
  CGameClientInput& Input() { return *m_subsystems.Input; }
  CGameClientProperties& AddonProperties() { return *m_subsystems.AddonProperties; }
  CGameClientStreams& Streams() { return *m_subsystems.Streams; }

  // Implementation of IAddon via CAddonDll
  std::string LibPath() const override;
  ADDON::AddonPtr GetRunningInstance() const override;

  // Query properties of the game client
  bool SupportsStandalone() const { return m_bSupportsStandalone; }
  bool SupportsPath() const;
  bool SupportsVFS() const { return m_bSupportsVFS; }
  const std::set<std::string>& GetExtensions() const { return m_extensions; }
  bool SupportsAllExtensions() const { return m_bSupportsAllExtensions; }
  bool IsExtensionValid(const std::string& strExtension) const;

  //! Whether the client boots a whole folder, as a DOS emulator does
  bool SupportsFolders() const;
  const std::string& GetEmulatorName() const { return m_emulatorName; }
  const std::string& GetPlatforms() const { return m_platforms; }
  const std::string& GetLibretroCore() const { return m_libretroCore; }

  /*!
   * \brief How far the core's states can be trusted, from libretro's core info
   */
  enum class SavestateFeatures
  {
    UNKNOWN,
    DISABLED,
    BASIC,
    SERIALIZED,
    DETERMINISTIC,
  };
  SavestateFeatures GetSavestateFeatures() const { return m_savestateFeatures; }
  bool SupportsDiscControl() const { return m_supportsDiscControl; }

  // Start/stop gameplay
  bool Initialize(void);
  void Unload();
  bool OpenFile(const CFileItem& file,
                RETRO::IStreamManager& streamManager,
                IGameInputCallback* input);
  bool OpenStandalone(RETRO::IStreamManager& streamManager, IGameInputCallback* input);
  void Reset();
  void CloseFile();
  const std::string& GetGamePath() const { return m_gamePath; }
  //! The file the client loaded: the game, or the copy of it taken out of its archive
  const std::string& GetMediaPath() const { return m_mediaPath; }

  // Playback control
  bool RequiresGameLoop() const { return m_bRequiresGameLoop; }
  bool IsPlaying() const { return m_bIsPlaying; }
  double GetFrameRate() const { return m_framerate.load(); }
  double GetSampleRate() const { return m_samplerate.load(); }
  void PollInput();
  void RunFrame(bool pollInput = true);

  /*!
   * \brief Run a frame that will be rolled back, without the side effects of a
   *        real one such as evaluating achievements
   *
   * \return False if the client can't, or the frame failed
   */
  bool RunFrameSpeculative();

  /*!
   * \brief Whether RunFrameSpeculative() may work, as far as is known yet
   */
  bool SupportsSpeculativeFrames() const;

  /*!
   * \brief Tell the client what speed the player is running at
   *
   * \param speed The speed as a multiple of normal speed, with the player's own
   *              meaning: 1.0 normal, 0.0 paused, above 1.0 fast-forward,
   *              between 0.0 and 1.0 slow motion, below 0.0 rewind
   *
   * Kept so the client can answer for it when asked. Clients that care use it
   * to drop work the user will not see at speed, and the audio limiter is the
   * usual one.
   */
  void SetPlaybackSpeed(double speed) { m_playbackSpeed = speed; }

  // Access memory
  enum class SerializeSizeMode
  {
    Lazy,
    Restore,
    // Asks again if the client's size can change, for a savestate of its own size
    Fresh,
  };
  size_t GetSerializeSize(SerializeSizeMode mode = SerializeSizeMode::Lazy) const;

  /*!
   * \brief False once the client has run for a while and still gives no
   *        savestate size, as it then can't save its state
   *
   * Reads what the client last answered to GetSerializeSize(), without asking it.
   */
  bool SupportsSavestates() const { return !m_noSerializeSize; }

  // Some clients only give a savestate size once they have booted, so no size
  // means no savestates only after this many frames, about ten seconds of play
  static constexpr unsigned int SAVESTATE_SIZE_FRAMES = 600;
  bool Serialize(uint8_t* data, size_t size);
  RestoreResult Deserialize(const uint8_t* data,
                            size_t size,
                            const CGameClientDiscModel* discState = nullptr);

  /*!
   * \brief Save the client's state to be put back by RestoreState() after
   * running frames ahead
   *
   * The client may refuse while a state couldn't be loaded back, such as
   * while a tape is loading.
   */
  bool SerializeSpeculative(uint8_t* data, size_t size);

  //! Whether SerializeSpeculative() asks the client for a state of its own
  bool HasSpeculativeStates() const;

  /*!
   * \brief Put back a state this client produced moments ago
   *
   * Unlike Deserialize(), leaves the discs alone: the state was taken from the
   * running client with the same media inserted.
   */
  bool RestoreState(const uint8_t* data, size_t size);

  /*!
   * \brief Hold the client still for the duration of a savestate snapshot
   *
   * Callers combining core and achievement state hold this lock across both
   * operations. Acquire the playback lock first when both locks are needed.
   *
   * The lock is recursive, so the calls made while holding it may take it
   * again.
   */
  std::unique_lock<CCriticalSection> LockForSnapshot() { return std::unique_lock(m_critSection); }

  /*!
   * \brief Take a snapshot of the client's achievement state
   *
   * Separate from the emulator's state, which must keep the exact size the
   * client reports. See savestate.fbs.
   *
   * \param[out] data The state, emptied if there is none
   *
   * \return True if state was captured, false if the client has none
   */
  bool SerializeAchievementState(std::vector<uint8_t>& data);

  /*!
   * \brief Restore the client's achievement state after a savestate load
   *
   * Called for every load, including savestates that carry no achievement
   * data: the client has to know the machine state jumped either way.
   */
  bool DeserializeAchievements(const uint8_t* data, size_t size);

  // Implementation of IHwFramebufferCallback
  bool HardwareContextReset() override;
  void HardwareContextDestroy() override;

  /*!
   * @brief To get the interface table used between addon and kodi
   * @todo This function becomes removed after old callback library system
   * is removed.
   */
  AddonInstance_Game* GetInstanceInterface() { return m_ifc.game; }

  // Helper functions
  bool LogError(GAME_ERROR error, const char* strMethod) const;
  void LogException(const char* strFunctionName) const;

private:
  // Private gameplay functions
  bool InitializeGameplay(const std::string& gamePath,
                          const std::string& mediaPath,
                          RETRO::IStreamManager& streamManager,
                          IGameInputCallback* input);
  bool LoadGameInfo();
  bool UnloadGame();
  void NotifyError(GAME_ERROR error);
  std::string GetMissingResource();

  // Helper functions
  void LogAddonProperties(void) const;

  /*!
   * @brief Callback functions from addon to kodi
   */
  //@{
  static bool cb_enable_hardware_rendering(void* kodiInstance,
                                           const game_hw_rendering_properties* properties);
  static void cb_close_game(KODI_HANDLE kodiInstance);
  static void cb_report_missing_file(KODI_HANDLE kodiInstance, const char* path);
  static double cb_get_playback_speed(KODI_HANDLE kodiInstance);
  static void cb_set_fast_forwarding(KODI_HANDLE kodiInstance, bool fastForward, double ratio);
  static void cb_set_serialization_quirks(KODI_HANDLE kodiInstance, uint64_t quirks);
  static void cb_set_game_timing(KODI_HANDLE kodiInstance, const game_system_timing* timingInfo);
  static bool cb_start_stream(KODI_HANDLE kodiInstance, KODI_GAME_STREAM_HANDLE stream);
  static KODI_GAME_STREAM_HANDLE cb_open_stream(KODI_HANDLE kodiInstance,
                                                const game_stream_properties* properties);
  static bool cb_get_stream_buffer(KODI_HANDLE kodiInstance,
                                   KODI_GAME_STREAM_HANDLE stream,
                                   unsigned int width,
                                   unsigned int height,
                                   game_stream_buffer* buffer);
  static void cb_add_stream_data(KODI_HANDLE kodiInstance,
                                 KODI_GAME_STREAM_HANDLE stream,
                                 const game_stream_packet* packet);
  static void cb_release_stream_buffer(KODI_HANDLE kodiInstance,
                                       KODI_GAME_STREAM_HANDLE stream,
                                       game_stream_buffer* buffer);
  static void cb_close_stream(KODI_HANDLE kodiInstance, KODI_GAME_STREAM_HANDLE stream);
  static game_proc_address_t cb_hw_get_proc_address(KODI_HANDLE kodiInstance, const char* sym);
  static bool cb_input_event(KODI_HANDLE kodiInstance, const game_input_event* event);
  static void cb_rc_on_game_loaded(KODI_HANDLE kodiInstance, const game_rc_game_loaded* data);
  static void cb_rc_on_achievement_triggered(KODI_HANDLE kodiInstance,
                                             const game_rc_achievement_triggered* data);
  static void cb_rc_on_game_completed(KODI_HANDLE kodiInstance, const char* title, bool hardcore);
  static void cb_rc_on_rich_presence_updated(KODI_HANDLE kodiInstance, const char* evaluation);
  static void cb_rc_on_login_result(KODI_HANDLE kodiInstance, const game_rc_login_result* data);
  static void cb_rc_on_achievement_progress(KODI_HANDLE kodiInstance,
                                            const game_rc_achievement_progress* progress,
                                            unsigned int count);
  static void cb_rc_on_server_error(KODI_HANDLE kodiInstance, const char* message, const char* api);
  static void cb_rc_on_connection_changed(KODI_HANDLE kodiInstance, bool connected);
  static void cb_rc_on_challenge_indicator(KODI_HANDLE kodiInstance,
                                           const game_rc_achievement_challenge* data,
                                           bool show);
  static void cb_rc_on_achievement_progress_show(
      KODI_HANDLE kodiInstance, const struct game_rc_achievement_progress_indicator* data);
  static void cb_rc_on_achievement_progress_update(
      KODI_HANDLE kodiInstance, const struct game_rc_achievement_progress_indicator* data);
  static void cb_rc_on_achievement_progress_hide(
      KODI_HANDLE kodiInstance, const struct game_rc_achievement_progress_indicator* data);
  static void cb_rc_on_leaderboard_started(KODI_HANDLE kodiInstance,
                                           const struct game_rc_leaderboard* data);
  static void cb_rc_on_leaderboard_failed(KODI_HANDLE kodiInstance,
                                          const struct game_rc_leaderboard* data);
  static void cb_rc_on_leaderboard_submitted(KODI_HANDLE kodiInstance,
                                             const struct game_rc_leaderboard* data);
  static void cb_rc_on_leaderboard_tracker_show(KODI_HANDLE kodiInstance,
                                                const struct game_rc_leaderboard_tracker* data);
  static void cb_rc_on_leaderboard_tracker_update(KODI_HANDLE kodiInstance,
                                                  const struct game_rc_leaderboard_tracker* data);
  static void cb_rc_on_leaderboard_tracker_hide(KODI_HANDLE kodiInstance,
                                                const struct game_rc_leaderboard_tracker* data);
  static void cb_rc_on_leaderboard_scoreboard(KODI_HANDLE kodiInstance,
                                              const struct game_rc_leaderboard_scoreboard* data);
  static void cb_rc_on_reset(KODI_HANDLE kodiInstance);
  static void cb_rc_on_subset_completed(KODI_HANDLE kodiInstance, const char* title);
  static void cb_rc_on_achievement_sets(KODI_HANDLE kodiInstance,
                                        const game_rc_achievement_sets* data);
  //@}

  /*!
   * \brief Parse the name of a libretro game add-on into its emulator name
   * and platforms
   *
   * \param addonName The name of the add-on, e.g. "Nintendo - SNES / SFC (Snes9x 2002)"
   *
   * \return A tuple of two strings:
   *   - first:  the emulator name, e.g. "Snes9x 2002"
   *   - second: the platforms, e.g. "Nintendo - SNES / SFC"
   *
   * For cores that don't emulate a platform, such as 2048 with the add-on name
   * "2048", then the emulator name will be the add-on name and platforms
   * will be empty, e.g.:
   *   - first:  "2048"
   *   - second: ""
   */
  static std::pair<std::string, std::string> ParseLibretroName(const std::string& addonName);

  // Game subsystems
  GameClientSubsystems m_subsystems;

  // Game API xml parameters
  bool m_bSupportsVFS;
  bool m_bSupportsStandalone;
  std::set<std::string> m_extensions;
  bool m_bSupportsAllExtensions = false;
  std::string m_emulatorName;
  std::string m_platforms;
  std::string m_libretroCore;
  SavestateFeatures m_savestateFeatures{SavestateFeatures::UNKNOWN};
  bool m_supportsDiscControl{false};

  // Properties of the current playing file
  std::atomic_bool m_bIsPlaying; // True between OpenFile() and CloseFile()
  std::atomic_bool m_hasFrameRun{false};
  std::atomic<unsigned int> m_framesRun{0}; // Counted up to SAVESTATE_SIZE_FRAMES
  std::atomic_bool m_speculativeSupported{true};
  // The speed the player is running at, as a multiple of normal speed. Written
  // by the thread that changes the speed and read by the client's own, so it is
  // atomic; a client asks for it from inside a call of its own, which can be on
  // any thread.
  //
  // Starts at normal speed rather than zero because clients ask this while
  // loading, before the player has set a speed for the first time, and the
  // honest answer to "am I being fast-forwarded" at that point is no. Zero
  // would read as paused and have a client behave as though the user had
  // stopped the game before it started.
  std::atomic<double> m_playbackSpeed{1.0};
  const std::unique_ptr<CGameClientFastForward> m_fastForward;
  std::string m_gamePath;
  std::string m_mediaPath;
  std::string m_missingFile; // The first file the client reported missing while loading
  bool m_bRequiresGameLoop = false;
  mutable size_t m_serializeSize = 0;
  mutable std::atomic_bool m_noSerializeSize{false};
  std::atomic_bool m_serializeSizeVariable{false}; // Set by the client for the instance's life
  IGameInputCallback* m_input = nullptr; // The input callback passed to OpenFile()
  std::atomic<double> m_framerate{0.0}; // Video frame rate (fps)
  std::atomic<double> m_samplerate{0.0}; // Audio sample rate (Hz)
  GAME_REGION m_region = GAME_REGION_UNKNOWN; // Region of the loaded game

  // In-game saves
  std::unique_ptr<CGameClientInGameSaves> m_inGameSaves;

  mutable CCriticalSection m_critSection;
};

} // namespace GAME
} // namespace KODI
