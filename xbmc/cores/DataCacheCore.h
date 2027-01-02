/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "EdlEdit.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class CDataCacheCore
{
public:
  CDataCacheCore();
  virtual ~CDataCacheCore();
  static CDataCacheCore& GetInstance();
  void Reset();
  void ResetAudioCache();
  bool HasAVInfoChanges();
  void SignalVideoInfoChange();
  void SignalAudioInfoChange();
  void SignalSubtitleInfoChange();

  // player video info
  void SetVideoDecoderName(std::string name, bool isHw);
  std::string GetVideoDecoderName();
  bool IsVideoHwDecoder();
  void SetVideoDeintMethod(std::string method);
  std::string GetVideoDeintMethod();
  void SetVideoPixelFormat(std::string pixFormat);
  std::string GetVideoPixelFormat();
  void SetVideoStereoMode(std::string mode);
  std::string GetVideoStereoMode();
  void SetVideoDimensions(int width, int height);
  int GetVideoWidth();
  int GetVideoHeight();
  void SetVideoFps(float fps);
  float GetVideoFps();
  void SetVideoDAR(float dar);
  float GetVideoDAR();
  void SetVideoLiveBitRate(int bitRate);
  int GetVideoLiveBitRate();
  void SetVideoQueueLevel(int level);
  int GetVideoQueueLevel();
  void SetVideoQueueDataLevel(int level);
  int GetVideoQueueDataLevel();

  /*!
   * @brief Set if the video is interlaced in cache.
   * @param isInterlaced Set true when the video is interlaced
   */
  void SetVideoInterlaced(bool isInterlaced);

  /*!
   * @brief Set whether the video is currently scaled by a hardware post-processor.
   */
  void SetVideoHwScaling(bool active);
  bool IsVideoHwScaling();

  /*!
   * @brief Size in framebuffer pixels at which the renderer draws the whole video frame
   */
  struct VideoDrawSize
  {
    int sourceWidth{0};
    int sourceHeight{0};
    int width{0};
    int height{0};
    unsigned int decoderId{0}; //!< decoder of the drawn picture
    bool operator==(const VideoDrawSize&) const = default;
  };
  void SetVideoDrawSize(const VideoDrawSize& size);
  VideoDrawSize GetVideoDrawSize();

  /*!
   * @brief Check if the video is interlaced from cache
   * @return True if interlaced, otherwise false
   */
  bool IsVideoInterlaced();

  // player audio info
  void SetAudioDecoderName(std::string name);
  std::string GetAudioDecoderName();
  void SetAudioChannels(std::string channels);
  std::string GetAudioChannels();
  void SetAudioSampleRate(int sampleRate);
  int GetAudioSampleRate();
  void SetAudioBitsPerSample(int bitsPerSample);
  int GetAudioBitsPerSample();
  void SetAudioLiveBitRate(int bitRate);
  int GetAudioLiveBitRate();
  void SetAudioQueueLevel(int level);
  int GetAudioQueueLevel();
  void SetAudioQueueDataLevel(int level);
  int GetAudioQueueDataLevel();

  // player subtitle info
  void SetSubtitleDecoderName(std::string name);
  std::string GetSubtitleDecoderName();

  // content info

  /*!
   * @brief Set the EDL edit list to cache.
   * @param editList The vector of edits to fill.
   */
  void SetEditList(const std::vector<EDL::Edit>& editList);

  /*!
   * @brief Get the EDL edit list in cache.
   * @return The EDL edits or an empty vector if no edits exist.
   */
  std::vector<EDL::Edit> GetEditList() const;

  /*!
   * @brief Set the EDL edits with their times in the file, cuts included.
   * @param edits The edits, sorted by start. None if the bookmarks of the file's episodes aren't
   * places in it (see CEdl::AreEpisodesCut()).
   * @param length The length of the file, 0 if it isn't known.
   */
  void SetFileEdits(const std::vector<EDL::Edit>& edits, std::chrono::milliseconds length);

  /*!
   * @brief Get the place in the file of a time of the player, which leaves out what is cut.
   * @param time The time as the player shows it. Where there is a cut, the place is after it.
   */
  std::chrono::milliseconds GetTimeInFile(std::chrono::milliseconds time) const;

  /*!
   * @brief Get the time of the player for a place in the file.
   * @param timeInFile The place. The time of one that is cut is where the cut is.
   */
  std::chrono::milliseconds GetTimeWithoutCuts(std::chrono::milliseconds timeInFile) const;

  /*!
   * @brief Whether a place in the file is cut with all that follows, as the episodes after the one
   * that plays are.
   * @param timeInFile The place.
   * @return false also if the length of the file isn't known, or if the place is past it.
   */
  bool IsCutToEnd(std::chrono::milliseconds timeInFile) const;

  /*!
   * @brief Set the list of cut markers in cache.
   * @return The list of cuts or an empty list if no cuts exist
   */
  void SetCuts(const std::vector<std::chrono::milliseconds>& cuts);

  /*!
   * @brief Get the list of cut markers from cache.
   * @return The list of cut markers or an empty vector if no cuts exist.
   */
  std::vector<std::chrono::milliseconds> GetCuts() const;

  /*!
   * @brief Set the list of scene markers in cache.
   * @return The list of scene markers or an empty list if no scene markers exist
   */
  void SetSceneMarkers(const std::vector<std::chrono::milliseconds>& sceneMarkers);

  /*!
   * @brief Get the list of scene markers markers from cache.
   * @return The list of scene markers or an empty vector if no scene exist.
   */
  std::vector<std::chrono::milliseconds> GetSceneMarkers() const;

  void SetChapters(const std::vector<std::pair<std::string, int64_t>>& chapters);

  /*!
   * @brief Get the chapter list in cache.
   * @return The list of chapters or an empty vector if no chapters exist.
   */
  std::vector<std::pair<std::string, int64_t>> GetChapters() const;

  /*!
   * \brief Set the list of bookmarks in cache.
   * \return The list of bookmarks or an empty list if no bookmarks exist
   */
  void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks);

  /*!
   * \brief Get the list of bookmarks from cache.
   * \return The list of bookmarks or an empty vector if no scene exist.
   */
  std::vector<std::chrono::milliseconds> GetBookmarks() const;

  /*!
   * \brief Get a counter that changes whenever the content info is modified.
   */
  uint64_t GetContentGeneration() const { return m_contentGeneration; }

  // render info
  void SetRenderClockSync(bool enabled);
  bool IsRenderClockSync();

  // player states
  /*!
   * @brief Notifies the cache core that a seek operation has finished
   * @param offset - the seek offset
  */
  void SeekFinished(int64_t offset);

  void SetStateSeeking(bool active);
  bool IsSeeking();

  /*!
   * @brief Checks if a seek has been performed in the last provided seconds interval
   * @param lastSecondInterval - the last elapsed second interval to check for a seek operation
   * @return true if a seek was performed in the lastSecondInterval, false otherwise
  */
  bool HasPerformedSeek(int64_t lastSecondInterval) const;

  /*!
   * @brief Gets the last seek offset
   * @return the last seek offset
  */
  int64_t GetSeekOffSet() const;

  void SetSpeed(float tempo, float speed);
  float GetSpeed();
  float GetTempo();
  void SetFrameAdvance(bool fa);
  bool IsFrameAdvance();
  bool IsPlayerStateChanged();
  void SetGuiRender(bool gui);
  bool GetGuiRender();
  void SetVideoRender(bool video);
  bool GetVideoRender();
  void SetPlayTimes(time_t start, int64_t current, int64_t min, int64_t max);
  void GetPlayTimes(time_t &start, int64_t &current, int64_t &min, int64_t &max);

  /*!
   * \brief Get the start time
   *
   * For a typical video this will be zero. For live TV, this is a reference time
   * in units of time_t (UTC) from which time elapsed starts. Ideally this would
   * be the start of the tv show but can be any other time as well.
   */
  time_t GetStartTime();

  /*!
   * \brief Get the current time of playback
   *
   * This is the time elapsed, in ms, since the start time.
   */
  int64_t GetPlayTime();

  /*!
   * \brief Get the current percentage of playback if a playback buffer is available.
   *
   *  If there is no playback buffer, percentage will be 0.
   */
  float GetPlayPercentage();

  /*!
   * \brief Get the minimum time
   *
   * This will be zero for a typical video. With timeshift, this is the time,
   * in ms, that the player can go back. This can be before the start time.
   */
  int64_t GetMinTime();

  /*!
   * \brief Get the maximum time
   *
   * This is the maximum time, in ms, that the player can skip forward. For a
   * typical video, this will be the total length. For live TV without
   * timeshift this is zero, and for live TV with timeshift this will be the
   * buffer ahead.
   */
  int64_t GetMaxTime();

protected:
  std::atomic_bool m_hasAVInfoChanges = false;

  CCriticalSection m_videoPlayerSection;
  struct SPlayerVideoInfo
  {
    std::string decoderName;
    bool isHwDecoder;
    std::string deintMethod;
    std::string pixFormat;
    std::string stereoMode;
    int width;
    int height;
    float fps;
    float dar;
    bool m_isInterlaced;
    bool m_hwScaling{false};
    VideoDrawSize m_drawSize;
    int liveBitRate;
    int queueLevel;
    int queueDataLevel;
  } m_playerVideoInfo;

  CCriticalSection m_audioPlayerSection;
  struct SPlayerAudioInfo
  {
    std::string decoderName;
    std::string channels;
    int sampleRate;
    int bitsPerSample;
    int liveBitRate;
    int queueLevel;
    int queueDataLevel;
  } m_playerAudioInfo;

  CCriticalSection m_subtitlePlayerSection;
  struct SPlayerSubtitleInfo
  {
    std::string m_decoderName;
  } m_playerSubtitleInfo;

  mutable CCriticalSection m_contentSection;
  std::atomic<uint64_t> m_contentGeneration{0};
  struct SContentInfo
  {
  public:
    /*!
      * @brief Set the EDL edit list in cache.
      * @param editList the list of edits to store in cache
      */
    void SetEditList(const std::vector<EDL::Edit>& editList) { m_editList = editList; }

    /*!
      * @brief Get the EDL edit list in cache.
      * @return the list of edits in cache
      */
    const std::vector<EDL::Edit>& GetEditList() const { return m_editList; }

    /*!
      * @brief Set the EDL edits with their times in the file in cache.
      * @param edits the edits to store in cache
      * @param length the length of the file
      */
    void SetFileEdits(const std::vector<EDL::Edit>& edits, std::chrono::milliseconds length)
    {
      m_fileEdits = edits;
      m_fileLength = length;
    }

    /*!
      * @brief Get the EDL edits with their times in the file in cache.
      * @return the edits in cache
      */
    const std::vector<EDL::Edit>& GetFileEdits() const { return m_fileEdits; }

    /*!
      * @brief Get the length of the file in cache.
      * @return the length, 0 if it isn't known
      */
    std::chrono::milliseconds GetFileLength() const { return m_fileLength; }

    /*!
      * @brief Save the list of cut markers in cache.
      * @param cuts the list of cut markers to store in cache
      */
    void SetCuts(const std::vector<std::chrono::milliseconds>& cuts) { m_cuts = cuts; }

    /*!
      * @brief Get the list of cut markers in cache.
      * @return the list of cut markers in cache
      */
    const std::vector<std::chrono::milliseconds>& GetCuts() const { return m_cuts; }

    /*!
      * @brief Save the list of scene markers in cache.
      * @param sceneMarkers the list of scene markers to store in cache
      */
    void SetSceneMarkers(const std::vector<std::chrono::milliseconds>& sceneMarkers)
    {
      m_sceneMarkers = sceneMarkers;
    }

    /*!
      * @brief Get the list of scene markers in cache.
      * @return the list of scene markers in cache
      */
    const std::vector<std::chrono::milliseconds>& GetSceneMarkers() const { return m_sceneMarkers; }

    /*!
      * @brief Save the chapter list in cache.
      * @param chapters the list of chapters to store in cache
      */
    void SetChapters(const std::vector<std::pair<std::string, int64_t>>& chapters)
    {
      m_chapters = chapters;
    }

    /*!
      * @brief Get the list of chapters in cache.
      * @return the list of chapters in cache
      */
    const std::vector<std::pair<std::string, int64_t>>& GetChapters() const { return m_chapters; }

    /*!
      * @brief Save the list of bookmarks in cache.
      * @param sceneMarkers the list of bookmarks to store in cache
      */
    void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
    {
      m_bookmarks = bookmarks;
    }

    /*!
      * \brief Get the list of bookmarks in cache.
      * \return the list of bookmarks in cache
      */
    const std::vector<std::chrono::milliseconds>& GetBookmarks() const { return m_bookmarks; }

    /*!
      * @brief Reset the content cache to the original values (all empty)
      */
    void Reset()
    {
      m_editList.clear();
      m_fileEdits.clear();
      m_fileLength = {};
      m_chapters.clear();
      m_cuts.clear();
      m_sceneMarkers.clear();
      m_bookmarks.clear();
    }

  private:
    /*!< list of EDL edits */
    std::vector<EDL::Edit> m_editList;
    /*!< edits with their times in the file */
    std::vector<EDL::Edit> m_fileEdits;
    /*!< length of the file, with what is cut */
    std::chrono::milliseconds m_fileLength{0};
    /*!< name and position for chapters */
    std::vector<std::pair<std::string, int64_t>> m_chapters;
    /*!< position for EDL cuts */
    std::vector<std::chrono::milliseconds> m_cuts;
    /*!< position for EDL scene markers */
    std::vector<std::chrono::milliseconds> m_sceneMarkers;
    /*!< position for bookmarks */
    std::vector<std::chrono::milliseconds> m_bookmarks;
  } m_contentInfo;

  CCriticalSection m_renderSection;
  struct SRenderInfo
  {
    bool m_isClockSync;
  } m_renderInfo{};

  mutable CCriticalSection m_stateSection;
  bool m_playerStateChanged = false;
  struct SStateInfo
  {
    bool m_stateSeeking{false};
    bool m_renderGuiLayer{false};
    bool m_renderVideoLayer{false};
    float m_tempo{1.0f};
    float m_speed{1.0f};
    bool m_frameAdvance{false};
    /*! Time point of the last seek operation */
    std::chrono::time_point<std::chrono::system_clock> m_lastSeekTime{
        std::chrono::time_point<std::chrono::system_clock>{}};
    /*! Last seek offset */
    int64_t m_lastSeekOffset{0};
  } m_stateInfo;

  struct STimeInfo
  {
    time_t m_startTime;
    int64_t m_time;
    int64_t m_timeMax;
    int64_t m_timeMin;
  } m_timeInfo = {};
};
