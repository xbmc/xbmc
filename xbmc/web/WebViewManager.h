/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/IApplicationComponent.h"
#include "guilib/DispResource.h"
#include "settings/lib/ISettingCallback.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "utils/Geometry.h"
#include "web/IWebBackend.h"
#include "web/IWebPageVideo.h"
#include "windowing/PageLayer.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ADDON
{
struct AddonEvent;
}

namespace KODI::WEB
{
class CContentFilterLists;
class IWebViewOwner;
enum class ContentFilterListState;
struct ContentFilterListProgress;

/*!
 * The page layers views are shown in, those of the window system Kodi runs on unless a test brings
 * its own, see CWinSystemBase::GetPageLayerCaps() and CWinSystemBase::CreatePageLayer().
 */
class IWebPageLayers
{
public:
  virtual ~IWebPageLayers() = default;

  virtual WINDOWING::PageLayerCaps GetCaps() const = 0;

  //! May wait for Kodi's render thread, so the view manager calls it within none of its sections.
  virtual std::shared_ptr<WINDOWING::IPageLayer> Create(const WINDOWING::PageSource& source) = 0;

  //! What shows a page's video on Kodi's video layer, where the caps say pageVideoOnVideoLayer;
  //! nullptr elsewhere.
  virtual std::shared_ptr<IWebPageVideo> CreatePageVideo() = 0;
};

/*!
 * Kodi's side of the web view layer: holds the backend of the platform and hands each view's
 * events to the feature that owns the view.
 */
class CWebViewManager : public IApplicationComponent,
                        private IWebBackendObserver,
                        private IRenderLoop,
                        private ISettingCallback
{
public:
  CWebViewManager();

  //! \param countActivity counts input a page takes as activity of the user, in place of Kodi's
  //! idle and screensaver timers
  explicit CWebViewManager(std::function<void()> countActivity);

  ~CWebViewManager() override;

  //! Start the backend of this build, if it has one.
  void Start();

  //! Start with the given backend, whose views are shown in the window system's page layers.
  bool Start(std::unique_ptr<IWebBackend> backend);

  bool Start(std::unique_ptr<IWebBackend> backend, std::shared_ptr<IWebPageLayers> pageLayers);

  //! Stop the backend. Owners of views still open get OnViewClosed().
  void Stop();

  bool HasBackend() const;
  bool HasCapability(WebCapability capability) const;

  //! The page layers take what the backend hands over for a page, so that views open.
  bool CanShowViews() const;

  //! See IWebBackend::GetEngineProduct(); empty without a backend.
  std::string GetEngineProduct() const;

  //! See IWebBackend::GetOwnedSchemeUrl(); empty without a backend.
  std::string GetOwnedSchemeUrl(const std::string& scheme, const std::string& path) const;

  //! See IWebBackend::PrepareEngine(); without a backend, the backend Start() registers next
  //! gets it, without a wait.
  void PrepareEngine(CEvent* cancel);

  //! See IWebBackend::AwaitEngine(); at once without a backend.
  void AwaitEngine(CEvent& cancel);

  /*!
   * \brief Open a view. Its shared content filter lists that state no expiry are checked against
   * the server again, see CContentFilterLists::Revalidate(). Every document of its main frame
   * reports the key systems it can use, see GetViewKeySystems(), and every document of every
   * frame the field of it taking text that has the focus, see GetViewTextField().
   * \param setup the view's configuration, applied before it loads anything
   * \param owner gets the view's events until OnViewClosed()
   * \return the view, INVALID_WEB_VIEW without a backend or where CanShowViews() is false
   */
  WebViewId OpenView(const WebViewSetup& setup, const std::shared_ptr<IWebViewOwner>& owner);

  //! Close the view. Its owner gets no further call for it once this returned, apart from one
  //! already in progress on the backend's thread.
  void CloseView(WebViewId view);

  //! The view was opened and is neither closed nor unavailable.
  bool IsViewOpen(WebViewId view) const;

  /*!
   * \brief Show or hide the view. The view made visible last, while it is visible, is the shown
   * view: its page goes into a page layer made for it, which the backend gets until the view hides
   * or another view is shown.
   */
  void SetViewVisible(WebViewId view, bool visible);

  //! The view made visible last, while it is visible; INVALID_WEB_VIEW where none is.
  WebViewId GetShownView() const;

  //! Called by the window system once it lost the page layers it made, as Windows loses them with
  //! its Direct3D device: the shown view is hidden and shown again, in a new page layer.
  void OnPageLayersLost();

  //! Move the page layer of the shown view to where its owner says the page is; done for every
  //! frame Kodi renders.
  void PlacePageLayer();

  bool GetViewSize(WebViewId view, float& width, float& height) const;
  void LoadUrl(WebViewId view, const std::string& url);
  void Navigate(WebViewId view, WebNavigation navigation);

  //! Where the view's main frame is, as the backend reported; empty until it did.
  WebNavigationState GetViewNavigation(WebViewId view) const;

  void RunScript(WebViewId view, const std::string& script);
  void SendKey(WebViewId view, WebRemoteKey key, bool down);

  //! Send an event of the remote's OK, which pages know as Enter, as Enter; false for other keys.
  bool SendKeyInPlaceOf(WebViewId view, const WebKey& key, bool down, bool keptPress);

  //! Ask the engine to pause or resume the media of the view's page, see
  //! IWebBackend::SetViewMediaPaused(); false without a backend.
  bool SetViewMediaPaused(WebViewId view, bool paused);

  //! Tell the backend where the pages of the shown views take pointer and touch input, as their
  //! owners say; done for every frame Kodi renders.
  void UpdatePointerAreas();

  //! Tell the backend whether the page of the shown view takes the keys, as its owner says; done
  //! for every frame Kodi renders.
  void UpdateTakesKeys();

  //! What the pages of the shown views play: the media of those of them that play, combined. A
  //! page that plays is the user's activity as Kodi's own playback is.
  WebMediaState GetPlayingMedia() const;

  //! The key systems the view's last document reported it can use, as the page sees them, before
  //! any script of the page or of Kodi's ran; none until it reported.
  std::vector<WebKeySystem> GetViewKeySystems(WebViewId view) const;

  //! The key systems the engine offers, whatever a view's encrypted media; a view reports its
  //! own with GetViewKeySystems()
  std::vector<WebKeySystem> GetEngineKeySystems() const;

  //! A field taking text has the focus in the view's page, as its frame reported last; no field
  //! has it in a new document of the main frame until a frame reports one.
  bool HasViewTextFocus(WebViewId view) const;

  //! The field taking text that has the focus in the view's page, see HasViewTextFocus(); its
  //! owner hears of every change with IWebViewOwner::OnViewTextField().
  std::optional<WebTextField> GetViewTextField(WebViewId view) const;

  //! See IWebBackend::EnterText().
  void EnterText(WebViewId view, const std::string& text);

  //! See IWebBackend::KeepTextFieldAbove().
  void KeepTextFieldAbove(WebViewId view, float coveredTop);

  /*!
   * \brief The owner offers Kodi's video layer to the video of the view's page, or takes the offer
   * back. The player's view, see SetPlayerView(), once the backend created it, is granted the layer
   * as long as its owner offers it, shown or not; else the view shown last, while it is shown, as
   * long as its owner offers it;
   * the layer is withdrawn otherwise, see IWebBackend::SetViewVideoLayer(). The page video
   * of the window system shows the frames of the granted view (IWebPageLayers::CreatePageVideo()),
   * whichever feature owns it. The owner hears with IWebViewOwner::OnViewVideoLayer() when the
   * page's video goes to the layer, and when Kodi's own player may use the layer again once the
   * grant was withdrawn. An owner offers the layer only while Kodi's own playback leaves it free:
   * the web player while it plays, an HbbTV application while Kodi's player has released the
   * channel's decoders.
   */
  void OfferVideoLayer(WebViewId view, bool offered);

  //! The view whose page Kodi's active player plays; INVALID_WEB_VIEW for none. Forgotten when the
  //! view goes.
  void SetPlayerView(WebViewId view);

  //! How the video of the view's page reaches the screen now.
  WebMediaPath GetViewMediaPath(WebViewId view) const;

  //! The pictures of the view's page video on Kodi's video layer; none while it shows none.
  std::optional<WebVideoPicture> GetViewVideoPicture(WebViewId view) const;

  //! Show the page video on Kodi's video layer, and let go of the layer after a withdrawal; done
  //! for every frame Kodi renders.
  void UpdatePageVideo();

  //! Hand the backend the Widevine CDM installed now, see IWebBackend::SetCdmDirectory(), which may
  //! wait for the engine to end; done when the backend starts, before it is known whether the
  //! engine takes the CDM from Kodi.
  void UpdateCdm();

  //! The backend was handed the Widevine CDM installed now, or takes none from Kodi.
  bool IsCdmCurrent() const;

  //! Discard the data of a storage profile, see IWebBackend::ClearStorage(). The backend is asked
  //! once none of the profile's views is open; views of the profile opened meanwhile open once it
  //! reported the data gone. The request is kept in Kodi's profile until then, so one made while
  //! no backend runs, or one that a stop of the backend cut short, is made again at the next start.
  void ClearStorage(const std::string& profile);

  //! ClearStorage() for every storage profile a view was opened with whose name starts with
  //! \p prefix, such as the profiles of one feature.
  void ClearStorageStartingWith(std::string_view prefix);

  //! Keep the shared content filter lists up to date that views are to name in
  //! WebViewSetup::contentFilterLists, and hand them to the backend; any thread, also before the
  //! backend started, which then gets them. A list whose fetch failed is fetched again.
  void WantContentFilterLists(const std::vector<std::string>& names);

  ContentFilterListState GetContentFilterListState(const std::string& name) const;
  ContentFilterListProgress GetContentFilterListProgress(const std::string& name) const;

  //! Set whenever the state of a shared content filter list changes.
  CEvent& ContentFilterListsChanged() { return m_contentFilterListsChanged; }

private:
  void OnEngineAbilities(const WebEngineAbilities& abilities) override;
  void OnEngineReady() override {}
  void OnViewVideo(WebViewId, const std::string&) override {}
  void OnEngineStale() override;
  void OnViewCreated(WebViewId view) override;
  void OnViewUnavailable(WebViewId view, const std::string& reason) override;
  void OnViewClosed(WebViewId view) override;
  void OnViewExit(WebViewId view) override;
  void OnViewNewDocument(WebViewId view, const std::string& url) override;
  void OnViewUrl(WebViewId view, const std::string& url) override;
  void OnViewTitle(WebViewId view, const std::string& title) override;
  void OnViewHistory(WebViewId view, bool canGoBack, bool canGoForward) override;
  void OnViewPageRequest(WebViewId view, WebRequestId request, const std::string& body) override;
  void OnViewDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const WebDocumentRequest& document) override;
  void OnViewResourceRequest(WebViewId view, WebRequestId request, const std::string& url) override;
  WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat) override;
  void OnViewKeyHeld(WebViewId view) override;
  void OnViewInput(WebViewId view) override;
  void OnViewMediaState(WebViewId view, const WebMediaState& state) override;
  void OnStorageCleared(const std::string& profile) override;
  void OnContentFilterListPrepared(const std::string& name, bool prepared) override;
  void OnContentFilterListCompiling(const std::string& name,
                                    uint64_t done,
                                    uint64_t total) override;
  void OnViewVideoLayer(WebViewId view, bool held) override;
  void OnViewVideoFrame(WebViewId view, CVideoBuffer* frame, const WebVideoFormat& format) override;
  void OnViewVideoRect(WebViewId view, const CRect& rect) override;
  void OnViewVideoClear(WebViewId view) override;

  void StartContentFilterLists();
  //! The backend and its content filter lists, once an engine is active
  void StartBackend();
  //! The fill and the start of the backend, where one does not run and web is enabled
  void StartEngine();
  void UpdateVideoLayer();
  void StopStaleEngine();
  void OnAddonEvent(const ADDON::AddonEvent& event);

  // implementation of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  // implementation of IRenderLoop
  void FrameMove() override
  {
    PlacePageLayer();
    UpdatePageVideo();
    UpdatePointerAreas();
    UpdateTakesKeys();
  }

  struct ReleasedView
  {
    std::shared_ptr<IWebViewOwner> owner;
    bool opened{false}; //!< the backend was asked to open it
    std::string profileToClear; //!< the view was the last one keeping this profile's clear back
    std::shared_ptr<WINDOWING::IPageLayer> pageLayer; //!< the view was shown in it
  };

  std::shared_ptr<WINDOWING::IPageLayer> ChangeShownView(
      IWebBackend& backend,
      WebViewId view,
      bool visible,
      const std::shared_ptr<WINDOWING::IPageLayer>& layer);

  //! A page video whose grant was withdrawn, until it left Kodi's video layer
  struct LeavingVideo
  {
    WebViewId view{INVALID_WEB_VIEW};
    std::shared_ptr<IWebPageVideo> video;
    bool held{false}; //!< the owner heard that the view's video goes to the layer
  };

  std::shared_ptr<IWebBackend> Backend() const;
  std::shared_ptr<IWebViewOwner> OwnerOf(WebViewId view) const;
  std::shared_ptr<IWebPageVideo> PageVideoOf(WebViewId view) const;
  void TakeKeySystems(WebViewId view, const std::vector<WebKeySystem>& keySystems);
  void TakeTextField(WebViewId view, std::optional<WebTextField> field);
  void LogRefusal(WebViewId view, const std::string& kind, size_t size);
  ReleasedView ReleaseView(WebViewId view);
  std::vector<std::pair<WebViewId, WebViewSetup>> TakeHeldViews(
      const std::function<bool(const WebViewSetup&)>& released);
  bool IsProfileOpen(const std::string& profile) const;
  void ClearReleasedProfile(const std::string& profile);

  const std::function<void()> m_countActivity;
  mutable CCriticalSection m_critSection;
  std::shared_ptr<IWebBackend> m_backend;
  std::shared_ptr<IWebPageLayers> m_pageLayers;
  std::map<WebViewId, std::shared_ptr<IWebViewOwner>> m_owners;
  //! Storage profiles of the views the backend was asked to open.
  std::map<WebViewId, std::string> m_viewProfiles;
  //! Views opened while the data of their storage profile is being discarded, or while a stale
  //! engine ends.
  std::map<WebViewId, WebViewSetup> m_heldViews;
  std::set<std::string> m_profilesWaiting; //!< to clear once their views are closed
  std::set<std::string> m_profilesClearing; //!< the backend is clearing them
  WebViewId m_lastView{INVALID_WEB_VIEW};
  std::set<WebViewId> m_visibleViews;
  //! The view made visible last, while it is visible
  WebViewId m_shownView{INVALID_WEB_VIEW};
  //! Orders the changes of the shown view, whose layer is handed to the backend outside m_critSection
  CCriticalSection m_shownViewSection;
  //! The page layer of the shown view
  std::shared_ptr<WINDOWING::IPageLayer> m_pageLayer;
  //! Where m_pageLayer was placed last, on the render thread
  std::optional<CRect> m_pageRect;
  std::set<WebViewId> m_videoLayerOffers;
  WebViewId m_playerView{INVALID_WEB_VIEW};
  //! The view whose page's video goes to the video layer, as the backend reported
  WebViewId m_videoLayerView{INVALID_WEB_VIEW};
  //! Orders the grants of the video layer, which are made outside m_critSection
  CCriticalSection m_videoLayerSection;
  WebViewId m_videoLayerGrant{INVALID_WEB_VIEW};
  //! The page video of m_videoLayerGrant and those still leaving the layer; never called into
  //! within the section
  mutable CCriticalSection m_pageVideoSection;
  std::shared_ptr<IWebPageVideo> m_pageVideo;
  WebViewId m_pageVideoView{INVALID_WEB_VIEW};
  std::vector<LeavingVideo> m_leavingVideos;
  std::set<WebViewId> m_createdViews;
  //! The running engine started with settings changed since, see OnEngineStale()
  bool m_engineStale{false};
  //! StopStaleEngine() is ending the engine
  bool m_engineStopping{false};
  //! A PrepareEngine() asked without a backend; the backend Start() registers next gets it
  bool m_prepareEngine{false};
  //! Areas the backend was told, on the render thread only
  std::map<WebViewId, CRect> m_pointerAreas;
  //! Whether the page takes the keys, as told to the backend; an absent view takes them by default
  std::map<WebViewId, bool> m_takesKeys;
  std::map<WebViewId, WebMediaState> m_mediaStates;
  std::map<WebViewId, std::vector<WebKeySystem>> m_keySystems;
  //! The key systems the probe reports the engine offers, see GetEngineKeySystems()
  std::vector<WebKeySystem> m_engineKeySystems;
  //! The key systems a view reports without a page report: the platform's key systems, or none
  //! where the view's encrypted media is withheld, see IWebBackend::GetPlatformKeySystems()
  std::map<WebViewId, std::vector<WebKeySystem>> m_platformKeySystems;
  //! The secret the key systems probe of a view reports with, see KeySystemsProbeScript()
  std::map<WebViewId, std::string> m_keySystemsSecrets;
  std::map<WebViewId, WebNavigationState> m_navigation;
  std::map<WebViewId, WebTextField> m_textFields;
  std::map<WebViewId, std::set<std::string>> m_refusedInputs;
  //! Views whose owner takes page requests, see WebViewSetup::pageRequestPrompt
  std::set<WebViewId> m_ownerPageRequests;
  //! The CDM the backend was handed last, see WidevineCdmIn()
  std::string m_handedCdm;
  std::unique_ptr<CContentFilterLists> m_contentFilterLists;
  std::set<std::string> m_wantedContentFilterLists;
  CEvent m_contentFilterListsChanged;
  bool m_addonEvents{false};
};

} // namespace KODI::WEB
