/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/IMsgTargetCallback.h"
#include "messaging/IMessageTarget.h"
#include "playlists/PlayListTypes.h"

#include <chrono>
#include <map>
#include <memory>

class CAction;
class CFileItem; typedef std::shared_ptr<CFileItem> CFileItemPtr;
class CFileItemList;

namespace ANNOUNCEMENT::EVENT::PLAYLIST
{
struct PropertiesChanged;
}

namespace KODI::PLAYLIST
{
class CPlayList;

class CPlayListPlayer : public IMsgTargetCallback,
                        public KODI::MESSAGING::IMessageTarget
{

public:
  CPlayListPlayer(void);
  ~CPlayListPlayer(void) override;
  bool OnMessage(CGUIMessage &message) override;

  int GetMessageMask() override;
  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* pMsg) override;

  /*! \brief Play the next (or another) entry in the current playlist
   \param offset The offset from the current entry (defaults to 1, i.e. the next entry).
   \param autoPlay Whether we should start playing if not already (defaults to false).
   */
  bool PlayNext(int offset = 1, bool autoPlay = false);

  /*! \brief Play the previous entry in the current playlist
   \sa PlayNext
   */
  bool PlayPrevious();
  bool PlayItemIdx(int itemIdx);
  bool Play();

  /*!
   * \brief Creates a new playlist for an item and starts playing it
   * \param pItem The item to play.
   * \param player The player name.
   * \return True if has success, otherwise false.
   */
  bool Play(const CFileItemPtr& pItem, const std::string& player);

  /*! \brief Start playing a particular entry in the current playlist
   \param index the index of the item to play. This value is modified to ensure it lies within the current playlist.
   \param replace whether this item should replace the currently playing item. See CApplication::PlayFile (defaults to false).
   \param playPreviousOnFail whether to go back to the previous item if playback fails (default to false)
   */
  bool Play(int index,
            const std::string& player,
            bool replace = false,
            bool playPreviousOnFail = false);

  /*! \brief Returns the index of the current item in active playlist.
   \return Current item in the active playlist.
   \sa SetCurrentItemIdx
   */
  int GetCurrentItemIdx() const;

  /*! \brief Change the current item in the active playlist.
   \param index item index in playlist. Set only if the index is within the range of the current playlist.
   \sa GetCurrentItemIdx
   */
  void SetCurrentItemIdx(int index);

  int GetNextItemIdx();

  /*! \brief Get the index in the playlist that is offset away from the current index in the current playlist.
   Obeys any repeat settings (eg repeat one will return the current index regardless of offset)
   \return the index of the entry, or -1 if there is no current playlist. There is no guarantee that the returned index is valid.
   */
  int GetNextItemIdx(int offset) const;

  /*! \brief Set the active playlist
   \param playlistId Id of playlist
   \sa GetCurrentPlaylist
   */
  void SetCurrentPlaylist(Id playlistId);

  /*! \brief Get the currently active playlist
   \return Id of playlist
   \sa SetCurrentPlaylist, GetPlaylist
   */
  Id GetCurrentPlaylist() const;

  /*! \brief Get a particular playlist object
   \param playlistId Id of playlist
   \return A reference to the CPlayList object.
   \sa GetCurrentPlaylist
   */
  CPlayList& GetPlaylist(Id playlistId);
  const CPlayList& GetPlaylist(Id playlistId) const;

  /*! \brief Removes any item from all playlists located on a removable share
   \return Number of items removed from PLAYLIST::TYPE_MUSIC and PLAYLIST::TYPE_VIDEO
   */
  int RemoveDVDItems();

  /*! \brief Resets the current song and unplayable counts.
   Does not alter the active playlist.
  */
  void Reset();

  void ClearPlaylist(Id playlistId);
  void Clear();

  /*! \brief Set shuffle state of a playlist.
   If the shuffle state changes, the playlist is shuffled or unshuffled.
   Has no effect if Party Mode is enabled.
   \param playlistId the playlist to (un)shuffle, PLAYLIST::TYPE_MUSIC or PLAYLIST::TYPE_VIDEO.
   \param shuffle set true to shuffle, false to unshuffle.
   \param notify notify the user with a Toast notification (defaults to false)
   \sa IsShuffled
   */
  void SetShuffle(Id playlistId, bool shuffle, bool notify = false);

  /*! \brief Return whether a playlist is shuffled.
   If partymode is enabled, this always returns false.
   \param playlistId the playlist to query for shuffle state, PLAYLIST::TYPE_MUSIC or PLAYLIST::TYPE_VIDEO.
   \return true if the given playlist is shuffled and party mode isn't enabled, false otherwise.
   \sa SetShuffle
   */
  bool IsShuffled(Id playlistId) const;

  /*! \brief Return whether or not something has been played yet from the current playlist.
   \return true if something has been played, false otherwise.
   */
  bool HasPlayedFirstFile() const;

  /*! \brief Set repeat state of a playlist.
   If called while in Party Mode, repeat is disabled.
   \param playlistId the playlist to set repeat state for, PLAYLIST::TYPE_MUSIC or PLAYLIST::TYPE_VIDEO.
   \param state set to RepeatState::NONE, RepeatState::ONE or RepeatState::ALL
   \param notify notify the user with a Toast notification
   \sa GetRepeat
   */
  void SetRepeat(Id playlistId, RepeatState state, bool notify = false);
  RepeatState GetRepeat(Id playlistId) const;

  // add items via the playlist player
  void Add(Id playlistId, const CPlayList& playlist);
  void Add(Id playlistId, const CFileItemPtr& pItem);
  void Add(Id playlistId, const CFileItemList& items);
  void Insert(Id playlistId, const CPlayList& playlist, int iIndex);
  void Insert(Id playlistId, const CFileItemPtr& pItem, int iIndex);
  void Insert(Id playlistId, const CFileItemList& items, int iIndex);
  void Remove(Id playlistId, int iPosition);
  void Swap(Id playlistId, int indexItem1, int indexItem2);

  bool IsSingleItemNonRepeatPlaylist() const;

  /*! \brief Forget that the current item has started, as another one now takes its place.
   The stop of the current item then doesn't end the playlist.
   */
  void ResetPlaybackStarted() { m_bPlaybackStarted = false; }

  bool OnAction(const CAction &action);

protected:
  /*! \brief Drop a video tag that holds nothing but playback state from an item that is audio
   \param item An item an add-on has just resolved
   */
  static void ForgetVideoPlaybackOfAudio(CFileItem& item);

  /*! \brief Returns true if the given is set to repeat all
   \param playlistId Playlist to be query
   \return true if the given playlist is set to repeat all, false otherwise.
   */
  bool Repeated(Id playlistId) const;

  /*! \brief Returns true if the given is set to repeat one
   \param playlistId Playlist to be query
   \return true if the given playlist is set to repeat one, false otherwise.
   */
  bool RepeatedOne(Id playlistId) const;

  void ReShuffle(Id playlistId, int iPosition);

  void AnnouncePropertyChanged(Id playlistId,
                               const ANNOUNCEMENT::EVENT::PLAYLIST::PropertiesChanged& changed);

  bool m_bPlayedFirstFile;
  bool m_bPlaybackStarted;
  int m_iFailedSongs;
  std::chrono::time_point<std::chrono::steady_clock> m_failedSongsStart;
  int m_iCurrentSong;
  Id m_iCurrentPlayList{Id::TYPE_NONE};
  CPlayList* m_PlaylistMusic;
  CPlayList* m_PlaylistVideo;
  CPlayList* m_PlaylistEmpty;
  std::map<Id, RepeatState> m_repeatState{
      {Id::TYPE_MUSIC, RepeatState::NONE},
      {Id::TYPE_VIDEO, RepeatState::NONE},
      {Id::TYPE_PICTURE, RepeatState::NONE},
  };
};

} // namespace KODI::PLAYLIST
