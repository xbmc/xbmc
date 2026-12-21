/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include "platform/posix/utils/FileHandle.h"

#include <cstdint>
#include <ctime>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <sys/types.h>

struct wl_client;
struct wl_display;
struct wl_event_loop;
struct wl_event_source;
struct wl_global;
struct wl_listener;
struct wl_resource;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace KODI
{
namespace WAYLANDHOST
{

class CWaylandBuffer;
class CWaylandSurface;

/*!
 * \brief What the focused page tells about its text input: the text around
 * the caret with the byte offsets of the caret and of the selection anchor,
 * the content type and the caret rectangle in surface coordinates
 */
struct TextInputState
{
  bool enabled{false};
  std::string surrounding;
  int32_t cursor{0};
  int32_t anchor{0};
  uint32_t hint{0};
  uint32_t purpose{0};
  int32_t caretX{0};
  int32_t caretY{0};
  int32_t caretWidth{0};
  int32_t caretHeight{0};

  bool IsHidden() const;
};

/*!
 * \brief A file descriptor of kodi_bridge_v1 and the size of what it holds
 */
struct BridgeBody
{
  UTILS::POSIX::CFileHandle fd;
  uint32_t size{0};
};

/*!
 * \brief A message of kodi_bridge_v1: its envelope and the bodies it refers to
 */
struct BridgeMessage
{
  BridgeBody envelope;
  std::vector<BridgeBody> bodies;
};

/*!
 * \brief Receives what the clients do. All methods run on the host thread.
 */
class IWaylandHostObserver
{
public:
  virtual ~IWaylandHostObserver() = default;

  virtual void OnSurfaceMapped(CWaylandSurface& surface) = 0;
  virtual void OnSurfaceUnmapped(CWaylandSurface& surface) = 0;
  virtual void OnSurfaceDestroyed(CWaylandSurface& surface) = 0;

  /*!
   * \brief The surface shows new content; the buffer is locked for the
   * observer, which unlocks it when it no longer needs the pixels
   */
  virtual void OnSurfaceFrame(CWaylandSurface& surface, std::shared_ptr<CWaylandBuffer> buffer) = 0;

  /*!
   * \brief A client ended, or could not be started (pid -1); status is -1
   * when it is unknown
   */
  virtual void OnClientExited(pid_t pid, int status) = 0;

  /*!
   * \brief The host thread stopped on an error: from now on no client is served, none is started
   * and none is seen to end; the running ones were asked to terminate
   */
  virtual void OnHostEnded() = 0;

  // kodi_bridge_v1, what the engine does; an observer may ignore any of it
  virtual void OnBridgeReady() {}
  virtual void OnBridgeViewBound(uint32_t view, CWaylandSurface& surface) {}
  virtual void OnBridgeViewUnbound(uint32_t view) {}
  virtual void OnBridgeMessage(BridgeMessage message) {}

  // zwp_text_input_v3: a text field of the focused page takes the focus,
  // then reports its text and caret after every change
  virtual void OnTextInputEnabled(const TextInputState& state) {}
  virtual void OnTextInputUpdated(const TextInputState& state) {}
  virtual void OnTextInputDisabled() {}
};

struct WaylandHostConfig
{
  int32_t width{0};
  int32_t height{0};
  int32_t refreshMilliHz{0};
  // the screen's size in millimetres, 0 when not known
  int32_t physicalWidth{0};
  int32_t physicalHeight{0};
  std::string renderDevicePath;
  // the display's KMS device, which scans out buffers on its planes; 0 when there is none
  dev_t scanoutDevice{0};
  std::string keyboardLayout;
};

/*!
 * \brief Functions posted from any thread for the host thread to run. A
 * consumer may hold the queue beyond the host's life; once the host has
 * closed it, posted functions are dropped.
 */
class CWaylandTaskQueue
{
public:
  CWaylandTaskQueue() = default;
  ~CWaylandTaskQueue();

  CWaylandTaskQueue(const CWaylandTaskQueue&) = delete;
  CWaylandTaskQueue& operator=(const CWaylandTaskQueue&) = delete;

  /*!
   * \brief Accept functions until Close(); returns an eventfd that becomes
   * readable when one is posted, or -1
   */
  int Open();
  void Close();

  // any thread
  void Post(std::function<void()> task);

  // host thread only
  void Run();

private:
  CCriticalSection m_lock;
  std::list<std::function<void()>> m_tasks;
  int m_wakeFd{-1};
};

/*!
 * \brief A Wayland compositor without a screen of its own: clients connect
 * through socket pairs handed to processes the host spawns, their buffers
 * are passed to the observer, and input comes from Kodi.
 */
class CWaylandHost : private CThread
{
public:
  CWaylandHost(IWaylandHostObserver& observer, WaylandHostConfig config);
  ~CWaylandHost() override;

  bool Start();
  void Stop();

  /*!
   * \brief Run a function on the host thread; any thread
   */
  void Post(std::function<void()> task);

  /*!
   * \brief Start a client process connected to this host; any thread
   */
  void SpawnClient(std::vector<std::string> argv, std::map<std::string, std::string> env);

  /*!
   * \brief Ask every client process to terminate; any thread
   */
  void TerminateClients();

  /*!
   * \brief Tell the clients the output's new mode and resize their surfaces
   * that have no size of their own to it; any thread
   */
  void SetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz);

  /*!
   * \brief Tell the clients to allocate their buffers for scanout by the display's KMS device
   * first, as a display plane shows them, or no longer; any thread
   */
  void SetScanout(bool scanout);

  // input injection; any thread
  void KeyboardKey(uint32_t evdevCode, bool pressed);
  void PointerMotion(int32_t x, int32_t y);
  void PointerButton(uint32_t evdevButton, bool pressed);
  void PointerAxis(int32_t value120);

  /*!
   * \brief The pointer left the focused surface, which it enters again with
   * its next motion; any thread
   */
  void PointerLeave();

  /*!
   * \brief Scroll the content under a point of the focused surface by a
   * number of pixels, as a touchpad would; a pointer that had left the
   * surface has left it again afterwards; any thread
   */
  void PointerScroll(int32_t x, int32_t y, int32_t pixels);

  /*!
   * \brief Touch points of the focused surface in surface coordinates; a
   * touch stays with the surface it went down on until its last point is
   * up; TouchFrame() ends a set of changes; any thread
   */
  void TouchDown(int32_t id, int32_t x, int32_t y);
  void TouchMotion(int32_t id, int32_t x, int32_t y);
  void TouchUp(int32_t id);
  void TouchFrame();
  void TouchCancel();

  /*!
   * \brief A display refresh has passed; any thread
   */
  void FrameDone();

  /*!
   * \brief Replace the surrounding text the enabled text input last reported;
   * any thread
   */
  void TextInputCommit(std::string text);

  /*!
   * \brief Send a message to the engine bound to kodi_bridge_v1, dropped while none is; any
   * thread
   */
  void BridgeSend(BridgeMessage message);

  /*!
   * \brief End the connection of the engine bound to kodi_bridge_v1 for a message Kodi cannot
   * take; any thread
   */
  void BridgeReject(std::string reason);

  /*!
   * \brief Give the keyboard focus to the surface bound to a view, 0 for none; any thread
   */
  void BridgeFocusView(uint32_t view);

  struct BridgeView
  {
    CWaylandHost* host{nullptr};
    wl_resource* resource{nullptr};
    uint32_t view{0};
    CWaylandSurface* surface{nullptr};
  };

  struct TextInput
  {
    CWaylandHost* host{nullptr};
    wl_resource* resource{nullptr};
    CWaylandSurface* surface{nullptr};
    TextInputState current;
    TextInputState pending;
    uint32_t serial{0};
    bool keyboardShown{false};
  };

  // host thread only
  wl_display* GetDisplay() const { return m_display; }
  void OnBridgeManagerDestroyed(wl_resource* manager);
  void OnBridgeReady(wl_resource* manager);
  void OnBridgeCreateView(wl_client* client,
                          wl_resource* manager,
                          uint32_t id,
                          uint32_t view,
                          wl_resource* surfaceResource);
  void OnBridgeViewDestroyed(BridgeView& view);
  void OnBridgeBody(wl_resource* manager, UTILS::POSIX::CFileHandle fd, uint32_t size);
  void OnBridgeMessage(wl_resource* manager, UTILS::POSIX::CFileHandle fd, uint32_t size);
  void AddTextInput(wl_client* client, uint32_t version, uint32_t id);
  void OnTextInputEnable(TextInput& input, bool enable);
  void OnTextInputSurroundingText(TextInput& input,
                                  const char* text,
                                  int32_t cursor,
                                  int32_t anchor);
  void OnTextInputContentType(TextInput& input, uint32_t hint, uint32_t purpose);
  void OnTextInputCursorRectangle(
      TextInput& input, int32_t x, int32_t y, int32_t width, int32_t height);
  void OnTextInputCommit(TextInput& input);
  void OnTextInputResourceDestroyed(TextInput& input);
  const WaylandHostConfig& GetConfig() const { return m_config; }
  const std::shared_ptr<CWaylandTaskQueue>& GetTaskQueue() const { return m_tasks; }
  uint32_t NextSerial();
  void OnSurfaceCreated(CWaylandSurface* surface);
  void OnSurfaceDestroyed(CWaylandSurface* surface);
  void OnSurfaceMapped(CWaylandSurface& surface);
  void OnSurfaceUnmapped(CWaylandSurface& surface);
  void OnSurfaceReleased(CWaylandSurface& surface);
  void OnSurfaceFrame(CWaylandSurface& surface, std::shared_ptr<CWaylandBuffer> buffer);
  void AddDmabufFeedback(wl_client* client, uint32_t version, uint32_t id);
  void RemoveDmabufFeedback(wl_resource* feedback);
  void AddKeyboard(wl_client* client, uint32_t version, uint32_t id);
  void RemoveKeyboard(wl_resource* keyboard);
  void AddPointer(wl_client* client, uint32_t version, uint32_t id);
  void RemovePointer(wl_resource* pointer);
  void AddTouch(wl_client* client, uint32_t version, uint32_t id);
  void RemoveTouch(wl_resource* touch);

protected:
  void Process() override;

private:
  struct ClientWatch;
  struct Client
  {
    CWaylandHost* host{nullptr};
    pid_t pid{-1};
    int pidfd{-1};
    wl_client* client{nullptr};
    //! Learns of the end of the client's connection
    std::unique_ptr<ClientWatch> watch;
    wl_event_source* exitSource{nullptr};
    bool terminating{false};
  };

  bool CreateGlobals();
  bool CreateKeymap();
  bool CreateFormatTable();
  static int SealedMemfd(const char* name, const void* data, size_t size);
  void DestroyAll();
  void DoSpawnClient(const std::vector<std::string>& argv,
                     const std::map<std::string, std::string>& env);
  void DoTerminateClients();
  void TerminateClient(Client& client);
  static bool HasExited(const Client& client);
  static void ReapClient(const Client& client);
  void DoKeyboardKey(uint32_t evdevCode, bool pressed);
  void DoPointerMotion(int32_t x, int32_t y);
  void DoPointerButton(uint32_t evdevButton, bool pressed);
  void DoPointerAxis(int32_t value120);
  void DoPointerScroll(int32_t x, int32_t y, int32_t pixels);
  void DoTouchDown(int32_t id, int32_t x, int32_t y);
  void DoTouchMotion(int32_t id, int32_t x, int32_t y);
  void DoTouchUp(int32_t id);
  void DoTouchFrame();
  void DoTouchCancel();
  void DoFrameDone();
  void DoSetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz);
  void SendOutputMode(wl_resource* output) const;
  void DoSetScanout(bool scanout);
  void SendDmabufFeedback(wl_resource* feedback);
  void SendDmabufTranche(wl_resource* feedback, dev_t target, uint32_t flags) const;
  void SetKeyboardFocus(CWaylandSurface* surface);
  void SendKeyboardEnter(CWaylandSurface& surface);
  void SendKeyboardEnterTo(wl_resource* keyboard, CWaylandSurface& surface);
  void SendKeyboardLeave(CWaylandSurface& surface);
  void SendPointerEnter(CWaylandSurface& surface);
  void SendPointerEnterTo(wl_resource* pointer, CWaylandSurface& surface);
  void SendPointerLeave();
  bool FollowKeyboardFocus();
  std::vector<wl_resource*> TouchesOfFocus() const;
  void SendModifiers();
  void OnClientExit(Client& client);
  void OnClientConnectionEnded(Client& client);

  static int OnWake(int fd, uint32_t mask, void* data);
  static int OnClientExitStatic(int fd, uint32_t mask, void* data);
  static void OnClientDestroyedStatic(wl_listener* listener, void* data);
  static int OnExitTimeout(void* data);

  // globals
  static void BindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindOutput(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void OutputDestroyed(wl_resource* resource);
  static void BindSeat(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindXdgWmBase(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindLinuxDmabuf(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindPresentation(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindTextInputManager(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindBridgeManager(wl_client* client, void* data, uint32_t version, uint32_t id);

  void DoBridgeSend(const BridgeMessage& message);
  void DoBridgeReject(const std::string& reason);
  void DoBridgeFocusView(uint32_t view);
  BridgeView* BridgeViewOf(const CWaylandSurface* surface);

  void SendTextInputFocus(CWaylandSurface* surface, bool entered);
  void ResetTextInput(TextInput& input);

  IWaylandHostObserver& m_observer;
  // changed only on the host thread
  WaylandHostConfig m_config;

  wl_display* m_display{nullptr};
  wl_event_loop* m_loop{nullptr};
  wl_event_source* m_wakeSource{nullptr};
  wl_event_source* m_exitTimerSource{nullptr};
  std::vector<wl_global*> m_globals;

  const std::shared_ptr<CWaylandTaskQueue> m_tasks{std::make_shared<CWaylandTaskQueue>()};

  std::list<Client> m_clients;
  std::list<CWaylandSurface*> m_surfaces;
  std::list<TextInput> m_textInputs;
  wl_resource* m_bridgeManager{nullptr};
  std::vector<BridgeBody> m_bridgeBodies;
  std::list<BridgeView> m_bridgeViews;
  uint32_t m_bridgeFocus{0};
  std::list<wl_resource*> m_outputs;
  std::list<wl_resource*> m_keyboards;
  std::list<wl_resource*> m_pointers;
  std::list<wl_resource*> m_touches;
  CWaylandSurface* m_keyboardFocus{nullptr};
  CWaylandSurface* m_pointerFocus{nullptr};
  int32_t m_pointerX{0};
  int32_t m_pointerY{0};
  CWaylandSurface* m_touchFocus{nullptr};
  std::set<int32_t> m_touchIds;

  xkb_context* m_xkbContext{nullptr};
  xkb_keymap* m_xkbKeymap{nullptr};
  xkb_state* m_xkbState{nullptr};
  int m_keymapFd{-1};
  size_t m_keymapSize{0};
  uint32_t m_modsDepressed{0};
  uint32_t m_modsLatched{0};
  uint32_t m_modsLocked{0};
  uint32_t m_modsGroup{0};

  int m_formatTableFd{-1};
  size_t m_formatTableSize{0};
  dev_t m_renderDevice{0};
  std::list<wl_resource*> m_dmabufFeedbacks;
  bool m_scanout{false};

  uint32_t m_serial{0};
};

} // namespace WAYLANDHOST
} // namespace KODI
