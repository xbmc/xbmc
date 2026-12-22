/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/wayland/WebVideoServer.h"
#include "web/wayland/kodi-web-video.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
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

constexpr uint32_t FOURCC_NV12 = 'N' | 'V' << 8 | '1' << 16 | '2' << 24;
constexpr uint64_t MODIFIER_LINEAR = 0;
constexpr const char* DMA_HEAP = "system";

class CObserver : public IWebVideoObserver
{
public:
  void OnWebVideoFrame(CVideoBuffer* frame, const WebVideoFormat& format) override
  {
    {
      std::unique_lock lock(m_lock);
      m_format = format;
    }
    ++m_frames;
    frame->Release();
  }
  void OnWebVideoClear() override { ++m_clears; }
  void OnWebVideoRect(const CRect& rect) override
  {
    std::unique_lock lock(m_lock);
    m_rect = rect;
  }

  CRect Rect()
  {
    std::unique_lock lock(m_lock);
    return m_rect;
  }

  WebVideoFormat Format()
  {
    std::unique_lock lock(m_lock);
    return m_format;
  }

  std::atomic<int> m_frames{0};
  std::atomic<int> m_clears{0};

private:
  std::mutex m_lock;
  CRect m_rect;
  WebVideoFormat m_format;
};

//! What Kodi sent a sink, up to the reply to its hello
struct Received
{
  std::unique_ptr<kodi_web_video_hello_reply> reply{std::make_unique<kodi_web_video_hello_reply>()};
  std::vector<uint32_t> before;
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
    m_server->SetViewVideo(1, "view-1");
    m_server->SetVideoLayerView(1);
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

  static void SendHello(int fd, const std::string& videoId = "view-1", uint32_t version = 0)
  {
    const kodi_web_video_hello hello{KODI_WEB_VIDEO_HELLO,
                                     version ? version : KODI_WEB_VIDEO_VERSION};
    const uint32_t length = videoId.size();
    std::vector<uint8_t> packet(sizeof(hello) + sizeof(length) + length);
    memcpy(packet.data(), &hello, sizeof(hello));
    memcpy(packet.data() + sizeof(hello), &length, sizeof(length));
    memcpy(packet.data() + sizeof(hello) + sizeof(length), videoId.data(), length);
    EXPECT_EQ(send(fd, packet.data(), packet.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(packet.size()));
  }

  static Received NextReply(int fd)
  {
    Received received;
    while (true)
    {
      const ssize_t len = recv(fd, received.reply.get(), sizeof(*received.reply), 0);
      EXPECT_GT(len, 0);
      if (len <= 0 || received.reply->type == KODI_WEB_VIDEO_HELLO_REPLY)
        return received;
      received.before.push_back(received.reply->type);
    }
  }

  // the server answers a sink's messages in their order, and applies Accept() and Decline()
  // before the messages a sink sends after them, so its reply to a hello tells that it handled
  // all of that
  static Received Hello(int fd)
  {
    SendHello(fd);
    return NextReply(fd);
  }

  static void Sync(int fd) { Hello(fd); }

  // a frame of a sink not holding the plane is released at once, which tells that the server
  // handled the hello before it without a reply
  static void HelloWithoutReply(int fd, uint32_t id)
  {
    SendHello(fd);
    SendFrame(fd, id);
    ExpectReleased(fd, id);
  }

  static void ExpectOffered(int fd, bool offered) { ExpectReply(Hello(fd), offered); }

  static void ExpectReply(const Received& received, bool offered)
  {
    EXPECT_EQ(received.reply->version, static_cast<uint32_t>(KODI_WEB_VIDEO_VERSION));
    EXPECT_EQ(received.reply->format_count, offered ? 1u : 0u);
    EXPECT_EQ(received.reply->held_frames, VIDEO_FRAMES_HELD);
    EXPECT_STREQ(received.reply->dma_heap, offered ? DMA_HEAP : "");
    if (offered)
    {
      EXPECT_EQ(received.reply->formats[0].fourcc, FOURCC_NV12);
      EXPECT_EQ(received.reply->formats[0].modifier, MODIFIER_LINEAR);
    }
  }

  static void ExpectReceived(int fd, uint32_t type)
  {
    const Received received = Hello(fd);
    EXPECT_EQ(received.before, std::vector<uint32_t>{type});
  }

  static void ExpectNothingReceived(int fd)
  {
    const Received received = Hello(fd);
    EXPECT_TRUE(received.before.empty());
  }

  static void ExpectReleased(int fd, uint32_t id)
  {
    kodi_web_video_release release{};
    ASSERT_EQ(recv(fd, &release, sizeof(release), 0), static_cast<ssize_t>(sizeof(release)));
    EXPECT_EQ(release.type, static_cast<uint32_t>(KODI_WEB_VIDEO_RELEASE));
    EXPECT_EQ(release.id, id);
  }

  static void ExpectClosedBy(int fd, const void* message, size_t size)
  {
    ASSERT_EQ(send(fd, message, size, MSG_NOSIGNAL), static_cast<ssize_t>(size));
    char reply[sizeof(kodi_web_video_release)];
    EXPECT_EQ(recv(fd, reply, sizeof(reply), 0), 0);
    close(fd);
  }

  // the server ends a closed connection before it serves one made later
  void SyncClosed()
  {
    const int fd = Connect();
    Sync(fd);
    close(fd);
  }

  static void SendFrame(int fd, uint32_t id = 0, int objects = 1)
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
    frame.par_n = 4;
    frame.par_d = 3;
    frame.matrix = KODI_WEB_VIDEO_MATRIX_BT709;
    frame.range = KODI_WEB_VIDEO_RANGE_FULL;
    frame.transfer = KODI_WEB_VIDEO_TRANSFER_PQ;

    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    iovec iov{&frame, sizeof(frame)};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (objects > 0)
    {
      msg.msg_control = control;
      msg.msg_controllen = sizeof(control);
      cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
      cmsg->cmsg_level = SOL_SOCKET;
      cmsg->cmsg_type = SCM_RIGHTS;
      cmsg->cmsg_len = CMSG_LEN(sizeof(int));
      std::memcpy(CMSG_DATA(cmsg), &memory, sizeof(int));
    }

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

TEST_F(TestWebVideoServer, OffersTheFormatsToASinkOnlyOnceKodiAccepts)
{
  EXPECT_FALSE(m_server->IsAccepting());
  const int declined = Connect();
  ExpectOffered(declined, false);

  m_server->Accept();
  EXPECT_TRUE(m_server->IsAccepting());
  const int holder = Connect();
  ExpectOffered(holder, true);

  close(declined);
  close(holder);
}

TEST_F(TestWebVideoServer, ASinkOfferedNoFormatAtItsHelloGetsNoneOnceKodiAccepts)
{
  const int refused = Connect();
  ExpectOffered(refused, false);

  m_server->Accept();
  ExpectNothingReceived(refused);
  ExpectOffered(refused, false);
  SendFrame(refused, 4);
  ExpectReleased(refused, 4);
  Sync(refused);
  EXPECT_EQ(m_observer.m_frames, 0);

  close(refused);
}

TEST_F(TestWebVideoServer, TheFramesOfTheSinkHoldingThePlaneAreShownAndReleased)
{
  m_server->Accept();
  const int sink = Connect();
  Sync(sink);
  SendFrame(sink, 9);
  ExpectReleased(sink, 9);
  Sync(sink);
  EXPECT_EQ(m_observer.m_frames, 1);

  const WebVideoFormat format = m_observer.Format();
  EXPECT_EQ(format.parN, 4u);
  EXPECT_EQ(format.parD, 3u);
  EXPECT_EQ(format.colorSpace, AVCOL_SPC_BT709);
  EXPECT_EQ(format.primaries, AVCOL_PRI_BT709);
  EXPECT_TRUE(format.fullRange);
  EXPECT_EQ(format.transfer, AVCOL_TRC_SMPTE2084);

  close(sink);
}

TEST_F(TestWebVideoServer, AFrameWithoutItsBuffersIsReleasedUnshown)
{
  m_server->Accept();
  const int sink = Connect();
  Sync(sink);
  SendFrame(sink, 5, 0);
  ExpectReleased(sink, 5);
  Sync(sink);
  EXPECT_EQ(m_observer.m_frames, 0);

  close(sink);
}

TEST_F(TestWebVideoServer, DeclineHoldsBackTheFramesOfTheHolderUntilAccept)
{
  m_server->Accept();
  const int holder = Connect();
  Sync(holder);
  SendFrame(holder, 1);
  ExpectReleased(holder, 1);
  Sync(holder);
  EXPECT_EQ(m_observer.m_frames, 1);

  m_server->Decline();
  ExpectReceived(holder, KODI_WEB_VIDEO_DECLINE);
  EXPECT_EQ(m_observer.m_clears, 1);
  SendFrame(holder, 2);
  ExpectReleased(holder, 2);
  Sync(holder);
  EXPECT_EQ(m_observer.m_frames, 1);

  const int later = Connect();
  ExpectOffered(later, false);

  m_server->Accept();
  ExpectReceived(holder, KODI_WEB_VIDEO_ACCEPT);
  ExpectNothingReceived(later);
  SendFrame(holder, 3);
  ExpectReleased(holder, 3);
  Sync(holder);
  EXPECT_EQ(m_observer.m_frames, 2);

  close(holder);
  close(later);
}

TEST_F(TestWebVideoServer, ADeclineWithoutAVideoShownClearsNothing)
{
  m_server->Accept();
  const int holder = Connect();
  Sync(holder);

  m_server->Decline();
  ExpectReceived(holder, KODI_WEB_VIDEO_DECLINE);
  EXPECT_EQ(m_observer.m_clears, 0);

  close(holder);
}

TEST_F(TestWebVideoServer, ASinkThatConnectsAfterTheHolderClosedWhileDeclinedHoldsThePlane)
{
  m_server->Accept();
  const int holder = Connect();
  ExpectOffered(holder, true);
  m_server->Decline();
  ExpectReceived(holder, KODI_WEB_VIDEO_DECLINE);
  close(holder);
  SyncClosed();

  m_server->Accept();
  const int next = Connect();
  ExpectOffered(next, true);

  close(next);
}

TEST_F(TestWebVideoServer, ClearThenCloseEndsTheVideoOnce)
{
  m_server->Accept();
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
  m_server->Accept();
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
  m_server->Accept();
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
  m_server->Accept();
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
  m_server->Accept();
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
  m_server->Accept();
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
  m_server->Accept();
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

  m_server->Accept();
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

  m_server->Accept();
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

TEST_F(TestWebVideoServer, AMessageAgainstTheProtocolEndsTheConnection)
{
  m_server->Accept();

  const int oldVersion = Connect();
  SendHello(oldVersion, "view-1", 1);
  char closed[sizeof(kodi_web_video_release)];
  EXPECT_EQ(recv(oldVersion, closed, sizeof(closed), 0), 0);
  close(oldVersion);

  const int emptyId = Connect();
  SendHello(emptyId, "");
  EXPECT_EQ(recv(emptyId, closed, sizeof(closed), 0), 0);
  close(emptyId);

  const kodi_web_video_hello otherVersion{KODI_WEB_VIDEO_HELLO, KODI_WEB_VIDEO_VERSION + 1};
  ExpectClosedBy(Connect(), &otherVersion, sizeof(otherVersion));

  const kodi_web_video_rect negative{KODI_WEB_VIDEO_RECT, 0, 0, -1, 10};
  ExpectClosedBy(Connect(), &negative, sizeof(negative));

  const kodi_web_video_accept fromSink{KODI_WEB_VIDEO_ACCEPT};
  ExpectClosedBy(Connect(), &fromSink, sizeof(fromSink));

  const kodi_web_video_hello truncated{KODI_WEB_VIDEO_FRAME, 0};
  ExpectClosedBy(Connect(), &truncated, sizeof(truncated));

  const int holder = Connect();
  ExpectOffered(holder, true);
  close(holder);
}

TEST_F(TestWebVideoServer, OnlyTheViewHoldingTheLayerGetsTheFormats)
{
  m_server->Accept();
  m_server->SetViewVideo(2, "view-2");
  const int otherFirst = Connect();
  SendHello(otherFirst, "view-2");
  ExpectReply(NextReply(otherFirst), false);

  const int layerView = Connect();
  SendHello(layerView, "view-1");
  ExpectReply(NextReply(layerView), true);
  Sync(otherFirst);
  Sync(layerView);
  EXPECT_EQ(m_observer.m_frames, 0);
  close(otherFirst);
  close(layerView);
}

TEST_F(TestWebVideoServer, TheLayerViewGetsTheFormatsWhenItsSinkSaysHelloFirst)
{
  m_server->Accept();
  m_server->SetViewVideo(2, "view-2");
  const int layerView = Connect();
  ExpectOffered(layerView, true);

  const int other = Connect();
  SendHello(other, "view-2");
  ExpectReply(NextReply(other), false);
  close(layerView);
  close(other);
}

TEST_F(TestWebVideoServer, AHelloWaitsForItsViewVideoReport)
{
  m_server->Accept();
  const int sink = Connect();
  SendHello(sink, "reported-later");
  SendFrame(sink, 3);
  ExpectReleased(sink, 3);
  m_server->SetViewVideo(1, "reported-later");
  ExpectReply(NextReply(sink), true);
  close(sink);
}

TEST_F(TestWebVideoServer, AHelloWaitsForItsViewVideoAcrossOtherChanges)
{
  const int sink = Connect();
  SendHello(sink, "reported-later");
  SendFrame(sink, 3);
  ExpectReleased(sink, 3);

  m_server->Accept();
  SendFrame(sink, 4);
  ExpectReleased(sink, 4);

  m_server->SetViewVideo(2, "view-2");
  SendFrame(sink, 5);
  ExpectReleased(sink, 5);

  m_server->SetVideoLayerView(2);
  SendFrame(sink, 6);
  ExpectReleased(sink, 6);

  m_server->SetVideoLayerView(1);
  SendFrame(sink, 7);
  ExpectReleased(sink, 7);

  m_server->SetViewVideo(1, "reported-later");
  ExpectReply(NextReply(sink), true);
  close(sink);
}

TEST_F(TestWebVideoServer, ReplacingTheLayerViewsIdentifierMovesThePlane)
{
  m_server->Accept();
  const int oldSink = Connect();
  ExpectOffered(oldSink, true);
  SendFrame(oldSink, 4);
  ExpectReleased(oldSink, 4);
  Sync(oldSink);
  EXPECT_EQ(m_observer.m_frames, 1);

  m_server->SetViewVideo(1, "view-1-new");
  const int newSink = Connect();
  SendHello(newSink, "view-1-new");
  ExpectReply(NextReply(newSink), true);
  EXPECT_EQ(m_observer.m_clears, 1);
  ExpectOffered(oldSink, false);
  close(oldSink);
  close(newSink);
}

TEST_F(TestWebVideoServer, ClosingAViewClosesItsSinks)
{
  m_server->Accept();
  const int sink = Connect();
  ExpectOffered(sink, true);
  m_server->CloseView(1);
  char closed[sizeof(kodi_web_video_release)];
  EXPECT_EQ(recv(sink, closed, sizeof(closed), 0), 0);
  close(sink);
}

TEST_F(TestWebVideoServer, EndingTheEngineClosesASinkWaitingForItsView)
{
  const int sink = Connect();
  SendHello(sink, "unknown-view");
  SendFrame(sink, 5);
  ExpectReleased(sink, 5);
  m_server->EndEngine();
  char closed[sizeof(kodi_web_video_release)];
  EXPECT_EQ(recv(sink, closed, sizeof(closed), 0), 0);
  close(sink);
}

TEST_F(TestWebVideoServer, TheReplyToAHelloWhileKodiPreparesWaitsUntilKodiAccepts)
{
  m_server->PrepareAccept();
  EXPECT_FALSE(m_server->IsAccepting());
  const int sink = Connect();
  HelloWithoutReply(sink, 1);

  m_server->Accept();
  ExpectReply(NextReply(sink), true);
  SendFrame(sink, 2);
  ExpectReleased(sink, 2);
  Sync(sink);
  EXPECT_EQ(m_observer.m_frames, 1);

  close(sink);
}

TEST_F(TestWebVideoServer, ASinkWaitingForItsReplyOrHoldingThePlaneAsksForIt)
{
  EXPECT_FALSE(m_server->IsAsked());
  m_server->PrepareAccept();
  const int sink = Connect();
  HelloWithoutReply(sink, 1);
  EXPECT_TRUE(m_server->IsAsked());

  m_server->Accept();
  ExpectReply(NextReply(sink), true);
  EXPECT_TRUE(m_server->IsAsked());
  m_server->Decline();
  Sync(sink);
  EXPECT_TRUE(m_server->IsAsked());

  close(sink);
  SyncClosed();
  EXPECT_FALSE(m_server->IsAsked());
}

TEST_F(TestWebVideoServer, ASinkOfferedNoFormatDoesNotAskForThePlane)
{
  const int refused = Connect();
  ExpectOffered(refused, false);

  m_server->PrepareAccept();
  ExpectOffered(refused, false);
  EXPECT_FALSE(m_server->IsAsked());

  close(refused);
}

TEST_F(TestWebVideoServer, AHelloWhileKodiPreparesIsOfferedNoFormatOnceKodiDeclines)
{
  m_server->PrepareAccept();
  const int sink = Connect();
  HelloWithoutReply(sink, 1);

  m_server->Decline();
  ExpectReply(NextReply(sink), false);
  m_server->Accept();
  ExpectOffered(sink, false);
  SendFrame(sink, 2);
  ExpectReleased(sink, 2);
  Sync(sink);
  EXPECT_EQ(m_observer.m_frames, 0);

  close(sink);
}

TEST_F(TestWebVideoServer, TheFirstSinkWaitingForItsReplyHoldsThePlane)
{
  m_server->PrepareAccept();
  const int first = Connect();
  HelloWithoutReply(first, 1);
  const int second = Connect();
  HelloWithoutReply(second, 2);

  m_server->Accept();
  ExpectReply(NextReply(first), true);
  ExpectReply(NextReply(second), false);

  close(first);
  close(second);
}

TEST_F(TestWebVideoServer, ASinkThatClosesWhileItsReplyWaitsNeverHoldsThePlane)
{
  m_server->PrepareAccept();
  const int gone = Connect();
  HelloWithoutReply(gone, 1);
  const int later = Connect();
  close(gone);
  // the server ends a connection before it serves one made later
  SendFrame(later, 2);
  ExpectReleased(later, 2);

  m_server->Accept();
  const int next = Connect();
  ExpectOffered(next, true);

  close(later);
  close(next);
}

TEST_F(TestWebVideoServer, TheSinkHoldingThePlaneIsAnsweredWhileKodiPrepares)
{
  m_server->Accept();
  const int holder = Connect();
  ExpectOffered(holder, true);
  m_server->Decline();
  ExpectReceived(holder, KODI_WEB_VIDEO_DECLINE);

  m_server->PrepareAccept();
  ExpectNothingReceived(holder);
  m_server->Accept();
  ExpectReceived(holder, KODI_WEB_VIDEO_ACCEPT);

  close(holder);
}
