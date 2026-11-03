/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WaylandHost.h"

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
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

extern char** environ;

using namespace KODI::WAYLANDHOST;

namespace
{

constexpr uint32_t OUTPUT_VERSION = 2;
// a client blocked in teardown, e.g. on a stale network mount, is killed after this
constexpr std::chrono::seconds CLIENT_EXIT_TIMEOUT{25};

constexpr uint32_t DMABUF_FORMATS[] = {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888,
                                       DRM_FORMAT_ABGR8888, DRM_FORMAT_XBGR8888};

struct FormatTableEntry
{
  uint32_t format;
  uint32_t padding;
  uint64_t modifier;
};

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
  m_globals.push_back(
      wl_global_create(m_display, &wl_output_interface, OUTPUT_VERSION, this, BindOutput));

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
  wl_display_flush_clients(m_display);
}
