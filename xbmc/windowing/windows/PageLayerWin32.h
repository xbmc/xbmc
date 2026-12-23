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

#include <atomic>
#include <memory>

#include <d3d11.h>
#include <dxgi1_2.h>

namespace KODI::WINDOWING::WINDOWS
{

class CPageLayersWin32Tree;

/*!
 * \brief The page layers of Kodi's Win32 window: a DirectComposition tree on the window, above
 * what Kodi's swap chain presents, which exists only while a page layer does. While a layer shows,
 * the tree holds the page's container visual, laid out at the window's size and scaled onto the
 * layer's destination, so that a stretch deforms the page as it deforms a video, and above it
 * Kodi's GUI in a swap chain with alpha, the top layer. Without a page layer Kodi's window has no
 * DirectComposition target, and its frames cost one check of HasTree(). Win32 only:
 * IDCompositionDevice::CreateTargetForHwnd is for desktop apps, a CoreWindow port composes with
 * Windows.UI.Composition instead.
 */
class CPageLayersWin32
{
public:
  CPageLayersWin32();
  ~CPageLayersWin32();

  //! Render thread: Kodi's Direct3D device and window, which the tree is made on; again after a
  //! device loss
  void Init(ID3D11Device* device, HWND window);
  //! Render thread: drop the tree, as before the device goes. The layers made until now are lost:
  //! their visuals belong to the released device, so none of them shows again.
  void Release();

  //! What the page layers take; nothing without a device
  PageLayerCaps GetCaps() const;

  //! Whether a layer shows a page now
  bool IsShowing() const;

  //! See CWinSystemBase::CreatePageLayer(); makes the tree where it is not there yet
  std::shared_ptr<IPageLayer> Create(const PageSource& source);

  //! Any thread, without a lock: whether the tree exists, so that Commit() and the top layer are
  //! called at all
  bool HasTree() const { return m_hasTree.load(std::memory_order_acquire); }

  //! Render thread: the swap chain Kodi's GUI goes into while a page shows, nullptr otherwise
  IDXGISwapChain1* GetTopLayer(unsigned int width, unsigned int height);

  /*!
   * \brief Render thread, once Kodi presented: commit what changed in the tree, or drop the tree
   * once no page layer is left.
   * \return false if the tree is gone, so the top layer is to be released
   */
  bool Commit(const CSize& window);

private:
  const std::shared_ptr<CPageLayersWin32Tree> m_tree;
  std::atomic<bool> m_hasTree{false};
};

} // namespace KODI::WINDOWING::WINDOWS
