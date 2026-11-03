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
#include <memory>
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
   * \brief A client's connection ended; a client that runs on is told to
   * terminate by the observer, whose end report may come after this
   */
  virtual void OnClientConnectionEnded() {}

  /*!
   * \brief The host thread stopped on an error: from now on no client is served, none is started
   * and none is seen to end; the running ones were asked to terminate
   */
  virtual void OnHostEnded() = 0;
};

/*!
 * \brief The XDG base directories a client keeps its files in; an empty one leaves
 * the variable Kodi's environment has
 */
struct WaylandClientDirectories
{
  std::string data;
  std::string config;
  std::string state;
  std::string cache;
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
 * through socket pairs whose end the host is handed, their buffers are
 * passed to the observer, and input comes from Kodi.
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
   * \brief Serve the connected end of an AF_UNIX stream socket as a client
   * of this host; any thread
   */
  void ServeClient(UTILS::POSIX::CFileHandle socket);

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

  /*!
   * \brief A display refresh has passed; any thread
   */
  void FrameDone();

  // host thread only
  wl_display* GetDisplay() const { return m_display; }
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

protected:
  void Process() override;

private:
  struct ClientWatch;
  struct Client
  {
    CWaylandHost* host{nullptr};
    wl_client* client{nullptr};
    //! Learns of the end of the client's connection
    std::unique_ptr<ClientWatch> watch;
  };

  bool CreateGlobals();
  bool CreateKeymap();
  bool CreateFormatTable();
  static int SealedMemfd(const char* name, const void* data, size_t size);
  void DestroyAll();
  void DoServeClient(UTILS::POSIX::CFileHandle& socket);
  void DoFrameDone();
  void DoSetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz);
  void SendOutputMode(wl_resource* output) const;
  void DoSetScanout(bool scanout);
  void SendDmabufFeedback(wl_resource* feedback);
  void SendDmabufTranche(wl_resource* feedback, dev_t target, uint32_t flags) const;
  void OnClientConnectionEnded(Client& client);

  static int OnWake(int fd, uint32_t mask, void* data);
  static void OnClientDestroyedStatic(wl_listener* listener, void* data);

  // globals
  static void BindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindOutput(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void OutputDestroyed(wl_resource* resource);
  static void BindXdgWmBase(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindLinuxDmabuf(wl_client* client, void* data, uint32_t version, uint32_t id);
  static void BindPresentation(wl_client* client, void* data, uint32_t version, uint32_t id);

  IWaylandHostObserver& m_observer;
  // changed only on the host thread
  WaylandHostConfig m_config;

  wl_display* m_display{nullptr};
  wl_event_loop* m_loop{nullptr};
  wl_event_source* m_wakeSource{nullptr};
  std::vector<wl_global*> m_globals;

  const std::shared_ptr<CWaylandTaskQueue> m_tasks{std::make_shared<CWaylandTaskQueue>()};

  std::list<Client> m_clients;
  std::list<CWaylandSurface*> m_surfaces;
  std::list<wl_resource*> m_outputs;

  xkb_context* m_xkbContext{nullptr};
  xkb_keymap* m_xkbKeymap{nullptr};
  xkb_state* m_xkbState{nullptr};
  int m_keymapFd{-1};
  size_t m_keymapSize{0};

  int m_formatTableFd{-1};
  size_t m_formatTableSize{0};
  dev_t m_renderDevice{0};
  std::list<wl_resource*> m_dmabufFeedbacks;
  bool m_scanout{false};

  uint32_t m_serial{0};
};

} // namespace WAYLANDHOST
} // namespace KODI
