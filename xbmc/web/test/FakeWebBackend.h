/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "filesystem/File.h"
#include "web/IWebBackend.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace KODI::WEB
{

//! CWebViewManager keeps the storage profiles views used and those to clear in Kodi's profile,
//! which outlives a test.
inline void ForgetStorageProfiles()
{
  XFILE::CFile::Delete("special://profile/webprofiles.txt");
  XFILE::CFile::Delete("special://profile/webprofiles-to-clear.txt");
}

//! The secret of the key systems probe, the last string of the first script CWebViewManager gives
//! a view.
inline std::string KeySystemsSecretOf(const WebViewSetup& opened)
{
  if (opened.documentStartScripts.empty())
    return {};
  const std::string& probe = opened.documentStartScripts.front().source;
  const size_t end = probe.rfind('"');
  if (end == std::string::npos || end == 0)
    return {};
  const size_t start = probe.rfind('"', end - 1);
  return start == std::string::npos ? std::string() : probe.substr(start + 1, end - start - 1);
}

inline std::string KeySystemsReport(const WebViewSetup& opened, const std::string& entries)
{
  return "kodi-key-systems:" + KeySystemsSecretOf(opened) + ":" + entries;
}

//! A backend that records the calls it gets and creates every view at once.
class CFakeWebBackend : public IWebBackend
{
public:
  bool Start(IWebBackendObserver& observer) override
  {
    ++*m_starts;
    m_observer = &observer;
    return true;
  }
  void Stop() override {}
  bool HasCapability(WebCapability capability) const override
  {
    return m_capabilities.contains(capability);
  }
  std::vector<WebKeySystem> GetPlatformKeySystems() const override { return m_platformKeySystems; }
  WINDOWING::PageSource GetPageSource() const override { return m_pageSource; }
  std::string GetEngineProduct() const override { return "FakeWebKit/1.0"; }
  std::string GetOwnedSchemeUrl(const std::string& scheme, const std::string& path) const override
  {
    if (m_ownedSchemeOrigin.empty())
      return IWebBackend::GetOwnedSchemeUrl(scheme, path);
    return m_ownedSchemeOrigin + "/" + scheme + "/" + path;
  }
  void PrepareEngine(CEvent* cancel) override
  {
    ++*m_enginesPrepared;
    *m_preparedAtOnce = cancel == nullptr;
  }
  void StopEngine() override { ++m_enginesStopped; }
  void AwaitEngine(CEvent& cancel) override { ++m_engineAwaited; }
  void OpenView(WebViewId view, const WebViewSetup& setup) override
  {
    m_opened[view] = setup;
    if (m_createViews)
      m_observer->OnViewCreated(view);
  }
  void CloseView(WebViewId view) override { m_closed.push_back(view); }
  void SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer) override
  {
    m_visible[view] = layer != nullptr;
    m_layers[view] = std::move(layer);
  }
  void SetViewPointerArea(WebViewId view, const std::optional<CRect>& area) override
  {
    m_pointerAreas.emplace_back(view, area);
  }
  void SetViewTakesKeys(WebViewId view, bool takesKeys) override
  {
    m_takesKeys.emplace_back(view, takesKeys);
  }
  void SetViewPageRect(WebViewId view, const CRect& screenPixels) override
  {
    m_pageRects.emplace_back(view, screenPixels);
  }
  bool GetViewSize(WebViewId view, float& width, float& height) const override
  {
    width = 1920.0f;
    height = 1080.0f;
    return m_opened.contains(view);
  }
  void LoadUrl(WebViewId view, const std::string& url) override { m_urls.emplace_back(view, url); }
  void Navigate(WebViewId view, WebNavigation navigation) override
  {
    m_navigations.emplace_back(view, navigation);
  }
  void RunScript(WebViewId view, const std::string& script) override
  {
    m_scripts.emplace_back(view, script);
  }
  void SendKey(WebViewId view, WebRemoteKey key, bool down) override
  {
    m_keys.emplace_back(view, key, down);
  }
  bool SetViewMediaPaused(WebViewId view, bool paused) override
  {
    if (!m_pausesMedia)
      return IWebBackend::SetViewMediaPaused(view, paused);
    m_mediaPauses.emplace_back(view, paused);
    return true;
  }
  void AnswerPageRequest(WebViewId view, WebRequestId request, const std::string& answer) override
  {
    m_pageAnswers[request] = answer;
  }
  void AnswerDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebDocument>& document) override
  {
    m_documentAnswers[request] = document;
  }
  void AnswerResourceRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebResource>& resource) override
  {
    m_resourceAnswers[request] = resource;
  }
  //! Answered by the test with OnStorageCleared()
  void ClearStorage(const std::string& profile) override { m_cleared.push_back(profile); }
  void ResumeStorageClears() override { ++m_clearsResumed; }
  void SetContentFilterList(const std::string& name, const std::string& file) override
  {
    m_filterLists[name] = file;
  }
  void SetCdmDirectory(const std::string& directory) override
  {
    m_cdmDirectories.push_back(directory);
  }
  //! Answered by the test with OnViewVideoLayer()
  void SetViewVideoLayer(WebViewId view, bool granted) override
  {
    m_videoLayerGrants.emplace_back(view, granted);
    if (m_onVideoLayerGrant)
      m_onVideoLayerGrant(view, granted);
  }

  std::set<WebCapability> m_capabilities;
  std::vector<WebKeySystem> m_platformKeySystems;
  WINDOWING::PageSource m_pageSource{{}, {WINDOWING::PageBufferKind::DMA_BUF}};
  //! the secure origin the backend serves owned schemes at, none if empty
  std::string m_ownedSchemeOrigin;
  std::shared_ptr<int> m_starts{std::make_shared<int>(0)};
  std::shared_ptr<int> m_enginesPrepared{std::make_shared<int>(0)};
  //! Whether the last PrepareEngine() call had a null cancel
  std::shared_ptr<bool> m_preparedAtOnce{std::make_shared<bool>(false)};
  int m_enginesStopped{0};
  bool m_createViews{false};
  IWebBackendObserver* m_observer{nullptr};
  std::map<WebViewId, WebViewSetup> m_opened;
  std::vector<WebViewId> m_closed;
  std::map<WebViewId, bool> m_visible;
  //! The page layer each view is shown in, nullptr while hidden
  std::map<WebViewId, std::shared_ptr<WINDOWING::IPageLayer>> m_layers;
  std::vector<std::pair<WebViewId, std::optional<CRect>>> m_pointerAreas;
  std::vector<std::pair<WebViewId, bool>> m_takesKeys;
  std::vector<std::pair<WebViewId, CRect>> m_pageRects;
  std::vector<std::pair<WebViewId, std::string>> m_urls;
  std::vector<std::pair<WebViewId, WebNavigation>> m_navigations;
  std::vector<std::pair<WebViewId, std::string>> m_scripts;
  std::vector<std::tuple<WebViewId, WebRemoteKey, bool>> m_keys;
  //! the engine takes requests to pause or resume a page's media, which it records
  bool m_pausesMedia{false};
  std::vector<std::pair<WebViewId, bool>> m_mediaPauses;
  std::map<WebRequestId, std::string> m_pageAnswers;
  std::map<WebRequestId, std::optional<WebDocument>> m_documentAnswers;
  std::map<WebRequestId, std::optional<WebResource>> m_resourceAnswers;
  std::vector<std::string> m_cleared;
  int m_clearsResumed{0};
  std::map<std::string, std::string> m_filterLists;
  std::vector<std::string> m_cdmDirectories;
  std::vector<std::pair<WebViewId, bool>> m_videoLayerGrants;
  //! Told of every grant as it is made, in the order of the other calls of the test
  std::function<void(WebViewId view, bool granted)> m_onVideoLayerGrant;
  unsigned int m_engineAwaited{0};
};

} // namespace KODI::WEB
