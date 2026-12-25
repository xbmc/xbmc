/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/DmaBufIdentityCache.h"
#include "guilib/IGUIMediaOverlay.h"
#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "windowing/PageLayer.h"
#include "windowing/linux/PageLayerComposed.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <tuple>

namespace KODI::WINDOWING::GBM
{
class CDRMAtomic;
class CDRMPlane;

/*!
 * \brief The page layers of GBM. With the render method "Direct to plane" a shown page goes on the
 * display's plane between the video and the GUI plane, each setup tested once before use. Kodi
 * composes the page with its GUI otherwise, and until a page that moves onto the plane has a
 * picture there. The page's plane changes in the commit of the video and the GUI plane.
 */
class CPageLayersGbm : public IGUIMediaOverlay, public std::enable_shared_from_this<CPageLayersGbm>
{
public:
  CPageLayersGbm(std::shared_ptr<CDRMAtomic> drm,
                 LINUX::CPageComposition::DrawerFactory makeDrawer,
                 PageAllocation allocation);
  ~CPageLayersGbm() override;

  PageLayerCaps GetCaps() const;

  //! See CWinSystemBase::CreatePageLayer(); takes Kodi's graphics context for the first layer.
  std::shared_ptr<IPageLayer> Create(const PageSource& source);

  //! A page shows on a plane or waits for one, so every frame is to be committed; render thread
  bool IsOnPlane() const;

  //! Add the page's plane to the request of the frame, before its commit; render thread
  void AddPlanes(bool videoLayerHeld, bool guiPlaneShowsVideo);

  //! The request of the frame was committed; render thread
  void Flipped();

  // implementation of IGUIMediaOverlay
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions) override;
  void ProcessVideoControl(unsigned int currentTime) override;
  void Render() override;
  bool IsVisible() const override { return m_composition->IsVisible(); }

private:
  class CLayer;

  struct LayerState
  {
    std::shared_ptr<IPageLayer> composed;
    bool visible{false};
    CRect destination;
    std::function<void()> frameCallback;
    //! the layer's pictures go to a plane; the composed layer shows the last one until then
    bool toPlane{false};
    std::optional<PageBuffer> pending;
  };

  struct PlanePicture
  {
    PageBuffer buffer;
    uint32_t fb{0};
  };

  //! plane, format, modifier, width, height and destination of a tested plane setup
  using Setup = std::tuple<uint32_t, uint32_t, uint64_t, unsigned int, unsigned int, CRect>;

  bool PlanesUsable() const;
  void SetBuffer(unsigned int layer, PageBuffer buffer);
  void SetDestination(unsigned int layer, const CRect& screenPixels);
  void SetVisible(unsigned int layer, bool visible);
  void SetFrameCallback(unsigned int layer, std::function<void()> callback);
  void Remove(unsigned int layer);
  PageAllocation GetAllocation() const;

  uint32_t Framebuffer(const PageBuffer& buffer);
  bool Accepts(CDRMPlane* plane, uint32_t fb, const PageBuffer& buffer, const CRect& destination);
  void ShowOnPlane(CDRMPlane* plane,
                   uint32_t fb,
                   const PageBuffer& buffer,
                   const CRect& destination);
  void Compose(unsigned int layer, std::optional<PageBuffer> buffer);
  void HidePlane(bool videoLayerHeld);
  void ReleasePlanePictures();
  void ReleaseFramebuffers(std::span<const uint32_t> keep);
  void ReleaseFramebuffers(std::initializer_list<uint32_t> keep)
  {
    ReleaseFramebuffers(std::span<const uint32_t>(keep.begin(), keep.size()));
  }

  const std::shared_ptr<CDRMAtomic> m_drm;
  const std::shared_ptr<LINUX::CPageComposition> m_composition;
  const PageAllocation m_allocation;

  mutable CCriticalSection m_critSection;
  std::map<unsigned int, LayerState> m_layers;
  unsigned int m_lastLayer{0};
  bool m_placed{false};

  std::atomic_bool m_showPage{false};
  std::atomic_bool m_videoControlPlaneAvailable{false};

  // render thread only
  unsigned int m_planeLayer{0};
  CDRMPlane* m_plane{nullptr};
  PlanePicture m_shown;
  PlanePicture m_previous;
  bool m_releaseAfterFlip{false};
  bool m_ownsVideoRender{false};
  std::function<void()> m_flipCallback;
  std::optional<Setup> m_tested;
  bool m_accepted{false};
  DRMPRIME::CDmaBufIdentityCache m_fbCache;
};

} // namespace KODI::WINDOWING::GBM
