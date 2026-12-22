/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/IWebBackend.h"

#include <memory>
#include <optional>
#include <string>

#ifdef __OBJC__
@class NSEvent;
#else
struct NSEvent;
#endif

namespace KODI::WEB
{
class CWebBackendOSXState;

/*!
 * Web views in WKWebView. Each view is shown in a transparent child window above Kodi's window,
 * with Kodi's GUI in the top layer above the view. The engine is used on the main thread.
 */
class CWebBackendOSX : public IWebBackend
{
public:
  CWebBackendOSX();
  ~CWebBackendOSX() override;

  //! A key event of Kodi's window, offered to the view opened last. True if the view took it.
  static bool HandleKeyEvent(NSEvent* event);

  bool Start(IWebBackendObserver& observer) override;
  void Stop() override;
  bool HasCapability(WebCapability capability) const override;
  WINDOWING::PageSource GetPageSource() const override;
  std::string GetEngineProduct() const override;
  void PrepareEngine(CEvent* cancel) override;
  void AwaitEngine(CEvent& cancel) override {}
  void OpenView(WebViewId view, const WebViewSetup& setup) override;
  void CloseView(WebViewId view) override;
  void SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer) override;
  void SetViewPointerArea(WebViewId view, const std::optional<CRect>& area) override;
  bool GetViewSize(WebViewId view, float& width, float& height) const override;
  void LoadUrl(WebViewId view, const std::string& url) override;
  void Navigate(WebViewId view, WebNavigation navigation) override;
  void RunScript(WebViewId view, const std::string& script) override;
  void SendKey(WebViewId view, WebRemoteKey key, bool down) override;
  void AnswerPageRequest(WebViewId view, WebRequestId request, const std::string& answer) override;
  void AnswerDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebDocument>& document) override;
  void AnswerResourceRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebResource>& resource) override;
  void ClearStorage(const std::string& profile) override;
  void SetContentFilterList(const std::string& name, const std::string& file) override;
  void SetCdmDirectory(const std::string& directory) override {}
  void SetViewVideoLayer(WebViewId view, bool granted) override {}

private:
  std::shared_ptr<CWebBackendOSXState> m_state;
};

} // namespace KODI::WEB
