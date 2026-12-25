/*
 *  Copyright (C) 2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/DmaBufIdentityCache.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "windowing/gbm/VideoLayerBridge.h"

#include <memory>
#include <vector>

#include <drm_mode.h>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{
enum class CaptureFormat;
struct CaptureLayer;
struct CaptureResult;
} // namespace CAPTURE
} // namespace RENDERING

namespace WINDOWING
{
namespace GBM
{
class CDRMAtomic;
class CDRMPlane;
}
} // namespace WINDOWING
} // namespace KODI

class CVideoBufferDRMPRIME;

class CVideoLayerBridgeDRMPRIME : public KODI::WINDOWING::GBM::CVideoLayerBridge
{
public:
  CVideoLayerBridgeDRMPRIME(std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> drm);
  ~CVideoLayerBridgeDRMPRIME() override;
  void Disable() override;

  virtual void Configure(CVideoBufferDRMPRIME* buffer);
  virtual void SetVideoPlane(CVideoBufferDRMPRIME* buffer, const CRect& destRect);
  virtual void UpdateVideoPlane(const CRect& destRect);

  /*!
   * \brief Capture what this bridge shows on its planes as layers of a capture
   * of the screen, bottom first; a plane whose buffer cannot be read is left
   * out; render thread, GL context current
   */
  virtual void CaptureLayers(const KODI::RENDERING::CAPTURE::CaptureResult& screen,
                             std::vector<KODI::RENDERING::CAPTURE::CaptureLayer>& layers);

  //! \brief Convert the buffer's descriptor to a framebuffer of the DRM device \p fd; 0 on failure.
  static uint32_t CreateFramebuffer(int fd, CVideoBufferDRMPRIME* buffer);

  static constexpr size_t MAX_FB_CACHE = 32;

protected:
  //! \brief Add a buffer shown at rect, in screen pixels, to the layers.
  void CaptureLayer(CVideoBufferDRMPRIME* buffer,
                    const CRect& rect,
                    KODI::RENDERING::CAPTURE::CaptureFormat format,
                    const KODI::RENDERING::CAPTURE::CaptureResult& screen,
                    std::vector<KODI::RENDERING::CAPTURE::CaptureLayer>& layers);

  //! \brief Add the properties that show a plane at destRect, in screen pixels.
  void AddPlaneDestination(KODI::WINDOWING::GBM::CDRMPlane* plane, const CRect& destRect);

  std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> m_DRM;

private:
  void Acquire(CVideoBufferDRMPRIME* buffer, uint32_t fbId);
  void Release(CVideoBufferDRMPRIME* buffer);
  bool PrepareBuffer(CVideoBufferDRMPRIME* buffer);
  void AddPlaneProperties(KODI::WINDOWING::GBM::CDRMPlane* plane, const CRect& destRect);

  DRMPRIME::CDmaBufIdentityCache m_fbCache{MAX_FB_CACHE, "bridge-fb"};
  CVideoBufferDRMPRIME* m_buffer = nullptr;
  CVideoBufferDRMPRIME* m_prev_buffer = nullptr;
  uint32_t m_fb_id{0};
  uint32_t m_prev_fb_id{0};
  CRect m_destRect;
  bool m_shown{false};
};
