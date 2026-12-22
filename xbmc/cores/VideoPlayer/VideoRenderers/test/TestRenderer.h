/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "utils/Geometry.h"

namespace KODI::VIDEO::TEST
{

//! \brief A renderer that lays a picture of a given size out and draws nothing
class CTestRenderer : public CBaseRenderer
{
public:
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override
  {
    return true;
  }
  bool IsConfigured() override { return true; }
  void AddVideoPicture(const VideoPicture& picture, int index) override {}
  void UnInit() override {}
  void Update() override {}
  void RenderUpdate(
      int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override
  {
  }
  bool ConfigChanged(const VideoPicture& picture) override { return false; }
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ESCALINGMETHOD method) const override { return false; }

  void SetPicture(unsigned int width, unsigned int height)
  {
    m_sourceWidth = width;
    m_sourceHeight = height;
    CalculateFrameAspectRatio(width, height);
  }

  //! \brief The destination rectangle of the picture, in GUI coordinates
  CRect LayOut()
  {
    ManageRenderArea();
    return m_destRect;
  }
};

} // namespace KODI::VIDEO::TEST
