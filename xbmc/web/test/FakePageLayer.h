/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "utils/Geometry.h"
#include "web/IWebPageVideo.h"
#include "web/WebViewManager.h"
#include "windowing/PageLayer.h"

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace KODI::WEB
{

//! A page layer that records what it is told
class CFakePageLayer : public WINDOWING::IPageLayer
{
public:
  void SetBuffer(WINDOWING::PageBuffer buffer) override { ++m_buffers; }
  void SetNativeView(WINDOWING::NativeViewKind kind,
                     void* view,
                     WINDOWING::IPageLayerInput* input) override
  {
    m_nativeView = view;
  }
  void SetDestination(const CRect& screenPixels) override
  {
    m_destinations.push_back(screenPixels);
  }
  void SetVisible(bool visible) override { m_visible = visible; }
  void SetFrameCallback(std::function<void()> callback) override
  {
    m_frameCallback = std::move(callback);
  }
  WINDOWING::PageAllocation GetAllocation() const override { return {}; }

  int m_buffers{0};
  void* m_nativeView{nullptr};
  std::vector<CRect> m_destinations;
  bool m_visible{false};
  std::function<void()> m_frameCallback;
};

//! A page video that records what it is told, and leaves the video layer once m_left allows it
class CFakePageVideo : public IWebPageVideo
{
public:
  void AddFrame(CVideoBuffer* frame, const WebVideoFormat& format) override
  {
    ++m_frames;
    m_picture = WebVideoPicture{640, 360, 16.0f / 9.0f};
    frame->Release();
  }
  void SetVideoRect(const CRect& rect) override { m_videoRect = rect; }
  void Clear() override { ++m_clears; }
  void FrameMove(const CRect& pageRect, const CSize& pageSize) override
  {
    m_pageRect = pageRect;
    m_pageSize = pageSize;
  }
  void Stop() override { m_stopped = true; }
  bool HasLeft() const override { return m_stopped && m_left; }
  std::optional<WebVideoPicture> GetPicture() const override { return m_picture; }

  int m_frames{0};
  CRect m_videoRect;
  int m_clears{0};
  CRect m_pageRect;
  CSize m_pageSize;
  bool m_stopped{false};
  bool m_left{true};
  std::optional<WebVideoPicture> m_picture;
};

//! Page layers of a window system that takes DMA-BUF buffers, as the fake backend hands over, and
//! shows a page's video on its video layer
class CFakePageLayers : public IWebPageLayers
{
public:
  WINDOWING::PageLayerCaps GetCaps() const override { return m_caps; }
  std::shared_ptr<WINDOWING::IPageLayer> Create(const WINDOWING::PageSource& source) override
  {
    if (!m_creates || !m_caps.Takes(source))
      return nullptr;
    auto layer = std::make_shared<CFakePageLayer>();
    m_created.push_back(layer);
    return layer;
  }
  std::shared_ptr<IWebPageVideo> CreatePageVideo() override
  {
    if (!m_caps.pageVideoOnVideoLayer)
      return nullptr;
    auto video = std::make_shared<CFakePageVideo>();
    m_videos.push_back(video);
    return video;
  }

  WINDOWING::PageLayerCaps m_caps{{}, {WINDOWING::PageBufferKind::DMA_BUF}, false, true};
  bool m_creates{true};
  std::vector<std::weak_ptr<CFakePageLayer>> m_created;
  std::vector<std::shared_ptr<CFakePageVideo>> m_videos;
};

} // namespace KODI::WEB
