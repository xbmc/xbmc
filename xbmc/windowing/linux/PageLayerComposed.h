/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/IGUIMediaOverlay.h"
#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "windowing/PageLayer.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>

namespace KODI::RENDERING
{
class IPageDrawer;
}

namespace KODI::WINDOWING::LINUX
{

/*!
 * \brief The page layers Kodi composes with its GUI. The window manager draws the newest picture
 * of every visible layer right after the media window, while a media window is active, and each
 * such frame tells the layer's engine to draw the next. A picture stays out of its engine's hands
 * until a later picture of its layer was drawn, or the layer hid or went.
 */
class CPageComposition : public IGUIMediaOverlay,
                         public std::enable_shared_from_this<CPageComposition>
{
public:
  using DrawerFactory = std::function<std::unique_ptr<RENDERING::IPageDrawer>()>;

  explicit CPageComposition(DrawerFactory makeDrawer, PageAllocation allocation = {});
  ~CPageComposition() override;

  //! A layer of the composition, which lives as long as its last holder; any thread.
  std::shared_ptr<IPageLayer> CreateLayer();

  // implementation of IGUIMediaOverlay, on the render thread
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions) override;
  void Render() override;
  bool IsVisible() const override;

private:
  class CLayer;

  struct LayerState
  {
    bool visible{false};
    bool gone{false};
    CRect destination;
    std::optional<PageBuffer> next;
    //! the drawer is to forget its picture
    bool clear{false};
    std::function<void()> frameCallback;
    // on the render thread only
    std::unique_ptr<RENDERING::IPageDrawer> drawer;
    PageBuffer drawn;
    bool undrawable{false};
  };

  //! What Render() took of a layer's state
  struct Pending
  {
    LayerState* state;
    std::optional<PageBuffer> next;
    CRect destination;
    bool clear;
    bool shown;
    bool gone;
  };

  void SetBuffer(unsigned int layer, PageBuffer buffer);
  void SetDestination(unsigned int layer, const CRect& screenPixels);
  void SetVisible(unsigned int layer, bool visible);
  void SetFrameCallback(unsigned int layer, std::function<void()> callback);
  void Remove(unsigned int layer);
  void DrawLayer(Pending& layer);

  const DrawerFactory m_makeDrawer;
  const PageAllocation m_allocation;
  mutable CCriticalSection m_critSection;
  std::map<unsigned int, LayerState> m_layers;
  unsigned int m_lastLayer{0};
  bool m_changed{false};
};

/*!
 * \brief The page layers of a window system that composes pages: one composition, in the window
 * manager's place for a page from the first layer on, as long as the window system lives.
 */
class CComposedPageLayers
{
public:
  explicit CComposedPageLayers(CPageComposition::DrawerFactory makeDrawer,
                               PageAllocation allocation = {});
  ~CComposedPageLayers();

  PageLayerCaps GetCaps() const;

  //! See CWinSystemBase::CreatePageLayer(); takes Kodi's graphics context for the first layer.
  std::shared_ptr<IPageLayer> Create(const PageSource& source);

private:
  const std::shared_ptr<CPageComposition> m_composition;
  CCriticalSection m_critSection;
  bool m_placed{false};
};

} // namespace KODI::WINDOWING::LINUX
