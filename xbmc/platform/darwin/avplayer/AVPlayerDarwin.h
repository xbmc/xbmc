/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/IPlayer.h"

#include <memory>

/*!
 * \brief Plays HLS with the system AVPlayer, which is the only way to play
 * FairPlay Streaming protected content.
 */
class CAVPlayerDarwin : public IPlayer
{
public:
  explicit CAVPlayerDarwin(IPlayerCallback& callback);
  ~CAVPlayerDarwin() override;

  /*!
   * \brief Whether the item carries a FairPlay license configuration
   */
  static bool Handles(const CFileItem& item);

  bool OpenFile(const CFileItem& file, const CPlayerOptions& options) override;
  bool CloseFile(bool reopen = false) override;
  bool IsPlaying() const override;
  void Pause() override;
  bool HasVideo() const override { return true; }
  bool HasAudio() const override { return true; }
  void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false) override;
  void SeekPercentage(float fPercent = 0) override;
  void SetMute(bool bOnOff) override;
  void SetVolume(float volume) override;
  void SeekTime(int64_t iTime = 0) override;
  bool SeekTimeRelative(int64_t iTime) override;
  void SetSpeed(float speed) override;
  bool IsRenderingVideo() const override { return IsPlaying(); }
  bool OnAction(const CAction& action) override;

  int GetAudioStreamCount() const override;
  int GetAudioStream() override;
  void SetAudioStream(int iStream) override;
  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const override;

  int GetVideoStream() const override;
  int GetVideoStreamCount() const override;
  void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const override;

  int GetSubtitleCount() const override;
  int GetSubtitle() override;
  void SetSubtitle(int iStream) override;
  void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const override;
  bool GetSubtitleVisible() const override;
  void SetSubtitleVisible(bool bVisible) override;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};
