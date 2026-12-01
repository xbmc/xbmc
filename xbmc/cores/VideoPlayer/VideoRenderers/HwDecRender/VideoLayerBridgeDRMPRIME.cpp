/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoLayerBridgeDRMPRIME.h"

#include "DRMPRIMECaptureGLES.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "rendering/capture/CaptureComposite.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#include "windowing/gbm/drm/DRMAtomic.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

using namespace KODI::WINDOWING::GBM;
using namespace DRMPRIME;

CVideoLayerBridgeDRMPRIME::CVideoLayerBridgeDRMPRIME(std::shared_ptr<CDRMAtomic> drm)
  : m_DRM(std::move(drm))
{
}

CVideoLayerBridgeDRMPRIME::~CVideoLayerBridgeDRMPRIME()
{
  // a refused plane-off commit leaves the plane still scanning these
  // framebuffers; returning the buffers to the pool would let the decoder
  // reuse them while they are on screen
  auto plane = m_DRM->GetVideoPlane();
  if (!plane || plane->GetPropertyValue("CRTC_ID").value_or(0) == 0)
  {
    Release(m_prev_buffer);
    Release(m_buffer);
  }

  // the plane-off commit from Disable has run by now, so these are plain frees
  for (uint32_t fbId : m_fbCache.TakeAll())
    drmModeRmFB(m_DRM->GetFileDescriptor(), fbId);
}

void CVideoLayerBridgeDRMPRIME::Disable()
{
  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  // disable video plane
  m_DRM->AddProperty(plane, "FB_ID", 0);
  m_DRM->AddProperty(plane, "CRTC_ID", 0);
  m_shown = false;
}

void CVideoLayerBridgeDRMPRIME::Acquire(CVideoBufferDRMPRIME* buffer, uint32_t fbId)
{
  // release the buffer that is no longer presented on screen
  Release(m_prev_buffer);

  // release the buffer currently being presented next call
  m_prev_buffer = m_buffer;
  m_prev_fb_id = m_fb_id;

  // reference count the buffer that is going to be presented on screen
  m_buffer = buffer;
  m_fb_id = fbId;
  m_buffer->Acquire();
}

void CVideoLayerBridgeDRMPRIME::Release(CVideoBufferDRMPRIME* buffer)
{
  if (!buffer)
    return;

  buffer->Release();
}

uint32_t CVideoLayerBridgeDRMPRIME::PrepareBuffer(CVideoBufferDRMPRIME* buffer)
{
  if (!buffer->AcquireDescriptor())
  {
    CLog::Log(LOGERROR, "CVideoLayerBridgeDRMPRIME::{} - failed to acquire descriptor",
              __FUNCTION__);
    return 0;
  }

  const auto identity =
      DRMPRIME::GetDmaBufIdentity(buffer->GetDescriptor(), buffer->GetWidth(), buffer->GetHeight());
  if (!identity)
  {
    buffer->ReleaseDescriptor();
    CLog::Log(LOGERROR, "CVideoLayerBridgeDRMPRIME::{} - failed to identify buffer memory",
              __FUNCTION__);
    return 0;
  }

  uint32_t fbId = m_fbCache.Lookup(*identity);
  if (!fbId)
  {
    fbId = CreateFramebuffer(buffer);
    if (!fbId)
    {
      buffer->ReleaseDescriptor();
      return 0;
    }
    m_fbCache.Insert(*identity, fbId);
  }
  buffer->ReleaseDescriptor();

  return fbId;
}

uint32_t CVideoLayerBridgeDRMPRIME::CreateFramebuffer(CVideoBufferDRMPRIME* buffer)
{
  AVDRMFrameDescriptor* descriptor = buffer->GetDescriptor();
  uint32_t fbId = 0;
  uint32_t objectHandles[AV_DRM_MAX_PLANES] = {};
  uint32_t handles[4] = {}, pitches[4] = {}, offsets[4] = {}, flags = 0;
  uint64_t modifier[4] = {};
  int ret = 0;

  // convert Prime FD to GEM handle
  for (int object = 0; object < descriptor->nb_objects; object++)
  {
    ret = drmPrimeFDToHandle(m_DRM->GetFileDescriptor(), descriptor->objects[object].fd,
                             &objectHandles[object]);
    if (ret < 0)
    {
      CLog::Log(LOGERROR,
                "CVideoLayerBridgeDRMPRIME::{} - failed to convert prime fd {} to gem handle {}, "
                "ret = {}",
                __FUNCTION__, descriptor->objects[object].fd, objectHandles[object], ret);
      break;
    }
  }

  if (ret == 0)
  {
    AVDRMLayerDescriptor* layer = &descriptor->layers[0];

    for (int plane = 0; plane < layer->nb_planes; plane++)
    {
      int object = layer->planes[plane].object_index;
      uint32_t handle = objectHandles[object];
      if (handle)
      {
        handles[plane] = handle;
        pitches[plane] = layer->planes[plane].pitch;
        offsets[plane] = layer->planes[plane].offset;
        modifier[plane] = descriptor->objects[object].format_modifier;
      }
    }

    if (modifier[0] && modifier[0] != DRM_FORMAT_MOD_INVALID)
      flags = DRM_MODE_FB_MODIFIERS;

    // add the video frame FB
    ret = drmModeAddFB2WithModifiers(m_DRM->GetFileDescriptor(), buffer->GetWidth(),
                                     buffer->GetHeight(), layer->format, handles, pitches, offsets,
                                     modifier, &fbId, flags);
    if (ret < 0)
      CLog::Log(LOGERROR,
                "CVideoLayerBridgeDRMPRIME::{} - failed to add fb, format {:#x} modifier {:#x} "
                "ret = {}",
                __FUNCTION__, layer->format, modifier[0], ret);
  }

  // close the GEM handles now: the fb holds its own references, and the
  // dedup entry drops with them, so a later importer of this dma-buf (the
  // screencap EGL import) solely owns a fresh handle instead of sharing ours
  for (int i = 0; i < AV_DRM_MAX_PLANES; i++)
  {
    if (objectHandles[i])
    {
      struct drm_gem_close gem_close;
      gem_close.handle = objectHandles[i];
      drmIoctl(m_DRM->GetFileDescriptor(), DRM_IOCTL_GEM_CLOSE, &gem_close);
    }
  }

  if (ret < 0)
    return 0;

  return fbId;
}

void CVideoLayerBridgeDRMPRIME::Configure(CVideoBufferDRMPRIME* buffer)
{
  // a new renderer generation brings a new buffer pool; old entries can never match again
  m_fbCache.InvalidateAll();
  for (uint32_t doomed : m_fbCache.Reap({m_fb_id, m_prev_fb_id}))
    drmModeRmFB(m_DRM->GetFileDescriptor(), doomed);

  m_tested.reset();

  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  const VideoPicture& picture = buffer->GetPicture();

  std::optional<uint64_t> colorEncoding =
      plane->GetPropertyEnumValue("COLOR_ENCODING", GetColorEncoding(picture));
  if (colorEncoding)
    m_DRM->AddProperty(plane, "COLOR_ENCODING", colorEncoding.value());

  std::optional<uint64_t> colorRange =
      plane->GetPropertyEnumValue("COLOR_RANGE", GetColorRange(picture));
  if (colorRange)
    m_DRM->AddProperty(plane, "COLOR_RANGE", colorRange.value());
}

void CVideoLayerBridgeDRMPRIME::SetVideoPlane(CVideoBufferDRMPRIME* buffer, const CRect& destRect)
{
  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  const uint32_t fbId = PrepareBuffer(buffer);
  if (!fbId)
    return;

  m_destRect = destRect;
  // the last presented pair stays protected until the plane accepts the replacement
  if (!AddPlaneProperties(plane, fbId, buffer, true))
    return;

  if (m_buffer != buffer)
    Acquire(buffer, fbId);
  else
    m_fb_id = fbId;

  // reap after the id shift so protection covers the new presented pair
  for (uint32_t doomed : m_fbCache.Reap({m_fb_id, m_prev_fb_id}))
    drmModeRmFB(m_DRM->GetFileDescriptor(), doomed);
}

void CVideoLayerBridgeDRMPRIME::UpdateVideoPlane(const CRect& destRect)
{
  if (!m_buffer || !m_fb_id)
    return;

  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  m_destRect = destRect;
  AddPlaneProperties(plane, m_fb_id, m_buffer, false);
}

bool CVideoLayerBridgeDRMPRIME::Refuses(uint32_t width, uint32_t height) const
{
  return m_refused == std::make_pair(width, height);
}

// the request that last set up the plane may never have reached the kernel
bool CVideoLayerBridgeDRMPRIME::AddPlaneProperties(CDRMPlane* plane,
                                                   uint32_t fbId,
                                                   CVideoBufferDRMPRIME* buffer,
                                                   bool recordRefusal)
{
  const int32_t dstX1 = MathUtils::round_int(m_destRect.x1);
  const int32_t dstY1 = MathUtils::round_int(m_destRect.y1);
  const int32_t dstX2 = MathUtils::round_int(m_destRect.x2);
  const int32_t dstY2 = MathUtils::round_int(m_destRect.y2);

  const Properties properties = {
      {"FB_ID", fbId},
      {"CRTC_ID", m_DRM->GetCrtc()->GetCrtcId()},
      {"SRC_X", 0},
      {"SRC_Y", 0},
      {"SRC_W", buffer->GetWidth() << 16},
      {"SRC_H", buffer->GetHeight() << 16},
      {"CRTC_X", dstX1},
      {"CRTC_Y", dstY1},
      {"CRTC_W", static_cast<uint32_t>(std::max(0, dstX2 - dstX1))},
      {"CRTC_H", static_cast<uint32_t>(std::max(0, dstY2 - dstY1))},
  };

  if (!PlaneAccepts(plane, std::make_pair(buffer->GetWidth(), buffer->GetHeight()), properties,
                    recordRefusal))
    return false;

  for (const auto& [name, value] : properties)
    m_DRM->AddProperty(plane, name, value);

  m_shown = true;
  return true;
}

// a new size or place is tested once, as a refused request would fail every frame
bool CVideoLayerBridgeDRMPRIME::PlaneAccepts(CDRMPlane* plane,
                                             const std::pair<uint32_t, uint32_t>& size,
                                             const Properties& properties,
                                             bool recordRefusal)
{
  const auto setup = std::make_pair(size, m_destRect);
  if (m_tested == setup)
  {
    // the refusal stays pending until this size is tested and accepted again
    if (!m_accepted && recordRefusal)
      m_refused = size;
    return m_accepted;
  }

  m_tested = setup;
  m_accepted = m_DRM->TestProperties(plane, properties);
  if (m_accepted)
  {
    if (m_refused == size)
      m_refused.reset();
    return true;
  }

  LogRefusal(size, strerror(errno));
  // a repeated render tests the retained buffer, not the requested size, so it must
  // not replace the pending refusal for the requested size
  if (recordRefusal)
    m_refused = size;
  return false;
}

void CVideoLayerBridgeDRMPRIME::LogRefusal(const std::pair<uint32_t, uint32_t>& size,
                                           const char* reason) const
{
  CLog::Log(LOGINFO,
            "CVideoLayerBridgeDRMPRIME::{} - the video plane refuses {}x{} at {}x{}: {}, the "
            "video is left to GL rendering",
            __FUNCTION__, size.first, size.second, m_destRect.Width(), m_destRect.Height(), reason);
}

void CVideoLayerBridgeDRMPRIME::CommitRefused()
{
  if (!m_buffer)
    return;

  const auto size = std::make_pair(m_buffer->GetWidth(), m_buffer->GetHeight());
  if (m_accepted)
    LogRefusal(size, "the frame's request is refused with it");

  // leave m_tested set: the video-only properties pass, so a re-test would clear the refusal
  m_accepted = false;
  // a refusal for another size may still be awaited by the renderer, so do
  // not overwrite it
  if (!m_refused || *m_refused == size)
    m_refused = size;
}

void CVideoLayerBridgeDRMPRIME::CaptureLayers(
    const KODI::RENDERING::CAPTURE::CaptureResult& screen,
    std::vector<KODI::RENDERING::CAPTURE::CaptureLayer>& layers)
{
  if (!m_buffer || !m_shown)
    return;

  CaptureLayer(m_buffer, m_destRect, KODI::RENDERING::CAPTURE::CaptureFormat::NATIVE, screen,
               layers);
}

void CVideoLayerBridgeDRMPRIME::CaptureLayer(
    CVideoBufferDRMPRIME* buffer,
    const CRect& rect,
    KODI::RENDERING::CAPTURE::CaptureFormat format,
    const KODI::RENDERING::CAPTURE::CaptureResult& screen,
    std::vector<KODI::RENDERING::CAPTURE::CaptureLayer>& layers)
{
  using namespace KODI::RENDERING::CAPTURE;

  const RESOLUTION_INFO mode = m_DRM->GetCurrentMode();
  const CRectGen<int> area = CaptureScaleRect(screen, rect, mode.iScreenWidth, mode.iScreenHeight);
  const CRectGen<int> bounds{0, 0, static_cast<int>(screen.width), static_cast<int>(screen.height)};
  if (area.IsEmpty() || !area.Intersects(bounds))
    return;

  // the plane shows the whole buffer at rect; the composite clips it
  CaptureSpec spec;
  spec.format = format;
  spec.width = static_cast<unsigned int>(area.Width());
  spec.height = static_cast<unsigned int>(area.Height());

  KODI::RENDERING::CAPTURE::CaptureLayer layer{{}, area.x1, area.y1};
  if (CaptureDRMPRIMEVideo(buffer, spec, layer.capture))
    layers.push_back(std::move(layer));
}
