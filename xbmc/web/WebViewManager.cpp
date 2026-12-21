/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebViewManager.h"

#include "ServiceBroker.h"
#include "utils/log.h"
#include "web/IWebViewOwner.h"
#include "web/WebInputLimits.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <mutex>
#include <utility>

using namespace KODI::WEB;
using namespace KODI::WINDOWING;

namespace
{
class CWindowSystemPageLayers : public IWebPageLayers
{
public:
  PageLayerCaps GetCaps() const override
  {
    const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    return winSystem ? winSystem->GetPageLayerCaps() : PageLayerCaps();
  }

  std::shared_ptr<IPageLayer> Create(const PageSource& source) override
  {
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    return winSystem ? winSystem->CreatePageLayer(source) : nullptr;
  }
};

CRect ScreenRect()
{
  const CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return {};

  const RESOLUTION_INFO info = winSystem->GetGfxContext().GetResInfo();
  return CRect(0.0f, 0.0f, static_cast<float>(info.iScreenWidth),
               static_cast<float>(info.iScreenHeight));
}
} // namespace

CWebViewManager::~CWebViewManager()
{
  Stop();
}

void CWebViewManager::Start()
{
#if defined(HAS_WEB_BACKEND)
  std::unique_ptr<IWebBackend> backend = CreateWebBackend();
  if (backend && !Start(std::move(backend)))
    CLog::Log(LOGERROR, "CWebViewManager: the web backend did not start");
#endif
}

bool CWebViewManager::Start(std::unique_ptr<IWebBackend> backend)
{
  return Start(std::move(backend), std::make_shared<CWindowSystemPageLayers>());
}

bool CWebViewManager::Start(std::unique_ptr<IWebBackend> backend,
                            std::shared_ptr<IWebPageLayers> pageLayers)
{
  if (!backend || !pageLayers)
    return false;
  if (!pageLayers->GetCaps().Takes(backend->GetPageSource()))
  {
    CLog::Log(LOGINFO, "CWebViewManager: no page layer takes what the web backend hands over");
    return false;
  }
  if (!backend->Start(*this))
    return false;

  std::shared_ptr<IWebBackend> started;
  bool prepareEngine = false;
  {
    std::unique_lock lock(m_critSection);
    m_backend = std::move(backend);
    m_pageLayers = std::move(pageLayers);
    started = m_backend;
    prepareEngine = std::exchange(m_prepareEngine, false);
  }

  if (prepareEngine)
    started->PrepareEngine(nullptr);

  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
    winSystem->RegisterRenderLoop(this);
  return true;
}

void CWebViewManager::Stop()
{
  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
    winSystem->UnregisterRenderLoop(this);

  std::shared_ptr<IWebBackend> backend;
  std::map<WebViewId, std::shared_ptr<IWebViewOwner>> owners;
  std::shared_ptr<IPageLayer> pageLayer;
  {
    std::unique_lock shownLock(m_shownViewSection);
    std::unique_lock lock(m_critSection);
    backend = std::move(m_backend);
    m_backend.reset();
    m_prepareEngine = false;
    m_pageLayers.reset();
    pageLayer = std::move(m_pageLayer);
    m_pageRect.reset();
    owners.swap(m_owners);
    m_visibleViews.clear();
    m_shownView = INVALID_WEB_VIEW;
    m_refusedInputs.clear();
  }

  if (backend)
    backend->Stop();
  if (pageLayer)
    pageLayer->SetVisible(false);

  for (const auto& [view, owner] : owners)
    owner->OnViewClosed(view);
}

bool CWebViewManager::HasBackend() const
{
  return Backend() != nullptr;
}

bool CWebViewManager::HasCapability(WebCapability capability) const
{
  const auto backend = Backend();
  return backend && backend->HasCapability(capability);
}

bool CWebViewManager::CanShowViews() const
{
  std::shared_ptr<IWebBackend> backend;
  std::shared_ptr<IWebPageLayers> pageLayers;
  {
    std::unique_lock lock(m_critSection);
    backend = m_backend;
    pageLayers = m_pageLayers;
  }
  return backend && pageLayers && pageLayers->GetCaps().Takes(backend->GetPageSource());
}

std::string CWebViewManager::GetEngineProduct() const
{
  const auto backend = Backend();
  return backend ? backend->GetEngineProduct() : std::string();
}

std::string CWebViewManager::GetOwnedSchemeUrl(const std::string& scheme,
                                               const std::string& path) const
{
  const auto backend = Backend();
  return backend ? backend->GetOwnedSchemeUrl(scheme, path) : std::string();
}

void CWebViewManager::PrepareEngine(CEvent* cancel)
{
  std::shared_ptr<IWebBackend> backend;
  {
    std::unique_lock lock(m_critSection);
    if (!m_backend)
    {
      m_prepareEngine = true;
      return;
    }
    backend = m_backend;
  }
  backend->PrepareEngine(cancel);
}

WebViewId CWebViewManager::OpenView(const WebViewSetup& setup,
                                    const std::shared_ptr<IWebViewOwner>& owner)
{
  if (!CanShowViews())
  {
    if (HasBackend())
      CLog::Log(LOGERROR, "CWebViewManager: no page layer takes what the web backend hands over");
    return INVALID_WEB_VIEW;
  }

  std::shared_ptr<IWebBackend> backend;
  WebViewId view = INVALID_WEB_VIEW;
  {
    std::unique_lock lock(m_critSection);
    if (!m_backend || !owner)
      return INVALID_WEB_VIEW;

    backend = m_backend;
    view = ++m_lastView;
    m_owners.emplace(view, owner);
  }

  CLog::LogF(LOGDEBUG, "view {} for storage profile '{}'", view, setup.storageProfile);
  backend->OpenView(view, setup);
  return view;
}

void CWebViewManager::CloseView(WebViewId view)
{
  const ReleasedView released = ReleaseView(view);
  if (released.pageLayer)
    released.pageLayer->SetVisible(false);
  if (!released.owner)
    return;

  if (const auto backend = Backend())
    backend->CloseView(view);
}

bool CWebViewManager::IsViewOpen(WebViewId view) const
{
  return OwnerOf(view) != nullptr;
}

void CWebViewManager::SetViewVisible(WebViewId view, bool visible)
{
  std::shared_ptr<IWebBackend> backend;
  std::shared_ptr<IWebPageLayers> pageLayers;
  {
    std::unique_lock lock(m_critSection);
    if (!m_backend || !m_owners.contains(view))
      return;
    if (visible && m_shownView == view && m_pageLayer)
      return;
    backend = m_backend;
    pageLayers = m_pageLayers;
  }

  // a window system may wait for Kodi's render thread to make or drop a layer, so neither happens
  // within a section of the manager
  std::shared_ptr<IPageLayer> layer;
  if (visible)
  {
    layer = pageLayers->Create(backend->GetPageSource());
    if (layer)
      layer->SetVisible(true);
    else
      CLog::Log(LOGERROR, "CWebViewManager: the window system has no page layer for view {}", view);
  }

  const std::shared_ptr<IPageLayer> unused = ChangeShownView(*backend, view, visible, layer);
  if (unused)
    unused->SetVisible(false);
}

// returns the layer the backend no longer shows a page in, if any
std::shared_ptr<IPageLayer> CWebViewManager::ChangeShownView(
    IWebBackend& backend, WebViewId view, bool visible, const std::shared_ptr<IPageLayer>& layer)
{
  std::unique_lock shownLock(m_shownViewSection);
  WebViewId hidden = INVALID_WEB_VIEW;
  std::shared_ptr<IPageLayer> hiddenLayer;
  {
    std::unique_lock lock(m_critSection);
    if (!m_owners.contains(view) || (visible && m_shownView == view && m_pageLayer))
      return layer;

    if (visible)
      m_visibleViews.insert(view);
    else
      m_visibleViews.erase(view);
    if (visible || m_shownView == view)
    {
      if (m_pageLayer)
        hidden = m_shownView;
      hiddenLayer = std::exchange(m_pageLayer, layer);
      m_pageRect.reset();
      m_shownView = visible ? view : INVALID_WEB_VIEW;
    }
  }

  if (hiddenLayer)
    backend.SetViewVisible(hidden, nullptr);
  if (layer)
  {
    CLog::Log(LOGDEBUG, "CWebViewManager: view {} is shown in a page layer", view);
    backend.SetViewVisible(view, layer);
  }
  else if (hidden != view)
    backend.SetViewVisible(view, nullptr);
  return hiddenLayer;
}

WebViewId CWebViewManager::GetShownView() const
{
  std::unique_lock lock(m_critSection);
  return m_shownView;
}

void CWebViewManager::PlacePageLayer()
{
  std::shared_ptr<IPageLayer> layer;
  std::shared_ptr<IWebViewOwner> owner;
  WebViewId view = INVALID_WEB_VIEW;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_owners.find(m_shownView);
    if (!m_pageLayer || it == m_owners.end())
      return;
    layer = m_pageLayer;
    owner = it->second;
    view = m_shownView;
  }

  layer->UpdateVisibility();

  CRect rect = owner->OnViewPageRect(view);
  if (rect.IsEmpty())
    rect = ScreenRect();
  {
    std::unique_lock lock(m_critSection);
    if (layer != m_pageLayer || m_pageRect == rect)
      return;
    m_pageRect = rect;
  }
  CLog::Log(LOGDEBUG, "CWebViewManager: the page of view {} is at {:.0f},{:.0f} {:.0f}x{:.0f}",
            view, rect.x1, rect.y1, rect.Width(), rect.Height());
  layer->SetDestination(rect);
  if (const std::shared_ptr<IWebBackend> backend = Backend())
    backend->SetViewPageRect(view, rect);
}

bool CWebViewManager::GetViewSize(WebViewId view, float& width, float& height) const
{
  const auto backend = Backend();
  return backend && backend->GetViewSize(view, width, height);
}

void CWebViewManager::LoadUrl(WebViewId view, const std::string& url)
{
  if (const auto backend = Backend())
    backend->LoadUrl(view, url);
}

void CWebViewManager::RunScript(WebViewId view, const std::string& script)
{
  if (const auto backend = Backend())
    backend->RunScript(view, script);
}

void CWebViewManager::OnViewCreated(WebViewId view)
{
  if (const auto owner = OwnerOf(view))
    owner->OnViewCreated(view);
}

void CWebViewManager::OnViewUnavailable(WebViewId view, const std::string& reason)
{
  CLog::Log(LOGERROR, "CWebViewManager: view {} is unavailable: {}", view, reason);
  const ReleasedView released = ReleaseView(view);
  if (released.pageLayer)
    released.pageLayer->SetVisible(false);
  if (released.owner)
    released.owner->OnViewUnavailable(view, reason);
}

void CWebViewManager::OnViewClosed(WebViewId view)
{
  const ReleasedView released = ReleaseView(view);
  if (released.pageLayer)
    released.pageLayer->SetVisible(false);
  if (released.owner)
    released.owner->OnViewClosed(view);
}

void CWebViewManager::OnViewNewDocument(WebViewId view, const std::string& url)
{
  if (const auto owner = OwnerOf(view))
    owner->OnViewNewDocument(view, url);
}

void CWebViewManager::OnViewPageRequest(WebViewId view,
                                        WebRequestId request,
                                        const std::string& body)
{
  const auto owner = OwnerOf(view);
  const std::string answer = owner ? owner->OnViewPageRequest(view, body) : std::string();
  if (const auto backend = Backend())
    backend->AnswerPageRequest(view, request, answer);
}

void CWebViewManager::OnViewDocumentRequest(WebViewId view,
                                            WebRequestId request,
                                            const WebDocumentRequest& document)
{
  const auto owner = OwnerOf(view);
  if (document.url.size() > MAX_URL_BYTES)
    LogRefusal(view, "document URL", document.url.size());
  if (document.mimeType.size() > MAX_MIME_TYPE_BYTES)
    LogRefusal(view, "document MIME type", document.mimeType.size());
  if (document.cookies.size() > MAX_COOKIE_HEADER_BYTES)
    LogRefusal(view, "cookies", document.cookies.size());
  const auto answer = owner && document.url.size() <= MAX_URL_BYTES &&
                              document.mimeType.size() <= MAX_MIME_TYPE_BYTES &&
                              document.cookies.size() <= MAX_COOKIE_HEADER_BYTES
                          ? owner->OnViewDocumentRequest(view, document)
                          : std::nullopt;
  if (const auto backend = Backend())
    backend->AnswerDocumentRequest(view, request, answer);
}

void CWebViewManager::OnViewResourceRequest(WebViewId view,
                                            WebRequestId request,
                                            const std::string& url)
{
  const auto owner = OwnerOf(view);
  const bool allowed = owner && owner->ResourceUrlWithinBounds(url);
  if (owner && !allowed)
    LogRefusal(view, "resource URL", url.size());
  const auto answer = allowed ? owner->OnViewResourceRequest(view, url) : std::nullopt;
  if (const auto backend = Backend())
    backend->AnswerResourceRequest(view, request, answer);
}

WebKeyTarget CWebViewManager::OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat)
{
  const auto owner = OwnerOf(view);
  return owner ? owner->OnViewKey(view, key, down, repeat) : WebKeyTarget::KODI;
}

void CWebViewManager::OnViewKeyHeld(WebViewId view)
{
  if (const auto owner = OwnerOf(view))
    owner->OnViewKeyHeld(view);
}

std::shared_ptr<IWebBackend> CWebViewManager::Backend() const
{
  std::unique_lock lock(m_critSection);
  return m_backend;
}

std::shared_ptr<IWebViewOwner> CWebViewManager::OwnerOf(WebViewId view) const
{
  std::unique_lock lock(m_critSection);
  const auto it = m_owners.find(view);
  return it != m_owners.end() ? it->second : nullptr;
}

void CWebViewManager::LogRefusal(WebViewId view, const std::string& kind, size_t size)
{
  bool first;
  {
    std::unique_lock lock(m_critSection);
    first = m_owners.contains(view) && m_refusedInputs[view].insert(kind).second;
  }
  if (first)
    CLog::Log(LOGDEBUG, "CWebViewManager: refusing {} of view {}, size {}", kind, view, size);
}

CWebViewManager::ReleasedView CWebViewManager::ReleaseView(WebViewId view)
{
  std::unique_lock lock(m_critSection);
  ReleasedView released;
  const auto owner = m_owners.find(view);
  if (owner == m_owners.end())
    return released;

  released.owner = std::move(owner->second);
  m_owners.erase(owner);
  m_visibleViews.erase(view);
  if (m_shownView == view)
  {
    m_shownView = INVALID_WEB_VIEW;
    released.pageLayer = std::move(m_pageLayer);
    m_pageRect.reset();
  }
  m_refusedInputs.erase(view);
  return released;
}
