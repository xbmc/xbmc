/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItem.h"
#include "URL.h"
#include "cores/MenuType.h"
#include "filesystem/IFileTypes.h"
#include "utils/BitstreamStats.h"
#include "utils/Geometry.h"
#include "video/VideoInfoTag.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

enum DVDStreamType
{
  DVDSTREAM_TYPE_NONE   = -1,
  DVDSTREAM_TYPE_FILE   = 1,
  DVDSTREAM_TYPE_DVD    = 2,
  DVDSTREAM_TYPE_HTTP   = 3,
  DVDSTREAM_TYPE_MEMORY = 4,
  DVDSTREAM_TYPE_FFMPEG = 5,
  DVDSTREAM_TYPE_TV     = 6,
  DVDSTREAM_TYPE_MPLS   = 10,
  DVDSTREAM_TYPE_BLURAY = 11,
  DVDSTREAM_TYPE_PVRMANAGER = 12,
  DVDSTREAM_TYPE_MULTIFILES = 13,
  DVDSTREAM_TYPE_ADDON = 14
};

#define DVDSTREAM_SEEK_POSSIBLE 0x10 // flag used to check if protocol allows seeks

#define DVDSTREAM_BLOCK_SIZE_FILE (2048 * 16)
#define DVDSTREAM_BLOCK_SIZE_DVD  2048

namespace XFILE
{
  class CFile;
}

struct DemuxPacket;
class CDemuxStream;
class CStreamDetails;
struct SPlayerState;

class CDVDInputStream
{
public:

  class IDisplayTime
  {
  public:
    virtual ~IDisplayTime() = default;
    virtual int GetTotalTime() = 0;
    virtual int GetTime() = 0;
  };

  class ITimes
  {
  public:
    struct Times
    {
      time_t startTime;
      double ptsStart;
      double ptsBegin;
      double ptsEnd;
    };
    virtual ~ITimes() = default;
    virtual bool GetTimes(Times &times) = 0;
  };

  class IPosTime
  {
  public:
    virtual ~IPosTime() = default;
    virtual bool PosTime(int ms) = 0;
  };

  class IChapter
  {
  public:
    virtual ~IChapter() = default;
    virtual int GetChapter() = 0;
    virtual int GetChapterCount() = 0;
    virtual void GetChapterName(std::string& name, int ch = -1) = 0;
    virtual std::chrono::milliseconds GetChapterPos(int ch = -1) = 0;
    virtual bool SeekChapter(int ch) = 0;
  };

  class IMenus
  {
  public:
    virtual ~IMenus() = default;
    virtual void ActivateButton() = 0;
    virtual void SelectButton(int iButton) = 0;
    virtual int  GetCurrentButton() = 0;
    virtual int  GetTotalButtons() = 0;
    virtual void OnUp() = 0;
    virtual void OnDown() = 0;
    virtual void OnLeft() = 0;
    virtual void OnRight() = 0;

    /*! \brief Open the Menu
    * \return true if the menu is successfully opened, false otherwise
    */
    virtual bool OnMenu() = 0;
    virtual void OnBack() = 0;
    virtual void OnNext() = 0;
    virtual void OnPrevious() = 0;
    virtual bool OnMouseMove(const CPoint &point) = 0;
    virtual bool OnMouseClick(const CPoint &point) = 0;

    /*!
    * \brief Get the supported menu type
    * \return The supported menu type
    */
    virtual MenuType GetSupportedMenuType() = 0;

    virtual bool IsInMenu() = 0;
    virtual void SkipStill() = 0;
    virtual double GetTimeStampCorrection() { return 0.0; }
    virtual bool GetState(std::string &xmlstate) = 0;
    virtual bool SetState(const std::string &xmlstate) = 0;
    virtual bool CanSeek() { return !IsInMenu(); }
  };

  class IDemux
  {
  public:
    virtual ~IDemux() = default;
    virtual bool OpenDemux() = 0;
    virtual DemuxPacket* ReadDemux() = 0;
    virtual CDemuxStream* GetStream(int iStreamId) const = 0;
    virtual std::vector<CDemuxStream*> GetStreams() const = 0;
    /*!
     * \brief Enable or disable the delivery of packets of a stream.
     * \return true if the request was passed on to an implementation that can act on it,
     *         false if enabling/disabling streams is not supported
     */
    virtual bool EnableStream(int iStreamId, bool enable) { return false; }
    virtual bool OpenStream(int iStreamId) { return false; }
    virtual int GetNrOfStreams() const = 0;
    virtual void SetSpeed(int iSpeed) = 0;
    virtual void FillBuffer(bool mode) {}
    virtual bool SeekTime(double time, bool backward = false, double* startpts = NULL) = 0;
    virtual void AbortDemux() = 0;
    virtual void FlushDemux() = 0;
    virtual void SetVideoResolution(unsigned int width,
                                    unsigned int height,
                                    unsigned int maxWidth,
                                    unsigned int maxHeight)
    {
    }
  };

  enum ENextStream
  {
    NEXTSTREAM_NONE,
    NEXTSTREAM_OPEN,
    NEXTSTREAM_RETRY,
  };

  CDVDInputStream(DVDStreamType m_streamType, const CFileItem& fileitem);
  virtual ~CDVDInputStream();
  virtual bool Open();
  virtual void Close();
  virtual int Read(uint8_t* buf, int buf_size) = 0;
  virtual int64_t Seek(int64_t offset, int whence) = 0;
  virtual int64_t GetLength() = 0;
  virtual std::string& GetContent() { return m_content; }
  virtual std::string GetFileName();
  virtual CURL GetURL();
  virtual ENextStream NextStream() { return NEXTSTREAM_NONE; }
  // may be called from another thread; the demuxer stops reading once it's set
  virtual void Abort() { m_aborted = true; }
  bool Aborted() const { return m_aborted; }
  virtual int GetBlockSize() { return 0; }
  virtual bool CanSeek() { return true; } //! @todo drop this
  virtual bool CanPause() { return false; }

  /*! \brief Indicate expected read rate in bytes per second.
   *  This could be used to throttle caching rate. Should
   *  be seen as only a hint
   */
  virtual void SetReadRate(uint32_t rate) {}

  /*! \brief Get the cache status
   \return true when cache status was successfully obtained
   */
  virtual bool GetCacheStatus(XFILE::SCacheStatus *status) { return false; }

  bool IsStreamType(DVDStreamType type) const { return m_streamType == type; }
  virtual bool IsEOF() = 0;
  virtual BitstreamStats GetBitstreamStats() const { return m_stats; }

  bool ContentLookup() { return m_contentLookup; }

  virtual bool IsRealtime() { return m_realtime; }

  virtual bool IsStreaming() const;

  void SetRealtime(bool realtime) { m_realtime = realtime; }

  bool AllowsRealtimeAudioPassthrough() const { return m_realtimeAudioPassthrough; }

  // interfaces
  virtual IDemux* GetIDemux() { return nullptr; }
  virtual IPosTime* GetIPosTime() { return nullptr; }
  virtual IDisplayTime* GetIDisplayTime() { return nullptr; }
  virtual ITimes* GetITimes() { return nullptr; }
  virtual IChapter* GetIChapter() { return nullptr; }
  virtual IMenus* GetIMenus() { return nullptr; }

  const CVariant& GetProperty(const std::string& key) { return m_item.GetProperty(key); }

  enum class UpdateState : uint8_t
  {
    NONE,
    FINISHED,
    NOT_PLAYED
  };

  /*!
  \brief Saves the current state of the current stream (including stream details)
  \param details streamdetails of the current playing stream
  */
  virtual void SaveCurrentState(const CStreamDetails& details) {}

  /*!
  \brief Updates the given fileitem with the state and streamdetails of what is decided to be the main (ie. main movie) title
  \param item fileitem to update
  \param time current playback time
  \param closed sets closed to indicate if the stream was closed (=true) (ie. playback stopped before end) or finished (=false)
  \returns an UpdateState flag indicating if no main title was played (=NOT_PLAYED), the main title was played completely (=FINISHED) 
  \        or no update needs to be made to the VideoPlayer state (=NONE)
  */
  virtual UpdateState UpdateItemFromSavedStates(CFileItem& item, double time, bool& closed)
  {
    return UpdateState::NONE;
  }

  struct PlaylistInformation
  {
    int playlist{-1};
    bool inMenu{false};
    std::chrono::milliseconds duration{std::chrono::milliseconds::zero()};
    std::chrono::milliseconds watchedTime{std::chrono::milliseconds::zero()};
    std::chrono::milliseconds position{std::chrono::milliseconds::zero()};
    CStreamDetails details;
  };

  //! Only a longer playlist/title can be the main title. 5 minutes was chosen to exclude short menu
  //! clips and trailers/warnings etc.
  static constexpr std::chrono::minutes MIN_PLAYLIST_DURATION{5};

  /*!
  \brief Function shared with DVDInputStreamBluray (for Blurays) and DVDInputStreamNavigator (for DVDs) to save playlist/title details
  \param playedPlaylists vector of played playlists/titles to update
  \param startTime a time point indicating when playback started (used to calculate the actual time a playlist/title was played for)
  \param currentPlaylistInformation information about the current playlist/title being played
  */
  static void SavePlaylistDetails(std::vector<PlaylistInformation>& playedPlaylists,
                                  std::chrono::steady_clock::time_point startTime,
                                  const PlaylistInformation& currentPlaylistInformation);

  /*!
  \brief Whether the playlist/title an item is played by is the item itself (eg. a short episode or extra), and so what
  \      played, however short. One picked from the disc for the item is not, as it could be a trailer picked for a movie.
  \      That is saved as the movie's file, so a library movie's is not either.
  */
  static bool IsItemsOwnTitle(const CFileItem& item);

  /*!
  \brief Function shared with DVDInputStreamBluray (for Blurays) and DVDInputStreamNavigator (for DVDs) to updates the given fileitem with 
  \      the state and streamdetails of what is decided to be the main (ie. main movie) title
  \param type playback type (DVD or Bluray)
  \param playedPlaylists vector of played playlists/titles
  \param item fileitem to update
  \param time current playback time
  \param closed sets closed to indicate if the stream was closed (=true) (ie. playback stopped before end) or finished (=false)
  \param minDuration the main title is a playlist/title longer than this
  \returns an UpdateState flag indicating if no main title was played (=NOT_PLAYED), the main title was played completely (=FINISHED) 
  \        or no update needs to be made (=NONE)
  */
  static UpdateState UpdateItemFromPlaylistDetails(
      DVDStreamType type,
      std::vector<PlaylistInformation>& playedPlaylists,
      CFileItem& item,
      double time,
      bool& closed,
      std::chrono::milliseconds minDuration = MIN_PLAYLIST_DURATION);

  virtual void UpdateStack(CFileItem& item) {}

  static void UpdateStackItem(CFileItem& item, std::chrono::milliseconds length);

protected:
  DVDStreamType m_streamType;
  BitstreamStats m_stats;
  std::string m_content;
  CFileItem m_item;
  bool m_contentLookup;
  bool m_realtime;
  bool m_realtimeAudioPassthrough{false};
  std::atomic_bool m_aborted{false};
};
