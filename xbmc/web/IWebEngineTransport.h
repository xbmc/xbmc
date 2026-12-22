/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "web/WebChannel.h"
#include "web/WebTypes.h"
#include "windowing/PageLayer.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

class CVideoBuffer;

namespace KODI::WEB
{

//! A keyboard event expressed without a platform key code.
struct WebInputKey
{
  XBMCKey sym{XBMCK_UNKNOWN}; //!< Kodi key symbol.
  uint32_t unicode{0}; //!< Unicode value, if any.
  XBMCMod modifiers{XBMCKMOD_NONE}; //!< Kodi modifier flags.
  std::string code; //!< W3C KeyboardEvent.code.
  uint32_t nativeScancode{0}; //!< Opaque to the process backend; interpreted by the transport.
};

//! A mouse button using DOM MouseEvent.button values.
enum class WebPointerButton : uint8_t
{
  PRIMARY = 0,
  AUXILIARY = 1,
  SECONDARY = 2,
  BACK = 3,
  FORWARD = 4,
};

//! The phase of one neutral touch point.
enum class WebTouchAction : uint8_t
{
  DOWN,
  MOTION,
  UP,
};

//! A touch point in the page's surface coordinates.
struct WebTouchPoint
{
  int32_t id{0}; //!< Pointer identifier for this sequence.
  int32_t x{0}; //!< Horizontal page-surface coordinate.
  int32_t y{0}; //!< Vertical page-surface coordinate.
};

class IWebEngineChannelObserver
{
public:
  virtual ~IWebEngineChannelObserver() = default;
  //! Called on the channel I/O thread; message bodies stay valid through this call.
  virtual void OnEngineChannelMessage(unsigned int run, const WebChannelMessage& message) = 0;
  //! Called on the channel I/O thread at EOF or framing violation.
  virtual void OnEngineChannelEnded(unsigned int run, bool violation) = 0;
};

class IWebEngineChannel : public IWebChannelTransport
{
public:
  virtual ~IWebEngineChannel() = default;
  //! Queue a message from any thread; returns without waiting for carriage I/O.
  void Send(const WebChannelMessage& message) override = 0;
  //! Start channel I/O; caller thread, may block during setup.
  virtual bool Start() = 0;
  //! Stop I/O, join its thread, and release carriage resources.
  virtual void Close() = 0;
};

//! Text state reported by a focused page field.
struct WebTextInputState
{
  bool enabled{false}; //!< A text field has focus.
  std::string surrounding; //!< Text around the caret.
  int32_t cursor{0}; //!< Byte offset of the caret.
  int32_t anchor{0}; //!< Byte offset of the selection anchor.
  uint32_t hint{0}; //!< Text-input content hint.
  uint32_t purpose{0}; //!< Text-input purpose.
  int32_t caretX{0}; //!< Caret x coordinate on the page surface.
  int32_t caretY{0}; //!< Caret y coordinate on the page surface.
  int32_t caretWidth{0}; //!< Caret width on the page surface.
  int32_t caretHeight{0}; //!< Caret height on the page surface.
};

class IWebEngineTransportObserver
{
public:
  virtual ~IWebEngineTransportObserver() = default;
  //! Program exit callback; called from the program watcher thread and does not block.
  virtual void OnEngineProgramExited(unsigned int run, int status) = 0;
  //! A channel message callback; called from the channel I/O thread and does not block.
  virtual void OnEngineChannelMessage(unsigned int run, const WebChannelMessage& message) = 0;
  //! Channel EOF or framing violation; called from the channel I/O thread and does not block.
  virtual void OnEngineChannelEnded(unsigned int run, bool violation) = 0;
  //! Called on the host thread; does not block.
  virtual void OnViewBound(WebViewId view) = 0;
  //! Called on the host thread; does not block.
  virtual void OnViewUnbound(WebViewId view) = 0;
  //! Called on the host thread; does not block.
  virtual void OnViewMapped(WebViewId view, bool mapped) = 0;
  //! Called on the host thread; does not block.
  virtual void OnViewBuffer(WebViewId view, WINDOWING::PageBuffer buffer) = 0;
  //! Called on the host thread; does not block.
  virtual void OnTextInputState(const std::optional<WebTextInputState>& state) = 0;
  //! Called on the host thread; does not block.
  virtual void OnClientConnectionEnded() = 0;
  //! Called on the host thread; does not block.
  virtual void OnTransportEnded() = 0;
  //! Called on the video socket thread; does not block.
  virtual void OnVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) = 0;
  //! Called on the video socket thread; does not block.
  virtual void OnVideoRect(const CRect& rect) = 0;
  //! Called on the video socket thread; does not block.
  virtual void OnVideoClear() = 0;
};

class IWebEngineTransport
{
public:
  virtual ~IWebEngineTransport() = default;
  //! Install before Start; caller thread, does not block.
  virtual void SetObserver(IWebEngineTransportObserver& observer) = 0;
  //! Start the page host; caller thread, may block during setup.
  virtual bool Start() = 0;
  //! Start one engine run and return its channel; caller thread, may block during setup.
  virtual std::unique_ptr<IWebEngineChannel> StartEngine(
      std::string program, std::map<std::string, std::string> environment, unsigned int run) = 0;
  //! Request engine termination; does not wait for process exit.
  virtual void TerminateEngine() = 0;
  //! Whether the running engine's files have been replaced; any thread, does not block beyond
  //! reading a few files.
  virtual bool EngineFilesReplaced() const = 0;
  //! Stop the page host; caller thread, may block while joining its thread.
  virtual void Stop() = 0;
  //! Whether Kodi's video layer socket is available; does not block.
  virtual bool HasVideoLayer() const = 0;
  //! Whether Kodi's audio socket is available; does not block.
  virtual bool HasAudio() const = 0;
  //! Whether the current settings and DRM device permit a video socket; does not block.
  virtual bool VideoLayerWanted() const = 0;
  //! Whether the current DRM formats differ from the last engine offer; does not block.
  virtual bool VideoPlaneOfferChanged() const = 0;
  //! Prepare the video socket and environment for an engine run; caller thread, may block.
  virtual void UpdateVideoLayer(WebViewId view,
                                std::map<std::string, std::string>& environment) = 0;
  //! Grant or withdraw Kodi's video layer; any thread, does not block.
  virtual void SetVideoLayerView(WebViewId view, bool granted) = 0;
  //! Set a view's video identifier; any thread, does not block.
  virtual void SetViewVideo(WebViewId view, std::string videoId) = 0;
  //! Close the view's video sinks; any thread, does not block.
  virtual void CloseVideoView(WebViewId view) = 0;
  //! End video sinks for the engine; any thread, does not block.
  virtual void EndVideoEngine() = 0;
  //! Return this transport's page source; does not block.
  virtual WINDOWING::PageSource GetPageSource() const = 0;
  //! Serve the client socket; any thread, does not block.
  virtual void ServeClient(int fd) = 0;
  //! Set output dimensions, mode and refresh; any thread, does not block.
  virtual void SetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz) = 0;
  //! Set scanout allocation preference; any thread, does not block.
  virtual void SetScanout(bool scanout) = 0;
  //! Complete a page layer frame; any thread, does not block.
  virtual void FrameDone() = 0;
  //! Set focus to the view's surface, or none; any thread, does not block.
  virtual void SetFocus(WebViewId view) = 0;
  //! Set a view's surface size; any thread, does not block.
  virtual void SetViewSize(WebViewId view, int32_t width, int32_t height) = 0;
  //! Show the surface's current buffer; any thread, does not block.
  virtual void ShowCurrentBuffer(WebViewId view) = 0;
  //! Send a host key code; any thread, does not block.
  virtual void SendKey(const WebInputKey& key, bool down) = 0;
  //! Send pointer motion; any thread, does not block.
  virtual void PointerMotion(int32_t x, int32_t y) = 0;
  //! Send a host pointer button; any thread, does not block.
  virtual void PointerButton(WebPointerButton button, bool down) = 0;
  //! Send a wheel delta; any thread, does not block.
  virtual void PointerWheel(int32_t value120) = 0;
  //! Send pointer leave; any thread, does not block.
  virtual void PointerLeave() = 0;
  //! Send a touch point; any thread, does not block.
  virtual void TouchPoint(const WebTouchPoint& point, WebTouchAction action) = 0;
  //! Finish the current touch frame; any thread, does not block.
  virtual void TouchFrame() = 0;
  //! Cancel the touch sequence; any thread, does not block.
  virtual void TouchCancel() = 0;
  //! Commit text in the focused field; any thread, does not block.
  virtual void CommitText(std::string text) = 0;
  //! Scroll the caret; any thread, does not block.
  virtual void ScrollCaret(int32_t x, int32_t y, int32_t pixels) = 0;
};

} // namespace KODI::WEB
