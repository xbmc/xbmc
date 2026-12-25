/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "URL.h"
#include "cores/VideoSettings.h"
#include "pvr/guilib/hbbtv/PVRGUIHbbTVKeyPolicy.h"
#include "threads/CriticalSection.h"
#include "utils/Geometry.h"
#include "web/IWebViewOwner.h"
#include "web/WebKeyRouter.h"
#include "web/WebPageGeometry.h"
#include "web/WebTypes.h"

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

class CAction;
class CVariant;

namespace KODI::LANGUAGE
{
class CLanguage;
class CTerritory;
} // namespace KODI::LANGUAGE

namespace PVR
{

/*!
 * An HbbTV application in its web view: the native side of the ORB polyfill bridge.
 *
 * Takes the JSON requests the polyfill sends through window.prompt() and returns the JSON
 * responses. Broadcast related calls are mapped onto Kodi's PVR manager, everything else gets a
 * static default answer. An application without a broadcast, such as one a web app starts in a
 * view of its player, presents no channel, as one that left the broadcast service.
 *
 * Kodi's view settings place the application's page as the picture of its plane. While the page
 * is shown, the broadcast is fitted by its aspect ratio into the rectangle the application gives
 * it, else into the whole page, and mapped through the page's rectangle onto the screen.
 */
class CPVRGUIHbbTVApplication : public KODI::WEB::IWebViewOwner
{
public:
  //! Where the broadcast shows, in screen pixels (empty where Kodi's view settings place it), and
  //! whether its decoders are released.
  using BroadcastPresenter = std::function<void(const CRect& window, bool released)>;

  //! The broadcast as Kodi's player shows it: the view settings and the aspect ratio
  struct BroadcastPicture
  {
    CVideoSettings videoSettings;
    float aspect{1.0f};
  };
  using BroadcastView = std::function<BroadcastPicture()>;

  //! Shows the broadcast through Kodi's player.
  static void PresentBroadcast(const CRect& window, bool released);

  //! The broadcast Kodi's player shows now.
  static BroadcastPicture PlayingBroadcast();

  /*!
   * \param encryptedMedia whether the application's view offers its pages encrypted media
   * \param keySystems the key systems the view's pages are expected to use until its first
   * document reported them, such as those of the previous application
   * \param presentBroadcast nullptr for an application without a broadcast, whose view's owner
   * alone offers it Kodi's video layer
   */
  CPVRGUIHbbTVApplication(std::string url,
                          bool encryptedMedia = true,
                          std::vector<KODI::WEB::WebKeySystem> keySystems = {},
                          BroadcastPresenter presentBroadcast = PresentBroadcast,
                          BroadcastView broadcastView = PlayingBroadcast);

  /*!
   * The setup of the application's view, which the application keeps to. A web app of the
   * application's page, as its own view's setup describes it, overrides the HbbTV User-Agent and
   * the 1280x720 application plane with those it names, withholds encrypted media where it does
   * so, allows software video decoding where it does so, leaves through its uplink, and adds its
   * user scripts after the polyfill, its content filters and its shared content filter lists.
   */
  KODI::WEB::WebViewSetup Setup(const std::string& storageProfile,
                                const KODI::WEB::WebViewSetup& webApp = {});

  //! The key systems the documents of the application's view reported last, if any did.
  std::optional<std::vector<KODI::WEB::WebKeySystem>> ReportedKeySystems() const;

  //! The secret the polyfill's requests carry, made for this application alone; empty where no
  //! random token could be made, which leaves every request refused.
  const std::string& BridgeSecret() const { return m_secret; }

  //! Whether the application asked for the key set the given HbbTV VK_* code belongs to.
  bool AcceptsKey(int virtualKey) const;

  //! Kodi's keyboard dialog is collecting text for the application; keys stay with Kodi.
  bool IsTextInputActive() const;

  //! A field of the application's page that takes text has the focus.
  bool HasTextFocus() const;

  //! Deliver an HbbTV VK_* key to the focused element of the application.
  void SendKey(int virtualKey) const;

  //! Deliver the press or the release of an HbbTV VK_* key to the focused element.
  void SendKeyEvent(int virtualKey, bool down) const;

  //! See CWebViewManager::SendKeyInPlaceOf().
  bool SendKeyInPlaceOf(const KODI::WEB::WebKey& key, bool down, bool keptPress) const;

  //! Offer an action to the application as the key of a remote it stands for, or as pointer
  //! input while its page takes the pointer. True if the application took it.
  bool OnAction(const CAction& action);

  //! Collect text for the focused input field of the application with Kodi's keyboard dialog,
  //! if the application asked for it. Runs on the GUI thread, where the dialog is modal.
  void ShowKeyboard();

  //! Broadcast back to full screen and presented, if the application changed it, at once, as for an
  //! application whose view is gone.
  void ResetBroadcastPresentation();

  /*!
   * The answer to a Configuration method naming the viewer's languages or country.
   *
   * Languages are ISO 639-2/T codes, as the components of the broadcast are, or BCP 47 tags for
   * the methods ending in 47; the country is an ISO 3166-1 alpha-3 code.
   *
   * \return The answer, or a null variant for any other method.
   */
  static CVariant LocaleResult(const std::string& method,
                               const KODI::LANGUAGE::CLanguage& language,
                               const KODI::LANGUAGE::CTerritory& country);

  //! The CURL FetchDocument() opens for the given page URL
  static CURL DocumentUrl(const std::string& url);

  void OnViewCreated(KODI::WEB::WebViewId view) override;
  void OnViewUnavailable(KODI::WEB::WebViewId view, const std::string& reason) override;
  void OnViewClosed(KODI::WEB::WebViewId view) override;
  void OnViewNewDocument(KODI::WEB::WebViewId view, const std::string& url) override;
  std::string OnViewPageRequest(KODI::WEB::WebViewId view, const std::string& body) override;
  void OnViewKeySystems(KODI::WEB::WebViewId view,
                        const std::vector<KODI::WEB::WebKeySystem>& keySystems) override;
  std::optional<KODI::WEB::WebDocument> OnViewDocumentRequest(
      KODI::WEB::WebViewId view, const KODI::WEB::WebDocumentRequest& document) override;
  bool ResourceUrlWithinBounds(const std::string& url) const override;
  std::optional<KODI::WEB::WebResource> OnViewResourceRequest(KODI::WEB::WebViewId view,
                                                              const std::string& url) override;
  KODI::WEB::WebKeyTarget OnViewKey(KODI::WEB::WebViewId view,
                                    const KODI::WEB::WebKey& key,
                                    bool down,
                                    bool repeat) override;
  void OnViewKeyHeld(KODI::WEB::WebViewId view) override;
  std::optional<CRect> OnViewPointerArea(KODI::WEB::WebViewId view) override;
  bool OnViewTakesKeys(KODI::WEB::WebViewId view) override;
  CRect OnViewPageRect(KODI::WEB::WebViewId view) override;
  void OnViewVideoLayer(KODI::WEB::WebViewId view, bool held) override;

private:
  //! The shown application takes pointer and touch input while it takes keys.
  bool TakesPointer() const;
  //! Where Kodi's view settings put the application's plane, in screen pixels
  CRect PageRect(const CVideoSettings& videoSettings);
  // Returns true if the call produced a result (possibly null), false if it is void.
  bool HandleMethod(const std::string& method,
                    const CVariant& params,
                    CVariant& result,
                    bool& known);
  void SetVideoRectangle(float x, float y, float width, float height);
  void SetPresentationSuspended(bool suspended);
  void DeselectService();
  bool SelectServiceAgain(bool present);
  bool ServiceDeselected() const;
  bool HasBroadcast() const { return static_cast<bool>(m_presentBroadcast); }
  void NotifyBroadcastPresenting() const;
  void ApplyBroadcastPresentation();
  void ResetPresentation(bool viewGone);
  void OfferVideoLayer(bool offered) const;
  void RunScript(const std::string& script) const;
  KODI::WEB::WebViewId View() const;
  //! The DVB DRM system IDs of the key systems the pages can use.
  std::vector<std::string> DrmSystemIds() const;

  const std::string m_url;
  const std::string m_secret;
  const BroadcastPresenter m_presentBroadcast;
  const BroadcastView m_broadcastView;
  KODI::WEB::CWebPageGeometry m_pageGeometry;
  mutable CCriticalSection m_critSection;
  bool m_encryptedMedia;
  //! The view's User-Agent is set before its first document reports key systems
  bool m_drmInUserAgent;
  KODI::WEB::WebViewId m_view{KODI::WEB::INVALID_WEB_VIEW};
  std::string m_userAgent;
  //! The origin of the main document the view started last, the origin the player page expects of
  //! the document that embeds it
  std::string m_documentOrigin;
  std::set<KODI::WEB::WebViewId> m_refusedDocumentUrls;
  //! A request without the secret was refused, which is logged once per start
  bool m_refusedWithoutSecret{false};
  //! The plane the application lays out in and addresses the video in, its view's viewport
  float m_planeWidth;
  float m_planeHeight;
  CPVRGUIHbbTVKeyPolicy m_keyPolicy;
  KODI::WEB::CWebKeyRouter m_keyRouter;
  int m_keySet{0};
  // Set while the application replaces itself by another one through createApplication.
  bool m_handover{false};
  bool m_textInputActive{false};
  bool m_shown{false};
  //! The view settings m_pageGeometry was given last
  std::optional<CVideoSettings> m_geometrySettings;
  //! The page's rectangle and the broadcast's aspect ratio the broadcast was placed for last
  CRect m_presentedPage;
  float m_presentedAspect{0.0f};
  //! Where the page is, in screen pixels, as the view manager asked last
  CRect m_pageRect;
  // Broadcast presentation requested by the application.
  CRect m_videoRect; // in the application plane, empty = the whole page
  bool m_presentationSuspended{false};
  // The application's media holds Kodi's video layer, which the broadcast takes back once left.
  bool m_videoLayerHeld{false};
  // The application left the broadcast service (setChannel(null)) and runs without it.
  bool m_serviceDeselected{false};
  std::vector<KODI::WEB::WebKeySystem> m_keySystems;
  bool m_keySystemsReported{false};
};

} // namespace PVR
