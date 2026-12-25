/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Digest.h"
#include "utils/Geometry.h"
#include "web/WebTextFocus.h"
#include "web/WebTypes.h"
#include "windowing/PageLayer.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class CEvent;
class CVideoBuffer;

namespace KODI::WEB
{
struct ContentLoad;

class IWebEngineTransport;

/*!
 * What a backend reports to Kodi, from any of its threads. A request may be answered from inside
 * the call, which may block on the answer, so a backend makes it on a thread that may block. A
 * backend accepts calls of IWebBackend made from inside these calls.
 */
class IWebBackendObserver
{
public:
  virtual ~IWebBackendObserver() = default;

  //! The engine started and tells what it can do, before it is ready for views.
  virtual void OnEngineAbilities(const WebEngineAbilities& abilities) = 0;
  //! The engine can take views now.
  virtual void OnEngineReady() = 0;
  //! The engine chose or replaced a view's opaque video identifier.
  virtual void OnViewVideo(WebViewId view, const std::string& videoId) = 0;

  //! The running engine started with settings of Kodi's that changed since, such as the render
  //! method that decides about Kodi's video layer; see IWebBackend::StopEngine().
  virtual void OnEngineStale() = 0;

  virtual void OnViewCreated(WebViewId view) = 0;
  virtual void OnViewUnavailable(WebViewId view, const std::string& reason) = 0;

  //! The view is gone, closed by Kodi or on the engine's own account.
  virtual void OnViewClosed(WebViewId view) = 0;

  //! The page of the view's main frame called window.close(), which asks to leave; a backend
  //! may report it more than once, and the owner takes a repeat as the same request. The view
  //! stays open.
  virtual void OnViewExit(WebViewId view) = 0;

  //! A new document started in the view's main frame.
  virtual void OnViewNewDocument(WebViewId view, const std::string& url) = 0;

  //! The address of the view's main frame changed, also within its document.
  virtual void OnViewUrl(WebViewId view, const std::string& url) = 0;

  //! The title of the document of the view's main frame changed.
  virtual void OnViewTitle(WebViewId view, const std::string& title) = 0;

  //! Whether the view can go back or forward in its history changed, see IWebBackend::Navigate().
  virtual void OnViewHistory(WebViewId view, bool canGoBack, bool canGoForward) = 0;

  //! The page sent a request, see WebViewSetup::pageRequestPrompt. Answered with
  //! IWebBackend::AnswerPageRequest(), from inside this call or later.
  virtual void OnViewPageRequest(WebViewId view, WebRequestId request, const std::string& body) = 0;

  //! See WebViewSetup::documentRequests. Answered with IWebBackend::AnswerDocumentRequest().
  virtual void OnViewDocumentRequest(WebViewId view,
                                     WebRequestId request,
                                     const WebDocumentRequest& document) = 0;

  //! See WebViewSetup::ownedSchemes. Answered with IWebBackend::AnswerResourceRequest().
  virtual void OnViewResourceRequest(WebViewId view,
                                     WebRequestId request,
                                     const std::string& url) = 0;

  //! A key event the view got before Kodi did.
  virtual WebKeyTarget OnViewKey(WebViewId view, const WebKey& key, bool down, bool repeat) = 0;

  //! The key kept for WebKeyTarget::HOLD is still down after KODI::KEYBOARD::KEY_HOLD_TRESHOLD.
  virtual void OnViewKeyHeld(WebViewId view) = 0;

  //! The page of the view took input of the user that Kodi does not get, such as a touch.
  virtual void OnViewInput(WebViewId view) = 0;

  //! The media of the view's page started, paused, ended or changed, see WebMediaState.
  virtual void OnViewMediaState(WebViewId view, const WebMediaState& state) = 0;

  //! The storage of the profile is discarded, see IWebBackend::ClearStorage().
  virtual void OnStorageCleared(const std::string& profile) = 0;

  //! The backend prepared the rules of a shared content filter list, or cannot, see
  //! IWebBackend::SetContentFilterList(). Where it cannot, views keep the rules it prepared last.
  virtual void OnContentFilterListPrepared(const std::string& name, bool prepared) = 0;

  //! How far the engine has compiled the rules of a shared content filter list, in units of work
  //! it counts; from an engine that reports it.
  virtual void OnContentFilterListCompiling(const std::string& name,
                                            uint64_t done,
                                            uint64_t total) = 0;

  //! Whether the content rules of the view block a load, for an engine that applies none itself
  //! (WebEngineAbilities::contentRules); \p hiddenStyle takes the style sheet that hides the
  //! elements of a document it loads. Answered from inside the call.
  virtual bool OnViewContentCheck(WebViewId view, const ContentLoad& load, std::string& hiddenStyle)
  {
    return false;
  }

  //! The video of the view's page goes to Kodi's video layer from now on, or no longer does, see
  //! IWebBackend::SetViewVideoLayer().
  virtual void OnViewVideoLayer(WebViewId view, bool held) = 0;

  /*!
   * \brief A frame of the video of the view's page is due on Kodi's video layer, which the view
   * holds.
   * \param frame passed with a reference the observer releases
   */
  virtual void OnViewVideoFrame(WebViewId view,
                                CVideoBuffer* frame,
                                const WebVideoFormat& format) = 0;

  //! Where on the view the video of its page shows, in the view's pixels, with the page's
  //! object-fit applied; an empty rectangle leaves the placement to Kodi.
  virtual void OnViewVideoRect(WebViewId view, const CRect& rect) = 0;

  //! The video of the view's page ended, and nothing shows until its next frame.
  virtual void OnViewVideoClear(WebViewId view) = 0;
};

/*!
 * A web engine on one platform, as Kodi uses it. Methods may be called on any thread.
 */
class IWebBackend
{
public:
  virtual ~IWebBackend() = default;

  //! Kodi calls the observer from now on until Stop() returned.
  virtual bool Start(IWebBackendObserver& observer) = 0;

  //! Returns once the engine ended and no observer call is made any more.
  virtual void Stop() = 0;

  virtual bool HasCapability(WebCapability capability) const = 0;

  /*!
   * \brief The key systems every document of the engine can use, for an engine that must not be
   * asked from a page: asking WebView2 for PlayReady makes it refuse PlayReady to every later
   * document of its browser process. Empty, as by default, to ask each document at its start, see
   * KeySystemsProbeScript().
   */
  virtual std::vector<WebKeySystem> GetPlatformKeySystems() const { return {}; }

  //! What the backend hands a page layer for the page of a view: a native view of the platform,
  //! or buffers with the page's pictures.
  virtual WINDOWING::PageSource GetPageSource() const = 0;

  //! The engine's product token for a User-Agent, such as "AppleWebKit/605.1.15 (KHTML, like
  //! Gecko)", as the engine reports it; empty while the backend does not know it yet, see
  //! AwaitEngine().
  virtual std::string GetEngineProduct() const = 0;

  //! The URL a page loads \p path of an owned scheme at, see WebViewSetup::ownedSchemes; a backend
  //! whose engine keeps APIs such as encrypted media from the documents of such a scheme serves
  //! them at a URL relative to the page's scheme, and asks the owner for them by the scheme's URL.
  virtual std::string GetOwnedSchemeUrl(const std::string& scheme, const std::string& path) const
  {
    return scheme + "://" + path;
  }

  /*!
   * \brief Start the engine ahead of the first view, so that it opens without a stall.
   * \param cancel null to return at once; else return once the engine is ready or ended, or once
   * \p cancel is set, which the caller sets where it stops waiting
   */
  virtual void PrepareEngine(CEvent* cancel) = 0;

  //! Start the engine now and return once it is ready or ended, so that the capabilities that
  //! depend on the engine hold, or once \p cancel is set; returns at once where none does.
  virtual void AwaitEngine(CEvent& cancel) = 0;

  //! End the running engine, which has no view, so that the next view starts it again with Kodi's
  //! settings as they are then; returns once it ended. See IWebBackendObserver::OnEngineStale().
  virtual void StopEngine() {}

  //! Answered with OnViewCreated() or OnViewUnavailable(). The view loads nothing until
  //! LoadUrl(), which comes after OnViewCreated().
  virtual void OpenView(WebViewId view, const WebViewSetup& setup) = 0;

  //! Answered with OnViewClosed(). The view's storage profile stays.
  virtual void CloseView(WebViewId view) = 0;

  /*!
   * \brief Show the page of the view in a page layer of the window system, or hide it with
   * nullptr. The backend hands the layer what GetPageSource() names until the view hides or
   * closes; one view at a time is shown.
   */
  virtual void SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer) = 0;

  /*!
   * \brief Where the page of the view takes pointer and touch input, in Kodi's GUI coordinates;
   * nothing for Kodi to take them, as for a new view. A backend with WebCapability::INPUT_FROM_KODI
   * takes Kodi's input in the area of the shown view; elsewhere the platform hands the input to the
   * page while there is an area, and to Kodi otherwise.
   */
  virtual void SetViewPointerArea(WebViewId view, const std::optional<CRect>& area) = 0;

  //! Whether the page takes the keys; an untold view takes them by default.
  virtual void SetViewTakesKeys(WebViewId view, bool takesKeys) {}

  //! Where the page layer shows the page of the shown view, in screen pixels; a backend whose
  //! engine draws into buffers of its own has the view's drawn at a size for it.
  virtual void SetViewPageRect(WebViewId view, const CRect& screenPixels) {}

  //! Size of the view, in the platform's units; false if there is no such view.
  virtual bool GetViewSize(WebViewId view, float& width, float& height) const = 0;

  virtual void LoadUrl(WebViewId view, const std::string& url) = 0;

  //! Go back or forward in the view's history, or load its document again; a step its history does
  //! not have is not taken.
  virtual void Navigate(WebViewId view, WebNavigation navigation) = 0;

  //! Run a script in the document of the view's main frame.
  virtual void RunScript(WebViewId view, const std::string& script) = 0;

  //! Press or release a key of a remote in the page, as the platform's own key event, which the
  //! view does not offer to Kodi. A key the platform has no event for is not sent.
  virtual void SendKey(WebViewId view, WebRemoteKey key, bool down) = 0;

  /*!
   * \brief Ask the engine to pause or resume the media of the view's page. The request is advisory:
   * what the engine does with it shows only in the page's media state, OnViewMediaState().
   * \return false if the engine has no such request
   */
  virtual bool SetViewMediaPaused(WebViewId view, bool paused) { return false; }

  //! Replace what the field taking text that has the focus in the view's page holds, as typing
  //! \p text would; by default a script in the main frame does, see TextEntryScript().
  virtual void EnterText(WebViewId view, const std::string& text)
  {
    RunScript(view, TextEntryScript(text));
  }

  /*!
   * \brief Keep the focused field of the view's page, and its caret where the engine tells it,
   * above the part of the page Kodi's keyboard covers; by default a script in the main frame
   * scrolls the field once, see TextFieldAboveScript().
   * \param coveredTop where the covered part starts, as a fraction of the page's height from its
   * top; 1 once nothing covers the page
   */
  virtual void KeepTextFieldAbove(WebViewId view, float coveredTop)
  {
    if (coveredTop < 1.0f)
      RunScript(view, TextFieldAboveScript(coveredTop));
  }

  virtual void AnswerPageRequest(WebViewId view,
                                 WebRequestId request,
                                 const std::string& answer) = 0;

  //! std::nullopt lets the engine load the document itself.
  virtual void AnswerDocumentRequest(WebViewId view,
                                     WebRequestId request,
                                     const std::optional<WebDocument>& document) = 0;

  //! std::nullopt answers that there is no such resource.
  virtual void AnswerResourceRequest(WebViewId view,
                                     WebRequestId request,
                                     const std::optional<WebResource>& resource) = 0;

  //! Discards the cookies, storage and cache of a storage profile. Kodi asks only after the last
  //! of the profile's views was closed and opens none of them until OnStorageCleared().
  virtual void ClearStorage(const std::string& profile) = 0;

  //! A view waits for the clear of its storage profile: start, without waiting, what the backend
  //! needs to answer the clears it was asked for, such as an engine where the last one ended
  //! before it answered; nothing where every clear is answered anyway.
  virtual void ResumeStorageClears() {}

  /*!
   * \brief Prepare a shared content filter list, or replace one, for the views that name it in
   * WebViewSetup::contentFilterLists, also those of an engine started later. A view opened before
   * the list is prepared loads nothing until it is. Answered with OnContentFilterListPrepared().
   * \param file the list's rules, as WebContentFilter::rules, in a file that stays until the next
   * call for the list; empty drops the list
   */
  virtual void SetContentFilterList(const std::string& name, const std::string& file) = 0;

  /*!
   * \brief The directory the engine loads the Widevine CDM from, empty for none; an engine without
   * WebCapability::CDM_FROM_KODI loads nothing from it. An engine that runs with another CDM than
   * the directory holds now ends first, and with it its views; the call returns once it ended.
   */
  virtual void SetCdmDirectory(const std::string& directory) = 0;

  /*!
   * \brief Grant Kodi's video layer to the video of the view's page, or withdraw it; one view at a
   * time holds a grant. Answered with OnViewVideoLayer() once the page's video goes to the layer,
   * which never comes from a backend without WebCapability::VIDEO_LAYER or for a view whose video
   * it cannot show there, and once it no longer does.
   */
  virtual void SetViewVideoLayer(WebViewId view, bool granted) = 0;
};

//! Create the transport for a separately running engine on this platform, if it has one.
std::shared_ptr<IWebEngineTransport> CreateWebEngineTransport();

//! Create this platform's native web view backend, if it has one.
std::unique_ptr<IWebBackend> CreatePlatformWebBackend();

//! Choose a backend from the platform program path and the factories this build provides.
std::unique_ptr<IWebBackend> CreateWebBackendForEngine(
    const std::string& executablePath,
    const std::function<std::shared_ptr<IWebEngineTransport>()>& transportFactory,
    const std::function<std::unique_ptr<IWebBackend>()>& platformBackendFactory);

//! The backend of this build, or nullptr where the platform has no available web backend.
std::unique_ptr<IWebBackend> CreateWebBackend();

/*!
 * \brief A key of a storage profile of the Kodi profile in use, for an engine that keeps its stores
 * by key outside the Kodi profile.
 * \return 20 bytes, different for the same name in another Kodi profile
 */
std::string StorageProfileKey(const std::string& storageProfile);

/*!
 * \brief A digest that keys the Kodi profile in use alone, the part of a storage profile key that
 * every storage profile of the profile shares; StorageProfileKey() updates it with the storage
 * profile's name before finalizing it
 */
KODI::UTILITY::CDigest KodiProfileKeyDigest();

} // namespace KODI::WEB
