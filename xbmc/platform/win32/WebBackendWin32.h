/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/keyboard/interfaces/IKeyboardEventHandler.h"
#include "input/mouse/interfaces/IMouseDriverHandler.h"
#include "utils/Geometry.h"
#include "web/IWebBackend.h"

#include <memory>
#include <optional>
#include <string>

#include <windows.h>

struct XBMC_keysym;

namespace KODI::WEB
{

/*!
 * \brief What the WebView2 backend needs of Kodi. Win32 desktop: the views' parent is a window,
 * which a CoreWindow app (UWP, Xbox) does not have; such a port gives the backend another host.
 */
class IWebBackendWin32Host
{
public:
  virtual ~IWebBackendWin32Host() = default;

  //! Kodi's window, which every view's controller takes its input focus and position from
  virtual HWND GetWindow() const = 0;

  //! The size pages are laid out at, in pixels: Kodi's window's
  virtual CSize GetWindowSize() const = 0;

  //! The folder WebView2 keeps the data of the Kodi profile in use in
  virtual std::wstring GetUserDataFolder() const = 0;

  //! Kodi's keyboard and mouse go to these first from now on, until DetachInput()
  virtual void AttachInput(KEYBOARD::IKeyboardEventHandler& keyboard,
                           MOUSE::IMouseDriverHandler& mouse) = 0;
  virtual void DetachInput(KEYBOARD::IKeyboardEventHandler& keyboard,
                           MOUSE::IMouseDriverHandler& mouse) = 0;

  //! Where Kodi's pointer is, in Kodi's GUI coordinates
  virtual CPoint GetMousePosition() const = 0;

  //! Act on a key the backend took and the page did not want, as if the backend had not seen it
  virtual void PassKeyToKodi(const XBMC_keysym& keysym) = 0;
};

class CWebBackendWin32State;

/*!
 * \brief Web views in Microsoft Edge WebView2, hosted as DirectComposition visuals: a shown view's
 * page goes into the container visual of the window system's page layer. Kodi keeps the input
 * focus; keys reach the page through the DevTools protocol, the pointer through the composition
 * controller. WebView2 runs on a single-threaded apartment of the backend's own.
 */
class CWebBackendWin32 : public IWebBackend,
                         public KEYBOARD::IKeyboardEventHandler,
                         public MOUSE::IMouseDriverHandler
{
public:
  explicit CWebBackendWin32(std::unique_ptr<IWebBackendWin32Host> host);
  ~CWebBackendWin32() override;

  //! Whether a WebView2 runtime is installed, as the loader beside Kodi's executable finds it
  static bool IsRuntimeInstalled();

  bool Start(IWebBackendObserver& observer) override;
  void Stop() override;
  bool HasCapability(WebCapability capability) const override;
  std::vector<WebKeySystem> GetPlatformKeySystems() const override;
  WINDOWING::PageSource GetPageSource() const override;
  std::string GetEngineProduct() const override;
  void PrepareEngine(CEvent* cancel) override;
  void AwaitEngine(CEvent& cancel) override;
  void StopEngine() override;
  void OpenView(WebViewId view, const WebViewSetup& setup) override;
  void CloseView(WebViewId view) override;
  void SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer) override;
  void SetViewPointerArea(WebViewId view, const std::optional<CRect>& area) override;
  void SetViewPageRect(WebViewId view, const CRect& screenPixels) override;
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

  // KEYBOARD::IKeyboardEventHandler
  bool OnKeyboardEvent(const XBMC_keysym& keysym, const CKey& key, bool pressed) override;

  // MOUSE::IMouseDriverHandler
  bool OnPosition(int x, int y) override;
  bool OnButtonPress(MOUSE::BUTTON_ID button) override;
  void OnButtonRelease(MOUSE::BUTTON_ID button) override;

private:
  std::shared_ptr<CWebBackendWin32State> m_state;
};

} // namespace KODI::WEB
