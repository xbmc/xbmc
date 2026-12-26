/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebPageGeometry.h"

#include "ServiceBroker.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <mutex>

using namespace KODI::WEB;

namespace
{
// what a view mode depends on besides the picture
bool SameViewModeInputs(const RESOLUTION_INFO& a, const RESOLUTION_INFO& b)
{
  return a.iWidth == b.iWidth && a.iHeight == b.iHeight && a.iScreenWidth == b.iScreenWidth &&
         a.iScreenHeight == b.iScreenHeight && a.fPixelRatio == b.fPixelRatio &&
         a.Overscan.left == b.Overscan.left && a.Overscan.top == b.Overscan.top &&
         a.Overscan.right == b.Overscan.right && a.Overscan.bottom == b.Overscan.bottom;
}
} // unnamed namespace

void CWebPageGeometry::SetVideoSettings(const CVideoSettings& settings)
{
  std::unique_lock lock(m_critSection);
  CBaseRenderer::SetVideoSettings(settings);
}

void CWebPageGeometry::SetViewMode(int viewMode)
{
  std::unique_lock lock(m_critSection);
  if (m_width > 0 && m_height > 0)
    CBaseRenderer::SetViewMode(viewMode);
  else
    m_videoSettings.m_ViewMode = viewMode;
}

bool CWebPageGeometry::Supports(ERENDERFEATURE feature) const
{
  switch (feature)
  {
    case RENDERFEATURE_STRETCH:
    case RENDERFEATURE_ZOOM:
    case RENDERFEATURE_VERTICAL_SHIFT:
    case RENDERFEATURE_PIXEL_RATIO:
      return true;
    default:
      return false;
  }
}

CRect CWebPageGeometry::GetPageRect(unsigned int width, unsigned int height)
{
  if (width == 0 || height == 0)
    return {};

  std::unique_lock lock(m_critSection);
  const RESOLUTION_INFO resolution = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  if (width != m_width || height != m_height || !SameViewModeInputs(resolution, m_resolution))
  {
    m_width = width;
    m_height = height;
    m_resolution = resolution;
    m_sourceWidth = width;
    m_sourceHeight = height;
    CalculateFrameAspectRatio(width, height);
    CBaseRenderer::SetViewMode(m_videoSettings.m_ViewMode);
  }
  ManageRenderArea();
  if (m_destRect.IsEmpty() || resolution.iWidth <= 0 || resolution.iHeight <= 0)
    return {};

  const float scaleX =
      static_cast<float>(resolution.iScreenWidth) / static_cast<float>(resolution.iWidth);
  const float scaleY =
      static_cast<float>(resolution.iScreenHeight) / static_cast<float>(resolution.iHeight);
  return CRect(m_destRect.x1 * scaleX, m_destRect.y1 * scaleY, m_destRect.x2 * scaleX,
               m_destRect.y2 * scaleY);
}

CRect KODI::WEB::ScreenPixelsToGui(const CRect& screenPixels, const RESOLUTION_INFO& resolution)
{
  if (resolution.iScreenWidth <= 0 || resolution.iScreenHeight <= 0)
    return {};

  const float scaleX =
      static_cast<float>(resolution.iWidth) / static_cast<float>(resolution.iScreenWidth);
  const float scaleY =
      static_cast<float>(resolution.iHeight) / static_cast<float>(resolution.iScreenHeight);
  return CRect(screenPixels.x1 * scaleX, screenPixels.y1 * scaleY, screenPixels.x2 * scaleX,
               screenPixels.y2 * scaleY);
}

CSize KODI::WEB::PageSurfaceSize(const CRect& pageRect, const CSize& viewport, const CSize& screen)
{
  if (pageRect.Width() <= 0.0f || pageRect.Height() <= 0.0f || screen.Width() <= 0.0f ||
      screen.Height() <= 0.0f)
    return {};

  if (viewport.Width() <= 0.0f || viewport.Height() <= 0.0f)
    return CSize(std::round(std::min(pageRect.Width(), screen.Width())),
                 std::round(std::min(pageRect.Height(), screen.Height())));

  const float cover =
      std::max(pageRect.Width() / viewport.Width(), pageRect.Height() / viewport.Height());
  const float fit =
      std::min(screen.Width() / viewport.Width(), screen.Height() / viewport.Height());
  const float scale = std::min(cover, fit);
  return CSize(std::round(viewport.Width() * scale), std::round(viewport.Height() * scale));
}
