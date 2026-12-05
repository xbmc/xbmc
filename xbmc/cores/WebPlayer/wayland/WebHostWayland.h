/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/WebPlayer/IWebHost.h"

#include "platform/linux/waylandhost/WaylandHost.h"

#include <map>
#include <memory>
#include <string>

namespace KODI
{
namespace WEB
{

class CWebAudioServer;
class CWebVideoBufferPool;
class CWebVideoServer;

/*!
 * \brief The web host of Linux: the web client is a process spawned under a
 * Wayland host and speaks kodi_web_v1, its views are surfaces whose dmabufs
 * become DRM PRIME pictures, and its audio and video sinks connect to
 * sockets Kodi serves.
 */
class CWebHostWayland : public IWebHost, public WAYLANDHOST::IWaylandHostObserver
{
public:
  CWebHostWayland();
  ~CWebHostWayland() override;

  // implementation of IWebHost
  bool Start(IWebHostObserver& observer, const WebOutputMode& mode) override;
  void Stop() override;
  bool HasCapability(WebCapability capability) const override;
  bool IsValidName(const std::string& name) const override;
  void StartEngine(const std::string& cdmDirectory) override;
  void StopEngine() override;
  bool EngineOutdated() const override;
  void WantView(const std::string& profile, const std::string& uplink) override;
  void CloseView(const std::string& profile) override;
  void ClearProfile(const std::string& profile) override;
  void SetUserAgent(const std::string& profile, const std::string& userAgent) override;
  void SetViewport(const std::string& profile, uint32_t width, uint32_t height) override;
  void SetSoftwareVideoDecoding(const std::string& profile, bool allowed) override;
  bool AddUserScript(const std::string& profile,
                     const std::string& name,
                     const std::string& path) override;
  bool AddContentFilter(const std::string& profile,
                        const std::string& name,
                        const std::string& path) override;
  void AddContentFilterList(const std::string& profile, const std::string& name) override;
  void SetContentFilterList(const std::string& name, const std::string& path) override;
  void SetLayoutDirection(bool rightToLeft) override;
  void LoadUrl(const std::string& profile, const std::string& url) override;
  void Navigate(const std::string& profile, WebNavigation action) override;
  void SetActive(const std::string& profile, bool active) override;
  void SetOutputMode(const WebOutputMode& mode) override;
  void FrameDone() override;
  CVideoBuffer* ShareFrame(CVideoBuffer* frame) override;
  void Key(const XBMC_keysym& key, bool pressed) override;
  void PointerMotion(int32_t x, int32_t y) override;
  void PointerButton(MOUSE::BUTTON_ID button, bool pressed) override;
  void PointerAxis(int32_t value120) override;
  void PointerScroll(int32_t x, int32_t y, int32_t pixels) override;
  void PointerLeave() override;
  void TouchDown(int32_t id, int32_t x, int32_t y) override;
  void TouchMotion(int32_t id, int32_t x, int32_t y) override;
  void TouchUp(int32_t id) override;
  void TouchFrame() override;
  void TouchCancel() override;
  void TextInputCommit(const std::string& text) override;
  void SetVideoObserver(IWebVideoObserver* observer) override;
  void DeclineVideo() override;
  std::shared_ptr<IWebPresenter> CreatePresenter() override;

  // implementation of IWaylandHostObserver
  void OnSurfaceMapped(WAYLANDHOST::CWaylandSurface& surface) override;
  void OnSurfaceUnmapped(WAYLANDHOST::CWaylandSurface& surface) override;
  void OnSurfaceDestroyed(WAYLANDHOST::CWaylandSurface& surface) override;
  void OnSurfaceFrame(WAYLANDHOST::CWaylandSurface& surface,
                      std::shared_ptr<WAYLANDHOST::CWaylandBuffer> buffer) override;
  void OnClientExited(pid_t pid, int status) override;
  void OnWebClientReady() override;
  void OnWebViewCreated(const std::string& profile, WAYLANDHOST::CWaylandSurface& surface) override;
  void OnWebViewUnavailable(const std::string& profile, const std::string& message) override;
  void OnWebFilterListPrepared(const std::string& name, bool prepared) override;
  void OnWebFilterListProgress(const std::string& name,
                               uint32_t stage,
                               uint32_t done,
                               uint32_t total) override;
  void OnWebProfileCleared(const std::string& profile) override;
  void OnWebViewUrl(const std::string& profile, const std::string& url) override;
  void OnWebViewTitle(const std::string& profile, const std::string& title) override;
  void OnWebViewProgress(const std::string& profile, uint32_t percent) override;
  void OnWebViewNavigationState(const std::string& profile,
                                bool canGoBack,
                                bool canGoForward) override;
  void OnWebViewError(const std::string& profile,
                      uint32_t code,
                      const std::string& message) override;
  void OnWebViewExit(const std::string& profile) override;
  void OnWebViewMediaState(const std::string& profile,
                           bool video,
                           bool audio,
                           bool paused) override;
  void OnWebViewDestroyed(const std::string& profile) override;
  void OnWebViewTextFieldActivated(const std::string& profile, const std::string& text) override;
  void OnTextInputEnabled(const WAYLANDHOST::TextInputState& state) override;
  void OnTextInputUpdated(const WAYLANDHOST::TextInputState& state) override;
  void OnTextInputDisabled() override;

private:
  void UpdateVideo();
  void ForgetView(const std::string& profile);
  bool AddFile(const std::string& profile,
               const std::string& name,
               const std::string& path,
               bool script);

  IWebHostObserver* m_observer{nullptr};
  std::unique_ptr<WAYLANDHOST::CWaylandHost> m_host;
  std::unique_ptr<CWebAudioServer> m_audio;
  std::unique_ptr<CWebVideoServer> m_video;
  IWebVideoObserver* m_videoObserver{nullptr};
  const std::shared_ptr<CWebVideoBufferPool> m_pool;
  // host thread only
  std::map<std::string, WAYLANDHOST::CWaylandSurface*> m_views;
  std::map<WAYLANDHOST::CWaylandSurface*, std::string> m_surfaces;
};

} // namespace WEB
} // namespace KODI
