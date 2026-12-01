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

#include <drm_mode.h>

namespace KODI
{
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
struct gbm_bo;

class CVideoLayerBridgeDRMPRIME : public KODI::WINDOWING::GBM::CVideoLayerBridge
{
public:
  CVideoLayerBridgeDRMPRIME(std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> drm);
  ~CVideoLayerBridgeDRMPRIME() override;
  void Disable() override;

  virtual void Configure(CVideoBufferDRMPRIME* buffer);
  //! \brief Show \p srcRect of \p buffer, in the buffer's own pixels, at \p destRect on screen.
  virtual void SetVideoPlane(CVideoBufferDRMPRIME* buffer,
                             const CRect& srcRect,
                             const CRect& destRect);
  virtual void UpdateVideoPlane();
  //! \brief Whether the video plane can show the whole buffer at destRect; nothing is committed.
  bool TestVideoPlane(gbm_bo* guiBuffer, CVideoBufferDRMPRIME* buffer, const CRect& destRect);

protected:
  std::shared_ptr<KODI::WINDOWING::GBM::CDRMAtomic> m_DRM;

private:
  void Acquire(CVideoBufferDRMPRIME* buffer, uint32_t fbId);
  void Release(CVideoBufferDRMPRIME* buffer);
  bool PrepareBuffer(CVideoBufferDRMPRIME* buffer);
  //! \brief Convert the buffer's descriptor to a framebuffer; 0 on failure.
  uint32_t CreateFramebuffer(CVideoBufferDRMPRIME* buffer);
  //! \brief The colour properties the video plane supports, with the values for the buffer.
  auto GetColorProperties(KODI::WINDOWING::GBM::CDRMPlane* plane,
                          CVideoBufferDRMPRIME* buffer) const;
  //! \brief The video plane properties that show srcRect of the framebuffer at destRect.
  auto GetVideoPlaneProperties(KODI::WINDOWING::GBM::CDRMPlane* plane,
                               uint32_t fbId,
                               CVideoBufferDRMPRIME* buffer,
                               const CRect& srcRect,
                               const CRect& destRect) const;

  static constexpr size_t MAX_FB_CACHE = 32;

  DRMPRIME::CDmaBufIdentityCache m_fbCache{MAX_FB_CACHE, "bridge-fb"};
  CVideoBufferDRMPRIME* m_buffer = nullptr;
  CVideoBufferDRMPRIME* m_prev_buffer = nullptr;
  uint32_t m_fb_id{0};
  uint32_t m_prev_fb_id{0};
};
