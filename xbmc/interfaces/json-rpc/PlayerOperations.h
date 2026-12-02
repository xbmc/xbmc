/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItemHandler.h"
#include "JSONRPC.h"

#include <functional>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class CFileItem;
class CFileItemList;
class CPlayerCoreFactory;
class CVariant;

namespace PVR
{
class CPVRChannelGroup;
class CPVREpgInfoTag;
} // namespace PVR

namespace KODI::PLAYLIST
{
enum class Type;
} // namespace KODI::PLAYLIST

namespace JSONRPC
{
enum PlayerType
{
  None,
  Video,
  Audio,
  Picture
};

//! The playlist a player plays: none for the slideshow's, and the video one for None
std::optional<KODI::PLAYLIST::Type> PlayListOf(PlayerType player);
//! A player's name in the interfaces, which is the name of the playlist it plays
std::string_view NameOf(PlayerType player);

class CPlayerOperations : CFileItemHandler
{
public:
  static JSONRPC_STATUS GetPlayers(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetProperties(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetItem(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetProperties(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS VolumeUp(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS VolumeDown(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS PlayPause(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS Stop(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetAudioDelay(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetAudioDelay(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS NotifyAudioChainReady(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetSpeed(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetTempo(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS Seek(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS Move(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS Zoom(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetViewMode(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetViewMode(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetGeometry(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetGeometry(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GetDeclaredAspectRatio(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS Rotate(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS Open(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS GoTo(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetPartymode(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS SetAudioStream(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS AddSubtitle(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetSubtitle(const CVariant& parameterObject, CVariant& result);
  static JSONRPC_STATUS SetVideoStream(const CVariant& parameterObject, CVariant& result);

  static JSONRPC_STATUS GetChapters(const CVariant& parameterObject, CVariant& result);

protected:
  /*!
   \brief List a directory the way a slideshow of it would, split into the pictures and the
          playable media (video and audio) it holds
   \param path The directory
   \param recursive Whether to descend into subdirectories
   \param pictures Receives the picture files
   \param media Receives the video and audio files, in file order
   \param visitedPaths The directories already listed, or nullptr to start a new listing
   \return false if the directory could not be listed
   */
  static bool ListSlideshowDirectory(const std::string& path,
                                     bool recursive,
                                     CFileItemList& pictures,
                                     CFileItemList& media,
                                     std::set<std::string>* visitedPaths = nullptr);
  static JSONRPC_STATUS PlayFileItemList(CFileItemList& list,
                                         const CVariant& options,
                                         CVariant& result);
  /*!
   \brief The player a request names in its playerName option
   \param option The playerName option
   \param first The item playback starts with, or nullptr to check only that the player exists
   \param playerCoreFactory The players to look the name up in
   \param name Receives the player's name, or empty for the default player
   \return InvalidParams if no such player exists, or it cannot play first
   */
  static JSONRPC_STATUS PlayerNameFor(const CVariant& option,
                                      const CFileItem* first,
                                      const CPlayerCoreFactory& playerCoreFactory,
                                      std::string& name);

private:
  //! Open() with the geometry it states already armed.
  static JSONRPC_STATUS OpenItem(const CVariant& parameterObject, CVariant& result);
  //! Sends a volume step action and answers with the volume now in force.
  static JSONRPC_STATUS StepVolume(int action, CVariant& result);
  /*!
   * \brief The players a verb acts on: the one \p playlist names ("picture" is the slideshow), or
   * for "playing" everything playing (the playback and a slideshow beside it), or the playlist the
   * player would act on.
   */
  static std::vector<PlayerType> GetTargets(const CVariant& playlist);
  /*!
   * \brief The player a query answers for: the first of GetTargets(), or None when nothing plays
   * or \p playlist names one that is idle.
   */
  static PlayerType GetTarget(const CVariant& playlist);
  //! Whether \p playlist names one that nothing is playing through.
  static bool IsNamedIdle(const CVariant& playlist);
  //! Fails for the reason nothing-playing, concerning \p playlist when it names an idle one.
  static JSONRPC_STATUS FailNothingPlaying(const CVariant& playlist, CVariant& result);
  /*!
   * \brief Run a verb on the player for each target; it succeeds if it succeeds for any of them.
   * A named playlist that is not playing fails, and so does a verb with nothing playing, for the
   * reason nothing-playing.
   * \param result The verb's result, which the one that answers for the call is left in
   */
  static JSONRPC_STATUS ForEachTarget(const CVariant& parameterObject,
                                      CVariant& result,
                                      const std::function<JSONRPC_STATUS(PlayerType)>& verb);
  //! As ForEachTarget, for a verb that acts only on the \p applicable players and fails as
  //! not-applicable on any other.
  static JSONRPC_STATUS ForEachApplicableTarget(
      const CVariant& parameterObject,
      CVariant& result,
      std::initializer_list<PlayerType> applicable,
      const std::function<JSONRPC_STATUS(PlayerType)>& verb);
  /*!
   * \brief As ForEachTarget, for a verb about the playlist, which may name one that is not playing.
   * A failure's reason concerns the playlist of the player it failed on, unless the verb names
   * another target.
   */
  static JSONRPC_STATUS ForEachOnList(const CVariant& parameterObject,
                                      CVariant& result,
                                      const std::function<JSONRPC_STATUS(PlayerType)>& verb);
  //! Whether anything is seen or heard: playback or a slideshow.
  static bool IsAnythingPlaying();
  /*!
   * \return The playlist a verb or property is about: the one named, else the playing one, else
   * the one matching the player; none for the slideshow.
   */
  static std::optional<KODI::PLAYLIST::Type> GetPlayList(PlayerType player, const CVariant& named);
  static JSONRPC_STATUS StartSlideshow(const std::string& path,
                                       bool recursive,
                                       bool random,
                                       const std::string& firstPicturePath = "");
  static void SendSlideshowAction(int actionID);
  //! The value of a property answered without a player, InvalidParams when \p property is not one.
  static JSONRPC_STATUS GetOutputValue(const std::string& property, CVariant& result);
  static JSONRPC_STATUS GetPropertyValue(PlayerType player,
                                         const std::string& property,
                                         CVariant& result,
                                         const CVariant& named = CVariant());
  static bool IsPVRChannel();
  static std::shared_ptr<PVR::CPVREpgInfoTag> GetCurrentEpg();
};
} // namespace JSONRPC
