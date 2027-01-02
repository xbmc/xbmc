/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "network/websocket/WebSocket.h"
#include "network/websocket/WebSocketManager.h"

#include <cstring>
#include <initializer_list>
#include <string>

#include <gtest/gtest.h>

namespace
{
constexpr const char* KEY = "dGhlIHNhbXBsZSBub25jZQ==";

std::string HandshakeV13(const std::string& host,
                         const std::string& upgrade,
                         const std::string& connection,
                         const std::string& key)
{
  return "GET / HTTP/1.1\r\n" + host + upgrade + connection + "Sec-WebSocket-Version: 13\r\n" +
         key + "\r\n";
}

std::string HandshakeV8(const std::string& host, const std::string& key)
{
  return "GET / HTTP/1.1\r\n" + host + "Sec-WebSocket-Version: 8\r\n" + key + "\r\n";
}

std::string FrameBytes(const CWebSocketFrame& frame)
{
  return std::string(frame.GetFrameData(), frame.GetFrameLength());
}

std::string ApplicationPayload(const CWebSocketMessage& message)
{
  std::string payload;
  for (const CWebSocketFrame* frame : message.GetFrames())
    payload.append(frame->GetApplicationData(), frame->GetLength());
  return payload;
}
} // unnamed namespace

TEST(TestWebSocket, ACompleteHandshakeIsAccepted)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);

  ASSERT_NE(nullptr, websocket);
  EXPECT_FALSE(response.empty());
  EXPECT_EQ(WebSocketStateConnected, websocket->GetState());
  delete websocket;
}

TEST(TestWebSocket, AHandshakeMissingARequiredHeaderIsRejected)
{
  const std::string full =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  for (const std::string& header :
       {std::string("Host: localhost\r\n"), std::string("Upgrade: websocket\r\n"),
        std::string("Connection: Upgrade\r\n"), "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n"})
  {
    std::string request = full;
    const size_t pos = request.find(header);
    ASSERT_NE(std::string::npos, pos) << header;
    const std::string stripped = request.erase(pos, header.size());

    std::string response;
    bool incomplete = false;
    CWebSocket* websocket =
        CWebSocketManager::Handle(stripped.data(), stripped.size(), response, incomplete);

    EXPECT_EQ(nullptr, websocket) << "handshake without " << header << " was accepted";
    EXPECT_TRUE(response.starts_with("HTTP/1.1 400"));
    delete websocket;
  }
}

TEST(TestWebSocket, AHandshakeWithAnInvalidKeyIsRejected)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: short\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);

  EXPECT_EQ(nullptr, websocket);
  EXPECT_TRUE(response.starts_with("HTTP/1.1 400"));
  delete websocket;
}

TEST(TestWebSocket, AVersion8HandshakeMissingARequiredHeaderIsRejected)
{
  const std::string request = HandshakeV8("", "Sec-WebSocket-Key: short\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);

  EXPECT_EQ(nullptr, websocket);
  EXPECT_TRUE(response.starts_with("HTTP/1.1 400"));
  delete websocket;
}

TEST(TestWebSocket, AFragmentedMessageSurvivesBufferReuse)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);
  ASSERT_NE(nullptr, websocket);

  const CWebSocketFrame first(WebSocketTextFrame, "Hello ", 6, false, true, 0x01020304);
  std::string fragment = FrameBytes(first);

  const char* buffer = fragment.data();
  size_t length = fragment.size();
  bool send = false;
  ASSERT_EQ(nullptr, websocket->Handle(buffer, length, send));

  // The caller keeps only the unconsumed tail of its buffer; the fragment's bytes
  // must not be read back from it
  std::memset(fragment.data(), 'X', fragment.size());

  const CWebSocketFrame second(WebSocketContinuationFrame, "world", 5, true, true, 0x01020304);
  const std::string tail = FrameBytes(second);

  buffer = tail.data();
  length = tail.size();
  const CWebSocketMessage* message = websocket->Handle(buffer, length, send);

  ASSERT_NE(nullptr, message);
  EXPECT_TRUE(message->IsComplete());
  EXPECT_EQ("Hello world", ApplicationPayload(*message));

  delete message;
  delete websocket;
}

TEST(TestWebSocket, AnIncompleteMaskedFrameWaitsForTheRest)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);
  ASSERT_NE(nullptr, websocket);

  const std::string payload(4090, 'x');
  const CWebSocketFrame frame(WebSocketTextFrame, payload.data(), payload.size(), false, true,
                              0x01020304);
  std::string fragment = FrameBytes(frame);
  ASSERT_EQ(4098, fragment.size());
  fragment.resize(fragment.size() - 1);

  const char* buffer = fragment.data();
  size_t length = fragment.size();
  bool send = false;
  EXPECT_EQ(nullptr, websocket->Handle(buffer, length, send));
  EXPECT_EQ(fragment.size(), length);

  delete websocket;
}

TEST(TestWebSocket, AnUnfinishedFragmentedMessageIsSizeLimited)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);
  ASSERT_NE(nullptr, websocket);

  const std::string payload(2 * 1024 * 1024 + 16, 'x');
  const CWebSocketFrame frame(WebSocketTextFrame, payload.data(), payload.size(), false, true,
                              0x01020304);

  std::string first = FrameBytes(frame);
  const char* buffer = first.data();
  size_t length = first.size();
  bool send = false;
  ASSERT_EQ(nullptr, websocket->Handle(buffer, length, send));
  ASSERT_EQ(WebSocketStateConnected, websocket->GetState());

  std::string second = FrameBytes(frame);
  buffer = second.data();
  length = second.size();
  EXPECT_EQ(nullptr, websocket->Handle(buffer, length, send));
  EXPECT_EQ(WebSocketStateClosed, websocket->GetState());

  delete websocket;
}

TEST(TestWebSocket, AFrameLengthThatWrapsTheSizeCheckIsRejected)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);
  ASSERT_NE(nullptr, websocket);

  std::string frame;
  frame.push_back(static_cast<char>(0x81));
  frame.push_back(0x7f);
  frame.append(8, static_cast<char>(0xff));

  const char* buffer = frame.data();
  size_t length = frame.size();
  bool send = false;
  const CWebSocketMessage* message = websocket->Handle(buffer, length, send);

  EXPECT_EQ(nullptr, message);
  EXPECT_EQ(frame.size(), length);

  delete message;
  delete websocket;
}

TEST(TestWebSocket, ACompletedFragmentedMessageResetsTheSizeLimit)
{
  const std::string request =
      HandshakeV13("Host: localhost\r\n", "Upgrade: websocket\r\n", "Connection: Upgrade\r\n",
                   "Sec-WebSocket-Key: " + std::string(KEY) + "\r\n");

  std::string response;
  bool incomplete = false;
  CWebSocket* websocket =
      CWebSocketManager::Handle(request.data(), request.size(), response, incomplete);
  ASSERT_NE(nullptr, websocket);

  const std::string payload(1024 * 1024, 'x');
  const CWebSocketFrame first(WebSocketTextFrame, payload.data(), payload.size(), false, true,
                              0x01020304);
  std::string firstBytes = FrameBytes(first);
  const char* buffer = firstBytes.data();
  size_t length = firstBytes.size();
  bool send = false;
  ASSERT_EQ(nullptr, websocket->Handle(buffer, length, send));

  const CWebSocketFrame last(WebSocketContinuationFrame, "!", 1, true, true, 0x01020304);
  std::string lastBytes = FrameBytes(last);
  buffer = lastBytes.data();
  length = lastBytes.size();
  const CWebSocketMessage* message = websocket->Handle(buffer, length, send);
  ASSERT_NE(nullptr, message);
  delete message;

  const std::string largePayload(3 * 1024 * 1024, 'x');
  const CWebSocketFrame large(WebSocketTextFrame, largePayload.data(), largePayload.size(), false,
                              true, 0x01020304);
  std::string largeBytes = FrameBytes(large);
  buffer = largeBytes.data();
  length = largeBytes.size();
  EXPECT_EQ(nullptr, websocket->Handle(buffer, length, send));
  EXPECT_EQ(WebSocketStateConnected, websocket->GetState());

  delete websocket;
}
