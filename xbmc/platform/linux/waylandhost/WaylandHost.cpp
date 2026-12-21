/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WaylandHost.h"

#include "WaylandBuffer.h"
#include "WaylandSurface.h"
#include "utils/log.h"

#include "platform/posix/utils/Descriptors.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <signal.h>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <kodi-bridge-v1-server-protocol.h>
#include <linux-dmabuf-v1-server-protocol.h>
#include <poll.h>
#include <presentation-time-server-protocol.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <text-input-unstable-v3-server-protocol.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <xdg-shell-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

extern char** environ;

using namespace KODI::WAYLANDHOST;

namespace
{

constexpr uint32_t COMPOSITOR_VERSION = 5;
constexpr uint32_t OUTPUT_VERSION = 2;
constexpr uint32_t SEAT_VERSION = 7;
constexpr uint32_t XDG_WM_BASE_VERSION = 1;
constexpr uint32_t LINUX_DMABUF_VERSION = 4;
constexpr uint32_t PRESENTATION_VERSION = 1;
constexpr uint32_t TEXT_INPUT_VERSION = 1;
constexpr uint32_t BRIDGE_MANAGER_VERSION = 1;
// a client blocked in teardown, e.g. on a stale network mount, is killed after this
constexpr std::chrono::seconds CLIENT_EXIT_TIMEOUT{25};

// evdev key codes map to xkb key codes with this offset (xkbcommon convention)
constexpr uint32_t XKB_KEYCODE_OFFSET = 8;

// one wheel click is 120 in axis_value120 units and 15 on the wl_pointer axis
// (the libinput convention every compositor follows)
constexpr int32_t AXIS_UNITS_PER_VALUE120 = 8;

constexpr uint32_t DMABUF_FORMATS[] = {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888,
                                       DRM_FORMAT_ABGR8888, DRM_FORMAT_XBGR8888};

struct FormatTableEntry
{
  uint32_t format;
  uint32_t padding;
  uint64_t modifier;
};

timespec Now()
{
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now;
}

uint32_t Milliseconds(const timespec& now)
{
  return static_cast<uint32_t>(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

CWaylandHost& HostOf(wl_resource* resource)
{
  return *static_cast<CWaylandHost*>(wl_resource_get_user_data(resource));
}

CWaylandSurface* SurfaceOf(wl_resource* resource)
{
  return static_cast<CWaylandSurface*>(wl_resource_get_user_data(resource));
}

void DestroyResource(wl_client*, wl_resource* resource)
{
  wl_resource_destroy(resource);
}

void Ignore(wl_client*, wl_resource*)
{
}

void Ignore(wl_client*, wl_resource*, uint32_t)
{
}

void Ignore(wl_client*, wl_resource*, int32_t)
{
}

void Ignore(wl_client*, wl_resource*, int32_t, int32_t)
{
}

void Ignore(wl_client*, wl_resource*, wl_resource*)
{
}

void Ignore(wl_client*, wl_resource*, const char*)
{
}

void Ignore(wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t)
{
}

void Ignore(wl_client*, wl_resource*, wl_resource*, uint32_t)
{
}

void Ignore(wl_client*, wl_resource*, wl_resource*, uint32_t, uint32_t)
{
}

void Ignore(wl_client*, wl_resource*, wl_resource*, uint32_t, int32_t, int32_t)
{
}

void Ignore(wl_client*, wl_resource*, uint32_t, wl_resource*, int32_t, int32_t)
{
}

// wl_surface

void SurfaceAttach(wl_client*, wl_resource* resource, wl_resource* buffer, int32_t, int32_t)
{
  if (auto* surface = SurfaceOf(resource))
    surface->Attach(buffer);
}

void SurfaceFrame(wl_client* client, wl_resource* resource, uint32_t id)
{
  wl_resource* callback = wl_resource_create(client, &wl_callback_interface, 1, id);
  if (!callback)
  {
    wl_client_post_no_memory(client);
    return;
  }

  if (auto* surface = SurfaceOf(resource))
    surface->Frame(callback);
  else
    wl_resource_destroy(callback);
}

void SurfaceCommit(wl_client*, wl_resource* resource)
{
  if (auto* surface = SurfaceOf(resource))
    surface->Commit();
}

// filled by name: newer protocol headers add requests above the version advertised
constexpr struct wl_surface_interface SURFACE_IMPL = []
{
  struct wl_surface_interface impl = {};
  impl.destroy = DestroyResource;
  impl.attach = SurfaceAttach;
  impl.damage = Ignore;
  impl.frame = SurfaceFrame;
  impl.set_opaque_region = Ignore;
  impl.set_input_region = Ignore;
  impl.commit = SurfaceCommit;
  impl.set_buffer_transform = Ignore;
  impl.set_buffer_scale = Ignore;
  impl.damage_buffer = Ignore;
  impl.offset = Ignore;
  return impl;
}();

void SurfaceResourceDestroyed(wl_resource* resource)
{
  auto* surface = SurfaceOf(resource);
  if (!surface)
    return;

  surface->OnResourceDestroyed();
  delete surface;
}

const struct wl_region_interface REGION_IMPL = {
    DestroyResource,
    Ignore,
    Ignore,
};

// wl_compositor

void CompositorCreateSurface(wl_client* client, wl_resource* resource, uint32_t id)
{
  wl_resource* surfaceResource =
      wl_resource_create(client, &wl_surface_interface, wl_resource_get_version(resource), id);
  if (!surfaceResource)
  {
    wl_client_post_no_memory(client);
    return;
  }

  auto* surface = new CWaylandSurface(HostOf(resource), surfaceResource);
  wl_resource_set_implementation(surfaceResource, &SURFACE_IMPL, surface, SurfaceResourceDestroyed);
}

void CompositorCreateRegion(wl_client* client, wl_resource* resource, uint32_t id)
{
  wl_resource* region =
      wl_resource_create(client, &wl_region_interface, wl_resource_get_version(resource), id);
  if (!region)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(region, &REGION_IMPL, nullptr, nullptr);
}

constexpr struct wl_compositor_interface COMPOSITOR_IMPL = []
{
  struct wl_compositor_interface impl = {};
  impl.create_surface = CompositorCreateSurface;
  impl.create_region = CompositorCreateRegion;
  return impl;
}();

// xdg_wm_base

const struct xdg_positioner_interface POSITIONER_IMPL = {
    DestroyResource, Ignore, Ignore, Ignore, Ignore, Ignore, Ignore, Ignore, Ignore, Ignore,
};

const struct xdg_toplevel_interface TOPLEVEL_IMPL = {
    DestroyResource, Ignore, Ignore, Ignore, Ignore, Ignore, Ignore,
    Ignore,          Ignore, Ignore, Ignore, Ignore, Ignore, Ignore,
};

void ToplevelResourceDestroyed(wl_resource* resource)
{
  if (auto* surface = SurfaceOf(resource))
    surface->SetXdgToplevel(nullptr);
}

void XdgSurfaceGetToplevel(wl_client* client, wl_resource* resource, uint32_t id)
{
  auto* surface = SurfaceOf(resource);
  wl_resource* toplevel =
      wl_resource_create(client, &xdg_toplevel_interface, wl_resource_get_version(resource), id);
  if (!toplevel)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(toplevel, &TOPLEVEL_IMPL, surface, ToplevelResourceDestroyed);
  if (surface)
    surface->SetXdgToplevel(toplevel);
}

void XdgSurfaceGetPopup(wl_client*, wl_resource* resource, uint32_t, wl_resource*, wl_resource*)
{
  wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE, "popups are not supported");
}

void XdgSurfaceAckConfigure(wl_client*, wl_resource* resource, uint32_t serial)
{
  if (auto* surface = SurfaceOf(resource))
    surface->AckConfigure(serial);
}

const struct xdg_surface_interface XDG_SURFACE_IMPL = {
    DestroyResource, XdgSurfaceGetToplevel, XdgSurfaceGetPopup, Ignore, XdgSurfaceAckConfigure,
};

void XdgSurfaceResourceDestroyed(wl_resource* resource)
{
  if (auto* surface = SurfaceOf(resource))
    surface->SetXdgSurface(nullptr);
}

void WmBaseCreatePositioner(wl_client* client, wl_resource* resource, uint32_t id)
{
  wl_resource* positioner =
      wl_resource_create(client, &xdg_positioner_interface, wl_resource_get_version(resource), id);
  if (!positioner)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(positioner, &POSITIONER_IMPL, nullptr, nullptr);
}

void WmBaseGetXdgSurface(wl_client* client,
                         wl_resource* resource,
                         uint32_t id,
                         wl_resource* surfaceResource)
{
  auto* surface = SurfaceOf(surfaceResource);
  wl_resource* xdgSurface =
      wl_resource_create(client, &xdg_surface_interface, wl_resource_get_version(resource), id);
  if (!xdgSurface)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(xdgSurface, &XDG_SURFACE_IMPL, surface,
                                 XdgSurfaceResourceDestroyed);
  if (surface)
    surface->SetXdgSurface(xdgSurface);
}

const struct xdg_wm_base_interface WM_BASE_IMPL = {
    DestroyResource,
    WmBaseCreatePositioner,
    WmBaseGetXdgSurface,
    Ignore,
};

// zwp_linux_dmabuf_v1

struct BufferParams
{
  CWaylandHost* host{nullptr};
  std::array<DmaBufPlane, CWaylandBuffer::MAX_PLANES> planes;
  uint64_t modifier{DRM_FORMAT_MOD_INVALID};
  unsigned int planeCount{0};
  bool used{false};
};

void BufferResourceDestroyed(wl_resource* resource)
{
  auto* holder = static_cast<std::shared_ptr<CWaylandBuffer>*>(wl_resource_get_user_data(resource));
  if (!holder)
    return;

  (*holder)->SetResource(nullptr);
  delete holder;
}

const struct wl_buffer_interface BUFFER_IMPL = {
    DestroyResource,
};

void ParamsAdd(wl_client*,
               wl_resource* resource,
               int32_t fd,
               uint32_t planeIdx,
               uint32_t offset,
               uint32_t stride,
               uint32_t modifierHi,
               uint32_t modifierLo)
{
  auto* params = static_cast<BufferParams*>(wl_resource_get_user_data(resource));
  if (params->used)
  {
    close(fd);
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
                           "params were already used to create a wl_buffer");
    return;
  }
  if (planeIdx >= CWaylandBuffer::MAX_PLANES)
  {
    close(fd);
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX,
                           "plane index %u is too large", planeIdx);
    return;
  }
  if (params->planes[planeIdx].fd >= 0)
  {
    close(fd);
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET,
                           "plane %u was already set", planeIdx);
    return;
  }

  params->planes[planeIdx] = {fd, offset, stride};
  params->modifier = (static_cast<uint64_t>(modifierHi) << 32) | modifierLo;
  if (planeIdx >= params->planeCount)
    params->planeCount = planeIdx + 1;
}

bool FormatSupported(uint32_t format)
{
  return std::find(std::begin(DMABUF_FORMATS), std::end(DMABUF_FORMATS), format) !=
         std::end(DMABUF_FORMATS);
}

wl_resource* ParamsCreateBuffer(wl_client* client,
                                wl_resource* resource,
                                uint32_t bufferId,
                                int32_t width,
                                int32_t height,
                                uint32_t format,
                                uint32_t flags)
{
  auto* params = static_cast<BufferParams*>(wl_resource_get_user_data(resource));
  if (params->used)
  {
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
                           "params were already used to create a wl_buffer");
    return nullptr;
  }
  params->used = true;

  for (unsigned int i = 0; i < params->planeCount; ++i)
  {
    if (params->planes[i].fd < 0)
    {
      wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE,
                             "plane %u is missing", i);
      return nullptr;
    }
  }
  if (params->planeCount == 0)
  {
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE,
                           "no planes were added");
    return nullptr;
  }
  if (width <= 0 || height <= 0)
  {
    wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS,
                           "invalid buffer size %dx%d", width, height);
    return nullptr;
  }
  if (!FormatSupported(format) || flags != 0)
  {
    zwp_linux_buffer_params_v1_send_failed(resource);
    return nullptr;
  }

  wl_resource* buffer = wl_resource_create(client, &wl_buffer_interface, 1, bufferId);
  if (!buffer)
  {
    wl_client_post_no_memory(client);
    return nullptr;
  }

  auto* holder = new std::shared_ptr<CWaylandBuffer>(
      std::make_shared<CWaylandBuffer>(params->host->GetTaskQueue(), width, height, format,
                                       params->modifier, params->planes, params->planeCount));
  for (auto& plane : params->planes)
    plane.fd = -1;
  (*holder)->SetResource(buffer);
  wl_resource_set_implementation(buffer, &BUFFER_IMPL, holder, BufferResourceDestroyed);
  return buffer;
}

void ParamsCreate(wl_client* client,
                  wl_resource* resource,
                  int32_t width,
                  int32_t height,
                  uint32_t format,
                  uint32_t flags)
{
  wl_resource* buffer = ParamsCreateBuffer(client, resource, 0, width, height, format, flags);
  if (buffer)
    zwp_linux_buffer_params_v1_send_created(resource, buffer);
}

void ParamsCreateImmed(wl_client* client,
                       wl_resource* resource,
                       uint32_t bufferId,
                       int32_t width,
                       int32_t height,
                       uint32_t format,
                       uint32_t flags)
{
  ParamsCreateBuffer(client, resource, bufferId, width, height, format, flags);
}

constexpr struct zwp_linux_buffer_params_v1_interface PARAMS_IMPL = []
{
  struct zwp_linux_buffer_params_v1_interface impl = {};
  impl.destroy = DestroyResource;
  impl.add = ParamsAdd;
  impl.create = ParamsCreate;
  impl.create_immed = ParamsCreateImmed;
  return impl;
}();

void ParamsResourceDestroyed(wl_resource* resource)
{
  auto* params = static_cast<BufferParams*>(wl_resource_get_user_data(resource));
  for (auto& plane : params->planes)
  {
    if (plane.fd >= 0)
      close(plane.fd);
  }
  delete params;
}

void DmabufCreateParams(wl_client* client, wl_resource* resource, uint32_t id)
{
  wl_resource* params = wl_resource_create(client, &zwp_linux_buffer_params_v1_interface,
                                           wl_resource_get_version(resource), id);
  if (!params)
  {
    wl_client_post_no_memory(client);
    return;
  }

  auto* state = new BufferParams;
  state->host = &HostOf(resource);
  wl_resource_set_implementation(params, &PARAMS_IMPL, state, ParamsResourceDestroyed);
}

const struct zwp_linux_dmabuf_feedback_v1_interface FEEDBACK_IMPL = {
    DestroyResource,
};

void DmabufFeedbackResourceDestroyed(wl_resource* resource)
{
  HostOf(resource).RemoveDmabufFeedback(resource);
}

void DmabufGetFeedback(wl_client* client, wl_resource* resource, uint32_t id, wl_resource*)
{
  HostOf(resource).AddDmabufFeedback(client, wl_resource_get_version(resource), id);
}

void DmabufGetDefaultFeedback(wl_client* client, wl_resource* resource, uint32_t id)
{
  DmabufGetFeedback(client, resource, id, nullptr);
}

const struct zwp_linux_dmabuf_v1_interface DMABUF_IMPL = {
    DestroyResource,
    DmabufCreateParams,
    DmabufGetDefaultFeedback,
    DmabufGetFeedback,
};

// wl_seat

const struct wl_pointer_interface POINTER_IMPL = {
    Ignore,
    DestroyResource,
};

const struct wl_keyboard_interface KEYBOARD_IMPL = {
    DestroyResource,
};

const struct wl_touch_interface TOUCH_IMPL = {
    DestroyResource,
};

void PointerResourceDestroyed(wl_resource* resource)
{
  HostOf(resource).RemovePointer(resource);
}

void KeyboardResourceDestroyed(wl_resource* resource)
{
  HostOf(resource).RemoveKeyboard(resource);
}

void TouchResourceDestroyed(wl_resource* resource)
{
  HostOf(resource).RemoveTouch(resource);
}

void SeatGetPointer(wl_client* client, wl_resource* resource, uint32_t id)
{
  HostOf(resource).AddPointer(client, wl_resource_get_version(resource), id);
}

void SeatGetKeyboard(wl_client* client, wl_resource* resource, uint32_t id)
{
  HostOf(resource).AddKeyboard(client, wl_resource_get_version(resource), id);
}

void SeatGetTouch(wl_client* client, wl_resource* resource, uint32_t id)
{
  HostOf(resource).AddTouch(client, wl_resource_get_version(resource), id);
}

const struct wl_seat_interface SEAT_IMPL = {
    SeatGetPointer,
    SeatGetKeyboard,
    SeatGetTouch,
    DestroyResource,
};

// wp_presentation

void PresentationFeedback(wl_client* client,
                          wl_resource* resource,
                          wl_resource* surfaceResource,
                          uint32_t id)
{
  wl_resource* feedback = wl_resource_create(client, &wp_presentation_feedback_interface,
                                             wl_resource_get_version(resource), id);
  if (!feedback)
  {
    wl_client_post_no_memory(client);
    return;
  }

  auto* surface = SurfaceOf(surfaceResource);
  if (surface)
    surface->AddPresentationFeedback(feedback);
  else
  {
    wp_presentation_feedback_send_discarded(feedback);
    wl_resource_destroy(feedback);
  }
}

const struct wp_presentation_interface PRESENTATION_IMPL = {
    DestroyResource,
    PresentationFeedback,
};

// zwp_text_input_v3

CWaylandHost::TextInput* TextInputOf(wl_resource* resource)
{
  return static_cast<CWaylandHost::TextInput*>(wl_resource_get_user_data(resource));
}

void TextInputEnable(wl_client*, wl_resource* resource)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputEnable(*input, true);
}

void TextInputDisable(wl_client*, wl_resource* resource)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputEnable(*input, false);
}

void TextInputSetSurroundingText(
    wl_client*, wl_resource* resource, const char* text, int32_t cursor, int32_t anchor)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputSurroundingText(*input, text, cursor, anchor);
}

void TextInputSetContentType(wl_client*, wl_resource* resource, uint32_t hint, uint32_t purpose)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputContentType(*input, hint, purpose);
}

void TextInputSetCursorRectangle(
    wl_client*, wl_resource* resource, int32_t x, int32_t y, int32_t width, int32_t height)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputCursorRectangle(*input, x, y, width, height);
}

void TextInputCommit(wl_client*, wl_resource* resource)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputCommit(*input);
}

constexpr struct zwp_text_input_v3_interface TEXT_INPUT_IMPL = []
{
  struct zwp_text_input_v3_interface impl = {};
  impl.destroy = DestroyResource;
  impl.enable = TextInputEnable;
  impl.disable = TextInputDisable;
  impl.set_surrounding_text = TextInputSetSurroundingText;
  impl.set_text_change_cause = Ignore;
  impl.set_content_type = TextInputSetContentType;
  impl.set_cursor_rectangle = TextInputSetCursorRectangle;
  impl.commit = TextInputCommit;
  return impl;
}();

void TextInputResourceDestroyed(wl_resource* resource)
{
  if (auto* input = TextInputOf(resource))
    input->host->OnTextInputResourceDestroyed(*input);
}

void TextInputManagerGetTextInput(wl_client* client,
                                  wl_resource* resource,
                                  uint32_t id,
                                  wl_resource*)
{
  HostOf(resource).AddTextInput(client, wl_resource_get_version(resource), id);
}

const struct zwp_text_input_manager_v3_interface TEXT_INPUT_MANAGER_IMPL = {
    DestroyResource,
    TextInputManagerGetTextInput,
};

CWaylandHost::BridgeView* BridgeViewOf(wl_resource* resource)
{
  return static_cast<CWaylandHost::BridgeView*>(wl_resource_get_user_data(resource));
}

const struct kodi_bridge_view_v1_interface BRIDGE_VIEW_IMPL = {
    DestroyResource,
};

void BridgeViewResourceDestroyed(wl_resource* resource)
{
  if (auto* view = BridgeViewOf(resource))
    view->host->OnBridgeViewDestroyed(*view);
}

void BridgeManagerReady(wl_client*, wl_resource* resource)
{
  HostOf(resource).OnBridgeReady(resource);
}

void BridgeManagerCreateView(
    wl_client* client, wl_resource* resource, uint32_t id, uint32_t view, wl_resource* surface)
{
  HostOf(resource).OnBridgeCreateView(client, resource, id, view, surface);
}

void BridgeManagerBody(wl_client*, wl_resource* resource, int32_t fd, uint32_t size)
{
  HostOf(resource).OnBridgeBody(resource, KODI::UTILS::POSIX::CFileHandle(fd), size);
}

void BridgeManagerMessage(wl_client*, wl_resource* resource, int32_t fd, uint32_t size)
{
  HostOf(resource).OnBridgeMessage(resource, KODI::UTILS::POSIX::CFileHandle(fd), size);
}

const struct kodi_bridge_manager_v1_interface BRIDGE_MANAGER_IMPL = {
    DestroyResource,   BridgeManagerReady,   BridgeManagerCreateView,
    BridgeManagerBody, BridgeManagerMessage,
};

void BridgeManagerResourceDestroyed(wl_resource* resource)
{
  HostOf(resource).OnBridgeManagerDestroyed(resource);
}

wl_resource* BindGlobal(wl_client* client,
                        const wl_interface& interface,
                        uint32_t version,
                        uint32_t maxVersion,
                        uint32_t id,
                        const void* implementation,
                        void* data)
{
  wl_resource* resource = wl_resource_create(client, &interface, std::min(version, maxVersion), id);
  if (!resource)
  {
    wl_client_post_no_memory(client);
    return nullptr;
  }

  wl_resource_set_implementation(resource, implementation, data, nullptr);
  return resource;
}

} // unnamed namespace

CWaylandTaskQueue::~CWaylandTaskQueue()
{
  Close();
}

int CWaylandTaskQueue::Open()
{
  std::unique_lock lock(m_lock);
  if (m_wakeFd < 0)
    m_wakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  return m_wakeFd;
}

void CWaylandTaskQueue::Close()
{
  std::unique_lock lock(m_lock);
  m_tasks.clear();
  if (m_wakeFd >= 0)
    close(m_wakeFd);
  m_wakeFd = -1;
}

void CWaylandTaskQueue::Post(std::function<void()> task)
{
  std::unique_lock lock(m_lock);
  if (m_wakeFd < 0)
    return;

  m_tasks.push_back(std::move(task));
  const uint64_t one = 1;
  if (write(m_wakeFd, &one, sizeof(one)) != sizeof(one))
    CLog::Log(LOGERROR, "CWaylandTaskQueue::{}: wake failed: {}", __FUNCTION__, strerror(errno));
}

void CWaylandTaskQueue::Run()
{
  std::list<std::function<void()>> tasks;
  {
    std::unique_lock lock(m_lock);
    tasks.swap(m_tasks);
  }

  for (auto& task : tasks)
    task();
}

CWaylandHost::CWaylandHost(IWaylandHostObserver& observer, WaylandHostConfig config)
  : CThread("waylandhost"),
    m_observer(observer),
    m_config(std::move(config))
{
}

CWaylandHost::~CWaylandHost()
{
  Stop();
}

bool CWaylandHost::Start()
{
  if (m_display)
    return true;

  m_display = wl_display_create();
  if (!m_display)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: failed to create the display", __FUNCTION__);
    return false;
  }
  m_loop = wl_display_get_event_loop(m_display);

  const int wakeFd = m_tasks->Open();
  if (wakeFd < 0)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: eventfd failed: {}", __FUNCTION__, strerror(errno));
    DestroyAll();
    return false;
  }
  m_wakeSource = wl_event_loop_add_fd(m_loop, wakeFd, WL_EVENT_READABLE, OnWake, this);
  m_exitTimerSource = wl_event_loop_add_timer(m_loop, OnExitTimeout, this);

  if (!CreateKeymap() || !CreateFormatTable() || !CreateGlobals())
  {
    DestroyAll();
    return false;
  }

  Create();
  return true;
}

void CWaylandHost::Stop()
{
  if (!m_display)
    return;

  m_bStop = true;
  Post([]() {});
  StopThread(true);
  DestroyAll();
}

void CWaylandHost::Post(std::function<void()> task)
{
  m_tasks->Post(std::move(task));
}

void CWaylandHost::SpawnClient(std::vector<std::string> argv,
                               std::map<std::string, std::string> env)
{
  Post([this, argv = std::move(argv), env = std::move(env)]() { DoSpawnClient(argv, env); });
}

void CWaylandHost::TerminateClients()
{
  Post([this]() { DoTerminateClients(); });
}

void CWaylandHost::KeyboardKey(uint32_t evdevCode, bool pressed)
{
  Post([this, evdevCode, pressed]() { DoKeyboardKey(evdevCode, pressed); });
}

void CWaylandHost::PointerMotion(int32_t x, int32_t y)
{
  Post([this, x, y]() { DoPointerMotion(x, y); });
}

void CWaylandHost::PointerButton(uint32_t evdevButton, bool pressed)
{
  Post([this, evdevButton, pressed]() { DoPointerButton(evdevButton, pressed); });
}

void CWaylandHost::PointerAxis(int32_t value120)
{
  Post([this, value120]() { DoPointerAxis(value120); });
}

void CWaylandHost::PointerLeave()
{
  Post([this]() { SendPointerLeave(); });
}

void CWaylandHost::PointerScroll(int32_t x, int32_t y, int32_t pixels)
{
  Post([this, x, y, pixels]() { DoPointerScroll(x, y, pixels); });
}

void CWaylandHost::TouchDown(int32_t id, int32_t x, int32_t y)
{
  Post([this, id, x, y]() { DoTouchDown(id, x, y); });
}

void CWaylandHost::TouchMotion(int32_t id, int32_t x, int32_t y)
{
  Post([this, id, x, y]() { DoTouchMotion(id, x, y); });
}

void CWaylandHost::TouchUp(int32_t id)
{
  Post([this, id]() { DoTouchUp(id); });
}

void CWaylandHost::TouchFrame()
{
  Post([this]() { DoTouchFrame(); });
}

void CWaylandHost::TouchCancel()
{
  Post([this]() { DoTouchCancel(); });
}

void CWaylandHost::FrameDone()
{
  Post([this]() { DoFrameDone(); });
}

uint32_t CWaylandHost::NextSerial()
{
  return ++m_serial;
}

void CWaylandHost::Process()
{
  while (!m_bStop)
  {
    wl_display_flush_clients(m_display);
    if (wl_event_loop_dispatch(m_loop, -1) < 0 && errno != EINTR)
    {
      CLog::Log(LOGERROR, "CWaylandHost::{}: event loop failed: {}", __FUNCTION__, strerror(errno));
      break;
    }
  }
  if (m_bStop)
    return;

  DoTerminateClients();
  m_observer.OnHostEnded();
}

int CWaylandHost::OnWake(int fd, uint32_t, void* data)
{
  uint64_t count;
  while (read(fd, &count, sizeof(count)) == sizeof(count))
  {
  }

  static_cast<CWaylandHost*>(data)->m_tasks->Run();
  return 0;
}

bool CWaylandHost::CreateKeymap()
{
  m_xkbContext = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (!m_xkbContext)
    return false;

  xkb_rule_names names{};
  names.layout = m_config.keyboardLayout.empty() ? nullptr : m_config.keyboardLayout.c_str();
  m_xkbKeymap = xkb_keymap_new_from_names(m_xkbContext, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (!m_xkbKeymap)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: no keymap for layout \"{}\"", __FUNCTION__,
              m_config.keyboardLayout);
    return false;
  }
  m_xkbState = xkb_state_new(m_xkbKeymap);

  char* keymapString = xkb_keymap_get_as_string(m_xkbKeymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  if (!keymapString)
    return false;

  m_keymapSize = strlen(keymapString) + 1;
  m_keymapFd = SealedMemfd("kodi-keymap", keymapString, m_keymapSize);
  free(keymapString);
  return m_keymapFd >= 0;
}

bool CWaylandHost::CreateFormatTable()
{
  struct stat st = {};
  if (stat(m_config.renderDevicePath.c_str(), &st) != 0)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: cannot stat render device {}: {}", __FUNCTION__,
              m_config.renderDevicePath, strerror(errno));
    return false;
  }
  m_renderDevice = st.st_rdev;

  std::vector<FormatTableEntry> table;
  for (uint32_t format : DMABUF_FORMATS)
    table.push_back({format, 0, DRM_FORMAT_MOD_LINEAR});
  m_formatTableSize = table.size() * sizeof(FormatTableEntry);
  m_formatTableFd = SealedMemfd("kodi-dmabuf-formats", table.data(), m_formatTableSize);
  return m_formatTableFd >= 0;
}

int CWaylandHost::SealedMemfd(const char* name, const void* data, size_t size)
{
  const int fd = memfd_create(name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (fd >= 0 && write(fd, data, size) == static_cast<ssize_t>(size) &&
      fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0)
    return fd;

  CLog::Log(LOGERROR, "CWaylandHost::{}: {} memfd failed: {}", __FUNCTION__, name, strerror(errno));
  if (fd >= 0)
    close(fd);
  return -1;
}

bool CWaylandHost::CreateGlobals()
{
  if (wl_display_init_shm(m_display) != 0)
    return false;

  m_globals.push_back(wl_global_create(m_display, &wl_compositor_interface, COMPOSITOR_VERSION,
                                       this, BindCompositor));
  m_globals.push_back(
      wl_global_create(m_display, &wl_output_interface, OUTPUT_VERSION, this, BindOutput));
  m_globals.push_back(
      wl_global_create(m_display, &wl_seat_interface, SEAT_VERSION, this, BindSeat));
  m_globals.push_back(wl_global_create(m_display, &xdg_wm_base_interface, XDG_WM_BASE_VERSION, this,
                                       BindXdgWmBase));
  m_globals.push_back(wl_global_create(m_display, &zwp_linux_dmabuf_v1_interface,
                                       LINUX_DMABUF_VERSION, this, BindLinuxDmabuf));
  m_globals.push_back(wl_global_create(m_display, &wp_presentation_interface, PRESENTATION_VERSION,
                                       this, BindPresentation));
  m_globals.push_back(wl_global_create(m_display, &zwp_text_input_manager_v3_interface,
                                       TEXT_INPUT_VERSION, this, BindTextInputManager));
  m_globals.push_back(wl_global_create(m_display, &kodi_bridge_manager_v1_interface,
                                       BRIDGE_MANAGER_VERSION, this, BindBridgeManager));

  return std::all_of(m_globals.begin(), m_globals.end(), [](wl_global* g) { return g; });
}

void CWaylandHost::DestroyAll()
{
  DoTerminateClients();
  if (m_display)
    wl_display_destroy_clients(m_display);
  for (Client& client : m_clients)
  {
    if (client.exitSource)
      wl_event_source_remove(client.exitSource);
    if (client.pid > 0)
      ReapClient(client);
    if (client.pidfd >= 0)
      close(client.pidfd);
  }
  m_clients.clear();
  m_textInputs.clear();
  m_bridgeManager = nullptr;
  m_bridgeBodies.clear();
  m_bridgeViews.clear();

  for (wl_global* global : m_globals)
  {
    if (global)
      wl_global_destroy(global);
  }
  m_globals.clear();
  if (m_wakeSource)
  {
    wl_event_source_remove(m_wakeSource);
    m_wakeSource = nullptr;
  }
  if (m_exitTimerSource)
  {
    wl_event_source_remove(m_exitTimerSource);
    m_exitTimerSource = nullptr;
  }
  if (m_display)
  {
    wl_display_destroy(m_display);
    m_display = nullptr;
    m_loop = nullptr;
  }
  m_tasks->Close();
  for (int* fd : {&m_keymapFd, &m_formatTableFd})
  {
    if (*fd >= 0)
      close(*fd);
    *fd = -1;
  }
  if (m_xkbState)
    xkb_state_unref(m_xkbState);
  if (m_xkbKeymap)
    xkb_keymap_unref(m_xkbKeymap);
  if (m_xkbContext)
    xkb_context_unref(m_xkbContext);
  m_xkbState = nullptr;
  m_xkbKeymap = nullptr;
  m_xkbContext = nullptr;
}

struct CWaylandHost::ClientWatch
{
  wl_listener destroyed{};
  Client* client{nullptr};
};

void CWaylandHost::DoSpawnClient(const std::vector<std::string>& argv,
                                 const std::map<std::string, std::string>& env)
{
  if (argv.empty())
    return;

  int fds[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: socketpair failed: {}", __FUNCTION__, strerror(errno));
    m_observer.OnClientExited(-1, -1);
    return;
  }

  // everything the child needs is prepared before fork(), only
  // async-signal-safe calls happen between fork() and exec
  std::vector<std::string> envStrings;
  for (char** entry = environ; entry && *entry; ++entry)
  {
    std::string pair = *entry;
    const std::string name = pair.substr(0, pair.find('='));
    if (name == "WAYLAND_DISPLAY" || name == "WAYLAND_SOCKET" || env.count(name))
      continue;
    envStrings.push_back(std::move(pair));
  }
  for (const auto& [name, value] : env)
    envStrings.push_back(name + "=" + value);
  envStrings.push_back("WAYLAND_SOCKET=3");

  std::vector<char*> envp;
  for (auto& entry : envStrings)
    envp.push_back(entry.data());
  envp.push_back(nullptr);

  std::vector<std::string> argStrings = argv;
  std::vector<char*> args;
  for (auto& entry : argStrings)
    args.push_back(entry.data());
  args.push_back(nullptr);

  const long descriptorLimit = KODI::UTILS::POSIX::GetDescriptorLimit();
  const pid_t pid = fork();
  if (pid < 0)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: fork failed: {}", __FUNCTION__, strerror(errno));
    close(fds[0]);
    close(fds[1]);
    m_observer.OnClientExited(-1, -1);
    return;
  }
  if (pid == 0)
  {
    if (fds[1] == 3 ? fcntl(3, F_SETFD, 0) == 0 : dup2(fds[1], 3) == 3)
    {
      KODI::UTILS::POSIX::CloseDescriptorsFrom(4, descriptorLimit);
      execvpe(args[0], args.data(), envp.data());
    }
    _exit(127);
  }

  close(fds[1]);

  m_clients.emplace_back();
  Client& client = m_clients.back();
  client.host = this;
  client.pid = pid;
  client.client = wl_client_create(m_display, fds[0]);
  if (!client.client)
  {
    CLog::Log(LOGERROR, "CWaylandHost::{}: wl_client_create failed", __FUNCTION__);
    close(fds[0]);
    kill(pid, SIGTERM);
  }

  client.pidfd = static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
  if (client.pidfd < 0)
  {
    // a client whose exit goes unnoticed could never be replaced
    CLog::Log(LOGERROR, "CWaylandHost::{}: pidfd_open failed: {}", __FUNCTION__, strerror(errno));
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    m_clients.pop_back();
    m_observer.OnClientExited(-1, -1);
    return;
  }
  if (client.client)
  {
    client.watch = std::make_unique<ClientWatch>();
    client.watch->client = &client;
    client.watch->destroyed.notify = OnClientDestroyedStatic;
    wl_client_add_destroy_listener(client.client, &client.watch->destroyed);
  }
  client.exitSource =
      wl_event_loop_add_fd(m_loop, client.pidfd, WL_EVENT_READABLE, OnClientExitStatic, &client);

  CLog::Log(LOGINFO, "CWaylandHost::{}: started {} as pid {}", __FUNCTION__, argv[0], pid);
}

int CWaylandHost::OnClientExitStatic(int, uint32_t, void* data)
{
  auto* client = static_cast<Client*>(data);
  client->host->OnClientExit(*client);
  return 0;
}

void CWaylandHost::OnClientExit(Client& client)
{
  int status = -1;
  pid_t reaped;
  do
    reaped = waitpid(client.pid, &status, WNOHANG);
  while (reaped < 0 && errno == EINTR);
  if (reaped == 0)
    return;
  // a readable pidfd means the client has ended; another waitpid() may have
  // reaped it, which leaves its status unknown
  if (reaped < 0)
    status = -1;

  CLog::Log(LOGINFO, "CWaylandHost::{}: client pid {} exited with status {}", __FUNCTION__,
            client.pid, status);
  wl_event_source_remove(client.exitSource);
  close(client.pidfd);
  // a process the client started may keep the connection open; it ends with the client
  if (client.client)
  {
    wl_list_remove(&client.watch->destroyed.link);
    wl_client_destroy(client.client);
  }
  const pid_t pid = client.pid;
  const bool terminating = client.terminating;
  m_clients.remove_if([&client](const Client& entry) { return &entry == &client; });
  if (terminating && m_exitTimerSource &&
      std::none_of(m_clients.begin(), m_clients.end(),
                   [](const Client& entry) { return entry.terminating; }))
    wl_event_source_timer_update(m_exitTimerSource, 0);
  m_observer.OnClientExited(pid, status);
}

void CWaylandHost::OnClientDestroyedStatic(wl_listener* listener, void*)
{
  ClientWatch* watch = wl_container_of(listener, watch, destroyed);
  watch->client->host->OnClientConnectionEnded(*watch->client);
}

// without its connection a client does nothing for Kodi, which would wait for it all the same; one
// that has exited is ended by its exit, whose event may come after the hang-up
void CWaylandHost::OnClientConnectionEnded(Client& client)
{
  client.client = nullptr;
  if (m_bStop || client.terminating || HasExited(client))
    return;

  CLog::Log(LOGWARNING, "CWaylandHost::{}: the connection of client pid {} ended, stopping it",
            __FUNCTION__, client.pid);
  TerminateClient(client);
}

// the pidfd is readable once the process has ended; nothing is waited for
bool CWaylandHost::HasExited(const Client& client)
{
  struct pollfd exited = {client.pidfd, POLLIN, 0};
  return poll(&exited, 1, 0) > 0;
}

void CWaylandHost::ReapClient(const Client& client)
{
  struct pollfd exited = {client.pidfd, POLLIN, 0};
  const int timeout = static_cast<int>(std::chrono::milliseconds(CLIENT_EXIT_TIMEOUT).count());

  if (client.pidfd < 0 || poll(&exited, 1, timeout) <= 0)
  {
    CLog::Log(LOGWARNING, "CWaylandHost::{}: client pid {} did not exit, killing it", __FUNCTION__,
              client.pid);
    kill(client.pid, SIGKILL);
  }
  waitpid(client.pid, nullptr, 0);
}

void CWaylandHost::DoTerminateClients()
{
  for (Client& client : m_clients)
  {
    if (client.pid > 0)
      TerminateClient(client);
  }
}

void CWaylandHost::TerminateClient(Client& client)
{
  kill(client.pid, SIGTERM);
  client.terminating = true;
  if (m_exitTimerSource)
    wl_event_source_timer_update(
        m_exitTimerSource,
        static_cast<int>(std::chrono::milliseconds(CLIENT_EXIT_TIMEOUT).count()));
}

int CWaylandHost::OnExitTimeout(void* data)
{
  auto* host = static_cast<CWaylandHost*>(data);
  for (Client& client : host->m_clients)
  {
    if (client.terminating && client.pid > 0)
    {
      CLog::Log(LOGWARNING, "CWaylandHost::{}: client pid {} did not exit, killing it",
                __FUNCTION__, client.pid);
      kill(client.pid, SIGKILL);
    }
  }
  wl_event_source_timer_update(host->m_exitTimerSource, 0);
  return 0;
}

void CWaylandHost::BindCompositor(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  BindGlobal(client, wl_compositor_interface, version, COMPOSITOR_VERSION, id, &COMPOSITOR_IMPL,
             data);
}

void CWaylandHost::BindOutput(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  auto* host = static_cast<CWaylandHost*>(data);
  wl_resource* resource =
      BindGlobal(client, wl_output_interface, version, OUTPUT_VERSION, id, nullptr, data);
  if (!resource)
    return;

  wl_resource_set_destructor(resource, OutputDestroyed);
  host->m_outputs.push_back(resource);
  wl_output_send_geometry(resource, 0, 0, host->m_config.physicalWidth,
                          host->m_config.physicalHeight, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Kodi", "Kodi",
                          WL_OUTPUT_TRANSFORM_NORMAL);
  host->SendOutputMode(resource);
}

void CWaylandHost::OutputDestroyed(wl_resource* resource)
{
  static_cast<CWaylandHost*>(wl_resource_get_user_data(resource))->m_outputs.remove(resource);
}

void CWaylandHost::SendOutputMode(wl_resource* output) const
{
  wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, m_config.width,
                      m_config.height, m_config.refreshMilliHz);
  if (wl_resource_get_version(output) >= WL_OUTPUT_SCALE_SINCE_VERSION)
    wl_output_send_scale(output, 1);
  if (wl_resource_get_version(output) >= WL_OUTPUT_DONE_SINCE_VERSION)
    wl_output_send_done(output);
}

void CWaylandHost::SetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz)
{
  Post([this, width, height, refreshMilliHz] { DoSetOutputMode(width, height, refreshMilliHz); });
}

void CWaylandHost::DoSetOutputMode(int32_t width, int32_t height, int32_t refreshMilliHz)
{
  if (width == m_config.width && height == m_config.height &&
      refreshMilliHz == m_config.refreshMilliHz)
    return;

  CLog::Log(LOGINFO, "CWaylandHost::{}: {}x{} at {} mHz", __FUNCTION__, width, height,
            refreshMilliHz);
  m_config.width = width;
  m_config.height = height;
  m_config.refreshMilliHz = refreshMilliHz;
  for (wl_resource* output : m_outputs)
    SendOutputMode(output);
  for (CWaylandSurface* surface : m_surfaces)
    surface->SendConfigure();
  wl_display_flush_clients(m_display);
}

void CWaylandHost::BindSeat(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  wl_resource* resource =
      BindGlobal(client, wl_seat_interface, version, SEAT_VERSION, id, &SEAT_IMPL, data);
  if (!resource)
    return;

  wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD |
                                          WL_SEAT_CAPABILITY_TOUCH);
  if (wl_resource_get_version(resource) >= WL_SEAT_NAME_SINCE_VERSION)
    wl_seat_send_name(resource, "seat0");
}

void CWaylandHost::BindXdgWmBase(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  BindGlobal(client, xdg_wm_base_interface, version, XDG_WM_BASE_VERSION, id, &WM_BASE_IMPL, data);
}

void CWaylandHost::BindLinuxDmabuf(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  wl_resource* resource = BindGlobal(client, zwp_linux_dmabuf_v1_interface, version,
                                     LINUX_DMABUF_VERSION, id, &DMABUF_IMPL, data);
  if (!resource)
    return;

  if (wl_resource_get_version(resource) < ZWP_LINUX_DMABUF_V1_GET_DEFAULT_FEEDBACK_SINCE_VERSION)
  {
    for (uint32_t format : DMABUF_FORMATS)
      zwp_linux_dmabuf_v1_send_format(resource, format);
  }
}

void CWaylandHost::BindPresentation(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  wl_resource* resource = BindGlobal(client, wp_presentation_interface, version,
                                     PRESENTATION_VERSION, id, &PRESENTATION_IMPL, data);
  if (resource)
    wp_presentation_send_clock_id(resource, CLOCK_MONOTONIC);
}

void CWaylandHost::BindTextInputManager(wl_client* client,
                                        void* data,
                                        uint32_t version,
                                        uint32_t id)
{
  BindGlobal(client, zwp_text_input_manager_v3_interface, version, TEXT_INPUT_VERSION, id,
             &TEXT_INPUT_MANAGER_IMPL, data);
}

void CWaylandHost::BindBridgeManager(wl_client* client, void* data, uint32_t version, uint32_t id)
{
  wl_resource* resource = BindGlobal(client, kodi_bridge_manager_v1_interface, version,
                                     BRIDGE_MANAGER_VERSION, id, &BRIDGE_MANAGER_IMPL, data);
  if (!resource)
    return;

  wl_resource_set_destructor(resource, BridgeManagerResourceDestroyed);
  auto* host = static_cast<CWaylandHost*>(data);
  host->m_bridgeManager = resource;
  host->m_bridgeBodies.clear();
}

void CWaylandHost::OnBridgeManagerDestroyed(wl_resource* manager)
{
  if (manager != m_bridgeManager)
    return;

  m_bridgeManager = nullptr;
  m_bridgeBodies.clear();
}

void CWaylandHost::OnBridgeReady(wl_resource* manager)
{
  if (manager == m_bridgeManager)
    m_observer.OnBridgeReady();
}

void CWaylandHost::OnBridgeCreateView(wl_client* client,
                                      wl_resource* manager,
                                      uint32_t id,
                                      uint32_t view,
                                      wl_resource* surfaceResource)
{
  if (view == 0 || std::ranges::find(m_bridgeViews, view, &BridgeView::view) != m_bridgeViews.end())
  {
    wl_resource_post_error(manager, KODI_BRIDGE_MANAGER_V1_ERROR_INVALID_VIEW,
                           "view %u is invalid or bound", view);
    return;
  }

  CWaylandSurface* surface = SurfaceOf(surfaceResource);
  if (!surface || BridgeViewOf(surface))
  {
    wl_resource_post_error(manager, KODI_BRIDGE_MANAGER_V1_ERROR_INVALID_SURFACE,
                           "the surface belongs to another view");
    return;
  }

  wl_resource* resource = wl_resource_create(client, &kodi_bridge_view_v1_interface,
                                             wl_resource_get_version(manager), id);
  if (!resource)
  {
    wl_client_post_no_memory(client);
    return;
  }

  m_bridgeViews.push_back({this, resource, view, surface});
  wl_resource_set_implementation(resource, &BRIDGE_VIEW_IMPL, &m_bridgeViews.back(),
                                 BridgeViewResourceDestroyed);
  m_observer.OnBridgeViewBound(view, *surface);
  if (view == m_bridgeFocus && surface->IsMapped())
    SetKeyboardFocus(surface);
}

void CWaylandHost::OnBridgeViewDestroyed(BridgeView& view)
{
  const uint32_t id = view.view;
  m_bridgeViews.remove_if([&view](const BridgeView& bound) { return &bound == &view; });
  m_observer.OnBridgeViewUnbound(id);
}

void CWaylandHost::OnBridgeBody(wl_resource* manager, UTILS::POSIX::CFileHandle fd, uint32_t size)
{
  if (manager == m_bridgeManager)
    m_bridgeBodies.push_back({std::move(fd), size});
}

void CWaylandHost::OnBridgeMessage(wl_resource* manager,
                                   UTILS::POSIX::CFileHandle fd,
                                   uint32_t size)
{
  if (manager != m_bridgeManager)
    return;

  BridgeMessage message{{std::move(fd), size}, std::move(m_bridgeBodies)};
  m_bridgeBodies.clear();
  m_observer.OnBridgeMessage(std::move(message));
}

void CWaylandHost::BridgeSend(BridgeMessage message)
{
  // std::function takes only copyable functions, and the descriptors move
  auto shared = std::make_shared<BridgeMessage>(std::move(message));
  Post([this, shared]() { DoBridgeSend(*shared); });
}

void CWaylandHost::DoBridgeSend(const BridgeMessage& message)
{
  if (!m_bridgeManager)
    return;

  for (const BridgeBody& body : message.bodies)
    kodi_bridge_manager_v1_send_body(m_bridgeManager, body.fd, body.size);
  kodi_bridge_manager_v1_send_message(m_bridgeManager, message.envelope.fd, message.envelope.size);
}

void CWaylandHost::BridgeReject(std::string reason)
{
  Post([this, reason = std::move(reason)]() { DoBridgeReject(reason); });
}

void CWaylandHost::DoBridgeReject(const std::string& reason)
{
  if (m_bridgeManager)
    wl_resource_post_error(m_bridgeManager, KODI_BRIDGE_MANAGER_V1_ERROR_INVALID_MESSAGE, "%s",
                           reason.c_str());
}

void CWaylandHost::BridgeFocusView(uint32_t view)
{
  Post([this, view]() { DoBridgeFocusView(view); });
}

void CWaylandHost::DoBridgeFocusView(uint32_t view)
{
  m_bridgeFocus = view;
  const auto bound = std::ranges::find(m_bridgeViews, view, &BridgeView::view);
  if (bound == m_bridgeViews.end() || !bound->surface || !bound->surface->IsMapped())
    SetKeyboardFocus(nullptr);
  else
    SetKeyboardFocus(bound->surface);
}

CWaylandHost::BridgeView* CWaylandHost::BridgeViewOf(const CWaylandSurface* surface)
{
  const auto bound = std::ranges::find(m_bridgeViews, surface, &BridgeView::surface);
  return bound != m_bridgeViews.end() ? &*bound : nullptr;
}

void CWaylandHost::AddDmabufFeedback(wl_client* client, uint32_t version, uint32_t id)
{
  wl_resource* feedback =
      wl_resource_create(client, &zwp_linux_dmabuf_feedback_v1_interface, version, id);
  if (!feedback)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(feedback, &FEEDBACK_IMPL, this, DmabufFeedbackResourceDestroyed);
  m_dmabufFeedbacks.push_back(feedback);
  SendDmabufFeedback(feedback);
}

void CWaylandHost::RemoveDmabufFeedback(wl_resource* feedback)
{
  m_dmabufFeedbacks.remove(feedback);
}

void CWaylandHost::SetScanout(bool scanout)
{
  Post([this, scanout] { DoSetScanout(scanout); });
}

void CWaylandHost::DoSetScanout(bool scanout)
{
  if (scanout == m_scanout || !m_config.scanoutDevice)
    return;

  CLog::Log(LOGINFO, "CWaylandHost::{}: buffers for scanout {}", __FUNCTION__,
            scanout ? "first" : "no longer");
  m_scanout = scanout;
  for (wl_resource* feedback : m_dmabufFeedbacks)
    SendDmabufFeedback(feedback);
  wl_display_flush_clients(m_display);
}

void CWaylandHost::SendDmabufTranche(wl_resource* feedback, dev_t target, uint32_t flags) const
{
  wl_array device;
  wl_array_init(&device);
  memcpy(wl_array_add(&device, sizeof(target)), &target, sizeof(target));
  zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(feedback, &device);
  wl_array_release(&device);

  zwp_linux_dmabuf_feedback_v1_send_tranche_flags(feedback, flags);

  wl_array indices;
  wl_array_init(&indices);
  const size_t count = m_formatTableSize / sizeof(FormatTableEntry);
  auto* index = static_cast<uint16_t*>(wl_array_add(&indices, count * sizeof(uint16_t)));
  for (size_t i = 0; i < count; ++i)
    index[i] = static_cast<uint16_t>(i);
  zwp_linux_dmabuf_feedback_v1_send_tranche_formats(feedback, &indices);
  wl_array_release(&indices);

  zwp_linux_dmabuf_feedback_v1_send_tranche_done(feedback);
}

void CWaylandHost::SendDmabufFeedback(wl_resource* feedback)
{
  zwp_linux_dmabuf_feedback_v1_send_format_table(feedback, m_formatTableFd, m_formatTableSize);

  wl_array device;
  wl_array_init(&device);
  memcpy(wl_array_add(&device, sizeof(m_renderDevice)), &m_renderDevice, sizeof(m_renderDevice));
  zwp_linux_dmabuf_feedback_v1_send_main_device(feedback, &device);
  wl_array_release(&device);

  if (m_scanout)
    SendDmabufTranche(feedback, m_config.scanoutDevice,
                      ZWP_LINUX_DMABUF_FEEDBACK_V1_TRANCHE_FLAGS_SCANOUT);
  SendDmabufTranche(feedback, m_renderDevice, 0);
  zwp_linux_dmabuf_feedback_v1_send_done(feedback);
}

void CWaylandHost::AddKeyboard(wl_client* client, uint32_t version, uint32_t id)
{
  wl_resource* keyboard = wl_resource_create(client, &wl_keyboard_interface, version, id);
  if (!keyboard)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(keyboard, &KEYBOARD_IMPL, this, KeyboardResourceDestroyed);
  m_keyboards.push_back(keyboard);

  wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, m_keymapFd, m_keymapSize);
  // Kodi delivers its own key repeats, the client must not add any
  if (version >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
    wl_keyboard_send_repeat_info(keyboard, 0, 0);

  if (m_keyboardFocus && wl_resource_get_client(m_keyboardFocus->GetResource()) == client)
    SendKeyboardEnterTo(keyboard, *m_keyboardFocus);
}

void CWaylandHost::RemoveKeyboard(wl_resource* keyboard)
{
  m_keyboards.remove(keyboard);
}

void CWaylandHost::AddPointer(wl_client* client, uint32_t version, uint32_t id)
{
  wl_resource* pointer = wl_resource_create(client, &wl_pointer_interface, version, id);
  if (!pointer)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(pointer, &POINTER_IMPL, this, PointerResourceDestroyed);
  m_pointers.push_back(pointer);

  if (m_pointerFocus && wl_resource_get_client(m_pointerFocus->GetResource()) == client)
    SendPointerEnterTo(pointer, *m_pointerFocus);
}

void CWaylandHost::RemovePointer(wl_resource* pointer)
{
  m_pointers.remove(pointer);
}

void CWaylandHost::AddTouch(wl_client* client, uint32_t version, uint32_t id)
{
  wl_resource* touch = wl_resource_create(client, &wl_touch_interface, version, id);
  if (!touch)
  {
    wl_client_post_no_memory(client);
    return;
  }

  wl_resource_set_implementation(touch, &TOUCH_IMPL, this, TouchResourceDestroyed);
  m_touches.push_back(touch);
}

void CWaylandHost::RemoveTouch(wl_resource* touch)
{
  m_touches.remove(touch);
}

void CWaylandHost::OnSurfaceCreated(CWaylandSurface* surface)
{
  m_surfaces.push_back(surface);
}

void CWaylandHost::OnSurfaceDestroyed(CWaylandSurface* surface)
{
  m_surfaces.remove(surface);
  for (TextInput& input : m_textInputs)
  {
    if (input.surface == surface)
      ResetTextInput(input);
  }
  if (BridgeView* view = BridgeViewOf(surface))
    view->surface = nullptr;
  if (m_keyboardFocus == surface)
    m_keyboardFocus = nullptr;
  if (m_pointerFocus == surface)
    m_pointerFocus = nullptr;
  if (m_touchFocus == surface)
  {
    m_touchFocus = nullptr;
    m_touchIds.clear();
  }
}

void CWaylandHost::OnSurfaceMapped(CWaylandSurface& surface)
{
  const BridgeView* view = BridgeViewOf(&surface);
  if (!view || view->view == m_bridgeFocus)
    SetKeyboardFocus(&surface);
  m_observer.OnSurfaceMapped(surface);
}

void CWaylandHost::OnSurfaceUnmapped(CWaylandSurface& surface)
{
  if (m_keyboardFocus == &surface)
    SetKeyboardFocus(nullptr);
  if (m_pointerFocus == &surface)
    SendPointerLeave();
  if (m_touchFocus == &surface)
    DoTouchCancel();
  m_observer.OnSurfaceUnmapped(surface);
}

void CWaylandHost::OnSurfaceReleased(CWaylandSurface& surface)
{
  m_observer.OnSurfaceDestroyed(surface);
}

void CWaylandHost::OnSurfaceFrame(CWaylandSurface& surface, std::shared_ptr<CWaylandBuffer> buffer)
{
  m_observer.OnSurfaceFrame(surface, std::move(buffer));
}

void CWaylandHost::SetKeyboardFocus(CWaylandSurface* surface)
{
  if (surface == m_keyboardFocus)
    return;

  if (m_keyboardFocus)
    SendKeyboardLeave(*m_keyboardFocus);
  // the pointer follows the keyboard focus with its next event
  SendPointerLeave();
  m_keyboardFocus = surface;
  if (surface)
    SendKeyboardEnter(*surface);
}

void CWaylandHost::SendKeyboardEnter(CWaylandSurface& surface)
{
  wl_client* client = wl_resource_get_client(surface.GetResource());
  for (wl_resource* keyboard : m_keyboards)
  {
    if (wl_resource_get_client(keyboard) == client)
      SendKeyboardEnterTo(keyboard, surface);
  }
  SendTextInputFocus(&surface, true);
}

void CWaylandHost::SendTextInputFocus(CWaylandSurface* surface, bool entered)
{
  if (!surface)
    return;

  wl_client* client = wl_resource_get_client(surface->GetResource());
  for (TextInput& input : m_textInputs)
  {
    if (wl_resource_get_client(input.resource) != client)
      continue;
    if (entered)
    {
      OnTextInputEnable(input, false);
      input.surface = surface;
      zwp_text_input_v3_send_enter(input.resource, surface->GetResource());
    }
    else
    {
      zwp_text_input_v3_send_leave(input.resource, surface->GetResource());
      ResetTextInput(input);
    }
  }
}

void CWaylandHost::AddTextInput(wl_client* client, uint32_t version, uint32_t id)
{
  wl_resource* resource = wl_resource_create(client, &zwp_text_input_v3_interface, version, id);
  if (!resource)
  {
    wl_client_post_no_memory(client);
    return;
  }

  TextInput input;
  input.host = this;
  input.resource = resource;
  m_textInputs.push_back(std::move(input));
  wl_resource_set_implementation(resource, &TEXT_INPUT_IMPL, &m_textInputs.back(),
                                 TextInputResourceDestroyed);
  if (m_keyboardFocus && wl_resource_get_client(m_keyboardFocus->GetResource()) == client)
  {
    m_textInputs.back().surface = m_keyboardFocus;
    zwp_text_input_v3_send_enter(resource, m_keyboardFocus->GetResource());
  }
}

void CWaylandHost::OnTextInputEnable(TextInput& input, bool enable)
{
  if (!enable)
  {
    input.pending = {};
    return;
  }

  input.pending.enabled = true;
}

void CWaylandHost::OnTextInputSurroundingText(TextInput& input,
                                              const char* text,
                                              int32_t cursor,
                                              int32_t anchor)
{
  input.pending.surrounding = text ? text : "";
  input.pending.cursor = cursor;
  input.pending.anchor = anchor;
}

void CWaylandHost::OnTextInputContentType(TextInput& input, uint32_t hint, uint32_t purpose)
{
  input.pending.hint = hint;
  input.pending.purpose = purpose;
}

void CWaylandHost::OnTextInputCursorRectangle(
    TextInput& input, int32_t x, int32_t y, int32_t width, int32_t height)
{
  input.pending.caretX = x;
  input.pending.caretY = y;
  input.pending.caretWidth = width;
  input.pending.caretHeight = height;
}

void CWaylandHost::OnTextInputCommit(TextInput& input)
{
  ++input.serial;
  if (!input.surface)
  {
    // state set without focus is ignored by the protocol
    input.pending = {};
    return;
  }

  input.current = input.pending;
  CLog::Log(LOGDEBUG, "CWaylandHost::{}: text input {}, caret {},{} {}x{}", __FUNCTION__,
            input.current.enabled ? "enabled" : "disabled", input.current.caretX,
            input.current.caretY, input.current.caretWidth, input.current.caretHeight);
  if (!input.current.enabled)
  {
    if (input.keyboardShown)
      m_observer.OnTextInputDisabled();
    input.keyboardShown = false;
    return;
  }

  if (input.keyboardShown)
  {
    m_observer.OnTextInputUpdated(input.current);
    return;
  }

  input.keyboardShown = true;
  m_observer.OnTextInputEnabled(input.current);
}

void CWaylandHost::OnTextInputResourceDestroyed(TextInput& input)
{
  const bool keyboardShown = input.keyboardShown;
  m_textInputs.remove_if([&input](const TextInput& entry) { return &entry == &input; });
  if (keyboardShown)
    m_observer.OnTextInputDisabled();
}

void CWaylandHost::ResetTextInput(TextInput& input)
{
  input.current = {};
  input.pending = {};
  input.surface = nullptr;
  if (input.keyboardShown)
  {
    input.keyboardShown = false;
    m_observer.OnTextInputDisabled();
  }
}

bool TextInputState::IsHidden() const
{
  return (hint & ZWP_TEXT_INPUT_V3_CONTENT_HINT_HIDDEN_TEXT) != 0 ||
         purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD ||
         purpose == ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PIN;
}

void CWaylandHost::TextInputCommit(std::string text)
{
  Post(
      [this, text = std::move(text)]()
      {
        if (!m_keyboardFocus)
          return;
        for (TextInput& input : m_textInputs)
        {
          if (!input.current.enabled || input.surface != m_keyboardFocus)
            continue;
          const auto size = static_cast<uint32_t>(input.current.surrounding.size());
          const uint32_t cursor =
              std::min(static_cast<uint32_t>(std::max<int32_t>(input.current.cursor, 0)), size);
          const uint32_t anchor =
              std::min(static_cast<uint32_t>(std::max<int32_t>(input.current.anchor, 0)), size);
          const uint32_t before = std::min(cursor, anchor);
          const uint32_t after = size - std::max(cursor, anchor);
          if (before || after)
            zwp_text_input_v3_send_delete_surrounding_text(input.resource, before, after);
          zwp_text_input_v3_send_commit_string(input.resource, text.c_str());
          zwp_text_input_v3_send_done(input.resource, input.serial);
        }
      });
}

void CWaylandHost::SendKeyboardEnterTo(wl_resource* keyboard, CWaylandSurface& surface)
{
  wl_array keys;
  wl_array_init(&keys);
  wl_keyboard_send_enter(keyboard, NextSerial(), surface.GetResource(), &keys);
  wl_array_release(&keys);
  wl_keyboard_send_modifiers(keyboard, NextSerial(), m_modsDepressed, m_modsLatched, m_modsLocked,
                             m_modsGroup);
}

void CWaylandHost::SendKeyboardLeave(CWaylandSurface& surface)
{
  wl_client* client = wl_resource_get_client(surface.GetResource());
  const uint32_t serial = NextSerial();
  for (wl_resource* keyboard : m_keyboards)
  {
    if (wl_resource_get_client(keyboard) == client)
      wl_keyboard_send_leave(keyboard, serial, surface.GetResource());
  }
  SendTextInputFocus(&surface, false);
}

void CWaylandHost::SendPointerEnter(CWaylandSurface& surface)
{
  m_pointerFocus = &surface;
  wl_client* client = wl_resource_get_client(surface.GetResource());
  for (wl_resource* pointer : m_pointers)
  {
    if (wl_resource_get_client(pointer) == client)
      SendPointerEnterTo(pointer, surface);
  }
}

void CWaylandHost::SendPointerEnterTo(wl_resource* pointer, CWaylandSurface& surface)
{
  wl_pointer_send_enter(pointer, NextSerial(), surface.GetResource(), wl_fixed_from_int(m_pointerX),
                        wl_fixed_from_int(m_pointerY));
  if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
    wl_pointer_send_frame(pointer);
}

void CWaylandHost::SendPointerLeave()
{
  if (!m_pointerFocus)
    return;

  wl_client* client = wl_resource_get_client(m_pointerFocus->GetResource());
  const uint32_t serial = NextSerial();
  for (wl_resource* pointer : m_pointers)
  {
    if (wl_resource_get_client(pointer) != client)
      continue;
    wl_pointer_send_leave(pointer, serial, m_pointerFocus->GetResource());
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(pointer);
  }
  m_pointerFocus = nullptr;
}

void CWaylandHost::SendModifiers()
{
  const uint32_t depressed = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_DEPRESSED);
  const uint32_t latched = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_LATCHED);
  const uint32_t locked = xkb_state_serialize_mods(m_xkbState, XKB_STATE_MODS_LOCKED);
  const uint32_t group = xkb_state_serialize_layout(m_xkbState, XKB_STATE_LAYOUT_EFFECTIVE);
  if (depressed == m_modsDepressed && latched == m_modsLatched && locked == m_modsLocked &&
      group == m_modsGroup)
    return;

  m_modsDepressed = depressed;
  m_modsLatched = latched;
  m_modsLocked = locked;
  m_modsGroup = group;
  if (!m_keyboardFocus)
    return;

  wl_client* client = wl_resource_get_client(m_keyboardFocus->GetResource());
  const uint32_t serial = NextSerial();
  for (wl_resource* keyboard : m_keyboards)
  {
    if (wl_resource_get_client(keyboard) == client)
      wl_keyboard_send_modifiers(keyboard, serial, depressed, latched, locked, group);
  }
}

void CWaylandHost::DoKeyboardKey(uint32_t evdevCode, bool pressed)
{
  xkb_state_update_key(m_xkbState, evdevCode + XKB_KEYCODE_OFFSET,
                       pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
  if (m_keyboardFocus)
  {
    wl_client* client = wl_resource_get_client(m_keyboardFocus->GetResource());
    const uint32_t serial = NextSerial();
    const uint32_t time = Milliseconds(Now());
    const uint32_t state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    for (wl_resource* keyboard : m_keyboards)
    {
      if (wl_resource_get_client(keyboard) == client)
        wl_keyboard_send_key(keyboard, serial, time, evdevCode, state);
    }
  }
  SendModifiers();
}

bool CWaylandHost::FollowKeyboardFocus()
{
  if (!m_keyboardFocus)
    return false;
  if (m_pointerFocus != m_keyboardFocus)
    SendPointerEnter(*m_keyboardFocus);
  return true;
}

void CWaylandHost::DoPointerMotion(int32_t x, int32_t y)
{
  m_pointerX = x;
  m_pointerY = y;
  // the enter carries the position
  const bool entering = m_pointerFocus != m_keyboardFocus;
  if (!FollowKeyboardFocus() || entering)
    return;

  wl_client* client = wl_resource_get_client(m_pointerFocus->GetResource());
  const uint32_t time = Milliseconds(Now());
  for (wl_resource* pointer : m_pointers)
  {
    if (wl_resource_get_client(pointer) != client)
      continue;
    wl_pointer_send_motion(pointer, time, wl_fixed_from_int(x), wl_fixed_from_int(y));
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(pointer);
  }
}

void CWaylandHost::DoPointerButton(uint32_t evdevButton, bool pressed)
{
  if (!FollowKeyboardFocus())
    return;

  wl_client* client = wl_resource_get_client(m_pointerFocus->GetResource());
  const uint32_t serial = NextSerial();
  const uint32_t time = Milliseconds(Now());
  const uint32_t state =
      pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
  for (wl_resource* pointer : m_pointers)
  {
    if (wl_resource_get_client(pointer) != client)
      continue;
    wl_pointer_send_button(pointer, serial, time, evdevButton, state);
    if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(pointer);
  }
}

void CWaylandHost::DoPointerAxis(int32_t value120)
{
  if (!FollowKeyboardFocus())
    return;

  wl_client* client = wl_resource_get_client(m_pointerFocus->GetResource());
  const uint32_t time = Milliseconds(Now());
  for (wl_resource* pointer : m_pointers)
  {
    if (wl_resource_get_client(pointer) != client)
      continue;
    const uint32_t version = wl_resource_get_version(pointer);
    if (version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION)
      wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
    if (version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION)
      wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, value120 / 120);
    wl_pointer_send_axis(pointer, time, WL_POINTER_AXIS_VERTICAL_SCROLL,
                         wl_fixed_from_int(value120 / AXIS_UNITS_PER_VALUE120));
    if (version >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(pointer);
  }
}

void CWaylandHost::DoPointerScroll(int32_t x, int32_t y, int32_t pixels)
{
  // a pointer that is off the surface enters it for the scroll alone
  const bool visiting = !m_pointerFocus;
  DoPointerMotion(x, y);
  if (!m_pointerFocus)
    return;

  wl_client* client = wl_resource_get_client(m_pointerFocus->GetResource());
  const uint32_t time = Milliseconds(Now());
  for (wl_resource* pointer : m_pointers)
  {
    if (wl_resource_get_client(pointer) != client)
      continue;
    const uint32_t version = wl_resource_get_version(pointer);
    // without a discrete step the client takes the value as pixels
    if (version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION)
      wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_FINGER);
    wl_pointer_send_axis(pointer, time, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(pixels));
    if (version >= WL_POINTER_FRAME_SINCE_VERSION)
      wl_pointer_send_frame(pointer);
  }

  if (visiting)
    SendPointerLeave();
}

std::vector<wl_resource*> CWaylandHost::TouchesOfFocus() const
{
  std::vector<wl_resource*> touches;
  if (!m_touchFocus)
    return touches;

  wl_client* client = wl_resource_get_client(m_touchFocus->GetResource());
  for (wl_resource* touch : m_touches)
  {
    if (wl_resource_get_client(touch) == client)
      touches.push_back(touch);
  }
  return touches;
}

void CWaylandHost::DoTouchDown(int32_t id, int32_t x, int32_t y)
{
  if (m_touchIds.empty())
    m_touchFocus = m_keyboardFocus;
  if (!m_touchFocus || !m_touchIds.insert(id).second)
    return;

  const uint32_t serial = NextSerial();
  const uint32_t time = Milliseconds(Now());
  for (wl_resource* touch : TouchesOfFocus())
    wl_touch_send_down(touch, serial, time, m_touchFocus->GetResource(), id, wl_fixed_from_int(x),
                       wl_fixed_from_int(y));
}

void CWaylandHost::DoTouchMotion(int32_t id, int32_t x, int32_t y)
{
  if (!m_touchIds.contains(id))
    return;

  const uint32_t time = Milliseconds(Now());
  for (wl_resource* touch : TouchesOfFocus())
    wl_touch_send_motion(touch, time, id, wl_fixed_from_int(x), wl_fixed_from_int(y));
}

void CWaylandHost::DoTouchUp(int32_t id)
{
  if (m_touchIds.erase(id) == 0)
    return;

  const uint32_t serial = NextSerial();
  const uint32_t time = Milliseconds(Now());
  for (wl_resource* touch : TouchesOfFocus())
    wl_touch_send_up(touch, serial, time, id);
}

void CWaylandHost::DoTouchFrame()
{
  for (wl_resource* touch : TouchesOfFocus())
    wl_touch_send_frame(touch);
  if (m_touchIds.empty())
    m_touchFocus = nullptr;
}

void CWaylandHost::DoTouchCancel()
{
  for (wl_resource* touch : TouchesOfFocus())
    wl_touch_send_cancel(touch);
  m_touchIds.clear();
  m_touchFocus = nullptr;
}

void CWaylandHost::DoFrameDone()
{
  const timespec now = Now();
  const uint32_t time = Milliseconds(now);
  const uint32_t refreshNs = m_config.refreshMilliHz > 0
                                 ? static_cast<uint32_t>(1000000000000ULL / m_config.refreshMilliHz)
                                 : 0;
  for (CWaylandSurface* surface : m_surfaces)
    surface->FrameDone(time, now, refreshNs);
}
