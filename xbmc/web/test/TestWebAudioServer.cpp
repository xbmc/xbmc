/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Interfaces/AEStream.h"
#include "threads/Event.h"
#include "web/wayland/WebAudioServer.h"
#include "web/wayland/kodi-web-audio.h"

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace KODI::WEB;

namespace
{

constexpr unsigned int SAMPLE_RATE = 48000;
constexpr bool NATIVE_BIG_ENDIAN = std::endian::native == std::endian::big;

// Takes every frame it is given and counts the bytes across the streams the
// engine makes, so the bytes that reached the engine stay visible after a
// flush or a new format
class CEngineStream : public IAEStream
{
public:
  CEngineStream(uint64_t* fed, CEvent* taken) : m_fed(fed), m_taken(taken) {}

  unsigned int GetSpace() override { return 0; }
  unsigned int AddData(const uint8_t* const* data,
                       unsigned int offset,
                       unsigned int frames,
                       ExtData* extData) override
  {
    *m_fed += static_cast<uint64_t>(frames) * GetFrameSize();
    m_taken->Set();
    return frames;
  }
  double GetDelay() override { return *m_fed; }
  CAESyncInfo GetSyncInfo() override { return {}; }
  bool IsBuffering() override { return false; }
  double GetCacheTime() override { return 0.0; }
  double GetCacheTotal() override { return 1.0; }
  double GetMaxDelay() override { return 1.0; }
  void Pause() override {}
  void Hold() override {}
  void Resume() override {}
  void Drain(bool wait) override {}
  bool IsDraining() override { return false; }
  bool IsDrained() override { return true; }
  void Flush() override {}
  float GetVolume() override { return 1.0f; }
  void SetVolume(float volume) override {}
  float GetReplayGain() override { return 1.0f; }
  void SetReplayGain(float factor) override {}
  float GetAmplification() override { return 1.0f; }
  void SetAmplification(float amplify) override {}
  void SetFFmpegInfo(int profile,
                     enum AVMatrixEncoding matrix_encoding,
                     enum AVAudioServiceType audio_service_type) override
  {
  }
  unsigned int GetFrameSize() const override { return 4; }
  unsigned int GetChannelCount() const override { return 2; }
  unsigned int GetSampleRate() const override { return SAMPLE_RATE; }
  enum AEDataFormat GetDataFormat() const override { return AE_FMT_S16NE; }
  bool HasSinkFormatChanged() const override { return true; }
  double GetResampleRatio() override { return 1.0; }
  void SetResampleRatio(double ratio) override {}
  void SetResampleMode(int mode) override {}
  void RegisterAudioCallback(IAudioCallback* pCallback) override {}
  void UnRegisterAudioCallback() override {}
  void RegisterSlave(IAEStream* stream) override {}

private:
  uint64_t* m_fed;
  CEvent* m_taken;
};

class CEngine : public IAE
{
public:
  CEngine() = default;

  bool Suspend() override { return true; }
  bool Resume() override { return true; }
  float GetVolume() override { return 1.0f; }
  void SetVolume(const float volume) override {}
  void SetMute(const bool enabled) override {}
  bool IsMuted() override { return false; }
  StreamPtr MakeStream(AEAudioFormat& audioFormat,
                       unsigned int options,
                       IAEClockCallback* clock) override
  {
    ++m_makeCalls;
    if (m_refuse)
      return StreamPtr(nullptr, IAEStreamDeleter(*this));
    return StreamPtr(new CEngineStream(&m_fed, &m_taken), IAEStreamDeleter(*this));
  }
  SoundPtr MakeSound(const std::string& file) override { return {}; }
  void EnumerateOutputDevices(AEDeviceList& devices, bool passthrough) override {}

  uint64_t m_fed{0};
  CEvent m_taken;
  CEvent m_freed;
  //! makes no stream, as the engine does beside a passthrough stream
  std::atomic<bool> m_refuse{false};
  std::atomic<int> m_makeCalls{0};

protected:
  void Start() override {}

private:
  bool FreeStream(IAEStream* stream, bool finish) override
  {
    delete static_cast<CEngineStream*>(stream);
    m_freed.Set();
    return true;
  }
  void FreeSound(IAESound* sound) override {}
};

int64_t DelayNs(const kodi_web_audio_shared* page)
{
  return std::atomic_ref<const int64_t>(page->delay_ns).load(std::memory_order_acquire);
}

void RaiseGeneration(kodi_web_audio_shared* page, uint32_t generation)
{
  std::atomic_ref<uint32_t>(page->generation).store(generation, std::memory_order_release);
}

void Pause(kodi_web_audio_shared* page)
{
  std::atomic_ref<uint32_t>(page->paused).store(1, std::memory_order_release);
}

void Signal(int fd)
{
  const uint64_t one = 1;
  ASSERT_EQ(write(fd, &one, sizeof(one)), static_cast<ssize_t>(sizeof(one)));
}

void SendHello(int fd)
{
  const kodi_web_audio_hello hello{KODI_WEB_AUDIO_HELLO, KODI_WEB_AUDIO_VERSION};
  ASSERT_EQ(send(fd, &hello, sizeof(hello), MSG_NOSIGNAL), static_cast<ssize_t>(sizeof(hello)));
}

class TestWebAudioServer : public testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::RegisterAE(&m_engine);
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, m_pair), 0);
    m_stream = std::make_unique<CWebAudioStream>(m_pair[1]);
    m_stream->Start();
  }

  void TearDown() override
  {
    m_stream.reset();
    CServiceBroker::UnregisterAE();

    if (m_page)
      munmap(m_page, sizeof(*m_page));
    m_page = nullptr;
    for (int fd : {m_pair[0], m_pageFd, m_eventFd})
    {
      if (fd >= 0)
        close(fd);
    }
  }

  // The reply carries the shared state page and the eventfd, so receiving it
  // is where the client gets both
  void ExpectHelloReply(int fd)
  {
    auto reply = std::make_unique<kodi_web_audio_hello_reply>();
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 2)]{};
    iovec iov{reply.get(), sizeof(*reply)};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);

    ASSERT_GT(recvmsg(fd, &msg, 0), 0);
    ASSERT_EQ(reply->type, static_cast<uint32_t>(KODI_WEB_AUDIO_HELLO_REPLY));

    cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    ASSERT_NE(cmsg, nullptr);
    ASSERT_EQ(cmsg->cmsg_level, SOL_SOCKET);
    ASSERT_EQ(cmsg->cmsg_type, SCM_RIGHTS);
    ASSERT_EQ(cmsg->cmsg_len, CMSG_LEN(sizeof(int) * 2));
    int fds[2]{};
    std::memcpy(fds, CMSG_DATA(cmsg), sizeof(fds));
    m_pageFd = fds[0];
    m_eventFd = fds[1];
    m_page = static_cast<kodi_web_audio_shared*>(
        mmap(nullptr, sizeof(*m_page), PROT_READ | PROT_WRITE, MAP_SHARED, m_pageFd, 0));
    ASSERT_NE(m_page, MAP_FAILED);
  }

  void SendFormat(int fd, uint32_t generation)
  {
    kodi_web_audio_format format{};
    format.type = KODI_WEB_AUDIO_FORMAT;
    format.generation = generation;
    format.encoding = NATIVE_BIG_ENDIAN ? KODI_WEB_AUDIO_S16BE : KODI_WEB_AUDIO_S16LE;
    format.rate = SAMPLE_RATE;
    format.channels = 2;
    format.positions[0] = KODI_WEB_AUDIO_POS_FL;
    format.positions[1] = KODI_WEB_AUDIO_POS_FR;
    ASSERT_EQ(send(fd, &format, sizeof(format), MSG_NOSIGNAL),
              static_cast<ssize_t>(sizeof(format)));
  }

  void ExpectFormatAccepted(int fd)
  {
    kodi_web_audio_format_reply reply{};
    ASSERT_EQ(recv(fd, &reply, sizeof(reply), 0), static_cast<ssize_t>(sizeof(reply)));
    ASSERT_EQ(reply.type, static_cast<uint32_t>(KODI_WEB_AUDIO_FORMAT_REPLY));
    ASSERT_EQ(reply.accepted, 1u);
  }

  // one message carries two stereo frames
  void SendData(int fd, uint32_t generation, uint16_t firstSample)
  {
    const uint16_t samples[4] = {firstSample, static_cast<uint16_t>(firstSample + 1),
                                 static_cast<uint16_t>(firstSample + 2),
                                 static_cast<uint16_t>(firstSample + 3)};
    std::vector<uint8_t> message(sizeof(kodi_web_audio_data) + sizeof(samples), 0);
    const kodi_web_audio_data header{KODI_WEB_AUDIO_DATA, generation};
    std::memcpy(message.data(), &header, sizeof(header));
    std::memcpy(message.data() + sizeof(header), samples, sizeof(samples));
    ASSERT_EQ(send(fd, message.data(), message.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(message.size()));
  }

  void SendFrames(int fd, uint32_t generation, unsigned int frames)
  {
    std::vector<uint8_t> message(sizeof(kodi_web_audio_data) + frames * 2 * sizeof(uint16_t), 0);
    const kodi_web_audio_data header{KODI_WEB_AUDIO_DATA, generation};
    std::memcpy(message.data(), &header, sizeof(header));
    ASSERT_EQ(send(fd, message.data(), message.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(message.size()));
  }

  CEngine m_engine;
  std::unique_ptr<CWebAudioStream> m_stream;
  int m_pair[2]{-1, -1};
  int m_pageFd{-1};
  int m_eventFd{-1};
  kodi_web_audio_shared* m_page{nullptr};
};

TEST_F(TestWebAudioServer, DataOfARaisedGenerationReachesTheSink)
{
  const int sink = m_pair[0];
  SendHello(sink);
  ExpectHelloReply(sink);
  SendFormat(sink, 0);
  ExpectFormatAccepted(sink);

  SendData(sink, 0, 1);
  m_engine.m_taken.Wait();

  RaiseGeneration(m_page, 1);
  SendData(sink, 1, 3);
  Signal(m_eventFd);

  // The reply tells the stream has handled the data above, and the new
  // format keeps the page from forgetting what reached the engine
  SendFormat(sink, 2);
  ExpectFormatAccepted(sink);

  EXPECT_EQ(DelayNs(m_page), 16000000000);
}

TEST_F(TestWebAudioServer, APausedStreamWithDataWaitingEndsWithItsSink)
{
  const int sink = m_pair[0];
  SendHello(sink);
  ExpectHelloReply(sink);
  SendFormat(sink, 0);
  ExpectFormatAccepted(sink);

  Pause(m_page);
  SendData(sink, 0, 1);
  close(sink);
  m_pair[0] = -1;

  m_engine.m_freed.Wait();
  EXPECT_EQ(m_engine.m_fed, 0u);
}

TEST_F(TestWebAudioServer, AStreamTheEngineTakesNoneOfIsTakenAsItWouldHavePlayed)
{
  m_engine.m_refuse = true;
  const int sink = m_pair[0];
  SendHello(sink);
  ExpectHelloReply(sink);
  SendFormat(sink, 0);
  ExpectFormatAccepted(sink);

  // the second message waits until the first, 20 ms long, has played; only then is the format read
  SendFrames(sink, 0, SAMPLE_RATE / 50);
  SendData(sink, 0, 1);
  SendFormat(sink, 1);
  ExpectFormatAccepted(sink);

  EXPECT_EQ(m_engine.m_fed, 0u);
  EXPECT_EQ(m_engine.m_makeCalls, 4);
}

TEST_F(TestWebAudioServer, ADataMessageOneBytePastTheMaximumEndsTheStream)
{
  const int sink = m_pair[0];
  SendHello(sink);
  ExpectHelloReply(sink);
  SendFormat(sink, 0);
  ExpectFormatAccepted(sink);

  std::vector<uint8_t> message(KODI_WEB_AUDIO_MAX_MESSAGE + 1, 0);
  const kodi_web_audio_data header{KODI_WEB_AUDIO_DATA, 0};
  std::memcpy(message.data(), &header, sizeof(header));
  ASSERT_EQ(send(sink, message.data(), message.size(), MSG_NOSIGNAL),
            static_cast<ssize_t>(message.size()));
  close(sink);
  m_pair[0] = -1;

  m_engine.m_freed.Wait();
  EXPECT_EQ(m_engine.m_fed, 0u);
}

TEST_F(TestWebAudioServer, ADataMessageAtTheMaximumIsTaken)
{
  const int sink = m_pair[0];
  SendHello(sink);
  ExpectHelloReply(sink);
  SendFormat(sink, 0);
  ExpectFormatAccepted(sink);

  std::vector<uint8_t> message(KODI_WEB_AUDIO_MAX_MESSAGE, 0);
  const kodi_web_audio_data header{KODI_WEB_AUDIO_DATA, 0};
  std::memcpy(message.data(), &header, sizeof(header));
  ASSERT_EQ(send(sink, message.data(), message.size(), MSG_NOSIGNAL),
            static_cast<ssize_t>(message.size()));

  SendFormat(sink, 1);
  ExpectFormatAccepted(sink);
  EXPECT_FALSE(m_stream->IsDone());
  close(sink);
  m_pair[0] = -1;
  m_engine.m_freed.Wait();
}

TEST(TestWebAudioSocket, ASinkThatConnectsIsAnsweredUntilTheServerStops)
{
  CEngine engine;
  CServiceBroker::RegisterAE(&engine);
  char directory[] = "/tmp/kodi-web-audio-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  const std::string path = std::string(directory) + "/audio";

  CWebAudioServer server;
  ASSERT_TRUE(server.Start(path));
  EXPECT_EQ(server.GetPath(), path);

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  path.copy(addr.sun_path, sizeof(addr.sun_path) - 1);
  const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
  SendHello(fd);

  auto reply = std::make_unique<kodi_web_audio_hello_reply>();
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 2)]{};
  iovec iov{reply.get(), sizeof(*reply)};
  msghdr msg{};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof(control);
  EXPECT_EQ(recvmsg(fd, &msg, MSG_CMSG_CLOEXEC), static_cast<ssize_t>(sizeof(*reply)));
  EXPECT_EQ(reply->type, static_cast<uint32_t>(KODI_WEB_AUDIO_HELLO_REPLY));
  EXPECT_GT(reply->pcm_count, 0u);
  if (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg && cmsg->cmsg_type == SCM_RIGHTS)
  {
    int fds[2]{};
    std::memcpy(fds, CMSG_DATA(cmsg), sizeof(fds));
    close(fds[0]);
    close(fds[1]);
  }

  server.Stop();
  char byte;
  EXPECT_EQ(recv(fd, &byte, sizeof(byte), 0), 0);
  EXPECT_NE(access(path.c_str(), F_OK), 0);

  close(fd);
  rmdir(directory);
  CServiceBroker::UnregisterAE();
}

} // unnamed namespace
