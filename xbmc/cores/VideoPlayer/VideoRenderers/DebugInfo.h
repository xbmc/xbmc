/*
 *  Copyright (C) 2005-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

//! What the player has read of a stream and not yet decoded
struct DEBUG_INFO_QUEUE
{
  int level{-1}; //!< in percent, negative without the stream
  double seconds{0.0};
  double bitRate{0.0}; //!< of the stream, in bits per second
};

struct DEBUG_INFO_AUDIO_SYNC
{
  //! How far the audio is ahead of the player's clock, averaged over about a second, empty if not
  //! measured
  std::optional<float> errorMs;
  float limitMs{0.0f}; //!< the error the player corrects its clock from, 0 if it doesn't
  int corrections{0}; //!< since the audio stream was opened
  float correctedMs{0.0f}; //!< the error of the last correction
  double resampleRatio{0.0}; //!< 0 if the audio isn't resampled to the player's clock
  DEBUG_INFO_QUEUE queue;
};

//! How the pictures meet the screen's refreshes
struct DEBUG_INFO_VSYNC
{
  //! The pictures' distance to the refreshes in ms, averaged over about a second, which the player
  //! evens out. Empty if the refresh rate is no multiple of the frame rate.
  std::optional<float> offsetMs;
  float refreshMs{0.0f}; //!< the time between two refreshes
  float latencyMs{0.0f}; //!< until a picture is on screen
  // Of the clock that follows the refreshes, if playback is synchronised to them
  double refreshRate{0.0}; //!< 0 without that clock
  double clockSpeed{0.0}; //!< 1 is normal
  int missed{0}; //!< refreshes since playback started
};

//! The speeds are in bytes per second and 0 if not known
struct DEBUG_INFO_NETWORK
{
  bool cached{false}; //!< the file is read through a file cache, without one nothing is known
  double rate{0.0}; //!< the source's speed in the last measurement
  double lowestRate{0.0}; //!< in the last seconds
  double fileRate{0.0}; //!< the file's average
  double stalledSeconds{0.0}; //!< without data although the cache has room
};

struct DEBUG_INFO_PICTURE
{
  int refreshes{0}; //!< it stayed on screen for
  bool offPattern{false}; //!< too long or too short
};

struct DEBUG_INFO_CADENCE
{
  //! How well the refresh rate suits the frame rate
  enum class Match
  {
    UNKNOWN,
    EXACT, //!< every picture stays for the same number of refreshes
    CLOSE, //!< a picture is repeated or skipped now and then, e.g. 23.976 fps on 24 Hz
    NONE //!< pictures stay for different times, e.g. 24 fps on 60 Hz
  };
  Match match{Match::UNKNOWN};
  float fps{0.0f};
  float refreshRate{0.0f};
  int offPattern{0}; //!< pictures shown too long or too short since the rates last changed
  int recentOffPattern{0}; //!< in the last 10 s
  //! The refreshes a picture should stay, or two values it alternates between, 0 for no pattern
  int patternLow{0};
  int patternHigh{0};
};

struct DEBUG_INFO_DECODER
{
  int dropped{0}; //!< pictures since the stream was opened
  float waitMs{0.0f}; //!< the player's average wait per picture
  float frameMs{0.0f}; //!< the wait at which decoding is too slow, 0 for hardware decoders
  int skipped{0}; //!< pictures that were decoded but came too late
  double fps{0.0};
  int timePattern{0}; //!< after how many pictures the time stamps repeat their pattern, 0 for none
  DEBUG_INFO_QUEUE queue;
};

struct DEBUG_INFO_PLAYER
{
  std::string audio;
  std::string video;
  std::string player;
  std::string audioOutput; //!< what goes to the audio device, empty without audio
  std::string vsync;
  std::string contentGeometry; //!< served rect, source and live gate state; empty without video
  std::string cadence; //!< refreshes per picture against the expected pattern, empty if unknown
  std::string decoder; //!< the video decoder and the wait for it per picture, empty without video
  std::string hdr; //!< the HDR format and where it goes, two lines, empty without video
  std::string network; //!< the source's speed, empty without a file cache
  DEBUG_INFO_NETWORK networkState;
  DEBUG_INFO_CADENCE cadenceState;
  DEBUG_INFO_DECODER decoderState;
  //! The Video Debug Info's lines, separated by newlines, only filled when its line is shown
  std::string renderer;
  // For the debug recorder
  int64_t cacheBytes{0}; //!< read ahead of the current position
  double cacheLevel{0.0}; //!< 0 to 1
  double cacheTime{0.0}; //!< seconds of playback in the cache
  uint32_t readRate{0}; //!< average read rate in bytes per second, 0 if not known
  DEBUG_INFO_AUDIO_SYNC audioSync;
  DEBUG_INFO_VSYNC vsyncState;
  std::optional<double> avDifference; //!< of the audio's and video's time stamps in seconds
  double cacheOffset{0.0}; //!< how far into the file the cache reaches ahead, 0 to 1
  //! The fewest decoded pictures that waited for their time since the last call
  int readyPictures{0};
  int maxReadyPictures{0};
  std::vector<DEBUG_INFO_PICTURE> pictures; //!< shown since the last call
  unsigned int playback{0}; //!< changes with every item that is played
  // For the network line
  uint64_t sourceBytes{0}; //!< read from the file's source, 0 without a file cache
  uint64_t sourceTimedBytes{0}; //!< the part of them that tells the speed
  std::chrono::nanoseconds sourceReadTime{0}; //!< spent reading that part
  double fileRate{0.0}; //!< the file's average in bytes per second, 0 if not known
  int seeks{0}; //!< finished ones
  bool seeking{false}; //!< one is running
  int trickSeeks{0}; //!< the seeks that fast forward and rewind consist of
  int seekMs{-1}; //!< how long the last one took, negative before the first
  bool sourceIdle{false}; //!< nothing is read on purpose, e.g. as the cache is full
  bool sourceEnd{false}; //!< the file was read to its end
};

struct DEBUG_INFO_VIDEO
{
  std::string videoSource;
  std::string metaPrim;
  std::string metaLight;
  std::string shader;
  std::string render;
};

struct DEBUG_INFO_RENDER
{
  std::string renderFlags;
  std::string videoOutput;
};

constexpr unsigned int DEBUG_INFO_FRAMES_MAX = 3840;

struct DEBUG_INFO_FRAME
{
  uint32_t size;
  char type; //!< 'I', 'P', 'B', or 0 if unknown
  uint8_t events; //!< KODI::DEBUG_EVENTS raised since the previous packet
  double time; //!< decode time stamp in seconds, NAN if unknown
};

struct DEBUG_INFO_FRAMES
{
  std::vector<DEBUG_INFO_FRAME> frames; //!< most recent video packets, oldest first
  uint64_t count{0}; //!< packets since the video codec was opened or the last seek
  uint64_t restarts{0}; //!< changes whenever count starts again
  uint64_t serial{0}; //!< changes whenever frames or audioRates change
  float fps{0.0f};
  //! Audio bitrate in Mb/s over the second up to each frame, NAN where unknown
  std::vector<float> audioRates;
};
