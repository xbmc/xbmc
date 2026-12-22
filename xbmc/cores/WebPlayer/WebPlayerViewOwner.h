/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "web/IWebViewOwner.h"
#include "web/WebTypes.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI::WEB
{

//! The web player's part in the events of its view, on the backend's threads
class IWebPlayerView
{
public:
  virtual ~IWebPlayerView() = default;

  virtual void OnViewCreated(WebViewId view) = 0;
  virtual void OnViewEnded(bool error) = 0;
  virtual WebKeyTarget OnViewKey(const WebKey& key, bool down, bool repeat) = 0;
  virtual void OnViewKeyHeld() = 0;
  virtual void OnViewTextField(const std::optional<WebTextField>& field) = 0;
  virtual void OnViewMediaState(const WebMediaState& state) = 0;
};

/*!
 * \brief The owner of the web player's view, which may outlive the player by a call in progress.
 *
 * The player publishes where its page is, where it takes the pointer, and whether its page takes
 * the keys: the view manager asks for them on the render thread, which a call into the player may
 * be waiting for.
 */
class CWebPlayerViewOwner : public IWebViewOwner
{
public:
  /*!
   * \param pages the owner of the view's pages, such as an HbbTV application, which loads them,
   * answers their requests and takes their keys; the player alone where there is none
   */
  explicit CWebPlayerViewOwner(IWebPlayerView& player,
                               std::shared_ptr<IWebViewOwner> pages = nullptr)
    : m_player(&player),
      m_pages(std::move(pages))
  {
  }

  //! No call reaches the player once this returned.
  void Detach();

  void SetPointerArea(const std::optional<CRect>& area);
  void SetPageRect(const CRect& rect);
  void SetTakesKeys(bool takesKeys);

  // implementation of IWebViewOwner
  void OnViewCreated(WebViewId view) override;
  void OnViewUnavailable(WebViewId view, const std::string& reason) override;
  void OnViewClosed(WebViewId view) override;
  void OnViewExit(WebViewId view) override;
  void OnViewNewDocument(WebViewId view, const std::string& url) override;
  std::string OnViewPageRequest(WebViewId view, const std::string& body) override;
  void OnViewKeySystems(WebViewId view, const std::vector<WebKeySystem>& keySystems) override;
  void OnViewMediaState(WebViewId view, const WebMediaState& state) override;
  std::optional<WebDocument> OnViewDocumentRequest(WebViewId view,
                                                   const WebDocumentRequest& document) override;
  std::optional<WebResource> OnViewResourceRequest(WebViewId view, const std::string& url) override;
  bool ResourceUrlWithinBounds(const std::string& url) const override;
  WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat) override;
  void OnViewKeyHeld(WebViewId view) override;
  void OnViewTextField(WebViewId view, const std::optional<WebTextField>& field) override;
  std::optional<CRect> OnViewPointerArea(WebViewId view) override;
  bool OnViewTakesKeys(WebViewId view) override;
  CRect OnViewPageRect(WebViewId view) override;
  void OnViewVideoLayer(WebViewId view, bool held) override;

private:
  CCriticalSection m_critSection;
  //! Keys come on Kodi's GUI thread, which a frame's call into the player may be waiting for.
  CCriticalSection m_keySection;
  IWebPlayerView* m_player;
  const std::shared_ptr<IWebViewOwner> m_pages;
  CCriticalSection m_areaSection;
  std::optional<CRect> m_pointerArea;
  CRect m_pageRect;
  bool m_takesKeys{true};
};

} // namespace KODI::WEB
