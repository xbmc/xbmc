/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

namespace KODI::WINDOWING
{
struct PageBuffer;
}

namespace KODI::RENDERING
{

/*!
 * \brief Draws the pictures of a page that Kodi composes with its GUI, with the render system's
 * API. Used on Kodi's render thread only.
 */
class IPageDrawer
{
public:
  virtual ~IPageDrawer() = default;

  //! Draw this picture from now on; the caller keeps it until Clear() or the next SetBuffer().
  //! \return false if the render system cannot draw it
  virtual bool SetBuffer(const WINDOWING::PageBuffer& buffer) = 0;

  //! Forget the picture, so that its buffer may go back to the engine.
  virtual void Clear() = 0;

  //! Draw the picture at a rectangle in screen pixels, blended by its alpha, above what the frame
  //! holds so far.
  virtual void Draw(const CRect& screenPixels) = 0;
};

} // namespace KODI::RENDERING
