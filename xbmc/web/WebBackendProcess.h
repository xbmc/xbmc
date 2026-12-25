/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/DispResource.h"
#include "input/keyboard/XBMC_keyboard.h"
#include "input/keyboard/interfaces/IKeyboardEventHandler.h"
#include "input/mouse/interfaces/IMouseDriverHandler.h"
#include "input/touch/ITouchEventHandler.h"
#include "settings/lib/ISettingCallback.h"
#include "threads/Condition.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"
#include "web/IWebBackend.h"
#include "web/IWebEngineTransport.h"
#include "web/WebChannel.h"
#include "web/WebPointer.h"
#include "web/filters/ContentFilterViews.h"

#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace KODI::WEB
{

//! The active engine program and the add-on identity for its saved abilities.
struct WebEngineProgram
{
  std::string path; //!< Executable path.
  std::string addonId; //!< Add-on identifier.
  std::string version; //!< Add-on version.
};

/*!
 * \brief The backend of a web engine program on every platform. Its channel uses a connection of
 * its own.
 *
 * Engine messages are handed to the observer on a thread of their own, which may block on an
 * answer while the host keeps serving the engine. Keys, the pointer and touch reach Kodi first and
 * go to the shown view where the view's owner says so.
 *
 * The shown view's page goes into the page layer the view manager made for it: the buffer the
 * view's surface shows when the layer comes, as a surface keeps its last one until the engine
 * attaches another, and each buffer the engine attaches after it are handed to the layer and go
 * back to the engine once the layer let go of them. The layer's frames tell the engine to draw the
 * next, and the engine allocates its buffers for scanout by the display first while the layer
 * shows them on a display plane. The buffers of every other surface go back at once.
 *
 */
class CWebBackendProcess : public IWebBackend,
                           private IWebBackendObserver,
                           private IWebChannelTransport,
                           private IWebEngineTransportObserver,
                           private KEYBOARD::IKeyboardEventHandler,
                           private MOUSE::IMouseDriverHandler,
                           private ITouchEventHandler,
                           private ISettingCallback,
                           private IDispResource,
                           private IRenderLoop,
                           private CThread
{
public:
  //! Construct the process backend over its platform transport and engine lookup.
  explicit CWebBackendProcess(std::shared_ptr<IWebEngineTransport> transport,
                              std::function<std::optional<WebEngineProgram>()> engineLookup = {});
  ~CWebBackendProcess() override;

  // implementation of IWebBackend
  bool Start(IWebBackendObserver& observer) override;
  void Stop() override;
  bool HasCapability(WebCapability capability) const override;
  WINDOWING::PageSource GetPageSource() const override;
  std::string GetEngineProduct() const override;
  void PrepareEngine(CEvent* cancel) override;
  void AwaitEngine(CEvent& cancel) override;
  void OpenView(WebViewId view, const WebViewSetup& setup) override;
  void CloseView(WebViewId view) override;
  void SetViewVisible(WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer) override;
  void SetViewPointerArea(WebViewId view, const std::optional<CRect>& area) override;
  void SetViewTakesKeys(WebViewId view, bool takesKeys) override;
  void SetViewPageRect(WebViewId view, const CRect& screenPixels) override;
  bool GetViewSize(WebViewId view, float& width, float& height) const override;
  void LoadUrl(WebViewId view, const std::string& url) override;
  void Navigate(WebViewId view, WebNavigation navigation) override;
  void RunScript(WebViewId view, const std::string& script) override;
  void SendKey(WebViewId view, WebRemoteKey key, bool down) override;
  void EnterText(WebViewId view, const std::string& text) override;
  void KeepTextFieldAbove(WebViewId view, float coveredTop) override;
  void AnswerPageRequest(WebViewId view, WebRequestId request, const std::string& answer) override;
  void AnswerDocumentRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebDocument>& document) override;
  void AnswerResourceRequest(WebViewId view,
                             WebRequestId request,
                             const std::optional<WebResource>& resource) override;
  void ClearStorage(const std::string& profile) override;
  void ResumeStorageClears() override;
  void SetContentFilterList(const std::string& name, const std::string& file) override;
  void SetCdmDirectory(const std::string& directory) override;
  void StopEngine() override;
  void SetViewVideoLayer(WebViewId view, bool granted) override;

private:
  enum class EngineState
  {
    STOPPED,
    STARTING,
    READY,
    //! Kodi ended the engine, which has not exited yet; what comes meanwhile is for the next one
    ENDING,
  };

  // implementation of IWebBackendObserver, for the channel's calls
  void OnEngineAbilities(const WebEngineAbilities& abilities) override;
  void OnEngineReady() override;
  void OnViewVideo(WebViewId view, const std::string& videoId) override;
  void OnEngineStale() override { m_observer->OnEngineStale(); }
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
  bool OnViewContentCheck(WebViewId view,
                          const ContentLoad& load,
                          std::string& hiddenStyle) override;
  void OnViewVideoLayer(WebViewId view, bool held) override {}
  void OnViewVideoFrame(WebViewId view, CVideoBuffer* frame, const WebVideoFormat& format) override;
  void OnViewVideoRect(WebViewId view, const CRect& rect) override {}
  void OnViewVideoClear(WebViewId view) override {}

  // implementation of IWebChannelTransport
  void Send(const WebChannelMessage& message) override;

  void OnViewBound(WebViewId view) override;
  void OnViewUnbound(WebViewId view) override;
  void OnViewMapped(WebViewId view, bool mapped) override;
  void OnViewBuffer(WebViewId view, WINDOWING::PageBuffer buffer) override;
  void OnTextInputState(const std::optional<WebTextInputState>& state) override;
  void OnClientConnectionEnded() override;
  void OnTransportEnded() override;
  void OnEngineProgramExited(unsigned int run, int status) override;
  void OnEngineChannelMessage(unsigned int run, const WebChannelMessage& message) override;
  void OnEngineChannelEnded(unsigned int run, bool violation) override;

  // implementation of IKeyboardEventHandler
  bool OnKeyboardEvent(const XBMC_keysym& keysym, const CKey& key, bool pressed) override;

  // implementation of IMouseDriverHandler
  bool OnPosition(int x, int y) override;
  bool OnButtonPress(MOUSE::BUTTON_ID button) override;
  void OnButtonRelease(MOUSE::BUTTON_ID button) override;

  // implementation of ITouchEventHandler
  bool OnTouchEvent(TouchInput event, float x, float y, int64_t time, int32_t pointer) override;

  // implementation of IDispResource
  void OnResetDisplay() override;

  // implementation of IRenderLoop
  void FrameMove() override;

  // implementation of CThread
  void Process() override;

  //! Where a point of Kodi's GUI is on the shown view
  struct PointerTarget
  {
    WebViewId view{INVALID_WEB_VIEW}; //!< the shown view, if its page takes the pointer
    WebViewPoint point;
  };

  WebViewId KeyView() const;
  void KeepCaretAbove();
  PointerTarget PointerAt(float x, float y) const;
  void PassKeyToKodi(const XBMC_keysym& keysym);
  void LeavePage();
  bool EndStarted();
  bool VideoLayerChosen() const;
  void EndEngineAndWait(std::unique_lock<CCriticalSection>& lock, const std::string& reason);
  void ReportEngineStale();

  // implementation of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) override;
  void OnVideoRect(const CRect& rect) override;
  void OnVideoClear() override;
  WebViewId VideoLayerView() const;

  bool EngineInTransition() const;
  void SetEngineState(EngineState state);
  void AwaitSettledEngine(std::unique_lock<CCriticalSection>& lock, CEvent& cancel);
  void StartEngine();
  void SetEngineReady(unsigned int run);
  void SendContentFilterList(const std::string& name, const std::string& file);
  bool EngineAppliesContentRules() const;
  void PrepareContentFilterList(const std::string& name, const std::string& file);
  std::map<WebViewId, bool> EndEngine();
  void ReportViewsEnded(const std::map<WebViewId, bool>& views);
  bool MarkViewCreated(WebViewId view);
  void ForgetView(WebViewId view);
  std::shared_ptr<WINDOWING::IPageLayer> SetShownView(
      WebViewId view, std::shared_ptr<WINDOWING::IPageLayer> layer = nullptr);
  bool TakesKeys(WebViewId view) const;
  CSize SurfaceSize(WebViewId view) const;
  CSize ViewSize(WebViewId view) const;
  void SizeSurfaces();
  void Receive(const WebChannelMessage& message);
  void OnViewCreated(WebViewId view, unsigned int run);
  void Reject(const std::string& reason);
  void BeginEngineEnd();
  void PostTask(std::function<void()> task);
  std::list<std::function<void()>> TakeTasks();
  void StopTasks();

  IWebBackendObserver* m_observer{nullptr};
  //! Shared with the frame callbacks of page layers, which may run after the backend stopped
  std::shared_ptr<IWebEngineTransport> m_transport;
  std::function<std::optional<WebEngineProgram>()> m_engineLookup;
  std::unique_ptr<IWebEngineChannel> m_channelConnection;
  CWebChannel m_channel{*this};
  float m_width{0.0f};
  float m_height{0.0f};

  mutable CCriticalSection m_critSection;
  XbmcThreads::ConditionVariable m_engineChanged;
  //! Between Start() and Stop(), the transport may be used
  bool m_started{false};
  //! The host thread stopped on an error, so no engine of this backend starts any more
  bool m_hostEnded{false};
  EngineState m_engine{EngineState::STOPPED};
  //! Set while m_engine is neither starting nor ending, for waits that may end on an event too
  CEvent m_engineSettled{true, true};
  //! Counts the engines started, so that a late ready of an engine that ended is told apart
  unsigned int m_engineRun{0};
  //! The starting engine that is stale already, reported so once it is ready
  std::optional<unsigned int> m_staleRun;
  //! What the engine reported last, kept across Kodi runs; none before any did
  WebEngineAbilities m_abilities;
  bool m_abilitiesReported{false};
  //! The engine add-on that started the engine, which the kept report belongs to
  std::string m_engineAddon;
  std::string m_engineVersion;
  //! What Kodi sent before the engine was ready, sent once it is
  struct PendingMessage
  {
    std::string envelope;
    std::vector<std::string> bodies;
  };
  std::vector<PendingMessage> m_pending;
  //! Storage profiles to clear that no engine reported cleared yet, sent to every engine ready
  std::set<std::string> m_clears;
  //! Open views, and whether the engine created them
  std::map<WebViewId, bool> m_views;
  std::set<WebViewId> m_createdViews;
  std::set<WebViewId> m_boundViews;
  //! The views of m_views opened while the engine was ending, opened in the next engine
  std::map<WebViewId, WebViewSetup> m_nextViews;
  //! An engine was asked for while the last one was ending
  bool m_startAfterEnd{false};
  //! The viewport the pages of each open view that names one are written for
  std::map<WebViewId, CSize> m_viewports;
  //! The size the surface of each view Kodi placed is laid out at, see SurfaceSize()
  std::map<WebViewId, CSize> m_viewSizes;
  //! Views whose surface the host shows; input reaches the page of no other view
  std::set<WebViewId> m_mappedViews;
  WebViewId m_shownView{INVALID_WEB_VIEW};
  //! The page layer of m_shownView; never called into, nor let go of, with m_critSection held
  std::shared_ptr<WINDOWING::IPageLayer> m_pageLayer;
  //! Where the pages of views take the pointer, see SetViewPointerArea()
  std::map<WebViewId, CRect> m_pointerAreas;
  //! Whether the page takes the keys, as told by the manager; an absent view takes them by default
  std::map<WebViewId, bool> m_takesKeys;
  //! The files of the shared content filter lists, sent to a ready engine that applies them and,
  //! for any other, prepared for the views
  std::map<std::string, std::string> m_filterLists;
  //! The lists and filters of the views, where the backend decides each load
  CContentFilterViews m_filters;
  //! The directory of the Widevine CDM an engine started now loads, see SetCdmDirectory()
  std::string m_cdmDirectory;
  //! The CDM the running engine loaded, see WidevineCdmIn()
  std::string m_engineCdm;
  //! The view whose page's video goes to Kodi's video layer; read by the socket's thread, which the
  //! socket's end waits for
  std::atomic<WebViewId> m_videoLayerView{INVALID_WEB_VIEW};

  // on the thread of Kodi's input only
  WebViewId m_keyView{INVALID_WEB_VIEW};
  std::set<uint32_t> m_viewKeys; //!< keys whose press m_keyView's owner got
  std::optional<XBMC_keysym> m_keptKey; //!< press kept for WebKeyTarget::HOLD
  bool m_passingToKodi{false};
  WebViewId m_pointerView{INVALID_WEB_VIEW}; //!< the view the pointer is on
  std::set<MOUSE::BUTTON_ID> m_pressedButtons; //!< buttons whose press the page got

  // on the thread of touch input
  CCriticalSection m_touchSection;
  WebViewId m_touchView{INVALID_WEB_VIEW}; //!< the view the current touch is with
  std::set<int32_t> m_touchPoints; //!< points of the current touch the page has
  std::set<int32_t> m_droppedTouches; //!< points that went down outside the page's area
  bool m_touchCancelled{false};
  //! The view whose page took a touch, reported as input on Kodi's next frame
  std::atomic<WebViewId> m_touchActivity{INVALID_WEB_VIEW};
  //! Kodi shows a screensaver or the display sleeps, so touch goes to Kodi, which wakes it
  std::atomic<bool> m_displayAsleep{false};

  CCriticalSection m_taskSection;
  XbmcThreads::ConditionVariable m_tasksQueued;
  std::list<std::function<void()>> m_tasks;

  //! The enabled text input of the shown view's page and where Kodi's keyboard covers the page,
  //! see KeepTextFieldAbove(); never held together with m_critSection
  CCriticalSection m_textSection;
  std::optional<WebTextInputState> m_textInput;
  WebViewId m_coveredView{INVALID_WEB_VIEW};
  float m_coveredTop{1.0f};
  std::optional<int32_t> m_scrolledCaretY;
};

} // namespace KODI::WEB
