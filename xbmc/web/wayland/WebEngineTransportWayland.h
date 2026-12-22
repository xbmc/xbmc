/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/IWebEngineTransport.h"
#include "web/WebEngineProgram.h"

#include "platform/linux/waylandhost/WaylandHost.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace KODI::WEB
{
class CWebAudioServer;

/*!
 * \brief The Linux transport for a web engine program, with its Wayland host, buffers, seat and
 * two sockets.
 *
 * The engine's video sinks hand page-video frames to the kodi-web-video socket, each naming the
 * video identifier its view reported (view.video); only the frames of the view holding Kodi's
 * video layer are shown. The audio socket carries page audio through Kodi's audio engine.
 */
class CWebEngineTransportWayland final : public IWebEngineTransport,
                                         private WAYLANDHOST::IWaylandHostObserver,
                                         private IWebEngineProgramObserver,
                                         private IWebEngineChannelObserver
{
public:
  //! Map a neutral key to an evdev code, if the key has one.
  static std::optional<uint32_t> EvdevKeyCode(const WebInputKey& key);
  //! Map a DOM pointer button to an evdev code, if the button has one.
  static std::optional<uint32_t> EvdevButtonCode(WebPointerButton button);
  CWebEngineTransportWayland();
  ~CWebEngineTransportWayland() override;
  void SetObserver(IWebEngineTransportObserver& observer) override;
  bool Start() override;
  std::unique_ptr<IWebEngineChannel> StartEngine(std::string program,
                                                 std::map<std::string, std::string> environment,
                                                 unsigned int run) override;
  void TerminateEngine() override;
  bool EngineFilesReplaced() const override;
  void Stop() override;
  bool HasVideoLayer() const override;
  bool HasAudio() const override;
  bool VideoLayerWanted() const override;
  bool VideoPlaneOfferChanged() const override;
  void UpdateVideoLayer(WebViewId view, std::map<std::string, std::string>& environment) override;
  void SetVideoLayerView(WebViewId view, bool granted) override;
  void SetViewVideo(WebViewId view, std::string videoId) override;
  void CloseVideoView(WebViewId view) override;
  void EndVideoEngine() override;
  WINDOWING::PageSource GetPageSource() const override;
  void ServeClient(int fd) override;
  void SetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz) override;
  void SetScanout(bool scanout) override;
  void FrameDone() override;
  void SetFocus(WebViewId view) override;
  void SetViewSize(WebViewId view, int32_t width, int32_t height) override;
  void ShowCurrentBuffer(WebViewId view) override;
  void SendKey(const WebInputKey& key, bool down) override;
  void PointerMotion(int32_t x, int32_t y) override;
  void PointerButton(WebPointerButton button, bool down) override;
  void PointerWheel(int32_t value120) override;
  void PointerLeave() override;
  void TouchPoint(const WebTouchPoint& point, WebTouchAction action) override;
  void TouchFrame() override;
  void TouchCancel() override;
  void CommitText(std::string text) override;
  void ScrollCaret(int32_t x, int32_t y, int32_t pixels) override;

private:
  class CVideoLayer;

  void OnVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format);
  void OnVideoRect(const CRect& rect);
  void OnVideoClear();
  void OnProgramExited(int status) override;
  void OnEngineChannelMessage(unsigned int run, const WebChannelMessage& message) override;
  void OnEngineChannelEnded(unsigned int run, bool violation) override;
  void OnSurfaceMapped(WAYLANDHOST::CWaylandSurface& surface) override;
  void OnSurfaceUnmapped(WAYLANDHOST::CWaylandSurface& surface) override;
  void OnSurfaceDestroyed(WAYLANDHOST::CWaylandSurface& surface) override;
  void OnSurfaceFrame(WAYLANDHOST::CWaylandSurface& surface,
                      std::shared_ptr<WAYLANDHOST::CWaylandBuffer> buffer) override;
  void OnClientConnectionEnded() override;
  void OnHostEnded() override;
  void OnBridgeViewBound(uint32_t view, WAYLANDHOST::CWaylandSurface& surface) override;
  void OnBridgeViewUnbound(uint32_t view) override;
  void OnTextInputEnabled(const WAYLANDHOST::TextInputState& state) override;
  void OnTextInputUpdated(const WAYLANDHOST::TextInputState& state) override;
  void OnTextInputDisabled() override;

  IWebEngineTransportObserver* m_observer{nullptr};
  std::unique_ptr<IWebEngineProgram> m_program;
  unsigned int m_programRun{0};
  struct Directories
  {
    std::string data;
    std::string config;
    std::string state;
    std::string cache;
  };
  Directories m_directories;
  std::shared_ptr<WAYLANDHOST::CWaylandHost> m_host;
  mutable std::mutex m_socketSection;
  std::unique_ptr<CVideoLayer> m_videoLayer;
  bool m_videoPlaneOffered{false};
  std::unique_ptr<CWebAudioServer> m_audio;
  std::map<WAYLANDHOST::CWaylandSurface*, WebViewId> m_surfaceViews;
  std::map<WebViewId, std::pair<int32_t, int32_t>> m_viewSizes;
};

} // namespace KODI::WEB
