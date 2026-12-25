/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"
#include "web/WebTypes.h"

#include <optional>

class CVideoBuffer;

namespace KODI::WEB
{

//! The pictures of a page's video that Kodi shows on its video layer
struct WebVideoPicture
{
  unsigned int width{0};
  unsigned int height{0};
  float aspect{0.0f}; //!< display aspect ratio

  bool operator==(const WebVideoPicture&) const = default;
};

/*!
 * \brief The video of the page of the view that holds Kodi's video layer, shown on that layer
 * beneath the page. It takes the layer at a frame once Kodi's own player let go of it, and places
 * the video where the page shows it, mapped linearly through the page's rectangle on the screen.
 */
class IWebPageVideo
{
public:
  virtual ~IWebPageVideo() = default;

  //! Show a frame; the caller's reference to it is taken over. On the thread of the frames.
  virtual void AddFrame(CVideoBuffer* frame, const WebVideoFormat& format) = 0;

  //! Where on the page the video shows, in the page's pixels; an empty rectangle fits it to the
  //! whole page by its aspect ratio. Any thread.
  virtual void SetVideoRect(const CRect& rect) = 0;

  //! Show nothing until the next frame; any thread.
  virtual void Clear() = 0;

  //! On every frame of the render thread, with the page of \p pageSize shown at \p pageRect in
  //! screen pixels.
  virtual void FrameMove(const CRect& pageRect, const CSize& pageSize) = 0;

  //! Leave Kodi's video layer; on the render thread.
  virtual void Stop() = 0;

  //! After Stop(), Kodi's own player may use the video layer again; on the render thread.
  virtual bool HasLeft() const = 0;

  //! The pictures shown now, none before the first; any thread.
  virtual std::optional<WebVideoPicture> GetPicture() const = 0;
};

} // namespace KODI::WEB
