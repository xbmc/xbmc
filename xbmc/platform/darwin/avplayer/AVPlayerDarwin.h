/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/IPlatformPlayback.h"

class CAVPlayerDarwin final : public IPlatformPlayback
{
public:
  static bool Handles(const CFileItem& item);
  static std::shared_ptr<IPlatformPlayback> Create(const CFileItem& item);

  CAVPlayerDarwin();
  bool Open(const CFileItem& item, const CPlayerOptions& options) override;
  void Close() override;
  State GetState() const override;
  Tracks GetTracks() const override;
  void SetSpeed(float speed) override;
  void SeekTime(int64_t timeMs) override;
  void SetMute(bool muted) override;
  void SetVolume(float volume) override;
  void SetAudioStream(int index) override;
  void SetSubtitle(int index) override;
  void SetSubtitleVisible(bool visible) override;
  void AddSubtitle(const std::string& path) override;
  void SetSubTitleDelay(float seconds) override;
  void SetSubtitleVerticalPosition(int value, bool save) override;
  void RenderOverlays() override;

private:
  struct Impl;
  std::shared_ptr<Impl> m_impl;
};
