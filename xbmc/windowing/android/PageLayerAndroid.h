/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "windowing/PageLayer.h"

#include <functional>
#include <memory>

struct ANativeWindow;

namespace KODI::WINDOWING
{

/*!
 * \brief The page layers of Android. A shown layer is a panel window above Kodi's window: the
 * native view of the page, laid out at the aspect ratio it measures unconstrained and at a size
 * covering both the display and the page's place, and scaled down onto the layer's destination,
 * so that a stretch deforms the page as it deforms a video; above it Kodi's GUI in the top layer.
 * Keys of the window go to the page's input first and on to Kodi where it declines them, and the
 * window takes pointer input while the page does. The windows live on the UI thread; the layers
 * never wait for it.
 */
class CPageLayersAndroid
{
public:
  //! Starts Kodi's GUI in a top layer presented on a window, or stops it with nullptr; takes over
  //! the caller's reference to the window.
  using TopLayerControl = std::function<void(ANativeWindow*)>;

  explicit CPageLayersAndroid(TopLayerControl topLayer);

  PageLayerCaps GetCaps() const;

  //! See CWinSystemBase::CreatePageLayer().
  std::shared_ptr<IPageLayer> Create(const PageSource& source);

  //! UI thread: the surface the shown layer has above its page for the top layer, or nullptr once
  //! it goes. Takes over the caller's reference.
  void SetTopLayerWindow(ANativeWindow* window);

  //! Shown layers no longer start or stop the top layer; for the window system's end.
  void Detach();

private:
  CCriticalSection m_topLayerSection;
  TopLayerControl m_topLayer;
};

} // namespace KODI::WINDOWING
