/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageLayerComposed.h"

#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "rendering/IPageDrawer.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::LINUX;

class CPageComposition::CLayer : public IPageLayer
{
public:
  CLayer(std::shared_ptr<CPageComposition> composition, unsigned int id)
    : m_composition(std::move(composition)),
      m_id(id)
  {
  }
  ~CLayer() override { m_composition->Remove(m_id); }

  void SetBuffer(PageBuffer buffer) override { m_composition->SetBuffer(m_id, std::move(buffer)); }
  void SetNativeView(NativeViewKind kind, void* view, IPageLayerInput* input) override {}
  void SetDestination(const CRect& screenPixels) override
  {
    m_composition->SetDestination(m_id, screenPixels);
  }
  void SetVisible(bool visible) override { m_composition->SetVisible(m_id, visible); }
  void SetFrameCallback(std::function<void()> callback) override
  {
    m_composition->SetFrameCallback(m_id, std::move(callback));
  }
  PageAllocation GetAllocation() const override { return m_composition->m_allocation; }

private:
  const std::shared_ptr<CPageComposition> m_composition;
  const unsigned int m_id;
};

CPageComposition::CPageComposition(DrawerFactory makeDrawer, PageAllocation allocation)
  : m_makeDrawer(std::move(makeDrawer)),
    m_allocation(std::move(allocation))
{
}

CPageComposition::~CPageComposition() = default;

std::shared_ptr<IPageLayer> CPageComposition::CreateLayer()
{
  unsigned int id = 0;
  {
    std::unique_lock lock(m_critSection);
    id = ++m_lastLayer;
    m_layers.try_emplace(id);
  }
  return std::make_shared<CLayer>(shared_from_this(), id);
}

void CPageComposition::SetBuffer(unsigned int layer, PageBuffer buffer)
{
  std::optional<PageBuffer> replaced;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_layers.find(layer);
    if (it == m_layers.end() || !it->second.visible)
      return;
    replaced = std::exchange(it->second.next, std::move(buffer));
    m_changed = true;
  }
}

void CPageComposition::SetDestination(unsigned int layer, const CRect& screenPixels)
{
  std::unique_lock lock(m_critSection);
  const auto it = m_layers.find(layer);
  if (it == m_layers.end() || it->second.destination == screenPixels)
    return;
  it->second.destination = screenPixels;
  m_changed = true;
}

void CPageComposition::SetVisible(unsigned int layer, bool visible)
{
  std::optional<PageBuffer> dropped;
  std::unique_lock lock(m_critSection);
  const auto it = m_layers.find(layer);
  if (it == m_layers.end() || it->second.visible == visible)
    return;
  LayerState& state = it->second;
  state.visible = visible;
  if (!visible)
  {
    dropped = std::move(state.next);
    state.next.reset();
    state.clear = true;
  }
  m_changed = true;
}

void CPageComposition::SetFrameCallback(unsigned int layer, std::function<void()> callback)
{
  std::unique_lock lock(m_critSection);
  const auto it = m_layers.find(layer);
  if (it != m_layers.end())
    it->second.frameCallback = std::move(callback);
}

void CPageComposition::Remove(unsigned int layer)
{
  std::optional<PageBuffer> dropped;
  std::function<void()> callback;
  std::unique_lock lock(m_critSection);
  const auto it = m_layers.find(layer);
  if (it == m_layers.end())
    return;
  LayerState& state = it->second;
  dropped = std::move(state.next);
  state.next.reset();
  callback = std::move(state.frameCallback);
  state.frameCallback = nullptr;
  state.visible = false;
  state.gone = true;
  state.clear = true;
  m_changed = true;
}

void CPageComposition::Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions)
{
  std::vector<std::function<void()>> frameCallbacks;
  bool changed = false;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& layer : m_layers)
    {
      if (layer.second.visible && layer.second.frameCallback)
        frameCallbacks.push_back(layer.second.frameCallback);
    }
    changed = std::exchange(m_changed, false);
  }

  for (const std::function<void()>& frameCallback : frameCallbacks)
    frameCallback();

  if (!changed)
    return;
  const CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  dirtyRegions.emplace_back(CRect(0.0f, 0.0f, static_cast<float>(context.GetWidth()),
                                  static_cast<float>(context.GetHeight())));
}

void CPageComposition::Render()
{
  // states are erased only here, on the render thread, so the pointers stay valid unlocked
  std::vector<Pending> pending;
  {
    std::unique_lock lock(m_critSection);
    for (auto& layer : m_layers)
    {
      LayerState& state = layer.second;
      pending.push_back({&state, std::move(state.next), state.destination,
                         std::exchange(state.clear, false), state.visible, state.gone});
      state.next.reset();
    }
  }

  bool gone = false;
  for (Pending& layer : pending)
  {
    DrawLayer(layer);
    gone |= layer.gone;
  }
  if (!gone)
    return;

  std::unique_lock lock(m_critSection);
  std::erase_if(m_layers, [](const auto& layer) { return layer.second.gone; });
}

bool CPageComposition::IsVisible() const
{
  std::unique_lock lock(m_critSection);
  return std::ranges::any_of(m_layers, [](const auto& layer) { return layer.second.visible; });
}

// on the render thread; the picture drawn before stays until the newest is drawn
void CPageComposition::DrawLayer(Pending& layer)
{
  LayerState& state = *layer.state;
  if (layer.clear)
  {
    if (state.drawer)
      state.drawer->Clear();
    state.drawn = PageBuffer();
  }
  if (layer.gone)
  {
    state.drawer.reset();
    return;
  }

  PageBuffer before;
  if (layer.next)
  {
    if (!state.drawer)
      state.drawer = m_makeDrawer();
    before = std::move(state.drawn);
    if (state.drawer && state.drawer->SetBuffer(*layer.next))
      state.drawn = std::move(*layer.next);
    else if (!std::exchange(state.undrawable, true))
      CLog::Log(LOGERROR, "CPageComposition: a page's picture of {}x{} cannot be drawn",
                layer.next->width, layer.next->height);
  }

  if (layer.shown && state.drawer)
    state.drawer->Draw(layer.destination);
}

CComposedPageLayers::CComposedPageLayers(CPageComposition::DrawerFactory makeDrawer,
                                         PageAllocation allocation)
  : m_composition(std::make_shared<CPageComposition>(std::move(makeDrawer), std::move(allocation)))
{
}

CComposedPageLayers::~CComposedPageLayers()
{
  std::unique_lock lock(m_critSection);
  if (m_placed && CServiceBroker::GetGUI())
    CServiceBroker::GetGUI()->GetWindowManager().SetMediaOverlay(nullptr);
}

PageLayerCaps CComposedPageLayers::GetCaps() const
{
  PageLayerCaps caps;
  caps.buffers = {PageBufferKind::DMA_BUF};
  caps.behindWindows = true;
  return caps;
}

std::shared_ptr<IPageLayer> CComposedPageLayers::Create(const PageSource& source)
{
  if (!GetCaps().Takes(source))
    return nullptr;

  std::unique_lock lock(m_critSection);
  if (!m_placed && CServiceBroker::GetGUI())
  {
    CServiceBroker::GetGUI()->GetWindowManager().SetMediaOverlay(m_composition.get());
    m_placed = true;
  }
  lock.unlock();
  return m_composition->CreateLayer();
}
