/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "windowing/Resolution.h"

namespace KODI::WEB
{

/*!
 * \brief Where Kodi's view settings put a page shown as the picture: the geometry a video renderer
 * computes for a picture of the page's size in the whole view window, without drawing. The view
 * mode's geometry stays its own, so the renderer of Kodi's playback beneath the page keeps its
 * own. Methods may be called on any thread.
 */
class CWebPageGeometry : private CBaseRenderer
{
public:
  //! As a renderer takes the player's video settings
  void SetVideoSettings(const CVideoSettings& settings);

  //! As a renderer takes a view mode
  void SetViewMode(int viewMode);

  //! The features a renderer with this geometry supports
  bool Supports(ERENDERFEATURE feature) const override;

  //! The rectangle in screen pixels a picture of this size occupies; empty where there is none
  CRect GetPageRect(unsigned int width, unsigned int height);

protected:
  void SetViewModeGeometry(const ViewModeGeometry& geometry) override { m_viewMode = geometry; }
  ViewModeGeometry GetViewModeGeometry() const override { return m_viewMode; }
  CRect GetPlacedVideoWindow() const override { return {}; }

private:
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override
  {
    return false;
  }
  bool IsConfigured() override { return false; }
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

  mutable CCriticalSection m_critSection;
  unsigned int m_width{0};
  unsigned int m_height{0};
  //! the resolution the view mode was applied at
  RESOLUTION_INFO m_resolution;
  ViewModeGeometry m_viewMode;
};

//! A rectangle of screen pixels in the GUI coordinates of \p resolution, which pointer and touch
//! input use; empty for a resolution without a screen size
CRect ScreenPixelsToGui(const CRect& screenPixels, const RESOLUTION_INFO& resolution);

/*!
 * \brief The size in pixels an engine drawing into buffers of its own draws a page at, shown at
 * \p pageRect on a screen of \p screen pixels: the \p viewport the page is written for, scaled
 * evenly to cover the rectangle but to no more pixels than the screen has, so that the page keeps
 * its viewport whatever a view mode does to the rectangle; without a viewport, the rectangle
 * within the screen. Empty for an empty rectangle or screen.
 */
CSize PageSurfaceSize(const CRect& pageRect, const CSize& viewport, const CSize& screen);

} // namespace KODI::WEB
