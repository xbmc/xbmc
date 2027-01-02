/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItem.h"
#include "cores/IPlayer.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

class CAVFoundationPlayer : public IPlayer
{
public:
  explicit CAVFoundationPlayer(IPlayerCallback& callback);
  ~CAVFoundationPlayer() override;

  bool Initialize(tinyxml2::XMLElement* pConfig) override;
  bool OpenFile(const CFileItem& file, const CPlayerOptions& options) override;
  bool CloseFile(bool reopen = false) override;

  bool IsPlaying() const override;
  bool CanPause() const override { return true; }
  void Pause() override;
  bool HasVideo() const override;
  bool HasAudio() const override;
  bool CanSeek() const override;

  void Seek(bool bPlus = true, bool bLargeStep = false, bool bChapterOverride = false) override;
  void SeekPercentage(float fPercent = 0) override;
  void SeekTime(int64_t iTime = 0) override;
  bool SeekTimeRelative(int64_t iTime) override;

  void SetSpeed(float speed) override;
  void SetTempo(float tempo) override;
  bool SupportsTempo() const override { return true; }

  void SetMute(bool bOnOff) override;
  void SetVolume(float volume) override;

  int GetAudioStreamCount() const override;
  int GetAudioStream() override;
  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const override;
  void SetAudioStream(int iStream) override;

  int GetSubtitleCount() const override;
  int GetSubtitle() override;
  void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const override;
  void SetSubtitle(int iStream) override;
  bool GetSubtitleVisible() const override;
  void SetSubtitleVisible(bool bVisible) override;

  int GetVideoStreamCount() const override;
  int GetVideoStream() const override;
  void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const override;

  bool IsCaching() const override;
  float GetCachePercentage() const override;

  void Render(bool clear, uint32_t alpha = 255, bool gui = true) override;
  bool IsRenderingVideo() const override;
  float GetRenderAspectRatio() const override;

  // Internal callbacks invoked by Objective-C observers
  void OnReadyToPlay(double durationSec, int width, int height);
  void OnTimeUpdate(double currentSec, double durationSec, bool buffering);
  void OnPlaybackEnded();
  void OnPlaybackFailed(const std::string& reason);

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;

  mutable CCriticalSection m_section;
  CFileItem m_item;
  std::atomic<bool> m_fileOpen{false};
  std::atomic<bool> m_isPlaying{false};
  std::atomic<bool> m_isPaused{false};
  std::atomic<bool> m_isCaching{false};
  std::atomic<bool> m_hasVideo{true};
  std::atomic<bool> m_hasAudio{true};
  std::atomic<bool> m_startedNotified{false};
  std::atomic<bool> m_ended{false};
  std::atomic<bool> m_failed{false};

  double m_startPercent{0.0};
  double m_startTimeSec{0.0};
  double m_currentTimeSec{0.0};
  double m_durationSec{0.0};
  float m_speed{1.0f};
  float m_tempo{1.0f};
  float m_volume{1.0f};
  bool m_muted{false};
  int m_videoWidth{0};
  int m_videoHeight{0};
  float m_aspectRatio{16.0f / 9.0f};
  bool m_subtitleVisible{false};
  int m_selectedSubtitle{-1};

  bool m_lastUnderlayValid{false};
  bool m_lastUnderlayFullScreen{true};
  float m_lastUnderlayX{0.0f};
  float m_lastUnderlayY{0.0f};
  float m_lastUnderlayW{1.0f};
  float m_lastUnderlayH{1.0f};
};
