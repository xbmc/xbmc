/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"
#include "web/WebInputLimits.h"
#include "web/WebTypes.h"

#include <optional>
#include <string>
#include <vector>

namespace KODI::WEB
{

/*!
 * The feature a view belongs to, such as a web app's player or an HbbTV application. Called on
 * the backend's thread; the answers are given by returning.
 */
class IWebViewOwner
{
public:
  virtual ~IWebViewOwner() = default;

  virtual void OnViewCreated(WebViewId view) {}
  virtual void OnViewUnavailable(WebViewId view, const std::string& reason) {}

  //! The view is gone. No further call is made for it.
  virtual void OnViewClosed(WebViewId view) {}

  //! The page asks to leave; the owner decides whether the view closes.
  virtual void OnViewExit(WebViewId view) {}

  virtual void OnViewNewDocument(WebViewId view, const std::string& url) {}

  virtual std::string OnViewPageRequest(WebViewId view, const std::string& body) { return {}; }

  //! The key systems the view's document can use changed, see
  //! CWebViewManager::GetViewKeySystems().
  virtual void OnViewKeySystems(WebViewId view, const std::vector<WebKeySystem>& keySystems) {}

  //! What the media of the view's page hold changed, see WebMediaState.
  virtual void OnViewMediaState(WebViewId view, const WebMediaState& state) {}

  //! std::nullopt lets the engine load the document itself.
  virtual std::optional<WebDocument> OnViewDocumentRequest(WebViewId view,
                                                           const WebDocumentRequest& document)
  {
    return {};
  }

  virtual std::optional<WebResource> OnViewResourceRequest(WebViewId view, const std::string& url)
  {
    return {};
  }

  //! Whether the owner accepts a resource URL of this size.
  virtual bool ResourceUrlWithinBounds(const std::string& url) const
  {
    return url.size() <= MAX_URL_BYTES;
  }

  virtual WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat)
  {
    return WebKeyTarget::PAGE;
  }

  virtual void OnViewKeyHeld(WebViewId view) {}

  //! The field taking text that has the focus in the view's page changed, what it holds included,
  //! or the user tapped it (WebTextField::activated); nothing once no field has the focus. See
  //! CWebViewManager::GetViewTextField().
  virtual void OnViewTextField(WebViewId view, const std::optional<WebTextField>& field) {}

  /*!
   * \brief Where the page of the shown view takes pointer and touch input now, in Kodi's GUI
   * coordinates; nothing while Kodi takes them. Called on Kodi's render thread, which the owner's
   * other calls may be waiting for, so the answer waits for none of them.
   */
  virtual std::optional<CRect> OnViewPointerArea(WebViewId view) { return {}; }

  /*!
   * \brief Whether the page of the shown view takes the keys now; the view's surface holds the
   * keyboard and text input focus while it does. Called on Kodi's render thread, which the
   * owner's other calls may be waiting for, so the answer waits for none of them.
   */
  virtual bool OnViewTakesKeys(WebViewId view) { return true; }

  /*!
   * \brief Where the page of the shown view is shown now, in screen pixels; empty for the whole
   * screen. Called on Kodi's render thread for every frame, so the answer waits for none of the
   * owner's other calls.
   */
  virtual CRect OnViewPageRect(WebViewId view) { return {}; }

  /*!
   * \brief The video of the view's page goes to Kodi's video layer from now on, or Kodi's own
   * player may use the layer again, see CWebViewManager::OfferVideoLayer().
   */
  virtual void OnViewVideoLayer(WebViewId view, bool held) {}
};

} // namespace KODI::WEB
