/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Direction.h"
#include "IPlayerCallback.h"
#include "Interface/StreamInfo.h"
#include "MenuType.h"
#include "VideoSettings.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#define CURRENT_STREAM -1

struct TextCacheStruct_t;
class CStreamDetails;
class CAction;
class IPlayerCallback;

namespace KODI::RENDERING::CAPTURE
{
struct CaptureResult;
} // namespace KODI::RENDERING::CAPTURE

namespace tinyxml2
{
class XMLElement;
} // namespace tinyxml2

class CPlayerOptions
{
public:
  CPlayerOptions()
  {
    starttime = 0LL;
    startpercent = 0LL;
    fullscreen = false;
    videoOnly = false;
    preferStereo = false;
  }
  double starttime; /* start time in seconds */
  double startpercent; /* start time in percent */
  std::string state;  /* potential playerstate to restore to */
  bool fullscreen; /* player is allowed to switch to fullscreen */
  bool videoOnly; /* player is not allowed to play audio streams, video streams only */
  bool preferStereo; /* prefer stereo streams when selecting initial audio stream*/
};

class CFileItem;

// \brief Player Audio capabilities
enum class IPlayerAudioCaps
{
  ALL, // All capabilities supported
  SELECT_STREAM, // Support to change stream
  SELECT_OUTPUT, // Support to select an output device
  OUTPUT_STEREO, // Support output in stereo mode
  OFFSET, // Support to change sync offset
  VOLUME_AMP, // Support volume amplification
};

// \brief Player Subtitle capabilities
enum class IPlayerSubtitleCaps
{
  ALL, // All capabilities supported
  SELECT_STREAM, // Support to change stream
  EXTERNAL, // Support to load external subtitles
  OFFSET, // Support to change sync offset
};

enum ERENDERFEATURE
{
  RENDERFEATURE_GAMMA,
  RENDERFEATURE_BRIGHTNESS,
  RENDERFEATURE_CONTRAST,
  RENDERFEATURE_NOISE,
  RENDERFEATURE_SHARPNESS,
  RENDERFEATURE_NONLINSTRETCH,
  RENDERFEATURE_ROTATION,
  RENDERFEATURE_STRETCH,
  RENDERFEATURE_ZOOM,
  RENDERFEATURE_VERTICAL_SHIFT,
  RENDERFEATURE_PIXEL_RATIO,
  RENDERFEATURE_POSTPROCESS,
  RENDERFEATURE_TONEMAP,
  RENDERFEATURE_HUE,
  RENDERFEATURE_SATURATION,
  RENDERFEATURE_FRAME_BLENDING
};

class IPlayer
{
public:
  explicit IPlayer(IPlayerCallback& callback) : m_callback(callback) {}
  virtual ~IPlayer() = default;
  virtual bool Initialize(tinyxml2::XMLElement* pConfig) { return true; }
  virtual bool OpenFile(const CFileItem& file, const CPlayerOptions& options){ return false;}
  virtual bool QueueNextFile(const CFileItem &file) { return false; }
  virtual void OnNothingToQueueNotify() {}
  virtual bool CloseFile(bool reopen = false) = 0;
  virtual bool IsPlaying() const { return false;}
  virtual bool CanPause() const { return true; }
  virtual void Pause() = 0;
  virtual bool HasVideo() const = 0;
  virtual bool HasAudio() const = 0;
  virtual bool HasGame() const { return false; }
  virtual bool HasRDS() const { return false; }
  virtual bool HasID3() const { return false; }
  virtual bool IsPassthrough() const { return false;}
  virtual bool CanSeek() const { return true; }
  virtual void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false) = 0;
  virtual bool SeekScene(Direction seekDirection) { return false; }
  virtual void SeekChapterOrSceneOrBigStep(Direction direction)
  {
    Seek(direction == Direction::FORWARD, true, true);
  }
  virtual void SeekPercentage(float fPercent = 0){}
  virtual float GetCachePercentage() const { return 0; }
  virtual void SetMute(bool bOnOff){}
  virtual void SetVolume(float volume){}
  virtual void SetDynamicRangeCompression(long drc){}

  /*!
   \brief Release the audio and video decoders and the video layer, or present again

   The source stays open and its other streams go on, such as the data of an interactive
   application; presenting again reopens the audio and video streams that played before. A new
   item presents.
   */
  virtual void SetDecodersReleased(bool released) {}

  /*!
   \brief Report that the downstream audio chain has finished settling

   Ends a pass-through hold early. The player cannot see the chain, so this is
   for an add-on that can - one per device. Ignored when nothing is holding.
   */
  virtual void NotifyAudioChainReady() {}

  virtual void SetAVDelay(float fValue = 0.0f) {}
  virtual float GetAVDelay() { return 0.0f; }

  virtual void SetSubTitleDelay(float fValue = 0.0f) {}
  virtual float GetSubTitleDelay()    { return 0.0f; }
  virtual int GetSubtitleCount() const { return 0; }
  virtual int  GetSubtitle()          { return -1; }
  virtual void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const {}
  virtual void SetSubtitle(int iStream) {}
  virtual bool GetSubtitleVisible() const { return false; }
  virtual void SetSubtitleVisible(bool bVisible) {}

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  virtual void SetSubtitleVerticalPosition(int value, bool save) {}

  /** \brief Adds the subtitle(s) provided by the given file to the available player streams
  *          and actives the first of the added stream(s). E.g., vob subs can contain multiple streams.
  *   \param[in] strSubPath The full path of the subtitle file.
  */
  virtual void AddSubtitle(const std::string& strSubPath) {}

  virtual int GetAudioStreamCount() const { return 0; }
  virtual int  GetAudioStream()       { return -1; }
  virtual void SetAudioStream(int iStream) {}
  virtual void GetAudioStreamInfo(int index, AudioStreamInfo& info) const {}

  virtual int GetVideoStream() const { return -1; }
  virtual int GetVideoStreamCount() const { return 0; }
  virtual void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const {}
  virtual void SetVideoStream(int iStream) {}

  virtual int GetPrograms(std::vector<ProgramInfo>& programs) { return 0; }
  virtual void SetProgram(int progId) {}
  virtual int GetProgramsCount() const { return 0; }

  virtual bool HasTeletextCache() const { return false; }
  virtual std::shared_ptr<TextCacheStruct_t> GetTeletextCache() { return nullptr; }
  virtual void LoadPage(int p, int sp, unsigned char* buffer) {}

  virtual int GetChapterCount() const { return 0; }
  virtual int GetChapter() const { return -1; }
  virtual void GetChapterName(std::string& strChapterName, int chapterIdx = -1) const {}
  virtual int64_t GetChapterPos(int chapterIdx = -1) const { return 0; }
  virtual int  SeekChapter(int iChapter)                       { return -1; }
//  virtual bool GetChapterInfo(int chapter, SChapterInfo &info) { return false; }
  virtual std::vector<std::chrono::milliseconds> GetBookmarks() const { return {}; }
  virtual void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks) {}

  virtual void SeekTime(int64_t iTime = 0) {}
  /*
   \brief seek relative to current time, returns false if not implemented by player
   \param iTime The time in milliseconds to seek. A positive value will seek forward, a negative backward.
   \return True if the player supports relative seeking, otherwise false
   */
  virtual bool SeekTimeRelative(int64_t iTime) { return false; }

  /*!
   \brief Sets the current time. This
   can be used for injecting the current time.
   This is not to be confused with a seek. It just
   can be used if endless streams contain multiple
   tracks in reality (like with airtunes)
   */
  virtual void SetTime(int64_t time) { }

  /*!
   \brief Set the total time in milliseconds
   this can be used for injecting the duration in case
   it's not available in the underlying decoder (airtunes for example)
   */
  virtual void SetTotalTime(int64_t time) { }
  virtual void SetSpeed(float speed) = 0;
  virtual void SetTempo(float tempo) {}
  virtual bool SupportsTempo() const { return false; }
  virtual void FrameAdvance(int frames) {}

  //Returns true if not playback (paused or stopped being filled)
  virtual bool IsCaching() const { return false; }
  //Cache filled in Percent
  virtual int GetCacheLevel() const { return -1; }

  //! True while playback is held for an audio format change to settle downstream
  virtual bool IsWaitingForAudio() const { return false; }
  //! Time left of that hold in percent, from 100 when it starts to 0 when it runs out
  virtual int GetWaitingForAudioRemaining() const { return 0; }

  virtual bool IsInMenu() const { return false; }

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  virtual MenuType GetSupportedMenuType() const { return MenuType::NONE; }

  virtual bool OnAction(const CAction& action) { return false; }

  //returns a state that is needed for resuming from a specific time
  virtual std::string GetPlayerState() { return ""; }
  virtual bool SetPlayerState(const std::string& state) { return false; }

  /*!
   * \brief Define the audio capabilities of the player
   */
  virtual void GetAudioCapabilities(std::vector<IPlayerAudioCaps>& caps) const
  {
    caps.assign(1, IPlayerAudioCaps::ALL);
  }

  /*!
   * \brief Define the subtitle capabilities of the player
   */
  virtual void GetSubtitleCapabilities(std::vector<IPlayerSubtitleCaps>& caps) const
  {
    caps.assign(1, IPlayerSubtitleCaps::ALL);
  }

  /*!
   \brief hook into render loop of render thread
   */
  virtual void Render(bool clear, uint32_t alpha = 255, bool gui = true) {}
  virtual bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return true;
  }
  virtual void FlushRenderer() {}
  virtual void SetRenderViewMode(int mode, float par, float shift, bool stretch) {}
  virtual float GetRenderAspectRatio() const { return 1.0; }
  virtual void TriggerUpdateResolution() {}
  virtual bool IsRenderingVideo() const { return false; }
  /*!
   * \brief True if any subtitle/overlay is actually visible on the current
   *  presented frame. Per-frame accurate. Default false for players that
   *  do not render overlays (e.g. retro, paplayer, external).
   */
  virtual bool HasVisibleOverlay() const { return false; }
  virtual bool IsLiveStream() const { return false; }
  virtual bool IsStreaming() const { return false; }
  virtual void GetRects(CRect& source, CRect& dest, CRect& view) const
  {
    source = {};
    dest = {};
    view = {};
  }
  virtual unsigned int GetOrientation() const { return 0; }
  virtual bool Supports(EINTERLACEMETHOD method) const { return false; }
  virtual EINTERLACEMETHOD GetDeinterlacingMethodDefault() const
  {
    return EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE;
  }
  virtual bool Supports(ESCALINGMETHOD method) const { return false; }
  virtual bool Supports(ERENDERFEATURE feature) const { return false; }

  // video and audio settings
  virtual CVideoSettings GetVideoSettings() const { return CVideoSettings(); }
  virtual void SetVideoSettings(CVideoSettings& settings) {}

  /*!
   * \brief Check if any players are playing a game
   *
   * \return True if at least one player has an input device attached to the
   * game, false otherwise
   */
  virtual bool HasGameAgent() const { return false; }

  /*!
   * \brief Check if disc for the currently playing item can be ejected or
   * swapped
   *
   * \return True if the media is disc-based and can be ejected or swapped,
   * false if the currently playing item isn't disc-based or disc control isn't
   * supported
   */
  virtual bool SupportsDiscControl() const { return false; }

  /*!
   * \brief Check if disc for the currently playing item is ejected
   *
   * \return True if the disc is ejected (tray is open), false if the currently
   * playing item isn't disc-based or the tray is closed
   */
  virtual bool IsDiscEjected() const { return false; }

  /*!
   * \brief Get the human-readable label of the currently playing disc, if the
   * media is disc-based
   *
   * \return The disc label, or an empty string if the currently playing item
   * isn't disc-based or the label isn't available
   */
  virtual std::string DiscLabel() const { return ""; }

  /*!
   * \brief Check if the virtual disc tray for the currently playing item is
   * empty
   *
   * \return True if no disc is selected in the tray, false if a disc is
   * selected or the currently playing item isn't disc-based
   */
  virtual bool IsTrayEmpty() const { return false; }

  /*!
   * \brief Check if the currently playing game has a bezel to frame it
   *
   * \return True if a bezel has loaded with a window for the game, false
   * otherwise
   */
  virtual bool HasBezel() const { return false; }

  std::string m_name;
  std::string m_type;

protected:
  IPlayerCallback& m_callback;
};
