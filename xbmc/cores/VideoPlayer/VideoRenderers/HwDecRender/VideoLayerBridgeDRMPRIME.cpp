/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoLayerBridgeDRMPRIME.h"

#include "ServiceBroker.h"
#include "cores/VideoPlayer/Buffers/VideoBufferDRMPRIME.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#include "windowing/gbm/drm/DRMAtomic.h"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

using namespace KODI::WINDOWING::GBM;
using namespace DRMPRIME;

CVideoLayerBridgeDRMPRIME::CVideoLayerBridgeDRMPRIME(std::shared_ptr<CDRMAtomic> drm)
  : m_DRM(std::move(drm))
{
}

CVideoLayerBridgeDRMPRIME::~CVideoLayerBridgeDRMPRIME()
{
  Release(m_prev_buffer);
  Release(m_buffer);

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

bool CVideoLayerBridgeDRMPRIME::PrepareBuffer(CVideoBufferDRMPRIME* buffer)
{
  if (!buffer->AcquireDescriptor())
  {
    CLog::Log(LOGERROR, "CVideoLayerBridgeDRMPRIME::{} - failed to acquire descriptor",
              __FUNCTION__);
    return false;
  }

  const auto identity =
      DRMPRIME::GetDmaBufIdentity(buffer->GetDescriptor(), buffer->GetWidth(), buffer->GetHeight());
  if (!identity)
  {
    buffer->ReleaseDescriptor();
    CLog::Log(LOGERROR, "CVideoLayerBridgeDRMPRIME::{} - failed to identify buffer memory",
              __FUNCTION__);
    return false;
  }

  uint32_t fbId = m_fbCache.Lookup(*identity);
  if (!fbId)
  {
    fbId = CreateFramebuffer(buffer);
    if (!fbId)
    {
      buffer->ReleaseDescriptor();
      return false;
    }
    m_fbCache.Insert(*identity, fbId);
  }
  buffer->ReleaseDescriptor();

  if (m_buffer != buffer)
    Acquire(buffer, fbId);
  else
    m_fb_id = fbId;

  // reap after the id shift so protection covers the new presented pair
  for (uint32_t doomed : m_fbCache.Reap({m_fb_id, m_prev_fb_id}))
    drmModeRmFB(m_DRM->GetFileDescriptor(), doomed);

  return true;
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

auto CVideoLayerBridgeDRMPRIME::GetColorProperties(CDRMPlane* plane,
                                                   CVideoBufferDRMPRIME* buffer) const
{
  const VideoPicture& picture = buffer->GetPicture();
  std::vector<CDRMAtomic::Property> properties;

  std::optional<uint64_t> colorEncoding =
      plane->GetPropertyEnumValue("COLOR_ENCODING", GetColorEncoding(picture));
  if (colorEncoding)
    properties.push_back({plane, "COLOR_ENCODING", colorEncoding.value()});

  std::optional<uint64_t> colorRange =
      plane->GetPropertyEnumValue("COLOR_RANGE", GetColorRange(picture));
  if (colorRange)
    properties.push_back({plane, "COLOR_RANGE", colorRange.value()});

  return properties;
}

void CVideoLayerBridgeDRMPRIME::Configure(CVideoBufferDRMPRIME* buffer)
{
  // a new renderer generation brings a new buffer pool; old entries can never match again
  m_fbCache.InvalidateAll();
  for (uint32_t doomed : m_fbCache.Reap({m_fb_id, m_prev_fb_id}))
    drmModeRmFB(m_DRM->GetFileDescriptor(), doomed);

  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  for (const auto& [object, name, value] : GetColorProperties(plane, buffer))
    m_DRM->AddProperty(object, name, value);
}

auto CVideoLayerBridgeDRMPRIME::GetVideoPlaneProperties(CDRMPlane* plane,
                                                        uint32_t fbId,
                                                        CVideoBufferDRMPRIME* buffer,
                                                        const CRect& srcRect,
                                                        const CRect& destRect) const
{
  // A picture cut to its content or to the screen's shape shows only part of the buffer. Some
  // drivers refuse a source on odd pixels in a subsampled format, so a cut edge moves inwards to
  // an even one.
  const int width = static_cast<int>(buffer->GetWidth());
  const int height = static_cast<int>(buffer->GetHeight());
  const auto first = [](float edge) { return (std::max(0, MathUtils::round_int(edge)) + 1) & ~1; };
  const auto last = [](float edge, int limit)
  {
    const int pixel = MathUtils::round_int(edge);
    return pixel >= limit ? limit : pixel & ~1;
  };
  int srcX1 = first(srcRect.x1);
  int srcY1 = first(srcRect.y1);
  int srcX2 = last(srcRect.x2, width);
  int srcY2 = last(srcRect.y2, height);
  if (srcX2 <= srcX1 || srcY2 <= srcY1)
  {
    srcX1 = srcY1 = 0;
    srcX2 = width;
    srcY2 = height;
  }

  const int32_t dstX1 = MathUtils::round_int(destRect.x1);
  const int32_t dstY1 = MathUtils::round_int(destRect.y1);
  const int32_t dstX2 = MathUtils::round_int(destRect.x2);
  const int32_t dstY2 = MathUtils::round_int(destRect.y2);

  return std::to_array<CDRMAtomic::Property>({
      {plane, "FB_ID", fbId},
      {plane, "CRTC_ID", m_DRM->GetCrtc()->GetCrtcId()},
      {plane, "SRC_X", static_cast<uint64_t>(srcX1) << 16},
      {plane, "SRC_Y", static_cast<uint64_t>(srcY1) << 16},
      {plane, "SRC_W", static_cast<uint64_t>(srcX2 - srcX1) << 16},
      {plane, "SRC_H", static_cast<uint64_t>(srcY2 - srcY1) << 16},
      {plane, "CRTC_X", static_cast<uint64_t>(dstX1)},
      {plane, "CRTC_Y", static_cast<uint64_t>(dstY1)},
      {plane, "CRTC_W", static_cast<uint32_t>(std::max(0, dstX2 - dstX1))},
      {plane, "CRTC_H", static_cast<uint32_t>(std::max(0, dstY2 - dstY1))},
  });
}

void CVideoLayerBridgeDRMPRIME::SetVideoPlane(CVideoBufferDRMPRIME* buffer,
                                              const CRect& srcRect,
                                              const CRect& destRect)
{
  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  if (!PrepareBuffer(buffer))
    return;

  for (const auto& [object, name, value] :
       GetVideoPlaneProperties(plane, m_fb_id, buffer, srcRect, destRect))
    m_DRM->AddProperty(object, name, value);
}

bool CVideoLayerBridgeDRMPRIME::TestVideoPlane(gbm_bo* guiBuffer,
                                               CVideoBufferDRMPRIME* buffer,
                                               const CRect& destRect)
{
  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return false;

  if (!buffer->AcquireDescriptor())
    return false;

  const uint32_t fbId = CreateFramebuffer(buffer);
  buffer->ReleaseDescriptor();
  if (!fbId)
    return false;

  std::vector<CDRMAtomic::Property> properties;
  // the colours are unknown until the buffer has its picture parameters
  if (buffer->GetPicture().iWidth)
    properties = GetColorProperties(plane, buffer);

  const CRect srcRect(0.0f, 0.0f, static_cast<float>(buffer->GetWidth()),
                      static_cast<float>(buffer->GetHeight()));
  const auto planeProperties = GetVideoPlaneProperties(plane, fbId, buffer, srcRect, destRect);
  properties.insert(properties.end(), planeProperties.begin(), planeProperties.end());

  const bool accepted = m_DRM->TestVideoPlane(guiBuffer, properties);
  if (!accepted)
    CLog::Log(LOGINFO, "CVideoLayerBridgeDRMPRIME::{} - video plane rejected {}x{} -> {}x{}",
              __FUNCTION__, buffer->GetWidth(), buffer->GetHeight(), destRect.Width(),
              destRect.Height());

  drmModeRmFB(m_DRM->GetFileDescriptor(), fbId);
  return accepted;
}

void CVideoLayerBridgeDRMPRIME::UpdateVideoPlane()
{
  if (!m_buffer || !m_fb_id)
    return;

  auto plane = m_DRM->GetVideoPlane();
  if (!plane)
    return;

  m_DRM->AddProperty(plane, "FB_ID", m_fb_id);
  m_DRM->AddProperty(plane, "CRTC_ID", m_DRM->GetCrtc()->GetCrtcId());
}
