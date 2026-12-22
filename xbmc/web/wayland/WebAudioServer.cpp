/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebAudioServer.h"

#include "kodi-web-audio.h"
#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <ctime>
#include <iterator>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

using namespace KODI::WEB;

namespace
{

int64_t MonotonicNs()
{
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

void Signal(int fd)
{
  const uint64_t one = 1;
  if (write(fd, &one, sizeof(one)) != sizeof(one))
    CLog::Log(LOGERROR, "CWebAudioServer: eventfd write failed: {}", strerror(errno));
}

void Drain(int fd)
{
  uint64_t count;
  if (read(fd, &count, sizeof(count)) < 0 && errno != EAGAIN)
    CLog::Log(LOGERROR, "CWebAudioServer: eventfd read failed: {}", strerror(errno));
}

WebAudioEncoding EncodingOf(uint32_t encoding)
{
  switch (encoding)
  {
    case KODI_WEB_AUDIO_U8:
      return WebAudioEncoding::U8;
    case KODI_WEB_AUDIO_S16LE:
    case KODI_WEB_AUDIO_S16BE:
      return WebAudioEncoding::S16;
    case KODI_WEB_AUDIO_S24LE:
    case KODI_WEB_AUDIO_S24BE:
      return WebAudioEncoding::S24;
    case KODI_WEB_AUDIO_S24_32LE:
    case KODI_WEB_AUDIO_S24_32BE:
      return WebAudioEncoding::S24_32;
    case KODI_WEB_AUDIO_S32LE:
    case KODI_WEB_AUDIO_S32BE:
      return WebAudioEncoding::S32;
    case KODI_WEB_AUDIO_F32LE:
    case KODI_WEB_AUDIO_F32BE:
      return WebAudioEncoding::F32;
    case KODI_WEB_AUDIO_F64LE:
    case KODI_WEB_AUDIO_F64BE:
      return WebAudioEncoding::F64;
    case KODI_WEB_AUDIO_AC3:
      return WebAudioEncoding::AC3;
    case KODI_WEB_AUDIO_EAC3:
      return WebAudioEncoding::EAC3;
    case KODI_WEB_AUDIO_DTS:
      return WebAudioEncoding::DTS;
    default:
      return WebAudioEncoding::UNKNOWN;
  }
}

bool IsBigEndian(uint32_t encoding)
{
  switch (encoding)
  {
    case KODI_WEB_AUDIO_S16BE:
    case KODI_WEB_AUDIO_S24BE:
    case KODI_WEB_AUDIO_S24_32BE:
    case KODI_WEB_AUDIO_S32BE:
    case KODI_WEB_AUDIO_F32BE:
    case KODI_WEB_AUDIO_F64BE:
      return true;
    default:
      return false;
  }
}

uint32_t PcmEncodings(uint32_t* encodings)
{
  constexpr uint32_t PREFERRED[] = {
      KODI_WEB_AUDIO_F32LE, KODI_WEB_AUDIO_F32BE, KODI_WEB_AUDIO_F64LE,    KODI_WEB_AUDIO_F64BE,
      KODI_WEB_AUDIO_S32LE, KODI_WEB_AUDIO_S32BE, KODI_WEB_AUDIO_S24_32LE, KODI_WEB_AUDIO_S24_32BE,
      KODI_WEB_AUDIO_S24LE, KODI_WEB_AUDIO_S24BE, KODI_WEB_AUDIO_S16LE,    KODI_WEB_AUDIO_S16BE,
      KODI_WEB_AUDIO_U8};
  uint32_t count = 0;
  for (bool direct : {true, false})
  {
    for (uint32_t encoding : PREFERRED)
    {
      if (CWebAudioSink::IsDirect(EncodingOf(encoding), IsBigEndian(encoding)) == direct &&
          count < KODI_WEB_AUDIO_MAX_PCM)
        encodings[count++] = encoding;
    }
  }
  return count;
}

uint32_t PassthroughRates(CWebAudioSink& sink, uint32_t encoding)
{
  constexpr uint32_t RATES[] = KODI_WEB_AUDIO_RATES;
  uint32_t rates = 0;
  for (size_t i = 0; i < std::size(RATES); ++i)
  {
    if (sink.SupportsPassthrough(EncodingOf(encoding), RATES[i]))
      rates |= 1u << i;
  }
  return rates;
}

AEChannel PositionToChannel(uint8_t position, unsigned int index)
{
  switch (position)
  {
    case KODI_WEB_AUDIO_POS_FL:
      return AE_CH_FL;
    case KODI_WEB_AUDIO_POS_FR:
      return AE_CH_FR;
    case KODI_WEB_AUDIO_POS_FC:
      return AE_CH_FC;
    case KODI_WEB_AUDIO_POS_LFE:
      return AE_CH_LFE;
    case KODI_WEB_AUDIO_POS_BL:
      return AE_CH_BL;
    case KODI_WEB_AUDIO_POS_BR:
      return AE_CH_BR;
    case KODI_WEB_AUDIO_POS_FLOC:
      return AE_CH_FLOC;
    case KODI_WEB_AUDIO_POS_FROC:
      return AE_CH_FROC;
    case KODI_WEB_AUDIO_POS_BC:
      return AE_CH_BC;
    case KODI_WEB_AUDIO_POS_SL:
      return AE_CH_SL;
    case KODI_WEB_AUDIO_POS_SR:
      return AE_CH_SR;
    case KODI_WEB_AUDIO_POS_TFL:
      return AE_CH_TFL;
    case KODI_WEB_AUDIO_POS_TFR:
      return AE_CH_TFR;
    case KODI_WEB_AUDIO_POS_TFC:
      return AE_CH_TFC;
    case KODI_WEB_AUDIO_POS_TC:
      return AE_CH_TC;
    case KODI_WEB_AUDIO_POS_TBL:
      return AE_CH_TBL;
    case KODI_WEB_AUDIO_POS_TBR:
      return AE_CH_TBR;
    case KODI_WEB_AUDIO_POS_TBC:
      return AE_CH_TBC;
    default:
      return static_cast<AEChannel>(AE_CH_UNKNOWN1 + index);
  }
}

} // unnamed namespace

CWebAudioStream::CWebAudioStream(int fd)
  : CThread("webaudio"),
    m_fd(fd),
    m_message(KODI_WEB_AUDIO_MAX_MESSAGE),
    m_sink(std::make_unique<CWebAudioEngineTarget>(), *this, MonotonicNs)
{
}

CWebAudioStream::~CWebAudioStream()
{
  Stop();
  m_sink.Close();
  if (m_shared)
    munmap(m_shared, sizeof(*m_shared));
  for (int fd : {m_fd, m_eventFd, m_stopFd, m_timerFd})
  {
    if (fd >= 0)
      close(fd);
  }
}

void CWebAudioStream::Start()
{
  m_stopFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  m_timerFd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
  if (m_stopFd < 0 || m_timerFd < 0)
  {
    CLog::Log(LOGERROR, "CWebAudioStream::{}: cannot wait for the stream: {}", __FUNCTION__,
              strerror(errno));
    m_done = true;
    return;
  }
  Create();
}

void CWebAudioStream::Stop()
{
  if (m_stopFd < 0)
    return;

  m_bStop = true;
  Signal(m_stopFd);
  StopThread(true);
}

void CWebAudioStream::Process()
{
  if (!Handshake())
  {
    m_done = true;
    return;
  }

  while (!m_bStop)
  {
    ApplyControl();
    if (m_sink.IsFeedable() && !m_sink.IsPaused() && m_sink.Feed())
      continue;
    SetTimer(m_sink.GetDeadline());

    // nothing more is read while data waits, so a full engine holds the sink back
    const short read = m_sink.IsFeedable() ? 0 : POLLIN;
    pollfd fds[4] = {
        {m_stopFd, POLLIN, 0}, {m_eventFd, POLLIN, 0}, {m_fd, read, 0}, {m_timerFd, POLLIN, 0}};
    if (poll(fds, 4, -1) < 0)
    {
      if (errno == EINTR)
        continue;
      CLog::Log(LOGERROR, "CWebAudioStream::{}: poll failed: {}", __FUNCTION__, strerror(errno));
      break;
    }

    if (fds[0].revents)
      break;
    if (fds[1].revents)
      Drain(m_eventFd);
    if (fds[3].revents)
      Drain(m_timerFd);
    if ((fds[2].revents & POLLIN) && !ReceiveMessage())
      break;
    if (!(fds[2].revents & POLLIN) && (fds[2].revents & (POLLHUP | POLLERR)))
      break;
  }

  m_sink.Close();
  m_done = true;
}

bool CWebAudioStream::Handshake()
{
  kodi_web_audio_hello hello{};
  if (recv(m_fd, &hello, sizeof(hello), 0) != sizeof(hello) || hello.type != KODI_WEB_AUDIO_HELLO ||
      hello.version != KODI_WEB_AUDIO_VERSION)
  {
    CLog::Log(LOGERROR, "CWebAudioStream::{}: the sink speaks another protocol", __FUNCTION__);
    return false;
  }

  const int shm = memfd_create("kodi-web-audio", MFD_CLOEXEC);
  m_eventFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (shm < 0 || m_eventFd < 0 || ftruncate(shm, sizeof(kodi_web_audio_shared)) < 0)
  {
    CLog::Log(LOGERROR, "CWebAudioStream::{}: cannot set up the shared state: {}", __FUNCTION__,
              strerror(errno));
    if (shm >= 0)
      close(shm);
    return false;
  }

  void* shared =
      mmap(nullptr, sizeof(kodi_web_audio_shared), PROT_READ | PROT_WRITE, MAP_SHARED, shm, 0);
  if (shared == MAP_FAILED)
  {
    CLog::Log(LOGERROR, "CWebAudioStream::{}: mmap failed: {}", __FUNCTION__, strerror(errno));
    close(shm);
    return false;
  }
  m_shared = static_cast<kodi_web_audio_shared*>(shared);

  kodi_web_audio_hello_reply reply{};
  reply.type = KODI_WEB_AUDIO_HELLO_REPLY;
  reply.version = KODI_WEB_AUDIO_VERSION;
  reply.pcm_count = PcmEncodings(reply.pcm);
  reply.passthrough[KODI_WEB_AUDIO_PT_AC3] = PassthroughRates(m_sink, KODI_WEB_AUDIO_AC3);
  reply.passthrough[KODI_WEB_AUDIO_PT_EAC3] = PassthroughRates(m_sink, KODI_WEB_AUDIO_EAC3);
  reply.passthrough[KODI_WEB_AUDIO_PT_DTS] = PassthroughRates(m_sink, KODI_WEB_AUDIO_DTS);
  reply.max_channels = KODI_WEB_AUDIO_MAX_CHANNELS;

  const int fds[2] = {shm, m_eventFd};
  char control[CMSG_SPACE(sizeof(fds))] = {};
  iovec iov{&reply, sizeof(reply)};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof(control);
  cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
  cmsg->cmsg_level = SOL_SOCKET;
  cmsg->cmsg_type = SCM_RIGHTS;
  cmsg->cmsg_len = CMSG_LEN(sizeof(fds));
  memcpy(CMSG_DATA(cmsg), fds, sizeof(fds));

  const bool sent = sendmsg(m_fd, &msg, MSG_NOSIGNAL) == sizeof(reply);
  close(shm);
  if (!sent)
  {
    CLog::Log(LOGERROR, "CWebAudioStream::{}: cannot answer the sink: {}", __FUNCTION__,
              strerror(errno));
    return false;
  }

  CLog::Log(LOGINFO,
            "CWebAudioStream::{}: web audio connected, passthrough rates AC3 0x{:x}, E-AC3 0x{:x}, "
            "DTS 0x{:x}",
            __FUNCTION__, reply.passthrough[KODI_WEB_AUDIO_PT_AC3],
            reply.passthrough[KODI_WEB_AUDIO_PT_EAC3], reply.passthrough[KODI_WEB_AUDIO_PT_DTS]);
  return true;
}

bool CWebAudioStream::ReceiveMessage()
{
  iovec iov{m_message.data(), m_message.size()};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;

  const ssize_t size = recvmsg(m_fd, &msg, 0);
  if (size < 0 && errno == EINTR)
    return true;
  if (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC))
    return false;
  if (size < static_cast<ssize_t>(sizeof(uint32_t)))
    return false;

  uint32_t type;
  memcpy(&type, m_message.data(), sizeof(type));
  if (type == KODI_WEB_AUDIO_FORMAT && size == sizeof(kodi_web_audio_format))
  {
    kodi_web_audio_format format;
    memcpy(&format, m_message.data(), sizeof(format));

    kodi_web_audio_format_reply reply{};
    reply.type = KODI_WEB_AUDIO_FORMAT_REPLY;
    reply.accepted = HandleFormat(format) ? 1 : 0;
    return send(m_fd, &reply, sizeof(reply), MSG_NOSIGNAL) == sizeof(reply);
  }

  if (type == KODI_WEB_AUDIO_DATA && size >= static_cast<ssize_t>(sizeof(kodi_web_audio_data)))
  {
    kodi_web_audio_data header;
    memcpy(&header, m_message.data(), sizeof(header));
    HandleData(header.generation,
               std::span{m_message}.first(static_cast<size_t>(size)).subspan(sizeof(header)));
    return true;
  }

  CLog::Log(LOGWARNING, "CWebAudioStream::{}: ignoring message {} of {} bytes", __FUNCTION__, type,
            size);
  return true;
}

bool CWebAudioStream::HandleFormat(const kodi_web_audio_format& format)
{
  WebAudioFormat audio;
  audio.encoding = EncodingOf(format.encoding);
  audio.bigEndian = IsBigEndian(format.encoding);
  audio.sampleRate = format.rate;
  if (format.channels <= KODI_WEB_AUDIO_MAX_CHANNELS)
  {
    for (unsigned int i = 0; i < format.channels; ++i)
      audio.channels.push_back(PositionToChannel(format.positions[i], i));
  }

  m_generation = format.generation;
  const bool accepted = m_sink.SetFormat(audio);
  CLog::Log(LOGINFO, "CWebAudioStream::{}: encoding {}, {} Hz, {} channels: {}", __FUNCTION__,
            format.encoding, format.rate, format.channels, accepted ? "playing" : "refused");
  Publish();
  return accepted;
}

void CWebAudioStream::HandleData(uint32_t generation, std::span<const uint8_t> data)
{
  // the sink raises the generation in the page before it sends data of it
  if (generation != m_generation)
    ApplyControl();
  if (generation != m_generation || data.empty())
    return;

  m_sink.Write(data.data(), data.size());
}

void CWebAudioStream::ApplyControl()
{
  const uint32_t generation =
      std::atomic_ref<uint32_t>(m_shared->generation).load(std::memory_order_acquire);
  const bool paused = std::atomic_ref<uint32_t>(m_shared->paused).load(std::memory_order_acquire);
  bool changed = false;

  if (generation != m_generation)
  {
    m_sink.Flush();
    m_generation = generation;
    changed = true;
  }

  if (paused != m_sink.IsPaused())
  {
    m_sink.SetPaused(paused);
    changed = true;
  }

  if (changed)
    Publish();
}

void CWebAudioStream::OnWebAudioConsumed()
{
  Publish();
}

void CWebAudioStream::SetTimer(const std::optional<int64_t>& deadline)
{
  itimerspec spec{};
  if (deadline)
  {
    spec.it_value.tv_sec = static_cast<time_t>(*deadline / 1000000000);
    spec.it_value.tv_nsec = static_cast<long>(*deadline % 1000000000);
  }
  if (timerfd_settime(m_timerFd, TFD_TIMER_ABSTIME, &spec, nullptr) < 0)
    CLog::Log(LOGERROR, "CWebAudioStream::{}: timerfd_settime failed: {}", __FUNCTION__,
              strerror(errno));
}

void CWebAudioStream::Publish()
{
  std::atomic_ref<uint32_t> sequence(m_shared->sequence);
  const uint32_t current = sequence.load(std::memory_order_relaxed);

  sequence.store(current + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  m_shared->applied_generation = m_generation;
  m_shared->consumed = m_sink.GetConsumed();
  m_shared->delay_ns = std::llround(m_sink.GetDelay() * 1e9);
  m_shared->stamp_ns = MonotonicNs();
  m_shared->playing = m_sink.IsPlaying() ? 1 : 0;
  sequence.store(current + 2, std::memory_order_release);
}

CWebAudioServer::CWebAudioServer() : CThread("webaudioserver")
{
}

CWebAudioServer::~CWebAudioServer()
{
  Stop();
}

bool CWebAudioServer::Start(const std::string& path)
{
  sockaddr_un addr{};
  if (path.size() >= sizeof(addr.sun_path))
  {
    CLog::Log(LOGERROR, "CWebAudioServer::{}: socket path {} is too long", __FUNCTION__, path);
    return false;
  }
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, path.c_str(), path.size());

  m_listenFd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  m_stopFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  unlink(path.c_str());
  if (m_listenFd < 0 || m_stopFd < 0 ||
      bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
      chmod(path.c_str(), S_IRUSR | S_IWUSR) < 0 || listen(m_listenFd, SOMAXCONN) < 0)
  {
    CLog::Log(LOGERROR, "CWebAudioServer::{}: cannot serve {}: {}", __FUNCTION__, path,
              strerror(errno));
    for (int* fd : {&m_listenFd, &m_stopFd})
    {
      if (*fd >= 0)
        close(*fd);
      *fd = -1;
    }
    return false;
  }

  m_path = path;
  Create();
  CLog::Log(LOGINFO, "CWebAudioServer::{}: web audio at {}", __FUNCTION__, path);
  return true;
}

void CWebAudioServer::Stop()
{
  if (m_listenFd < 0)
    return;

  m_bStop = true;
  Signal(m_stopFd);
  StopThread(true);
  m_streams.clear();

  close(m_listenFd);
  close(m_stopFd);
  m_listenFd = -1;
  m_stopFd = -1;
  unlink(m_path.c_str());
}

void CWebAudioServer::Process()
{
  while (!m_bStop)
  {
    pollfd fds[2] = {{m_stopFd, POLLIN, 0}, {m_listenFd, POLLIN, 0}};
    if (poll(fds, 2, -1) < 0)
    {
      if (errno == EINTR)
        continue;
      CLog::Log(LOGERROR, "CWebAudioServer::{}: poll failed: {}", __FUNCTION__, strerror(errno));
      return;
    }

    if (fds[0].revents)
      return;
    if (fds[1].revents)
      Accept();
  }
}

void CWebAudioServer::Accept()
{
  const int fd = accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
  if (fd < 0)
  {
    CLog::Log(LOGERROR, "CWebAudioServer::{}: accept failed: {}", __FUNCTION__, strerror(errno));
    return;
  }

  std::erase_if(m_streams, [](const auto& stream) { return stream->IsDone(); });
  auto stream = std::make_unique<CWebAudioStream>(fd);
  stream->Start();
  m_streams.push_back(std::move(stream));
}
