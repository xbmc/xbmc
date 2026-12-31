/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Interface/StreamInfo.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class CFileItem;
class CPlayerOptions;

// One session per item. Native callbacks publish into this session only.
// Close must invalidate callbacks without waiting for the GUI thread.
class IPlatformPlayback
{
public:
  using Factory = std::shared_ptr<IPlatformPlayback> (*)(const CFileItem&);

  enum class Status
  {
    OPENING,
    READY,
    ENDED,
    FAILED
  };

  struct State
  {
    Status status{Status::OPENING};
    int64_t positionMs{0};
    int64_t durationMs{0};
  };

  struct Tracks
  {
    std::vector<AudioStreamInfo> audio;
    std::vector<VideoStreamInfo> video;
    std::vector<SubtitleStreamInfo> subtitles;
    int audioIndex{-1};
    int subtitleIndex{-1};
    bool subtitleVisible{false};
  };

  virtual ~IPlatformPlayback() = default;
  virtual bool Open(const CFileItem& item, const CPlayerOptions& options) = 0;
  virtual void Close() = 0;
  virtual State GetState() const = 0;
  virtual void SetSpeed(float speed) = 0;
  virtual void SeekTime(int64_t timeMs) = 0;
  virtual void SetVolume(float volume) = 0;
  virtual void SetMute(bool muted) = 0;

  virtual Tracks GetTracks() const { return {}; }
  virtual void SetAudioStream(int index) {}
  virtual void SetSubtitle(int index) {}
  virtual void SetSubtitleVisible(bool visible) {}
  virtual void AddSubtitle(const std::string& path) {}
  virtual void SetSubTitleDelay(float seconds) {}
  virtual void SetSubtitleVerticalPosition(int value, bool save) {}
  virtual void RenderOverlays() {}
};
