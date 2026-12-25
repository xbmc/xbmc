/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"
#include "windowing/PageLayer.h"

#include <functional>
#include <memory>

#include <IOSurface/IOSurface.h>

#ifdef __OBJC__
@class NSEvent;
@class NSWindow;
#else
struct NSEvent;
struct NSWindow;
#endif

namespace KODI::WINDOWING::OSX
{

//! Called on the render thread with each new picture of Kodi's GUI in the top layer
using TopLayerSink = std::function<void(IOSurfaceRef)>;

//! Starts Kodi's GUI in a top layer with a sink for its pictures, or stops it with an empty one
using TopLayerControl = std::function<void(TopLayerSink)>;

/*!
 * \brief The size a native view lays its page out at, in the window's units: the largest of the
 * aspect ratio of the size the page is written for that fits the window, or the window's size
 * where \p writtenFor is empty.
 */
CSize PageLayoutSize(const CSize& writtenFor, const CSize& window);

/*!
 * \brief Where a page goes in the window, in the window's units from its bottom left: the
 * destination in screen pixels, scaled from the screen's size to the window's. Empty without a
 * screen size.
 */
CRect PageFrame(const CRect& destination, const CSize& screen, const CSize& window);

class CPageLayerWindows;

/*!
 * \brief The page layers of macOS. A shown layer is a transparent window above Kodi's window: the
 * native view of the page, laid out at PageLayoutSize() and scaled onto the layer's destination,
 * so that a stretch deforms the page as it deforms a video, and above it Kodi's GUI in the top
 * layer. Keys and pointer input of the window go to the page's input first, and on to Kodi where
 * it declines them.
 */
class CPageLayersOSX
{
public:
  explicit CPageLayersOSX(TopLayerControl topLayer);
  ~CPageLayersOSX();

  PageLayerCaps GetCaps() const;

  //! See CWinSystemBase::CreatePageLayer(); the layer's window goes above \p parent.
  std::shared_ptr<IPageLayer> Create(const PageSource& source, NSWindow* parent);

  //! Main thread: an input event of Kodi's window, offered to the page a layer shows. True if the
  //! page took it.
  bool OfferEvent(NSEvent* event);

  //! Shown layers no longer start or stop the top layer; for the window system's end.
  void Detach();

private:
  const std::shared_ptr<CPageLayerWindows> m_windows;
};

} // namespace KODI::WINDOWING::OSX
