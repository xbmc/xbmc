/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/DmaBufIdentityCache.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/VideoLayerBridgeDRMPRIME.h"
#include "cores/WebPlayer/IWebHost.h"
#include "threads/CriticalSection.h"
#include "utils/Geometry.h"

#include <atomic>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
class CDRMPlane;
}
} // namespace WINDOWING

namespace WEB
{

/*!
 * \brief The video layer bridge of the web player. While a page's video is
 * on the video plane, the page itself is on a plane between the video and
 * the GUI plane, where it covers the video except where it is transparent.
 */
class CWebLayerBridge : public CVideoLayerBridgeDRMPRIME, public IWebPresenter
{
public:
  using CVideoLayerBridgeDRMPRIME::CVideoLayerBridgeDRMPRIME;
  ~CWebLayerBridge() override;

  void Disable() override;
  void SetVideoPlane(CVideoBufferDRMPRIME* buffer, const CRect& destRect) override;
  void UpdateVideoPlane(const CRect& destRect) override;
  void CaptureLayers(const RENDERING::CAPTURE::CaptureResult& screen,
                     std::vector<RENDERING::CAPTURE::CaptureLayer>& layers) override;

  /*!
   * \brief Show the page on the overlay plane from the next flip on; takes
   * over the caller's reference to the page; any thread
   */
  void SetPage(CVideoBuffer* page) override;

  /*!
   * \brief Forget a page not yet shown with the flip that shows a page on the
   * video plane, as a video frame still to come is laid out in that page; the
   * overlay plane keeps its page until that flip; any thread
   */
  void ClearPage() override;

  /*!
   * \brief Show the video at a rectangle of the page, in the page's pixels; an
   * empty one is the whole page; any thread
   */
  void SetVideoRect(const CRect& rect) override;

  /*!
   * \brief Where the planes show the page, in screen pixels; empty while they
   * show nothing; any thread
   */
  CRect PageRect() override;

  /*!
   * \brief Whether a page had no plane to go on above its video; any thread
   */
  bool LacksPagePlane() const override { return m_lacksPagePlane; }

private:
  CRect FitVideo(CVideoBufferDRMPRIME* buffer, const CRect& destRect);
  CRect PlaceVideo(const CRect& destRect);
  void ApplyPage();
  void ShowPage();
  bool StackPage();
  void HidePage();
  CVideoBufferDRMPRIME* ShownPage(CRect& rect);

  CVideoBufferDRMPRIME* m_video{nullptr};

  CCriticalSection m_lock;
  CVideoBufferDRMPRIME* m_pending{nullptr};
  bool m_forgetPending{false};
  bool m_pageOnVideoPlane{false};
  std::atomic<bool> m_lacksPagePlane{false};
  CVideoBufferDRMPRIME* m_page{nullptr};
  CVideoBufferDRMPRIME* m_prevPage{nullptr};
  uint32_t m_pageFb{0};
  uint32_t m_prevPageFb{0};
  KODI::WINDOWING::GBM::CDRMPlane* m_plane{nullptr};
  KODI::WINDOWING::GBM::CDRMPlane* m_stackedOn{nullptr};
  CRect m_videoRect;
  CRect m_pageRect;
  float m_videoAspect{0.0f};
  DRMPRIME::CDmaBufIdentityCache m_fbCache{MAX_FB_CACHE, "web-page-fb"};
};

} // namespace WEB
} // namespace KODI
