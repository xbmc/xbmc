/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageLayerGbm.h"

#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Buffers/DmaBufIdentity.h"
#include "cores/VideoPlayer/Buffers/PageBufferDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/VideoLayerBridgeDRMPRIME.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/gbm/drm/DRMAtomic.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::GBM;

namespace
{

// the same screen pixels CVideoLayerBridgeDRMPRIME gives a video plane at destination
CRect CrtcRect(const CRect& destination)
{
  const int32_t x1 = MathUtils::round_int(destination.x1);
  const int32_t y1 = MathUtils::round_int(destination.y1);
  const int32_t x2 = std::max(x1, MathUtils::round_int(destination.x2));
  const int32_t y2 = std::max(y1, MathUtils::round_int(destination.y2));

  return CRect(static_cast<float>(x1), static_cast<float>(y1), static_cast<float>(x2),
               static_cast<float>(y2));
}

std::vector<std::pair<const char*, uint64_t>> PlaneProperties(uint32_t crtc,
                                                              uint32_t fb,
                                                              const PageBuffer& buffer,
                                                              const CRect& crtcRect)
{
  return {
      {"FB_ID", fb},
      {"CRTC_ID", crtc},
      {"SRC_X", 0},
      {"SRC_Y", 0},
      {"SRC_W", static_cast<uint64_t>(buffer.width) << 16},
      {"SRC_H", static_cast<uint64_t>(buffer.height) << 16},
      {"CRTC_X", static_cast<int32_t>(crtcRect.x1)},
      {"CRTC_Y", static_cast<int32_t>(crtcRect.y1)},
      {"CRTC_W", static_cast<uint32_t>(crtcRect.Width())},
      {"CRTC_H", static_cast<uint32_t>(crtcRect.Height())},
  };
}

} // unnamed namespace

class CPageLayersGbm::CLayer : public IPageLayer
{
public:
  CLayer(std::shared_ptr<CPageLayersGbm> layers, unsigned int id)
    : m_layers(std::move(layers)),
      m_id(id)
  {
  }
  ~CLayer() override { m_layers->Remove(m_id); }

  void SetBuffer(PageBuffer buffer) override { m_layers->SetBuffer(m_id, std::move(buffer)); }
  void SetNativeView(NativeViewKind kind, void* view, IPageLayerInput* input) override {}
  void SetDestination(const CRect& screenPixels) override
  {
    m_layers->SetDestination(m_id, screenPixels);
  }
  void SetVisible(bool visible) override { m_layers->SetVisible(m_id, visible); }
  void SetFrameCallback(std::function<void()> callback) override
  {
    m_layers->SetFrameCallback(m_id, std::move(callback));
  }
  PageAllocation GetAllocation() const override { return m_layers->GetAllocation(); }

private:
  const std::shared_ptr<CPageLayersGbm> m_layers;
  const unsigned int m_id;
};

CPageLayersGbm::CPageLayersGbm(std::shared_ptr<CDRMAtomic> drm,
                               LINUX::CPageComposition::DrawerFactory makeDrawer,
                               PageAllocation allocation)
  : m_drm(std::move(drm)),
    m_composition(std::make_shared<LINUX::CPageComposition>(std::move(makeDrawer), allocation)),
    m_allocation(std::move(allocation)),
    m_fbCache(CVideoLayerBridgeDRMPRIME::MAX_FB_CACHE, "page-fb")
{
}

CPageLayersGbm::~CPageLayersGbm()
{
  if (m_placed && CServiceBroker::GetGUI())
    CServiceBroker::GetGUI()->GetWindowManager().SetMediaOverlay(nullptr);

  if (!m_drm)
    return;

  // the commit that took the page off its plane has run by now
  for (uint32_t fb : m_fbCache.TakeAll())
    drmModeRmFB(m_drm->GetFileDescriptor(), fb);
}

bool CPageLayersGbm::PlanesUsable() const
{
  return m_drm && m_drm->GetOverlayPlane() && m_drm->IsDirectToPlane();
}

PageLayerCaps CPageLayersGbm::GetCaps() const
{
  PageLayerCaps caps;
  caps.buffers = {PageBufferKind::DMA_BUF};
  caps.planes = PlanesUsable();
  caps.pageVideoOnVideoLayer = caps.planes;
  caps.behindWindows = true;
  return caps;
}

std::shared_ptr<IPageLayer> CPageLayersGbm::Create(const PageSource& source)
{
  if (!GetCaps().Takes(source))
    return nullptr;

  std::shared_ptr<IPageLayer> composed = m_composition->CreateLayer();
  unsigned int id = 0;
  bool place = false;
  {
    std::unique_lock lock(m_critSection);
    id = ++m_lastLayer;
    m_layers[id].composed = std::move(composed);
    place = !m_placed && CServiceBroker::GetGUI();
    m_placed |= place;
  }

  if (place)
    CServiceBroker::GetGUI()->GetWindowManager().SetMediaOverlay(this);
  return std::make_shared<CLayer>(shared_from_this(), id);
}

void CPageLayersGbm::SetBuffer(unsigned int layer, PageBuffer buffer)
{
  std::optional<PageBuffer> replaced;
  std::shared_ptr<IPageLayer> composed;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_layers.find(layer);
    if (it == m_layers.end() || !it->second.visible)
      return;
    if (it->second.toPlane)
    {
      replaced = std::exchange(it->second.pending, std::move(buffer));
      return;
    }
    composed = it->second.composed;
  }
  composed->SetBuffer(std::move(buffer));
}

void CPageLayersGbm::SetDestination(unsigned int layer, const CRect& screenPixels)
{
  std::shared_ptr<IPageLayer> composed;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_layers.find(layer);
    if (it == m_layers.end())
      return;
    it->second.destination = screenPixels;
    composed = it->second.composed;
  }
  composed->SetDestination(screenPixels);
}

void CPageLayersGbm::SetVisible(unsigned int layer, bool visible)
{
  std::optional<PageBuffer> dropped;
  std::shared_ptr<IPageLayer> composed;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_layers.find(layer);
    if (it == m_layers.end())
      return;
    LayerState& state = it->second;
    state.visible = visible;
    if (!visible)
    {
      dropped = std::move(state.pending);
      state.pending.reset();
      state.toPlane = false;
    }
    composed = state.composed;
  }
  composed->SetVisible(visible);
}

void CPageLayersGbm::SetFrameCallback(unsigned int layer, std::function<void()> callback)
{
  std::shared_ptr<IPageLayer> composed;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_layers.find(layer);
    if (it == m_layers.end())
      return;
    it->second.frameCallback = callback;
    composed = it->second.composed;
  }
  composed->SetFrameCallback(std::move(callback));
}

void CPageLayersGbm::Remove(unsigned int layer)
{
  LayerState removed;
  std::unique_lock lock(m_critSection);
  const auto it = m_layers.find(layer);
  if (it == m_layers.end())
    return;
  removed = std::move(it->second);
  m_layers.erase(it);
  lock.unlock();
}

PageAllocation CPageLayersGbm::GetAllocation() const
{
  PageAllocation allocation = m_allocation;
  allocation.scanout = PlanesUsable();
  return allocation;
}

void CPageLayersGbm::Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions)
{
  m_showPage = true;
  m_composition->Process(currentTime, dirtyRegions);
}

void CPageLayersGbm::ProcessVideoControl(unsigned int currentTime)
{
  if (!m_videoControlPlaneAvailable)
    return;

  CDirtyRegionList dirtyRegions;
  m_showPage = true;
  m_composition->Process(currentTime, dirtyRegions);
}

void CPageLayersGbm::Render()
{
  m_composition->Render();
}

bool CPageLayersGbm::IsOnPlane() const
{
  if (m_plane)
    return true;

  std::unique_lock lock(m_critSection);
  return std::ranges::any_of(m_layers, [](const auto& layer)
                             { return layer.second.visible && layer.second.toPlane; });
}

void CPageLayersGbm::AddPlanes(bool videoLayerHeld, bool guiPlaneShowsVideo)
{
  const bool showPage = m_showPage.exchange(false);
  m_videoControlPlaneAvailable = PlanesUsable() && !guiPlaneShowsVideo && (!m_tested || m_accepted);

  unsigned int layer = 0;
  CRect destination;
  std::function<void()> callback;
  std::optional<PageBuffer> pending;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& [id, state] : m_layers)
    {
      if (state.visible)
        layer = id;
    }
    if (layer)
    {
      LayerState& state = m_layers[layer];
      destination = state.destination;
      callback = state.frameCallback;
      pending = std::move(state.pending);
      state.pending.reset();
    }
  }

  if (m_planeLayer && m_planeLayer != layer)
    HidePlane(videoLayerHeld);

  // a page leaving its plane takes its newest picture along into the composition
  const auto newest = [&]() -> std::optional<PageBuffer>
  {
    if (pending)
      return std::move(pending);
    if (m_plane && m_planeLayer == layer)
      return std::exchange(m_shown.buffer, PageBuffer());
    return std::nullopt;
  };

  // a video rendered onto the plane of the GUI covers the page plane
  CDRMPlane* plane = PlanesUsable() && !guiPlaneShowsVideo ? m_drm->GetOverlayPlane() : nullptr;
  if (!layer || !showPage || !plane)
  {
    if (layer)
      Compose(layer, newest());
    HidePlane(videoLayerHeld);
    return;
  }

  std::shared_ptr<IPageLayer> composed;
  {
    std::unique_lock lock(m_critSection);
    LayerState& state = m_layers[layer];
    state.toPlane = true;
    composed = state.composed;
  }

  // a page moving onto a plane stays composed until it has a picture there
  if (!pending && !m_plane)
    return;

  const PageBuffer& picture = pending ? *pending : m_shown.buffer;
  const uint32_t fb = pending ? Framebuffer(*pending) : m_shown.fb;
  if (!fb || !Accepts(plane, fb, picture, destination))
  {
    Compose(layer, newest());
    HidePlane(videoLayerHeld);
    // removing a framebuffer the plane still scans out switches the plane off
    if (!m_releaseAfterFlip)
      ReleaseFramebuffers({});
    return;
  }

  if (pending)
  {
    m_previous = std::exchange(m_shown, PlanePicture{std::move(*pending), fb});
    for (uint32_t doomed : m_fbCache.Reap({m_shown.fb, m_previous.fb}))
      drmModeRmFB(m_drm->GetFileDescriptor(), doomed);
  }

  ShowOnPlane(plane, m_shown.fb, m_shown.buffer, destination);
  m_plane = plane;
  m_planeLayer = layer;
  m_flipCallback = std::move(callback);
  composed->SetVisible(false);

  if (videoLayerHeld)
  {
    m_ownsVideoRender = false;
    return;
  }
  if (std::exchange(m_ownsVideoRender, true))
    return;

  // the GUI above the page clears to transparent while the video layer renders
  CServiceBroker::GetDataCacheCore().SetVideoRender(true);
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
}

void CPageLayersGbm::Flipped()
{
  if (std::exchange(m_releaseAfterFlip, false))
    ReleasePlanePictures();

  if (m_plane && m_flipCallback)
    m_flipCallback();
}

uint32_t CPageLayersGbm::Framebuffer(const PageBuffer& buffer)
{
  CPageBufferDRMPRIME picture;
  picture.Set(buffer);

  const auto identity =
      DRMPRIME::GetDmaBufIdentity(picture.GetDescriptor(), buffer.width, buffer.height);
  uint32_t fb = identity ? m_fbCache.Lookup(*identity) : 0;
  if (fb)
    return fb;

  fb = CVideoLayerBridgeDRMPRIME::CreateFramebuffer(m_drm->GetFileDescriptor(), &picture);
  if (fb && identity)
    m_fbCache.Insert(*identity, fb);
  return fb;
}

// a new setup is tested once, as a refused request would fail every frame's commit
bool CPageLayersGbm::Accepts(CDRMPlane* plane,
                             uint32_t fb,
                             const PageBuffer& buffer,
                             const CRect& destination)
{
  const CRect crtcRect = CrtcRect(destination);
  const Setup setup{plane->GetId(), buffer.fourcc, buffer.modifier,
                    buffer.width,   buffer.height, crtcRect};
  if (m_tested == setup)
    return m_accepted;

  m_tested = setup;
  m_accepted = m_drm->TestProperties(
      plane, PlaneProperties(m_drm->GetCrtc()->GetCrtcId(), fb, buffer, crtcRect));
  m_videoControlPlaneAvailable = m_accepted;
  if (!m_accepted)
    CLog::Log(LOGINFO, "CPageLayersGbm: plane {} refuses a page of {}x{} at {}x{}+{}+{}: {}",
              plane->GetId(), buffer.width, buffer.height, crtcRect.Width(), crtcRect.Height(),
              crtcRect.x1, crtcRect.y1, strerror(errno));
  return m_accepted;
}

void CPageLayersGbm::ShowOnPlane(CDRMPlane* plane,
                                 uint32_t fb,
                                 const PageBuffer& buffer,
                                 const CRect& destination)
{
  const CRect crtcRect = CrtcRect(destination);
  for (const auto& [name, value] :
       PlaneProperties(m_drm->GetCrtc()->GetCrtcId(), fb, buffer, crtcRect))
    m_drm->AddProperty(plane, name, value);
}

void CPageLayersGbm::Compose(unsigned int layer, std::optional<PageBuffer> buffer)
{
  std::shared_ptr<IPageLayer> composed;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_layers.find(layer);
    if (it == m_layers.end())
      return;
    it->second.toPlane = false;
    if (!it->second.visible)
      return;
    composed = it->second.composed;
  }

  composed->SetVisible(true);
  if (buffer)
    composed->SetBuffer(std::move(*buffer));
}

void CPageLayersGbm::HidePlane(bool videoLayerHeld)
{
  if (m_ownsVideoRender && !videoLayerHeld)
    CServiceBroker::GetDataCacheCore().SetVideoRender(false);
  m_ownsVideoRender = false;

  if (!m_plane)
    return;

  // the commit after a choice of roles switches the plane of an earlier choice off
  if (m_plane == m_drm->GetOverlayPlane())
  {
    m_drm->AddProperty(m_plane, "FB_ID", 0);
    m_drm->AddProperty(m_plane, "CRTC_ID", 0);
  }
  m_plane = nullptr;
  m_planeLayer = 0;
  m_flipCallback = nullptr;
  m_releaseAfterFlip = true;
}

void CPageLayersGbm::ReleasePlanePictures()
{
  if (m_plane)
  {
    m_previous = PlanePicture();
    ReleaseFramebuffers({m_shown.fb});
    return;
  }
  m_shown = PlanePicture();
  m_previous = PlanePicture();
  ReleaseFramebuffers({});
}

void CPageLayersGbm::ReleaseFramebuffers(std::span<const uint32_t> keep)
{
  m_fbCache.InvalidateAll();
  for (uint32_t fb : m_fbCache.Reap(keep))
    drmModeRmFB(m_drm->GetFileDescriptor(), fb);
}
