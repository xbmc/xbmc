/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/WebPlayer/wayland/WebVideoServer.h"
#include "cores/WebPlayer/wayland/kodi-web-video.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace KODI::WEB;

namespace
{

constexpr uint32_t FOURCC_NV12 = 'N' | 'V' << 8 | '1' << 16 | '2' << 24;
constexpr uint64_t MODIFIER_LINEAR = 0;
constexpr const char* DMA_HEAP = "system";

class CObserver : public IWebVideoObserver
{
public:
  void OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) override
  {
    ++m_frames;
    frame->Release();
  }
  void OnWebVideoClear() override { ++m_clears; }
  void OnWebVideoRect(const CRect& rect) override
  {
    std::unique_lock lock(m_rectLock);
    m_rect = rect;
  }

  CRect Rect()
  {
    std::unique_lock lock(m_rectLock);
    return m_rect;
  }

  std::atomic<int> m_frames{0};
  std::atomic<int> m_clears{0};

private:
  std::mutex m_rectLock;
  CRect m_rect;
};

class TestWebVideoServer : public testing::Test
{
protected:
  void SetUp() override
  {
    char directory[] = "/tmp/kodi-web-video-XXXXXX";
    ASSERT_NE(mkdtemp(directory), nullptr);
    m_directory = directory;

    m_server = std::make_unique<CWebVideoServer>();
    m_server->SetObserver(&m_observer);
    ASSERT_TRUE(m_server->Start(m_directory + "/video", {{FOURCC_NV12, MODIFIER_LINEAR}},
                                [] { return std::string(DMA_HEAP); }));
  }

  void TearDown() override
  {
    m_server.reset();
    rmdir(m_directory.c_str());
  }

  int Connect()
  {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    m_server->GetPath().copy(addr.sun_path, sizeof(addr.sun_path) - 1);

    const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    EXPECT_GE(fd, 0);
    EXPECT_EQ(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    return fd;
  }

  // the server answers a sink's messages in their order, so its reply tells
  // that it has handled all the sink sent before
  static void Sync(int fd)
  {
    auto reply = std::make_unique<kodi_web_video_hello_reply>();
    Hello(fd, *reply);
  }

  static void Hello(int fd, kodi_web_video_hello_reply& reply)
  {
    const kodi_web_video_hello hello{KODI_WEB_VIDEO_HELLO, KODI_WEB_VIDEO_VERSION};
    ASSERT_EQ(send(fd, &hello, sizeof(hello), MSG_NOSIGNAL), static_cast<ssize_t>(sizeof(hello)));

    do
    {
      ASSERT_GT(recv(fd, &reply, sizeof(reply), 0), 0);
    } while (reply.type != KODI_WEB_VIDEO_HELLO_REPLY);
  }

  static void ExpectOffered(int fd, bool offered)
  {
    auto reply = std::make_unique<kodi_web_video_hello_reply>();
    Hello(fd, *reply);
    EXPECT_EQ(reply->format_count, offered ? 1u : 0u);
    EXPECT_STREQ(reply->dma_heap, offered ? DMA_HEAP : "");
  }

  static void ExpectReleased(int fd, uint32_t id)
  {
    kodi_web_video_release release{};
    ASSERT_EQ(recv(fd, &release, sizeof(release), 0), static_cast<ssize_t>(sizeof(release)));
    EXPECT_EQ(release.type, static_cast<uint32_t>(KODI_WEB_VIDEO_RELEASE));
    EXPECT_EQ(release.id, id);
  }

  // the server ends a closed connection before it serves one made later
  void SyncClosed()
  {
    const int fd = Connect();
    Sync(fd);
    close(fd);
  }

  static void SendFrame(int fd, uint32_t id = 0)
  {
    const int memory = memfd_create("frame", MFD_CLOEXEC);
    ASSERT_GE(memory, 0);

    kodi_web_video_frame frame{};
    frame.type = KODI_WEB_VIDEO_FRAME;
    frame.id = id;
    frame.width = 16;
    frame.height = 16;
    frame.fourcc = FOURCC_NV12;
    frame.object_count = 1;
    frame.plane_count = 1;
    frame.stride[0] = 16;

    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    iovec iov{&frame, sizeof(frame)};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &memory, sizeof(int));

    EXPECT_EQ(sendmsg(fd, &msg, MSG_NOSIGNAL), static_cast<ssize_t>(sizeof(frame)));
    close(memory);
  }

  static void SendClear(int fd)
  {
    const kodi_web_video_clear clear{KODI_WEB_VIDEO_CLEAR};
    EXPECT_EQ(send(fd, &clear, sizeof(clear), MSG_NOSIGNAL), static_cast<ssize_t>(sizeof(clear)));
  }

  static void SendRect(int fd, const CRect& rect)
  {
    const kodi_web_video_rect message{
        KODI_WEB_VIDEO_RECT, static_cast<int32_t>(rect.x1), static_cast<int32_t>(rect.y1),
        static_cast<int32_t>(rect.Width()), static_cast<int32_t>(rect.Height())};
    EXPECT_EQ(send(fd, &message, sizeof(message), MSG_NOSIGNAL),
              static_cast<ssize_t>(sizeof(message)));
  }

  void ExpectPlacedAt(const CRect& expected)
  {
    const CRect placed = m_observer.Rect();
    EXPECT_EQ(placed, expected) << "placed at " << placed.Width() << "x" << placed.Height() << "+"
                                << placed.x1 << "+" << placed.y1;
  }

  CObserver m_observer;
  std::unique_ptr<CWebVideoServer> m_server;
  std::string m_directory;
};

} // unnamed namespace

TEST_F(TestWebVideoServer, ClearThenCloseEndsTheVideoOnce)
{
  const int sink = Connect();
  Sync(sink);
  SendFrame(sink);
  Sync(sink);
  EXPECT_EQ(m_observer.m_frames, 1);
  EXPECT_EQ(m_observer.m_clears, 0);

  SendClear(sink);
  Sync(sink);
  EXPECT_EQ(m_observer.m_clears, 1);

  close(sink);
  SyncClosed();
  EXPECT_EQ(m_observer.m_clears, 1);
}

TEST_F(TestWebVideoServer, CloseEndsTheVideo)
{
  const int sink = Connect();
  Sync(sink);
  SendFrame(sink);
  Sync(sink);

  close(sink);
  SyncClosed();
  EXPECT_EQ(m_observer.m_clears, 1);
}

TEST_F(TestWebVideoServer, OnlyTheSinkOfTheLastFrameEndsTheVideo)
{
  const int shown = Connect();
  Sync(shown);
  const int other = Connect();
  SendFrame(shown);
  Sync(shown);

  SendClear(other);
  Sync(other);
  EXPECT_EQ(m_observer.m_clears, 0);

  close(other);
  SyncClosed();
  EXPECT_EQ(m_observer.m_clears, 0);

  close(shown);
  SyncClosed();
  EXPECT_EQ(m_observer.m_clears, 1);
}

TEST_F(TestWebVideoServer, ClearWithoutFrameEndsNothing)
{
  const int sink = Connect();
  Sync(sink);
  SendClear(sink);
  Sync(sink);
  EXPECT_EQ(m_observer.m_clears, 0);

  close(sink);
  SyncClosed();
  EXPECT_EQ(m_observer.m_clears, 0);
}

TEST_F(TestWebVideoServer, ASecondSinkIsOfferedNoFormat)
{
  const int holder = Connect();
  ExpectOffered(holder, true);

  const int second = Connect();
  ExpectOffered(second, false);
  ExpectOffered(holder, true);

  close(holder);
  close(second);
}

TEST_F(TestWebVideoServer, TheNextSinkHoldsThePlaneOnceTheHolderCloses)
{
  const int holder = Connect();
  ExpectOffered(holder, true);
  const int refused = Connect();
  ExpectOffered(refused, false);

  close(holder);
  SyncClosed();
  ExpectOffered(refused, false);

  const int next = Connect();
  ExpectOffered(next, true);

  close(refused);
  close(next);
}

TEST_F(TestWebVideoServer, AFrameOfARefusedSinkIsReleasedUnshown)
{
  const int holder = Connect();
  ExpectOffered(holder, true);
  const int refused = Connect();
  ExpectOffered(refused, false);

  SendFrame(refused, 7);
  ExpectReleased(refused, 7);
  Sync(refused);
  EXPECT_EQ(m_observer.m_frames, 0);

  close(holder);
  SyncClosed();
  SendFrame(refused, 8);
  ExpectReleased(refused, 8);
  Sync(refused);
  EXPECT_EQ(m_observer.m_frames, 0);
  EXPECT_EQ(m_observer.m_clears, 0);

  close(refused);
}

TEST_F(TestWebVideoServer, TheVideoIsPlacedWhereTheSinkHoldingThePlaneIs)
{
  const CRect placeA(100.0f, 200.0f, 900.0f, 650.0f);
  const CRect placeB(1000.0f, 200.0f, 1800.0f, 650.0f);
  const CRect movedA(100.0f, 300.0f, 900.0f, 750.0f);

  const int a = Connect();
  Sync(a);
  SendRect(a, placeA);
  SendFrame(a);
  Sync(a);
  ExpectPlacedAt(placeA);

  const int b = Connect();
  Sync(b);
  SendRect(b, placeB);
  SendFrame(b);
  Sync(b);
  EXPECT_EQ(m_observer.m_frames, 1);
  ExpectPlacedAt(placeA);

  SendRect(a, movedA);
  Sync(a);
  ExpectPlacedAt(movedA);

  close(a);
  close(b);
}

TEST_F(TestWebVideoServer, ASinkThatEndsLeavesThePlaceOfTheSinkHoldingThePlane)
{
  const CRect placeA(100.0f, 200.0f, 900.0f, 650.0f);
  const CRect placeB(1000.0f, 200.0f, 1800.0f, 650.0f);

  const int a = Connect();
  Sync(a);
  SendRect(a, placeA);
  SendFrame(a);
  Sync(a);

  const int b = Connect();
  Sync(b);
  SendRect(b, placeB);
  SendFrame(b);
  SendClear(b);
  close(b);
  SyncClosed();
  EXPECT_EQ(m_observer.m_frames, 1);
  EXPECT_EQ(m_observer.m_clears, 0);
  ExpectPlacedAt(placeA);

  close(a);
}
