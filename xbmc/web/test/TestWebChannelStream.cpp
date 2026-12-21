/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "web/WebChannel.h"
#include "web/WebChannelStream.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{

WebChannelMessage Message(const std::string& envelope, const std::vector<std::string>& bodies)
{
  return {envelope, {bodies.begin(), bodies.end()}};
}

void ExpectFrame(const WebChannelMessage& actual,
                 const std::string& envelope,
                 const std::vector<std::string>& bodies)
{
  EXPECT_EQ(actual.envelope, envelope);
  EXPECT_EQ(std::vector<std::string>(actual.bodies.begin(), actual.bodies.end()), bodies);
}

struct Case
{
  std::string envelope;
  std::vector<std::string> bodies;
};

const std::vector<Case>& Frames()
{
  static const std::vector<Case> frames{
      {R"({"v":1,"k":"ev","id":0,"op":"view.close","b":{"view":3}})", {}},
      {R"({"v":1,"k":"ev","id":0,"op":"filter.list","b":{"name":"easylist","rules":0}})",
       {R"([{"a":1}])"}},
  };
  return frames;
}

std::vector<std::byte> EncodeFrames(const std::vector<Case>& frames)
{
  std::vector<std::byte> bytes;
  for (const Case& frame : frames)
  {
    const WebChannelMessage message = Message(frame.envelope, frame.bodies);
    std::vector<std::byte> encoded;
    if (!CWebChannelStream::Encode(message, encoded))
      return {};
    bytes.insert(bytes.end(), encoded.begin(), encoded.end());
  }
  return bytes;
}

void ExpectDecoded(CWebChannelStream& stream, const std::vector<Case>& frames)
{
  for (const Case& frame : frames)
  {
    const auto message = stream.Next();
    ASSERT_TRUE(message);
    ExpectFrame(*message, frame.envelope, frame.bodies);
  }
  EXPECT_TRUE(stream.Next() == std::nullopt);
  EXPECT_EQ(stream.Held(), 0u);
}

} // namespace

TEST(TestWebChannelStream, RoundTripsAMessageWithoutBodies)
{
  const WebChannelMessage message =
      Message(R"({"v":1,"k":"ev","id":0,"op":"view.close","b":{"view":3}})", {});

  std::vector<std::byte> frame;
  ASSERT_TRUE(CWebChannelStream::Encode(message, frame));

  CWebChannelStream stream;
  stream.Feed(frame);

  const auto decoded = stream.Next();
  ASSERT_TRUE(decoded);
  ExpectFrame(*decoded, message.envelope, {});
  EXPECT_TRUE(stream.Next() == std::nullopt);
  EXPECT_FALSE(stream.Violation());
  EXPECT_EQ(stream.Held(), 0u);
}

TEST(TestWebChannelStream, RoundTripsAMessageWithBodies)
{
  const std::vector<std::string> bodies{
      "",
      R"([{"action":{"type":"block"}}])",
      std::string("\0\xff", 2),
  };
  const WebChannelMessage message = Message(
      R"({"v":1,"k":"ev","id":0,"op":"filter.list","b":{"name":"easylist","rules":1}})", bodies);

  std::vector<std::byte> frame;
  ASSERT_TRUE(CWebChannelStream::Encode(message, frame));

  CWebChannelStream stream;
  stream.Feed(frame);

  const auto decoded = stream.Next();
  ASSERT_TRUE(decoded);
  ExpectFrame(*decoded, message.envelope, bodies);
  EXPECT_FALSE(stream.Violation());
  EXPECT_EQ(stream.Held(), 0u);
}

TEST(TestWebChannelStream, RejectsADeclaredFrameOneBytePastTheMaximumBeforePayload)
{
  const std::byte header[] = {
      std::byte{0xd}, std::byte{}, std::byte{}, std::byte{},
      std::byte{},    std::byte{}, std::byte{}, std::byte{},
  };

  CWebChannelStream stream(20);
  stream.Feed(header);

  EXPECT_TRUE(stream.Violation());
  EXPECT_EQ(stream.Held(), sizeof(header));
}

TEST(TestWebChannelStream, TakesAFrameAtTheMaximum)
{
  const WebChannelMessage message = Message("1234567890123", {});

  std::vector<std::byte> frame;
  ASSERT_TRUE(CWebChannelStream::Encode(message, frame));

  CWebChannelStream stream(frame.size());
  stream.Feed(frame);

  const auto decoded = stream.Next();
  ASSERT_TRUE(decoded);
  ExpectFrame(*decoded, message.envelope, {});
  EXPECT_FALSE(stream.Violation());
  EXPECT_EQ(stream.Held(), 0u);
}

TEST(TestWebChannelStream, RejectsTheBodyCountAsSoonAsTheHeaderArrives)
{
  const std::byte header[] = {
      std::byte{},  std::byte{}, std::byte{}, std::byte{},
      std::byte{1}, std::byte{}, std::byte{}, std::byte{},
  };

  CWebChannelStream stream(11);
  stream.Feed(header);

  EXPECT_TRUE(stream.Violation());
  EXPECT_EQ(stream.Held(), sizeof(header));
}

TEST(TestWebChannelStream, TakesFramesFedOneByteAtATime)
{
  const std::vector<Case> frames = Frames();
  const std::vector<std::byte> bytes = EncodeFrames(frames);
  ASSERT_FALSE(bytes.empty());

  CWebChannelStream stream;
  for (const std::byte byte : bytes)
    stream.Feed({&byte, 1});

  ExpectDecoded(stream, frames);
  EXPECT_FALSE(stream.Violation());
}

TEST(TestWebChannelStream, TakesSeveralFramesFedInOnePiece)
{
  const std::vector<Case> frames = Frames();
  const std::vector<std::byte> bytes = EncodeFrames(frames);
  ASSERT_FALSE(bytes.empty());

  CWebChannelStream stream;
  stream.Feed(bytes);

  ExpectDecoded(stream, frames);
  EXPECT_FALSE(stream.Violation());
}

TEST(TestWebChannelStream, DecodesAFrameOfKnownBytes)
{
  const std::byte frame[] = {
      // the envelope, 58 bytes, little endian
      std::byte{0x3a},
      std::byte{},
      std::byte{},
      std::byte{},
      // one body
      std::byte{0x01},
      std::byte{},
      std::byte{},
      std::byte{},
      // its length, 3 bytes
      std::byte{0x03},
      std::byte{},
      std::byte{},
      std::byte{},
      // the envelope
      std::byte{'{'},
      std::byte{'"'},
      std::byte{'v'},
      std::byte{'"'},
      std::byte{':'},
      std::byte{'1'},
      std::byte{','},
      std::byte{'"'},
      std::byte{'k'},
      std::byte{'"'},
      std::byte{':'},
      std::byte{'"'},
      std::byte{'e'},
      std::byte{'v'},
      std::byte{'"'},
      std::byte{','},
      std::byte{'"'},
      std::byte{'i'},
      std::byte{'d'},
      std::byte{'"'},
      std::byte{':'},
      std::byte{'0'},
      std::byte{','},
      std::byte{'"'},
      std::byte{'o'},
      std::byte{'p'},
      std::byte{'"'},
      std::byte{':'},
      std::byte{'"'},
      std::byte{'v'},
      std::byte{'i'},
      std::byte{'e'},
      std::byte{'w'},
      std::byte{'.'},
      std::byte{'c'},
      std::byte{'r'},
      std::byte{'e'},
      std::byte{'a'},
      std::byte{'t'},
      std::byte{'e'},
      std::byte{'d'},
      std::byte{'"'},
      std::byte{','},
      std::byte{'"'},
      std::byte{'b'},
      std::byte{'"'},
      std::byte{':'},
      std::byte{'{'},
      std::byte{'"'},
      std::byte{'v'},
      std::byte{'i'},
      std::byte{'e'},
      std::byte{'w'},
      std::byte{'"'},
      std::byte{':'},
      std::byte{'3'},
      std::byte{'}'},
      std::byte{'}'},
      // the body
      std::byte{'a'},
      std::byte{},
      std::byte{'b'},
  };

  CWebChannelStream stream;
  stream.Feed(frame);

  const auto decoded = stream.Next();
  ASSERT_TRUE(decoded);
  ExpectFrame(*decoded, R"({"v":1,"k":"ev","id":0,"op":"view.created","b":{"view":3}})",
              {std::string("a\0b", 3)});
  EXPECT_FALSE(stream.Violation());
}

TEST(TestWebChannelStream, HoldsOnlyTheBytesFed)
{
  const std::byte frame[] = {
      // an envelope of 0 bytes
      std::byte{},
      std::byte{},
      std::byte{},
      std::byte{},
      // one body
      std::byte{0xff},
      std::byte{0xff},
      std::byte{0xff},
      std::byte{0xff},
      // of 0xFFFFFFFF bytes, of which 4 arrive
      std::byte{0xff},
      std::byte{0xff},
      std::byte{0xff},
      std::byte{0xff},
      std::byte{1},
      std::byte{2},
      std::byte{3},
      std::byte{4},
  };

  CWebChannelStream stream;
  stream.Feed(frame);

  EXPECT_TRUE(stream.Next() == std::nullopt);
  EXPECT_FALSE(stream.Violation());
  EXPECT_EQ(stream.Held(), sizeof(frame));
}

TEST(TestWebChannelStream, ReportsTheEndOfTheStreamInsideAFrame)
{
  const std::vector<std::byte> bytes = EncodeFrames(Frames());
  ASSERT_GE(bytes.size(), 2u);

  CWebChannelStream stream;
  stream.Feed({bytes.data(), bytes.size() - 1});
  stream.End();
  EXPECT_TRUE(stream.Violation());

  // a header that is still incomplete is inside a frame as well
  CWebChannelStream header;
  header.Feed({bytes.data(), 5});
  header.End();
  EXPECT_TRUE(header.Violation());
}

TEST(TestWebChannelStream, TakesTheEndOfTheStreamAtAFrameBoundary)
{
  const std::vector<Case> frames = Frames();
  const std::vector<std::byte> bytes = EncodeFrames(frames);
  ASSERT_FALSE(bytes.empty());

  CWebChannelStream stream;
  stream.Feed(bytes);
  stream.End();
  EXPECT_FALSE(stream.Violation());
  ExpectDecoded(stream, frames);

  CWebChannelStream empty;
  empty.End();
  EXPECT_FALSE(empty.Violation());
}
