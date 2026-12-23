/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PageLayerWin32.h"

#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "utils/log.h"
#include "windowing/windows/WinSystemWin32DX.h"

#include <functional>
#include <mutex>

#include <dcomp.h>
#include <wrl/client.h>

#pragma comment(lib, "dcomp.lib")

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::WINDOWS;
using Microsoft::WRL::ComPtr;

namespace KODI::WINDOWING::WINDOWS
{

class CPageLayerWin32;

/*!
 * The tree the page layers share, which exists only while a page layer does. DirectComposition is
 * used under the lock only; the tree is committed, and dropped, on Kodi's render thread.
 */
class CPageLayersWin32Tree
{
public:
  // Under the lock: the tree on the recorded device and window, unless it is there already
  bool Make()
  {
    ComPtr<IDXGIDevice> dxgi;
    if (m_composition)
      return true;
    // above what Kodi's swap chain presents, and above child windows too
    if (!m_device || FAILED(m_device.As(&dxgi)) ||
        FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&m_composition))) ||
        FAILED(m_composition->CreateTargetForHwnd(m_window, TRUE, &m_target)) ||
        FAILED(m_composition->CreateVisual(&m_root)) ||
        FAILED(m_composition->CreateVisual(&m_topVisual)) ||
        FAILED(m_target->SetRoot(m_root.Get())))
    {
      CLog::Log(LOGERROR, "CPageLayersWin32: no DirectComposition tree on Kodi's window");
      Drop();
      return false;
    }
    m_changed = true;
    return true;
  }

  // Under the lock: take the tree off Kodi's window and let it go
  void Drop()
  {
    if (m_root)
      m_root->RemoveAllVisuals();
    if (m_composition)
      m_composition->Commit();
    m_topLayer.Reset();
    m_topVisual.Reset();
    m_root.Reset();
    m_target.Reset();
    m_composition.Reset();
    m_topWidth = 0;
    m_topHeight = 0;
    m_placedWindow = CSize();
    m_changed = false;
  }

  std::mutex m_section;
  ComPtr<ID3D11Device> m_device;
  HWND m_window{nullptr};
  ComPtr<IDCompositionDevice> m_composition;
  ComPtr<IDCompositionTarget> m_target;
  ComPtr<IDCompositionVisual> m_root;
  ComPtr<IDCompositionVisual> m_topVisual;
  ComPtr<IDXGISwapChain1> m_topLayer;
  unsigned int m_topWidth{0};
  unsigned int m_topHeight{0};
  //! The window size the shown page was placed for last
  CSize m_placedWindow;
  CPageLayerWin32* m_shown{nullptr};
  unsigned int m_layers{0};
  bool m_changed{false};
  //! Counts the releases: a layer made before the last holds a visual of a released device
  unsigned int m_generation{0};
};

class CPageLayerWin32 : public IPageLayer
{
public:
  // Under the tree's lock, which counts the layer then
  CPageLayerWin32(std::shared_ptr<CPageLayersWin32Tree> tree,
                  unsigned int generation,
                  ComPtr<IDCompositionVisual> container)
    : m_tree(std::move(tree)),
      m_generation(generation),
      m_container(std::move(container))
  {
  }

  ~CPageLayerWin32() override
  {
    std::unique_lock lock(m_tree->m_section);
    --m_tree->m_layers;
    if (m_tree->m_shown == this)
    {
      m_tree->m_shown = nullptr;
      m_tree->m_changed = true;
    }
  }

  void SetBuffer(PageBuffer buffer) override { buffer.Release(); }

  void SetNativeView(NativeViewKind kind, void* view, IPageLayerInput* input) override
  {
    std::unique_lock lock(m_tree->m_section);
    m_filled = kind == NativeViewKind::DCOMP_VISUAL && view == m_container.Get() && view;
    m_tree->m_changed = true;
  }

  void* GetNativeContainer(NativeViewKind kind) override
  {
    return kind == NativeViewKind::DCOMP_VISUAL ? m_container.Get() : nullptr;
  }

  void SetDestination(const CRect& screenPixels) override
  {
    std::unique_lock lock(m_tree->m_section);
    if (m_destination == screenPixels)
      return;
    m_destination = screenPixels;
    m_tree->m_changed = true;
  }

  void SetVisible(bool visible) override
  {
    auto* winSystem = dynamic_cast<CWinSystemWin32DX*>(CServiceBroker::GetWinSystem());
    const auto& windowManager = CServiceBroker::GetGUI()->GetWindowManager();
    const CGUIWindow* activeWindow = windowManager.GetWindow(windowManager.GetActiveWindow());
    if (visible && winSystem && winSystem->IsExclusiveFullscreen() &&
        (!activeWindow || !activeWindow->IsMediaWindow()))
      visible = false;

    std::unique_lock lock(m_tree->m_section);
    if (visible && m_generation != m_tree->m_generation)
      return;
    if (visible == (m_tree->m_shown == this))
      return;
    if (visible)
      m_tree->m_shown = this;
    else if (m_tree->m_shown == this)
      m_tree->m_shown = nullptr;
    m_tree->m_changed = true;
  }

  void UpdateVisibility() override { SetVisible(true); }

  void SetFrameCallback(std::function<void()> callback) override
  {
    std::unique_lock lock(m_tree->m_section);
    m_frameCallback = std::move(callback);
  }

  PageAllocation GetAllocation() const override { return {}; }

  // Under the tree's lock.
  IDCompositionVisual* Container() const { return m_filled ? m_container.Get() : nullptr; }
  const CRect& Destination() const { return m_destination; }
  std::function<void()> FrameCallback() const { return m_frameCallback; }

private:
  const std::shared_ptr<CPageLayersWin32Tree> m_tree;
  const unsigned int m_generation;
  const ComPtr<IDCompositionVisual> m_container;
  bool m_filled{false};
  CRect m_destination;
  std::function<void()> m_frameCallback;
};

} // namespace KODI::WINDOWING::WINDOWS

CPageLayersWin32::CPageLayersWin32() : m_tree(std::make_shared<CPageLayersWin32Tree>())
{
}

CPageLayersWin32::~CPageLayersWin32()
{
  Release();
}

void CPageLayersWin32::Init(ID3D11Device* device, HWND window)
{
  std::unique_lock lock(m_tree->m_section);
  m_tree->m_device = device;
  m_tree->m_window = window;
}

void CPageLayersWin32::Release()
{
  std::unique_lock lock(m_tree->m_section);
  m_tree->Drop();
  m_tree->m_device.Reset();
  m_tree->m_shown = nullptr;
  ++m_tree->m_generation;
  m_hasTree = false;
}

PageLayerCaps CPageLayersWin32::GetCaps() const
{
  PageLayerCaps caps;
  std::unique_lock lock(m_tree->m_section);
  if (!m_tree->m_device)
    return caps;
  caps.nativeViews = {NativeViewKind::DCOMP_VISUAL};
  caps.topLayer = TopLayerKind::DIRECT3D11;
  caps.behindWindows = true;
  return caps;
}

bool CPageLayersWin32::IsShowing() const
{
  std::unique_lock lock(m_tree->m_section);
  return m_tree->m_shown != nullptr;
}

std::shared_ptr<IPageLayer> CPageLayersWin32::Create(const PageSource& source)
{
  ComPtr<IDCompositionVisual> container;
  if (source.nativeView != NativeViewKind::DCOMP_VISUAL)
    return {};
  std::unique_lock lock(m_tree->m_section);
  if (!m_tree->Make() || FAILED(m_tree->m_composition->CreateVisual(&container)))
    return {};
  ++m_tree->m_layers;
  m_hasTree = true;
  return std::make_shared<CPageLayerWin32>(m_tree, m_tree->m_generation, std::move(container));
}

IDXGISwapChain1* CPageLayersWin32::GetTopLayer(unsigned int width, unsigned int height)
{
  std::unique_lock lock(m_tree->m_section);
  if (!m_tree->m_shown || !m_tree->m_composition || width == 0 || height == 0)
    return nullptr;
  if (m_tree->m_topLayer && m_tree->m_topWidth == width && m_tree->m_topHeight == height)
    return m_tree->m_topLayer.Get();

  if (m_tree->m_topLayer)
  {
    if (FAILED(m_tree->m_topLayer->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0)))
      m_tree->m_topLayer.Reset();
  }
  if (!m_tree->m_topLayer)
  {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    // 8 bits of alpha: Kodi's own 10-bit chain has 2
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(m_tree->m_device->QueryInterface(IID_PPV_ARGS(&dxgi))) ||
        FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateSwapChainForComposition(m_tree->m_device.Get(), &desc, nullptr,
                                                      &m_tree->m_topLayer)) ||
        FAILED(m_tree->m_topVisual->SetContent(m_tree->m_topLayer.Get())))
    {
      CLog::Log(LOGERROR, "CPageLayersWin32: no top layer of {}x{}", width, height);
      m_tree->m_topLayer.Reset();
      return nullptr;
    }
    m_tree->m_changed = true;
  }
  m_tree->m_topWidth = width;
  m_tree->m_topHeight = height;
  return m_tree->m_topLayer.Get();
}

bool CPageLayersWin32::Commit(const CSize& window)
{
  std::function<void()> presented;
  {
    std::unique_lock lock(m_tree->m_section);
    if (!m_tree->m_composition || m_tree->m_layers == 0)
    {
      m_tree->Drop();
      m_hasTree = false;
      return false;
    }

    IDCompositionVisual* container = m_tree->m_shown ? m_tree->m_shown->Container() : nullptr;
    if (container && m_tree->m_placedWindow != window)
      m_tree->m_changed = true;
    // Swap chain presents and WebView2's own visuals need no commit of this device, only
    // changes of its own visuals do
    if (m_tree->m_changed)
    {
      m_tree->m_root->RemoveAllVisuals();
      if (container)
      {
        m_tree->m_root->AddVisual(container, FALSE, nullptr);
        m_tree->m_root->AddVisual(m_tree->m_topVisual.Get(), TRUE, container);

        // the page is laid out at the window's size, see CWebBackendWin32
        const CRect& destination = m_tree->m_shown->Destination();
        D2D_MATRIX_3X2_F placement{};
        placement._11 = window.Width() > 0 ? destination.Width() / window.Width() : 1.0f;
        placement._22 = window.Height() > 0 ? destination.Height() / window.Height() : 1.0f;
        placement._31 = destination.x1;
        placement._32 = destination.y1;
        container->SetTransform(placement);
        m_tree->m_placedWindow = window;
      }
      m_tree->m_composition->Commit();
      m_tree->m_changed = false;
    }
    if (m_tree->m_shown)
      presented = m_tree->m_shown->FrameCallback();
  }
  if (presented)
    presented();
  return true;
}
