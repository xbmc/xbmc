/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderBufferPoolDMA.h"

#include "RenderBufferDMA.h"
#include "ServiceBroker.h"
#include "cores/RetroPlayer/rendering/RenderVideoSettings.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererDMAUtils.h"
#include "messaging/ApplicationMessenger.h"

#include <drm_fourcc.h>

using namespace KODI;
using namespace RETRO;

bool CRenderBufferPoolDMA::IsCompatible(const CRenderVideoSettings& renderSettings) const
{
  if (!CRPRendererDMAUtils::SupportsScalingMethod(renderSettings.GetScalingMethod()))
    return false;

  return true;
}

bool CRenderBufferPoolDMA::ConfigureInternal()
{
  switch (m_format)
  {
    case AV_PIX_FMT_0RGB32:
    {
      m_fourcc = DRM_FORMAT_ARGB8888;
      return true;
    }
    case AV_PIX_FMT_RGB555:
    {
      m_fourcc = DRM_FORMAT_ARGB1555;
      return true;
    }
    case AV_PIX_FMT_RGB565:
    {
      m_fourcc = DRM_FORMAT_RGB565;
      return true;
    }
    default:
      break; // we shouldn't even get this far if we are given an unsupported pixel format
  }

  return false;
}

void CRenderBufferPoolDMA::Return(IRenderBuffer* buffer)
{
  // Creating a fence flushes the GUI's rendering, so a drawn buffer is fenced
  // by FlushRendered() between frames
  if (static_cast<CRenderBufferDMA*>(buffer)->IsRenderPending())
  {
    std::unique_lock lock(m_pendingMutex);
    m_pending.emplace_back(buffer);
    return;
  }

  CBaseRenderBufferPool::Return(buffer);
}

void CRenderBufferPoolDMA::FlushRendered()
{
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
    return;

  std::vector<std::unique_ptr<IRenderBuffer>> pending;
  {
    std::unique_lock lock(m_pendingMutex);
    pending.swap(m_pending);
  }

  for (auto& buffer : pending)
  {
    static_cast<CRenderBufferDMA*>(buffer.get())->FenceRendered();
    CBaseRenderBufferPool::Return(buffer.release());
  }
}
