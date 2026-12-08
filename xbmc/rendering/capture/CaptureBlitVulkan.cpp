/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureBlitVulkan.h"

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

std::unique_ptr<CCaptureBlit> CCaptureBlit::Create()
{
  return std::make_unique<CCaptureBlitVulkan>();
}

bool CCaptureBlitVulkan::Blit(const CRect& srcRect,
                              unsigned int width,
                              unsigned int height,
                              CaptureFormat format)
{
  return false;
}

bool CCaptureBlitVulkan::Read(CaptureResult& result)
{
  return false;
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
