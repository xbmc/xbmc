/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "threads/CriticalSection.h"
#include "web/IWebPageVideo.h"

#include <atomic>
#include <memory>
#include <optional>

namespace KODI::WEB
{

/*!
 * \brief The page video of GBM with atomic DRM: a render manager of its own shows the frames on the
 * video plane, which a video layer bridge of its own places through the page's rectangle. The layer
 * is taken at the first frame after Kodi's player let go of it, once the page flip that disabled the
 * player's video plane dropped the player's bridge, and is free again once the page flip that
 * disabled this one's dropped its own.
 */
class CWebPageVideo : public IWebPageVideo, private IRenderMsg
{
public:
  CWebPageVideo();
  ~CWebPageVideo() override;

  // implementation of IWebPageVideo
  void AddFrame(CVideoBuffer* frame, const WebVideoFormat& format) override;
  void SetVideoRect(const CRect& rect) override;
  void Clear() override;
  void FrameMove(const CRect& pageRect, const CSize& pageSize) override;
  void Stop() override;
  bool HasLeft() const override;
  std::optional<WebVideoPicture> GetPicture() const override;

private:
  class CBridge;

  bool TakeVideoLayer();

  // implementation of IRenderMsg
  void VideoParamsChange() override {}
  void GetDebugInfo(DEBUG_INFO_PLAYER& info) override;
  void UpdateClockSync(bool enabled) override {}
  void UpdateRenderInfo(CRenderInfo& info) override {}
  void UpdateRenderBuffers(int queued, int discard, int free) override {}
  void UpdateGuiRender(bool gui) override;
  void UpdateVideoRender(bool video) override;
  CVideoSettings GetVideoSettings() const override { return {}; }

  CDVDClock m_clock;
  CRenderManager m_renderManager{m_clock, this};
  //! Kodi's video layer was taken; frames that come before go back at once
  std::atomic<bool> m_taken{false};
  std::atomic<bool> m_frameDue{false};
  std::atomic<bool> m_stop{false};
  std::atomic<bool> m_clear{false};

  // on the render thread only
  std::shared_ptr<CBridge> m_bridge;
  //! The window system holds it until a page flip disabled the video plane
  std::weak_ptr<CBridge> m_leavingBridge;
  bool m_videoRender{false};

  mutable CCriticalSection m_section;
  CRect m_videoRect;
  std::optional<WebVideoPicture> m_picture;
};

} // namespace KODI::WEB
