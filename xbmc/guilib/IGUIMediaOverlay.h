/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DirtyRegion.h"

/*!
 * \brief Drawn by Kodi above the media window and below the rest of the GUI, such as the page of a
 * web view whose frames Kodi draws. Process() and Render() run while the media window is active;
 * ProcessVideoControl() may run while a video control is visible.
 */
class IGUIMediaOverlay
{
public:
  virtual ~IGUIMediaOverlay() = default;

  //! On every frame, before Render(); adds the regions that changed.
  virtual void Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions) = 0;

  //! Process a frame while a video control is visible.
  virtual void ProcessVideoControl(unsigned int) {}

  virtual void Render() = 0;

  //! Render() draws something, which the frames Kodi does not render keep showing; on the render
  //! thread.
  virtual bool IsVisible() const = 0;
};
