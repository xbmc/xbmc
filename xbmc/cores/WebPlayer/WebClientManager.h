/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IWebHost.h"
#include "WebFilterLists.h"
#include "application/IApplicationComponent.h"
#include "guilib/DispResource.h"
#include "jobs/Job.h"
#include "settings/lib/ISettingCallback.h"
#include "threads/Condition.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>

namespace ADDON
{
struct AddonEvent;
}

namespace KODI
{
namespace WEB
{

/*!
 * \brief What a player wants to know about the view it asked for. All
 * methods run on the host thread, OnWebAppUninstalled() on any thread.
 */
class IWebViewObserver
{
public:
  virtual ~IWebViewObserver() = default;

  virtual void OnWebViewAvailable(const std::string& profile) = 0;
  virtual void OnWebViewUnavailable(const std::string& profile, const std::string& message) = 0;
  virtual void OnWebViewGone(const std::string& profile) = 0;

  /*!
   * \brief The view shows new content; the observer takes over one reference
   * to the frame
   */
  virtual void OnWebViewFrame(const std::string& profile, CVideoBuffer* frame) = 0;
  virtual void OnWebViewUnmapped(const std::string& profile) = 0;
  virtual void OnWebViewUrl(const std::string& profile, const std::string& url) = 0;
  virtual void OnWebViewTitle(const std::string& profile, const std::string& title) = 0;
  virtual void OnWebViewProgress(const std::string& profile, uint32_t percent) = 0;
  virtual void OnWebViewNavigationState(const std::string& profile,
                                        bool canGoBack,
                                        bool canGoForward) = 0;
  virtual void OnWebViewError(const std::string& profile,
                              WebViewError code,
                              const std::string& message) = 0;
  virtual void OnWebViewExit(const std::string& profile) = 0;
  virtual void OnWebViewMediaState(const std::string& profile,
                                   bool video,
                                   bool audio,
                                   bool paused) = 0;
  virtual void OnWebAppUninstalled(const std::string& profile) = 0;
};

/*!
 * \brief Runs the web host for Kodi's lifetime and the web client
 * alongside: the client is started once the GUI is up, a view lives as long
 * as the player that shows it, and a client that exits on its own stays down
 * until the next request.
 */
class CWebClientManager : public IApplicationComponent,
                          public IWebHostObserver,
                          public IRenderLoop,
                          public IDispResource,
                          public ISettingCallback
{
public:
  enum class State
  {
    ABSENT,
    STARTING,
    READY,
    FAILED,
  };

  struct ViewState
  {
    std::string profile;
    std::string url;
    std::string title;
    bool canGoBack{false};
    bool canGoForward{false};
  };

  CWebClientManager() = default;
  ~CWebClientManager() override;

  void Start();

  /*!
   * \brief Run a host that shows its frames; Start() does so with the web
   * host of this build
   */
  bool StartHost(std::unique_ptr<IWebHost> host, const WebOutputMode& mode);
  void Stop();

  bool IsEnabled() const;
  State GetState() const;

  /*!
   * \brief The host, for a player with a view: Stop() runs after it closed
   */
  IWebHost* GetHost() const;

  /*!
   * \brief Ask for the view of a profile on behalf of an observer; the
   * answer comes through the observer, at once if the view exists
   */
  bool RequestView(const std::string& profile, IWebViewObserver& observer);

  /*!
   * \brief The observer is done with its view, which closes; returns once no
   * call into the observer runs any more, so never from such a call
   */
  void ReleaseView(IWebViewObserver& observer);

  /*!
   * \brief What the view a player asked for reports; false without one
   */
  bool GetShownView(ViewState& state) const;

  /*!
   * \brief Whether the running client shows pages' video on a display plane
   */
  bool ShowsVideoOnPlane() const;

  /*!
   * \brief The display planes cannot show a page together with its video:
   * pages draw their video themselves until the video setting changes
   */
  void DeclineVideo();

  /*!
   * \brief Whether a web app wants the Widevine CDM installed before it
   * opens: it imports inputstreamhelper and pages have no CDM yet
   */
  bool WantsCdm(const std::string& profile) const;

  /*!
   * \brief Restart a running client that started without the CDM pages
   * can use now
   */
  void UseCdm();

  /*!
   * \brief Send the frames of pages' video to the observer, none with nullptr
   */
  void SetVideoObserver(IWebVideoObserver* observer);

  /*!
   * \brief The shared content filter lists a web app uses, fetched now if
   * they are not yet
   */
  std::set<std::string> WantFilterLists(const std::string& profile);
  CWebFilterLists::ListState FilterListState(const std::string& name) const;
  CWebFilterLists::Progress FilterListProgress(const std::string& name) const;

  /*!
   * \brief Set whenever a filter list's state changes
   */
  CEvent& FilterListsChanged() { return m_filterListsChanged; }

  /*!
   * \brief Tell the user that a web app cannot open without a filter list
   */
  void NotifyFilterListMissing(const std::string& profile, const std::string& list);

  void LoadUrl(const std::string& profile, const std::string& url);
  void Navigate(const std::string& profile, WebNavigation action);
  void SetActive(const std::string& profile, bool active);

  /*!
   * \brief Whether Select belongs to Kodi's keyboard: a text field of the
   * page has the focus and no keyboard to type on is attached
   */
  bool WantsKeyboard() const;

  /*!
   * \brief Open Kodi's keyboard on the focused text field; false when
   * Select belongs to the page
   */
  bool OpenKeyboard();

  /*!
   * \brief A web app was uninstalled: it ends if it is shown, and with
   * removeData the client discards what the app's pages stored, the next
   * one to run if none does; any thread
   */
  void OnWebAppUninstalled(const std::string& profile, bool removeData);

  // implementation of IRenderLoop
  void FrameMove() override;

  // implementation of IDispResource
  void OnResetDisplay() override;

  // implementation of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  // implementation of IWebHostObserver
  void OnEngineReady() override;
  void OnEngineExited(bool started, const std::string& description) override;
  void OnViewCreated(const std::string& profile) override;
  void OnViewUnavailable(const std::string& profile, const std::string& message) override;
  void OnViewDestroyed(const std::string& profile) override;
  void OnViewFrame(const std::string& profile, CVideoBuffer* frame) override;
  void OnViewUnmapped(const std::string& profile) override;
  void OnViewLost(const std::string& profile) override;
  void OnViewUrl(const std::string& profile, const std::string& url) override;
  void OnViewTitle(const std::string& profile, const std::string& title) override;
  void OnViewProgress(const std::string& profile, uint32_t percent) override;
  void OnViewNavigationState(const std::string& profile,
                             bool canGoBack,
                             bool canGoForward) override;
  void OnViewError(const std::string& profile,
                   WebViewError code,
                   const std::string& message) override;
  void OnViewExit(const std::string& profile) override;
  void OnViewMediaState(const std::string& profile, bool video, bool audio, bool paused) override;
  void OnFilterListPrepared(const std::string& name, bool prepared) override;
  void OnFilterListProgress(const std::string& name,
                            WebFilterListStage stage,
                            uint32_t done,
                            uint32_t total) override;
  void OnProfileCleared(const std::string& profile) override;
  void OnTextInputEnabled(const TextInputState& state) override;
  void OnTextInputUpdated(const TextInputState& state) override;
  void OnTextInputDisabled() override;
  void OnTextFieldActivated(const std::string& profile, const std::string& text) override;

  // the keyboard dialog's life, off the host thread
  void OnKeyboardOpening(int coveredTop);
  void OnKeyboardText(const std::string& text);
  void OnKeyboardDone();

private:
  // a call into the observer in progress, counted for ReleaseView(); made
  // under m_lock
  class CObserverCall
  {
  public:
    CObserverCall(CWebClientManager& manager, IWebViewObserver* observer);
    ~CObserverCall();
    CObserverCall(const CObserverCall&) = delete;
    CObserverCall& operator=(const CObserverCall&) = delete;

    explicit operator bool() const { return m_observer != nullptr; }
    IWebViewObserver* operator->() const { return m_observer; }

  private:
    CWebClientManager& m_manager;
    IWebViewObserver* m_observer;
  };

  void OnAddonEvent(const ADDON::AddonEvent& event);
  void Spawn();
  void SpawnIfPreloaded();
  void RestartClient(std::string_view reason);
  bool RestartIfDue();
  bool ConfigureView(const std::string& profile, bool webApp, std::string& failed);
  bool ConfigureViewFromAddon(const std::string& profile, std::string& failed);
  std::string UplinkOf(const std::string& profile) const;
  void SendSoftwareVideoDecoding(const std::string& profile);
  bool SendProfileFiles(const std::string& profile,
                        const std::string& path,
                        const std::string& extension,
                        bool scripts,
                        std::string& failed);
  bool SendProfileFile(const std::string& profile,
                       const std::string& file,
                       const std::string& name,
                       bool script,
                       std::string& failed);
  CObserverCall ObserverOf(const std::string& profile);
  CObserverCall ObserverOfFrames(const std::string& profile);
  CObserverCall ObserverLosingView(const std::string& profile);
  void CloseView(const std::string& profile);
  bool OpenKeyboard(std::unique_lock<CCriticalSection>& lock, const std::string& fieldText);
  bool HasPhysicalKeyboard() const;
  void EnsureCaretVisible();

  std::unique_ptr<IWebHost> m_host;
  bool m_registered{false};
  std::unique_ptr<CWebFilterLists> m_filterLists;
  CEvent m_filterListsChanged;
  mutable CCriticalSection m_lock;
  State m_state{State::ABSENT};
  bool m_restarting{false};
  bool m_restartWhenIdle{false};
  // the directory the running client loads its Widevine CDM from, if any
  std::string m_clientCdm;
  IWebViewObserver* m_observer{nullptr};
  int m_observerCalls{0};
  XbmcThreads::ConditionVariable m_observerCallsDone;
  std::string m_observedProfile;
  bool m_observedWebApp{false};
  ViewState m_shown;
  bool m_wantPending{false};
  bool m_viewLost{false};
  // the views of the client, true while one hands over frames
  std::map<std::string, bool> m_views;
  std::map<std::string, std::string> m_uplinks;
  std::set<std::string> m_closing;
  bool m_keyboardOpen{false};
  bool m_textInputActive{false};
  TextInputState m_textInput;
  std::string m_keyboardText;
  int32_t m_coveredTop{0};
  int32_t m_scrolledCaretY{0};
};

/*!
 * \brief Shows Kodi's keyboard dialog for a page's text input on a job
 * thread, so neither the host nor the GUI thread waits on it
 */
class CWebKeyboardJob : public CJob
{
public:
  CWebKeyboardJob(CWebClientManager& manager, std::string text, bool hidden)
    : m_manager(manager),
      m_text(std::move(text)),
      m_hidden(hidden)
  {
  }

  bool DoWork() override;
  const char* GetType() const override { return "webkeyboard"; }

private:
  CWebClientManager& m_manager;
  std::string m_text;
  const bool m_hidden;
};

} // namespace WEB
} // namespace KODI
