/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GameTypes.h"

#include <cstdint>
#include <mutex>
#include <set>
#include <string>

class CFileItem;
class CURL;

namespace ADDON
{
class IAddon;
using AddonPtr = std::shared_ptr<IAddon>;
using VECADDONS = std::vector<AddonPtr>;
} // namespace ADDON

namespace KODI
{
namespace GAME
{
/*!
 * \ingroup games
 *
 * \brief Game related utilities.
 */
class CGameUtils
{
public:
  /*!
   * \brief Set the game client property, prompt the user for a savestate if there are any
   * (savestates store the information of which game client created it).
   * If there are no savestates or the user wants a new savestate, prompt the user
   * for a game client.
   *
   * \param item The item with or without a game client in its info tag
   * \param savestatePath Output. The path to the savestate selected. Empty if new savestate was
   * selected
   *
   * \return True if the item has a valid game client ID in its info tag
   */
  static bool FillInGameClient(CFileItem& item, std::string& savestatePath);

  /*!
   * \brief Ask which emulator to remember for a game or folder
   *
   * A folder offers every installed emulator, a game only the ones that can
   * open it. Choosing "None" forgets the path again.
   *
   * \param item The game or folder
   *
   * \return True if the choice was stored
   */
  static bool ChooseAndSetDefaultGameClient(const CFileItem& item);

  /*!
   * \brief The game client playing right now, if a game is playing
   *
   * For callers outside the player that need the client itself rather than
   * what it is playing, such as the OSD.
   *
   * \return The client, or empty if no game is playing
   */
  static GameClientPtr GetPlayingGameClient();

  /*!
   * \brief Tell the player that hardcore mode withheld what they asked for
   *
   * Silently ignoring the request would read as a broken control.
   *
   * \param featureStringId The localized name of the feature that was withheld
   */
  static void NotifyBlockedByHardcore(uint32_t featureStringId);

  /*!
   * \brief Save the playing game over its quick save, with a notification
   */
  static void QuickSave();

  /*!
   * \brief Load the playing game's quick save, with a notification
   */
  static void QuickLoad();

  /*!
   * \brief Check if the file extension is supported by an add-on in
   *        a local or remote repository
   *
   * \param path The path of the game file
   *
   * \return true if the path's extension is supported by a known game client
   */
  static bool HasGameExtension(const std::string& path);

  /*!
   * \brief Get all game extensions
   */
  static std::set<std::string> GetGameExtensions();

  /*!
   * \brief Get the folder that holds everything kept for one game: its
   * savestates, in-game saves, disc state and cheat choice
   *
   * The folder follows the game's file name and the two folders above it, so
   * it stays the same when the library moves to another drive or share.
   *
   * \param gamePath The path of the game file
   *
   * \return The folder, which may not exist yet
   */
  static std::string GetGameFolder(const std::string& gamePath);

  /*!
   * \brief Get the bezel to frame a game with
   *
   * The game's own art if it has one, or else a picture beside it: the game's
   * name with -bezel.png for that game alone, or bezel.png for every game in
   * the folder.
   */
  static std::string GetBezel(const CFileItem& item);

  /*!
   * \brief Check if game script or game add-on can be launched directly
   *
   * \return true if the add-on can be launched, false otherwise
   */
  static bool IsStandaloneGame(const ADDON::AddonPtr& addon);

  /*!
   * \brief Called when the cache of installable game add-ons should be
   * refreshed, such as when a new add-on repo is installed
   */
  static void UpdateInstallableAddons();

private:
  /*!
   * \brief The emulator remembered for a game, or for the nearest folder above it
   *
   * \param path The game
   * \param candidates The emulators that can open this game
   *
   * \return The add-on ID of the remembered emulator, or empty if there is
   *         none or it can no longer open this game
   */
  static std::string GetDefaultGameClient(const std::string& path,
                                          const GameClientVector& candidates);

  static void GetInstalledGameClients(const CFileItem& file,
                                      GameClientVector& candidates,
                                      bool& bHasVfsGameClient);

  /*!
   * \brief Get the game clients that could be installed to open a file
   *
   * Reads the whole add-on repository, so it is only worth asking once the
   * installed clients have failed to answer the question.
   */
  static void GetInstallableGameClients(const CFileItem& file,
                                        GameClientVector& installable,
                                        bool& bHasVfsGameClient);
  static void GetGameClients(const ADDON::VECADDONS& addons,
                             const CURL& translatedUrl,
                             GameClientVector& candidates,
                             bool& bHasVfsGameClient);

  /*!
   * \brief Install the specified game client
   *
   * If the game client is not installed, a model dialog is shown installing
   * the game client. If the installation fails, an error dialog is shown.
   *
   * \param gameClient The game client to install
   *
   * \return True if the game client is installed, false otherwise
   */
  static bool Install(const std::string& gameClient);

  /*!
   * \brief Enable the specified game client
   *
   * \param gameClient the game client to enable
   *
   * \return True if the game client is enabled, false otherwise
   */
  static bool Enable(const std::string& gameClient);

  /*!
   * \brief Load and cache installable game add-ons
   */
  static void LoadInstallableAddons();

  /*!
   * \brief Cache of installable game add-ons used to compute the list of
   * known game file extensions
   */
  static ADDON::VECADDONS m_installableGameAddons;

  /*!
   * \brief Set to true to update cache of installable game add-ons
   */
  static bool m_checkInstallable;

  /*!
   * \brief Mutex to guard list of installable game add-ons
   */
  static std::mutex m_installableMutex;
};
} // namespace GAME
} // namespace KODI
