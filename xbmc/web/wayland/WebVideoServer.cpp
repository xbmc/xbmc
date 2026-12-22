/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebVideoServer.h"

#include "kodi-web-video.h"
#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace KODI::WEB;

namespace
{

// what Process() waits on, the connections last
enum PollSlot : size_t
{
  POLL_STOP,
  POLL_LISTEN,
  POLL_ACCEPTING,
  POLL_CONNECTIONS,
};

void Signal(int fd)
{
  if (eventfd_write(fd, 1) < 0)
    CLog::Log(LOGERROR, "CWebVideoServer: cannot signal: {}", strerror(errno));
}

void CloseAll(const std::vector<int>& fds)
{
  for (int fd : fds)
    close(fd);
}

bool FrameIsValid(const kodi_web_video_frame& frame, size_t fdCount)
{
  if (frame.object_count != fdCount || frame.object_count == 0 || frame.plane_count == 0 ||
      frame.plane_count > KODI_WEB_VIDEO_MAX_PLANES)
    return false;

  return std::all_of(frame.object, frame.object + frame.plane_count,
                     [&frame](uint32_t object) { return object < frame.object_count; });
}

AVColorSpace ColorSpaceOf(uint32_t matrix)
{
  switch (matrix)
  {
    case KODI_WEB_VIDEO_MATRIX_BT601:
      return AVCOL_SPC_SMPTE170M;
    case KODI_WEB_VIDEO_MATRIX_BT709:
      return AVCOL_SPC_BT709;
    case KODI_WEB_VIDEO_MATRIX_BT2020:
      return AVCOL_SPC_BT2020_NCL;
    default:
      return AVCOL_SPC_UNSPECIFIED;
  }
}

AVColorPrimaries PrimariesOf(uint32_t matrix)
{
  switch (matrix)
  {
    case KODI_WEB_VIDEO_MATRIX_BT601:
      return AVCOL_PRI_SMPTE170M;
    case KODI_WEB_VIDEO_MATRIX_BT709:
      return AVCOL_PRI_BT709;
    case KODI_WEB_VIDEO_MATRIX_BT2020:
      return AVCOL_PRI_BT2020;
    default:
      return AVCOL_PRI_UNSPECIFIED;
  }
}

AVColorTransferCharacteristic TransferOf(uint32_t transfer)
{
  switch (transfer)
  {
    case KODI_WEB_VIDEO_TRANSFER_SDR:
      return AVCOL_TRC_BT709;
    case KODI_WEB_VIDEO_TRANSFER_PQ:
      return AVCOL_TRC_SMPTE2084;
    case KODI_WEB_VIDEO_TRANSFER_HLG:
      return AVCOL_TRC_ARIB_STD_B67;
    default:
      return AVCOL_TRC_UNSPECIFIED;
  }
}

template<typename Message>
void SendTo(int fd, const Message& message)
{
  // a sink that is gone no longer waits for it
  send(fd, &message, sizeof(message), MSG_NOSIGNAL | MSG_DONTWAIT);
}

} // namespace

CWebVideoConnection::CWebVideoConnection(int fd) : m_fd(fd)
{
}

CWebVideoConnection::~CWebVideoConnection()
{
  close(m_fd);
}

void CWebVideoConnection::Release(uint32_t id)
{
  SendTo(m_fd, kodi_web_video_release{KODI_WEB_VIDEO_RELEASE, id});
}

void CWebVideoConnection::Decline()
{
  SendTo(m_fd, kodi_web_video_decline{KODI_WEB_VIDEO_DECLINE});
}

void CWebVideoConnection::Accept()
{
  SendTo(m_fd, kodi_web_video_accept{KODI_WEB_VIDEO_ACCEPT});
}

CWebVideoFrame::CWebVideoFrame(int id) : CVideoBufferDRMPRIME(id)
{
}

CWebVideoFrame::~CWebVideoFrame()
{
  Clear();
}

void CWebVideoFrame::Set(std::shared_ptr<CWebVideoConnection> connection,
                         const kodi_web_video_frame& frame,
                         const std::vector<int>& fds)
{
  Clear();
  m_connection = std::move(connection);
  m_frameId = frame.id;
  m_width = frame.width;
  m_height = frame.height;
  m_format = {};
  m_format.parN = frame.par_n ? frame.par_n : 1;
  m_format.parD = frame.par_d ? frame.par_d : 1;
  m_format.colorSpace = ColorSpaceOf(frame.matrix);
  m_format.fullRange = frame.range == KODI_WEB_VIDEO_RANGE_FULL;
  m_format.primaries = PrimariesOf(frame.matrix);
  m_format.transfer = TransferOf(frame.transfer);

  m_descriptor = {};
  m_descriptor.nb_objects = static_cast<int>(fds.size());
  for (size_t i = 0; i < fds.size(); ++i)
  {
    m_descriptor.objects[i].fd = fds[i];
    m_descriptor.objects[i].size = static_cast<size_t>(lseek(fds[i], 0, SEEK_END));
    m_descriptor.objects[i].format_modifier = frame.modifier;
  }

  AVDRMLayerDescriptor& layer = m_descriptor.layers[0];
  m_descriptor.nb_layers = 1;
  layer.format = frame.fourcc;
  layer.nb_planes = static_cast<int>(frame.plane_count);
  for (uint32_t i = 0; i < frame.plane_count; ++i)
  {
    layer.planes[i].object_index = static_cast<int>(frame.object[i]);
    layer.planes[i].offset = frame.offset[i];
    layer.planes[i].pitch = frame.stride[i];
  }
}

void CWebVideoFrame::Clear()
{
  for (int i = 0; i < m_descriptor.nb_objects; ++i)
    close(m_descriptor.objects[i].fd);
  m_descriptor = {};

  if (m_connection)
    m_connection->Release(m_frameId);
  m_connection.reset();
}

AVDRMFrameDescriptor* CWebVideoFrame::GetDescriptor() const
{
  return const_cast<AVDRMFrameDescriptor*>(&m_descriptor);
}

CWebVideoFramePool::~CWebVideoFramePool()
{
  for (CWebVideoFrame* frame : m_all)
    delete frame;
}

CVideoBuffer* CWebVideoFramePool::Get()
{
  std::unique_lock lock(m_critSection);

  CWebVideoFrame* frame;
  if (!m_free.empty())
  {
    frame = m_all[m_free.front()];
    m_free.pop_front();
  }
  else
  {
    frame = new CWebVideoFrame(static_cast<int>(m_all.size()));
    m_all.push_back(frame);
  }

  frame->Acquire(GetPtr());
  return frame;
}

void CWebVideoFramePool::Return(int id)
{
  std::unique_lock lock(m_critSection);
  m_all[id]->Clear();
  m_free.push_back(id);
}

CWebVideoServer::CWebVideoServer()
  : CThread("WebVideoServer"),
    m_pool(std::make_shared<CWebVideoFramePool>())
{
}

CWebVideoServer::~CWebVideoServer()
{
  Stop();
}

bool CWebVideoServer::Start(const std::string& path,
                            std::vector<std::pair<uint32_t, uint64_t>> formats,
                            std::function<std::string()> dmaHeap)
{
  sockaddr_un addr{};
  if (path.size() >= sizeof(addr.sun_path) || formats.empty())
  {
    CLog::LogF(LOGERROR, "cannot serve {} for {} formats", path, formats.size());
    return false;
  }
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, path.c_str(), path.size());

  m_listenFd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  m_stopFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  m_acceptingFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  unlink(path.c_str());
  if (m_listenFd < 0 || m_stopFd < 0 || m_acceptingFd < 0 ||
      bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
      chmod(path.c_str(), S_IRUSR | S_IWUSR) < 0 || listen(m_listenFd, SOMAXCONN) < 0)
  {
    CLog::LogF(LOGERROR, "cannot serve {}: {}", path, strerror(errno));
    for (int* fd : {&m_listenFd, &m_stopFd, &m_acceptingFd})
    {
      if (*fd >= 0)
        close(*fd);
      *fd = -1;
    }
    return false;
  }

  if (formats.size() > KODI_WEB_VIDEO_MAX_FORMATS)
  {
    CLog::LogF(LOGWARNING, "offering the first {} of {} formats", KODI_WEB_VIDEO_MAX_FORMATS,
               formats.size());
    formats.resize(KODI_WEB_VIDEO_MAX_FORMATS);
  }
  m_formats = std::move(formats);
  m_dmaHeap = std::move(dmaHeap);
  m_path = path;
  Create();
  CLog::LogF(LOGINFO, "web video at {}, {} formats", path, m_formats.size());
  return true;
}

void CWebVideoServer::Stop()
{
  if (m_listenFd < 0)
    return;

  m_bStop = true;
  Signal(m_stopFd);
  StopThread(true);
  m_connections.clear();
  m_shownBy.reset();
  m_holder.reset();
  m_waiting.clear();
  m_sinksAccepted = false;
  m_asked = false;

  close(m_listenFd);
  close(m_stopFd);
  close(m_acceptingFd);
  m_listenFd = -1;
  m_stopFd = -1;
  m_acceptingFd = -1;
  unlink(m_path.c_str());
}

void CWebVideoServer::Accept()
{
  SetAcceptance(Acceptance::ACCEPTING);
}

void CWebVideoServer::Decline()
{
  SetAcceptance(Acceptance::DECLINING);
}

void CWebVideoServer::PrepareAccept()
{
  SetAcceptance(Acceptance::PREPARING);
}

void CWebVideoServer::SetViewVideo(WebViewId view, std::string videoId)
{
  {
    std::unique_lock lock(m_commandLock);
    m_commands.push_back({Command::Type::VIDEO, view, std::move(videoId)});
  }
  if (m_acceptingFd >= 0)
    Signal(m_acceptingFd);
}

void CWebVideoServer::SetVideoLayerView(WebViewId view)
{
  {
    std::unique_lock lock(m_commandLock);
    m_commands.push_back({Command::Type::LAYER, view, {}});
  }
  if (m_acceptingFd >= 0)
    Signal(m_acceptingFd);
}

void CWebVideoServer::CloseView(WebViewId view)
{
  {
    std::unique_lock lock(m_commandLock);
    m_commands.push_back({Command::Type::CLOSE_VIEW, view, {}});
  }
  if (m_acceptingFd >= 0)
    Signal(m_acceptingFd);
}

void CWebVideoServer::EndEngine()
{
  {
    std::unique_lock lock(m_commandLock);
    m_commands.push_back({Command::Type::END_ENGINE, INVALID_WEB_VIEW, {}});
  }
  if (m_acceptingFd >= 0)
    Signal(m_acceptingFd);
}

void CWebVideoServer::SetAcceptance(Acceptance acceptance)
{
  if (m_acceptance.exchange(acceptance) == acceptance)
    return;

  switch (acceptance)
  {
    case Acceptance::ACCEPTING:
      CLog::LogF(LOGINFO, "the web video goes to Kodi's video layer");
      break;
    case Acceptance::PREPARING:
      CLog::LogF(LOGINFO, "the web video goes to Kodi's video layer once it is free");
      break;
    case Acceptance::DECLINING:
      CLog::LogF(LOGINFO, "no web video on Kodi's video layer");
      break;
  }
  if (m_acceptingFd >= 0)
    Signal(m_acceptingFd);
}

// only the last state counts, so a sink hears of a change that was not undone meanwhile
void CWebVideoServer::ApplyAccepting()
{
  eventfd_t changes;
  eventfd_read(m_acceptingFd, &changes);

  ApplyCommands();

  const Acceptance acceptance = m_acceptance;
  const bool accepting = acceptance == Acceptance::ACCEPTING;
  if (accepting != std::exchange(m_sinksAccepted, accepting))
  {
    if (accepting && m_holder)
      m_holder->Accept();
    if (!accepting && m_holder)
      m_holder->Decline();
    if (!accepting && m_shownBy)
      Clear();
  }

  if (acceptance == Acceptance::PREPARING)
    return;

  // a sink whose reply fails has closed, which its connection tells next
  for (const auto& connection : std::exchange(m_waiting, {}))
  {
    if (IsReported(connection))
      Reply(connection, accepting);
    else
      m_waiting.push_back(connection);
  }
  UpdateAsked();
}

void CWebVideoServer::ApplyCommands()
{
  std::vector<Command> commands;
  {
    std::unique_lock lock(m_commandLock);
    commands = std::exchange(m_commands, {});
  }
  for (Command& command : commands)
  {
    if (command.type == Command::Type::LAYER)
    {
      m_layerView = command.view;
      const auto view = m_views.find(m_layerView);
      if (m_holder && (view == m_views.end() || view->second.current != m_holder->VideoId()))
      {
        if (m_shownBy == m_holder)
          Clear();
        m_holder->Decline();
        m_holder.reset();
        UpdateAsked();
      }
      continue;
    }
    if (command.type == Command::Type::CLOSE_VIEW)
    {
      const auto it = m_views.find(command.view);
      if (it == m_views.end())
        continue;
      for (const auto& connection : m_connections)
      {
        if (it->second.identifiers.contains(connection->VideoId()))
          shutdown(connection->GetFd(), SHUT_RDWR);
      }
      m_views.erase(it);
      continue;
    }
    if (command.type == Command::Type::END_ENGINE)
    {
      for (const auto& connection : m_connections)
        shutdown(connection->GetFd(), SHUT_RDWR);
      m_views.clear();
      m_layerView = INVALID_WEB_VIEW;
      continue;
    }

    ViewVideo& view = m_views[command.view];
    const std::string old = view.current;
    view.current = std::move(command.videoId);
    view.identifiers.insert(view.current);
    if (command.view == m_layerView && !old.empty() && old != view.current && m_holder &&
        m_holder->VideoId() == old)
    {
      if (m_shownBy == m_holder)
        Clear();
      m_holder->Decline();
      m_holder.reset();
      UpdateAsked();
    }
    for (const auto& connection : std::exchange(m_waiting, {}))
    {
      if (connection->VideoId() == view.current && m_acceptance != Acceptance::PREPARING)
        Reply(connection, m_acceptance == Acceptance::ACCEPTING);
      else
        m_waiting.push_back(connection);
    }
    UpdateAsked();
  }
}

void CWebVideoServer::SetObserver(IWebVideoObserver* observer)
{
  std::unique_lock lock(m_observerLock);
  m_observer = observer;
}

void CWebVideoServer::Process()
{
  while (!m_bStop)
  {
    std::vector<pollfd> fds{
        {m_stopFd, POLLIN, 0}, {m_listenFd, POLLIN, 0}, {m_acceptingFd, POLLIN, 0}};
    for (const auto& connection : m_connections)
      fds.push_back({connection->GetFd(), POLLIN, 0});

    if (poll(fds.data(), fds.size(), -1) < 0)
    {
      if (errno == EINTR)
        continue;
      CLog::LogF(LOGERROR, "poll failed: {}", strerror(errno));
      return;
    }

    if (fds[POLL_STOP].revents)
      return;

    if (fds[POLL_ACCEPTING].revents)
      ApplyAccepting();

    std::vector<std::shared_ptr<CWebVideoConnection>> gone;
    for (size_t i = POLL_CONNECTIONS; i < fds.size(); ++i)
    {
      if (fds[i].revents && !Receive(m_connections[i - POLL_CONNECTIONS]))
        gone.push_back(m_connections[i - POLL_CONNECTIONS]);
    }
    if (!gone.empty())
    {
      const auto isGone = [&gone](const auto& connection)
      { return std::ranges::find(gone, connection) != gone.end(); };
      std::erase_if(m_connections, isGone);
      std::erase_if(m_waiting, isGone);
      if (std::ranges::find(gone, m_shownBy) != gone.end())
        Clear();
      if (std::ranges::find(gone, m_holder) != gone.end())
        m_holder.reset();
      UpdateAsked();
    }

    if (fds[POLL_LISTEN].revents)
      Connect();
  }
}

void CWebVideoServer::UpdateAsked()
{
  m_asked = m_holder || !m_waiting.empty();
}

void CWebVideoServer::Connect()
{
  const int fd = accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
  if (fd < 0)
  {
    CLog::LogF(LOGERROR, "accept failed: {}", strerror(errno));
    return;
  }
  m_connections.push_back(std::make_shared<CWebVideoConnection>(fd));
}

bool CWebVideoServer::Hello(const std::shared_ptr<CWebVideoConnection>& connection)
{
  if (!IsReported(connection))
  {
    if (std::ranges::find(m_waiting, connection) == m_waiting.end())
      m_waiting.push_back(connection);
    UpdateAsked();
    return true;
  }
  const Acceptance acceptance = m_acceptance;
  if (acceptance == Acceptance::PREPARING && connection != m_holder && !connection->IsRefused())
  {
    if (std::ranges::find(m_waiting, connection) == m_waiting.end())
      m_waiting.push_back(connection);
    UpdateAsked();
    return true;
  }
  return Reply(connection, acceptance == Acceptance::ACCEPTING);
}

bool CWebVideoServer::IsReported(const std::shared_ptr<CWebVideoConnection>& connection) const
{
  return std::ranges::any_of(m_views, [&](const auto& entry)
                             { return entry.second.identifiers.contains(connection->VideoId()); });
}

bool CWebVideoServer::Reply(const std::shared_ptr<CWebVideoConnection>& connection, bool accepting)
{
  const auto view = std::ranges::find_if(m_views, [&](const auto& entry)
                                         { return entry.second.current == connection->VideoId(); });
  const bool eligible = view != m_views.end() && view->first == m_layerView;
  if (!m_holder && !connection->IsRefused() && accepting && eligible)
    m_holder = connection;
  if (connection != m_holder)
    connection->Refuse();
  UpdateAsked();

  kodi_web_video_hello_reply reply{};
  reply.type = KODI_WEB_VIDEO_HELLO_REPLY;
  reply.version = KODI_WEB_VIDEO_VERSION;
  const bool offered = accepting && connection == m_holder;
  reply.format_count = offered ? static_cast<uint32_t>(m_formats.size()) : 0;
  reply.held_frames = VIDEO_FRAMES_HELD;
  for (size_t i = 0; i < reply.format_count; ++i)
  {
    reply.formats[i].fourcc = m_formats[i].first;
    reply.formats[i].modifier = m_formats[i].second;
  }
  const std::string heap = m_dmaHeap && offered ? m_dmaHeap() : std::string();
  heap.copy(reply.dma_heap, sizeof(reply.dma_heap) - 1);

  CLog::LogF(LOGINFO, "{} formats, {} frames held, dma-heap \"{}\"", reply.format_count,
             reply.held_frames, heap);
  return send(connection->GetFd(), &reply, sizeof(reply), MSG_NOSIGNAL) == sizeof(reply);
}

bool CWebVideoServer::Receive(const std::shared_ptr<CWebVideoConnection>& connection)
{
  alignas(kodi_web_video_frame) uint8_t message[sizeof(kodi_web_video_frame)];
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * KODI_WEB_VIDEO_MAX_PLANES)];
  iovec iov{message, sizeof(message)};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof(control);

  const ssize_t len = recvmsg(connection->GetFd(), &msg, MSG_CMSG_CLOEXEC);
  if (len <= 0)
    return false;

  std::vector<int> fds;
  for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg))
  {
    if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
      continue;
    const size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    const int* received = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
    fds.insert(fds.end(), received, received + count);
  }

  uint32_t type;
  if (static_cast<size_t>(len) < sizeof(type) || (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)))
  {
    CloseAll(fds);
    return false;
  }
  memcpy(&type, message, sizeof(type));

  switch (type)
  {
    case KODI_WEB_VIDEO_HELLO:
    {
      kodi_web_video_hello hello;
      CloseAll(fds);
      if (static_cast<size_t>(len) < sizeof(hello))
        return false;
      memcpy(&hello, message, sizeof(hello));
      if (hello.version != KODI_WEB_VIDEO_VERSION)
      {
        if (hello.version == 1)
          CLog::LogF(LOGINFO, "closing web video sink with no view identifier");
        return false;
      }
      if (static_cast<size_t>(len) < sizeof(hello) + sizeof(uint32_t))
        return false;
      uint32_t idLength;
      memcpy(&idLength, message + sizeof(hello), sizeof(idLength));
      if (idLength == 0)
      {
        CLog::LogF(LOGINFO, "closing web video sink with no view identifier");
        return false;
      }
      if (static_cast<size_t>(len) != sizeof(hello) + sizeof(idLength) + idLength)
        return false;
      connection->SetVideoId(std::string(
          reinterpret_cast<char*>(message + sizeof(hello) + sizeof(idLength)), idLength));
      return Hello(connection);
    }
    case KODI_WEB_VIDEO_FRAME:
    {
      kodi_web_video_frame frame;
      if (static_cast<size_t>(len) != sizeof(frame))
      {
        CloseAll(fds);
        return false;
      }
      memcpy(&frame, message, sizeof(frame));
      Deliver(connection, frame, fds);
      return true;
    }
    case KODI_WEB_VIDEO_CLEAR:
      CloseAll(fds);
      if (static_cast<size_t>(len) != sizeof(kodi_web_video_clear))
        return false;
      if (connection == m_shownBy)
        Clear();
      return true;
    case KODI_WEB_VIDEO_RECT:
    {
      kodi_web_video_rect rect;
      CloseAll(fds);
      if (static_cast<size_t>(len) != sizeof(rect))
        return false;
      memcpy(&rect, message, sizeof(rect));
      if (rect.width < 0 || rect.height < 0)
        return false;
      if (connection != m_holder)
        return true;
      connection->SetRect(CRect(static_cast<float>(rect.x), static_cast<float>(rect.y),
                                static_cast<float>(rect.x + rect.width),
                                static_cast<float>(rect.y + rect.height)));
      if (connection == m_shownBy)
        Place(connection->GetRect());
      return true;
    }
    default:
      CloseAll(fds);
      return false;
  }
}

void CWebVideoServer::Deliver(const std::shared_ptr<CWebVideoConnection>& connection,
                              const kodi_web_video_frame& frame,
                              const std::vector<int>& fds)
{
  if (!FrameIsValid(frame, fds.size()))
  {
    CLog::LogF(LOGERROR, "frame {} with {} planes in {} of {} objects", frame.id, frame.plane_count,
               fds.size(), frame.object_count);
    CloseAll(fds);
    connection->Release(frame.id);
    return;
  }

  if (!IsAccepting() || connection != m_holder)
  {
    CloseAll(fds);
    connection->Release(frame.id);
    return;
  }

  auto* buffer = static_cast<CWebVideoFrame*>(m_pool->Get());
  buffer->Set(connection, frame, fds);
  if (m_shownBy != connection)
  {
    m_shownBy = connection;
    Place(connection->GetRect());
  }

  std::unique_lock lock(m_observerLock);
  if (m_observer)
    m_observer->OnWebVideoFrame(buffer, buffer->GetWebFormat());
  else
    buffer->Release();
}

void CWebVideoServer::Clear()
{
  m_shownBy.reset();

  std::unique_lock lock(m_observerLock);
  if (m_observer)
    m_observer->OnWebVideoClear();
}

void CWebVideoServer::Place(const CRect& rect)
{
  std::unique_lock lock(m_observerLock);
  if (m_observer)
    m_observer->OnWebVideoRect(rect);
}
