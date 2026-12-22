/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/IWebEngineTransport.h"

#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace KODI::WEB
{

class CFakeWebEngineChannel : public IWebEngineChannel
{
public:
  explicit CFakeWebEngineChannel(
      std::vector<std::pair<std::string, std::vector<std::string>>>& sent)
    : m_sent(sent)
  {
  }

  void Send(const WebChannelMessage& message) override
  {
    std::vector<std::string> bodies;
    for (const std::string_view body : message.bodies)
      bodies.emplace_back(body);
    m_sent.emplace_back(message.envelope, std::move(bodies));
  }
  bool Start() override { return true; }
  void Close() override { m_closed = true; }

  bool m_closed{false};

private:
  std::vector<std::pair<std::string, std::vector<std::string>>>& m_sent;
};

class CFakeWebEngineTransport : public IWebEngineTransport
{
public:
  void SetObserver(IWebEngineTransportObserver& observer) override { m_observer = &observer; }
  bool Start() override { return true; }
  std::unique_ptr<IWebEngineChannel> StartEngine(std::string program,
                                                 std::map<std::string, std::string> environment,
                                                 unsigned int run) override
  {
    m_starts.emplace_back(std::move(program), std::move(environment), run);
    auto channel = std::make_unique<CFakeWebEngineChannel>(m_sent);
    m_channels.push_back(channel.get());
    return channel;
  }
  void TerminateEngine() override { ++m_terminations; }
  bool EngineFilesReplaced() const override { return m_engineFilesReplaced; }
  void Stop() override { ++m_stops; }
  bool HasVideoLayer() const override { return m_hasVideoLayer; }
  bool HasAudio() const override { return m_hasAudio; }
  bool VideoLayerWanted() const override { return m_videoLayerWanted; }
  bool VideoPlaneOfferChanged() const override { return m_videoPlaneOfferChanged; }
  void UpdateVideoLayer(WebViewId view, std::map<std::string, std::string>& environment) override
  {
    m_videoLayerUpdates.push_back(view);
  }
  void SetVideoLayerView(WebViewId view, bool granted) override
  {
    m_videoLayerViews.emplace_back(view, granted);
  }
  void SetViewVideo(WebViewId view, std::string videoId) override
  {
    m_viewVideos.emplace_back(view, std::move(videoId));
  }
  void CloseVideoView(WebViewId view) override { m_closedVideoViews.push_back(view); }
  void EndVideoEngine() override { ++m_videoEngineEnds; }
  WINDOWING::PageSource GetPageSource() const override { return m_pageSource; }
  void ServeClient(int fd) override { m_clients.push_back(fd); }
  void SetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz) override
  {
    m_outputModes.emplace_back(width, height, refreshMilliHz);
  }
  void SetScanout(bool scanout) override { m_scanouts.push_back(scanout); }
  void FrameDone() override { ++m_framesDone; }
  void SetFocus(WebViewId view) override { m_focus.push_back(view); }
  void SetViewSize(WebViewId view, int32_t width, int32_t height) override
  {
    m_viewSizes.emplace_back(view, width, height);
  }
  void ShowCurrentBuffer(WebViewId view) override { m_shownBuffers.push_back(view); }
  void SendKey(const WebInputKey& key, bool down) override { m_keys.emplace_back(key, down); }
  void PointerMotion(int32_t x, int32_t y) override { m_pointerMotions.emplace_back(x, y); }
  void PointerButton(WebPointerButton button, bool down) override
  {
    m_pointerButtons.emplace_back(button, down);
  }
  void PointerWheel(int32_t value120) override { m_pointerWheels.push_back(value120); }
  void PointerLeave() override { ++m_pointerLeaves; }
  void TouchPoint(const WebTouchPoint& point, WebTouchAction action) override
  {
    m_touchPoints.emplace_back(point, action);
  }
  void TouchFrame() override { ++m_touchFrames; }
  void TouchCancel() override { ++m_touchCancels; }
  void CommitText(std::string text) override { m_texts.push_back(std::move(text)); }
  void ScrollCaret(int32_t x, int32_t y, int32_t pixels) override
  {
    m_caretScrolls.emplace_back(x, y, pixels);
  }

  void ProgramExited(unsigned int run, int status)
  {
    m_observer->OnEngineProgramExited(run, status);
  }
  void ChannelMessage(unsigned int run, const WebChannelMessage& message)
  {
    m_observer->OnEngineChannelMessage(run, message);
  }
  void ChannelEnded(unsigned int run, bool violation)
  {
    m_observer->OnEngineChannelEnded(run, violation);
  }
  void ViewBound(WebViewId view) { m_observer->OnViewBound(view); }
  void ViewUnbound(WebViewId view) { m_observer->OnViewUnbound(view); }
  void ViewMapped(WebViewId view, bool mapped) { m_observer->OnViewMapped(view, mapped); }
  void ClientEnded() { m_observer->OnClientConnectionEnded(); }
  void TransportEnded() { m_observer->OnTransportEnded(); }

  IWebEngineTransportObserver* m_observer{nullptr};
  WINDOWING::PageSource m_pageSource{{}, {WINDOWING::PageBufferKind::CPU}};
  bool m_hasVideoLayer{false};
  bool m_hasAudio{false};
  bool m_videoLayerWanted{false};
  bool m_videoPlaneOfferChanged{false};
  bool m_engineFilesReplaced{false};
  std::vector<std::tuple<std::string, std::map<std::string, std::string>, unsigned int>> m_starts;
  std::vector<CFakeWebEngineChannel*> m_channels;
  std::vector<std::pair<std::string, std::vector<std::string>>> m_sent;
  int m_terminations{0};
  int m_stops{0};
  std::vector<WebViewId> m_videoLayerUpdates;
  std::vector<std::pair<WebViewId, bool>> m_videoLayerViews;
  std::vector<std::pair<WebViewId, std::string>> m_viewVideos;
  std::vector<WebViewId> m_closedVideoViews;
  int m_videoEngineEnds{0};
  std::vector<int> m_clients;
  std::vector<std::tuple<int32_t, int32_t, int32_t>> m_outputModes;
  std::vector<bool> m_scanouts;
  int m_framesDone{0};
  std::vector<WebViewId> m_focus;
  std::vector<std::tuple<WebViewId, int32_t, int32_t>> m_viewSizes;
  std::vector<WebViewId> m_shownBuffers;
  std::vector<std::pair<WebInputKey, bool>> m_keys;
  std::vector<std::pair<int32_t, int32_t>> m_pointerMotions;
  std::vector<std::pair<WebPointerButton, bool>> m_pointerButtons;
  std::vector<int32_t> m_pointerWheels;
  int m_pointerLeaves{0};
  std::vector<std::pair<WebTouchPoint, WebTouchAction>> m_touchPoints;
  int m_touchFrames{0};
  int m_touchCancels{0};
  std::vector<std::string> m_texts;
  std::vector<std::tuple<int32_t, int32_t, int32_t>> m_caretScrolls;
};

} // namespace KODI::WEB
