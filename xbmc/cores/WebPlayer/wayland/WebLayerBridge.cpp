/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebLayerBridge.h"

#include "WebVideoBuffer.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/PlaneDestination.h"
#include "cores/WebPlayer/WebPlayerDefs.h"
#include "rendering/capture/CaptureComposite.h"
#include "utils/log.h"
#include "windowing/gbm/drm/DRMAtomic.h"

#include <mutex>
#include <utility>

using namespace KODI::WEB;
using namespace KODI::WINDOWING::GBM;

CWebLayerBridge::~CWebLayerBridge()
{
  for (CVideoBufferDRMPRIME* buffer : {m_pending, m_page, m_prevPage, m_video})
  {
    if (buffer)
      buffer->Release();
  }

  // the plane-off commit from Disable has run by now
  for (uint32_t fbId : m_fbCache.TakeAll())
    drmModeRmFB(m_DRM->GetFileDescriptor(), fbId);
}

void CWebLayerBridge::SetPage(CVideoBuffer* page)
{
  std::unique_lock lock(m_lock);
  if (m_pending)
    m_pending->Release();
  m_pending = static_cast<CVideoBufferDRMPRIME*>(page);
  m_forgetPending = false;
}

void CWebLayerBridge::ClearPage()
{
  std::unique_lock lock(m_lock);
  m_forgetPending = true;
}

void CWebLayerBridge::SetVideoRect(const CRect& rect)
{
  std::unique_lock lock(m_lock);
  m_videoRect = rect;
}

void CWebLayerBridge::Disable()
{
  CVideoLayerBridgeDRMPRIME::Disable();
  std::unique_lock lock(m_lock);
  HidePage();
  m_pageRect = CRect();
}

CRect CWebLayerBridge::PageRect()
{
  std::unique_lock lock(m_lock);
  return m_pageRect;
}

void CWebLayerBridge::SetVideoPlane(CVideoBufferDRMPRIME* buffer, const CRect& destRect)
{
  if (buffer != m_video)
  {
    buffer->Acquire();
    if (m_video)
      m_video->Release();
    m_video = buffer;
  }

  CVideoLayerBridgeDRMPRIME::SetVideoPlane(buffer, FitVideo(buffer, destRect));
  ApplyPage();
}

CRect CWebLayerBridge::FitVideo(CVideoBufferDRMPRIME* buffer, const CRect& destRect)
{
  const VideoPicture& picture = buffer->GetPicture();

  std::unique_lock lock(m_lock);
  // pages come from the client's surface, video frames from its video sinks
  m_pageOnVideoPlane = dynamic_cast<CWebVideoBuffer*>(buffer) != nullptr;
  m_videoAspect = picture.iDisplayHeight ? static_cast<float>(picture.iDisplayWidth) /
                                               static_cast<float>(picture.iDisplayHeight)
                                         : 0.0f;
  return PlaceVideo(destRect);
}

void CWebLayerBridge::UpdateVideoPlane(const CRect& destRect)
{
  CRect dest;
  {
    std::unique_lock lock(m_lock);
    dest = PlaceVideo(destRect);
  }

  CVideoLayerBridgeDRMPRIME::UpdateVideoPlane(dest);
  ApplyPage();
}

// the renderer lays out the page, of which the video is a part
CRect CWebLayerBridge::PlaceVideo(const CRect& destRect)
{
  m_pageRect = DRMPRIME::AlignPlaneDestination(destRect);

  const CVideoBufferDRMPRIME* page = m_pending ? m_pending : m_page;
  if (m_pageOnVideoPlane || !page)
    return m_pageRect;

  const CSize pageSize(static_cast<float>(page->GetWidth()), static_cast<float>(page->GetHeight()));
  return CoverPlanePixels(PlaceWebLayers(m_pageRect, pageSize, m_videoRect, m_videoAspect).video);
}

void CWebLayerBridge::ApplyPage()
{
  std::unique_lock lock(m_lock);

  if (m_pageOnVideoPlane)
  {
    HidePage();
    m_stackedOn = nullptr;
    if (m_pending && m_forgetPending)
    {
      m_pending->Release();
      m_pending = nullptr;
    }
    if (m_prevPage)
      m_prevPage->Release();
    m_prevPage = std::exchange(m_page, nullptr);
    m_prevPageFb = std::exchange(m_pageFb, 0);
    return;
  }

  if (m_pending)
    ShowPage();

  if (!m_page || !StackPage())
    return;

  m_DRM->AddProperty(m_plane, "FB_ID", m_pageFb);
  m_DRM->AddProperty(m_plane, "CRTC_ID", m_DRM->GetCrtc()->GetCrtcId());
  m_DRM->AddProperty(m_plane, "SRC_X", 0);
  m_DRM->AddProperty(m_plane, "SRC_Y", 0);
  m_DRM->AddProperty(m_plane, "SRC_W", m_page->GetWidth() << 16);
  m_DRM->AddProperty(m_plane, "SRC_H", m_page->GetHeight() << 16);
  AddPlaneDestination(m_plane, m_pageRect);
}

void CWebLayerBridge::ShowPage()
{
  CVideoBufferDRMPRIME* page = std::exchange(m_pending, nullptr);
  AVDRMFrameDescriptor* descriptor = page->GetDescriptor();

  const auto identity =
      DRMPRIME::GetDmaBufIdentity(descriptor, page->GetWidth(), page->GetHeight());
  uint32_t fbId = identity ? m_fbCache.Lookup(*identity) : 0;
  if (!fbId)
  {
    fbId = CreateFramebuffer(page);
    if (!fbId)
    {
      page->Release();
      return;
    }
    if (identity)
      m_fbCache.Insert(*identity, fbId);
  }

  if (m_prevPage)
    m_prevPage->Release();
  m_prevPage = std::exchange(m_page, page);
  m_prevPageFb = std::exchange(m_pageFb, fbId);

  for (uint32_t doomed : m_fbCache.Reap({m_pageFb, m_prevPageFb}))
    drmModeRmFB(m_DRM->GetFileDescriptor(), doomed);
}

// the renderer picks the video plane anew for each new video format
bool CWebLayerBridge::StackPage()
{
  CDRMPlane* video = m_DRM->GetVideoPlane();
  if (m_stackedOn == video)
    return m_plane != nullptr;

  HidePage();
  const AVDRMFrameDescriptor* descriptor = m_page->GetDescriptor();
  const uint32_t format = descriptor->layers[0].format;
  const uint64_t modifier = descriptor->objects[0].format_modifier;
  m_plane = m_DRM->FindOverlayPlane(format, modifier, m_page->GetWidth(), m_page->GetHeight());
  m_stackedOn = video;
  if (!m_plane)
  {
    CLog::Log(LOGERROR, "CWebLayerBridge::{}: no plane between the video and the GUI plane",
              __FUNCTION__);
    m_lacksPagePlane = true;
  }
  return m_plane != nullptr;
}

void CWebLayerBridge::HidePage()
{
  CDRMPlane* plane = std::exchange(m_plane, nullptr);
  if (!plane)
    return;

  m_stackedOn = nullptr;
  m_DRM->ReleaseOverlayPlane();
  if (plane == m_DRM->GetGuiPlane() || plane == m_DRM->GetVideoPlane())
    return;

  m_DRM->AddProperty(plane, "FB_ID", 0);
  m_DRM->AddProperty(plane, "CRTC_ID", 0);
}

void CWebLayerBridge::CaptureLayers(const RENDERING::CAPTURE::CaptureResult& screen,
                                    std::vector<RENDERING::CAPTURE::CaptureLayer>& layers)
{
  CVideoLayerBridgeDRMPRIME::CaptureLayers(screen, layers);

  CRect rect;
  CVideoBufferDRMPRIME* page = ShownPage(rect);
  if (!page)
    return;

  CaptureLayer(page, rect, RENDERING::CAPTURE::CaptureFormat::BGRA8, screen, layers);
  page->Release();
}

CVideoBufferDRMPRIME* CWebLayerBridge::ShownPage(CRect& rect)
{
  std::unique_lock lock(m_lock);
  if (!m_page || !m_plane)
    return nullptr;

  rect = m_pageRect;
  m_page->Acquire();
  return m_page;
}
