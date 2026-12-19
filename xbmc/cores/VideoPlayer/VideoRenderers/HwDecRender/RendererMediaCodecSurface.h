/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "MediaCodecSurfaceCaptureQueue.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "rendering/capture/CaptureTypes.h"
#include "threads/Timer.h"

#include "platform/android/activity/JNIXBMCVideoView.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

class CMediaCodecVideoBuffer;

class CRendererMediaCodecSurface : public CBaseRenderer
{
public:
  CRendererMediaCodecSurface();
  ~CRendererMediaCodecSurface() override;

  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  void AddVideoPicture(const VideoPicture& picture, int index) override;
  void ReleaseBuffer(int idx) override;
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  bool ConfigChanged(const VideoPicture& picture) override { return false; }
  CRenderInfo GetRenderInfo() override;
  void UnInit() override{};
  void Update() override{};
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  bool CaptureVideoFrameAsync(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                              std::function<void(KODI::RENDERING::CAPTURE::CaptureResult)> callback,
                              std::function<bool()> isCancelled) override;
  bool SupportsMultiPassRendering() override { return false; }

  // Player functions
  bool IsGuiLayer() override { return false; }

  // Feature support
  bool Supports(ESCALINGMETHOD method) const override { return false; }
  bool Supports(ERENDERFEATURE feature) const override;

protected:
  void ReorderDrawPoints() override;

private:
  struct CaptureCompletion
  {
    std::mutex mutex;
    bool completed{false};
    bool deliveredByTimer{false};
  };

  void Reset();
  void ReleaseVideoBuffer(int idx, bool render);
  void ServiceCapture();
  void StopCaptureTimeout();

  enum class VideoViewSourceState
  {
    Unknown,
    NoVideoBuffer,
    NonMediaCodecBuffer,
    MediaCodecBufferWithoutView,
    Available,
  };

  bool m_bConfigured = false;
  CRect m_surfDestRect;
  int m_lastIndex = -1;
  std::shared_ptr<jni::CJNIXBMCVideoView> m_videoView;
  std::shared_ptr<jni::CJNIXBMCVideoView> m_captureView;
  VideoViewSourceState m_videoViewSourceState{VideoViewSourceState::Unknown};
  CMediaCodecSurfaceCaptureQueue m_pendingCaptures;
  bool m_captureInFlight{false};
  std::shared_ptr<CaptureCompletion> m_captureCompletion;
  uint32_t m_captureGeneration{0};
  std::unique_ptr<CTimer> m_captureTimeoutTimer;
  std::chrono::steady_clock::time_point m_nextCaptureTime{};
  std::chrono::steady_clock::time_point m_captureDeadline{};

  struct BUFFER
  {
    CVideoBuffer *videoBuffer = nullptr;
  } m_buffers[4];
};
