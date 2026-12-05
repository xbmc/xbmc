/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxCC.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxUtils.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using Bytes = std::vector<uint8_t>;

// cc_data triplets of CEA-608 field 1 data: a pop-on caption, "HI"
const Bytes POP_ON_608{0xFC, 0x94, 0x20, // RCL, with odd parity
                       0xFC, 0xC8, 0x49, // "HI"
                       0xFC, 0x94, 0x2F}; // EOC

constexpr uint8_t CR{0x0D};

Bytes Concat(std::initializer_list<Bytes> parts)
{
  Bytes all;
  for (const Bytes& part : parts)
    all.insert(all.end(), part.begin(), part.end());
  return all;
}

Bytes Text(const std::string& text)
{
  return {text.begin(), text.end()};
}

// A CEA-708 DefineWindow command for window 0: visible, at the bottom center of the screen,
// 32 columns wide and this many rows high
Bytes DefineBottomWindow(int rows)
{
  return {0x98, 0x38, 74, 0x00, static_cast<uint8_t>(0x70 | (rows - 1)), 0x1F, 0x00};
}

// cc_data triplets of one caption channel packet, with one service block for service 1
Bytes Packet708(int sequence, const Bytes& block)
{
  Bytes packet{0x00, static_cast<uint8_t>(1 << 5 | block.size())};
  packet.insert(packet.end(), block.begin(), block.end());
  if (packet.size() % 2)
    packet.push_back(0x00);
  packet[0] = static_cast<uint8_t>(sequence << 6 | packet.size() / 2);

  Bytes ccData;
  for (size_t i = 0; i < packet.size(); i += 2)
    ccData.insert(ccData.end(),
                  {static_cast<uint8_t>(i == 0 ? 0xFF : 0xFE), packet[i], packet[i + 1]});
  ccData.insert(ccData.end(), {0xFA, 0x00, 0x00}); // ends the packet
  return ccData;
}

// An H.264 access unit in Annex B: an SEI message with cc_data, if any, and an I slice
Bytes AccessUnit(const Bytes& ccData = {})
{
  // An SEI NAL unit with user_data_registered_itu_t_t35, and the ATSC A/53 cc_data in it
  const Bytes sei{0x00, 0x00, 0x00, 0x01, 0x06, 0x04, static_cast<uint8_t>(11 + ccData.size())};
  const Bytes atsc{
      0xB5, 0x00, 0x31, 'G', 'A', '9', '4', 0x03, static_cast<uint8_t>(0x40 | ccData.size() / 3),
      0xFF};
  const Bytes iSlice{0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x80, 0x80};
  if (ccData.empty())
    return iSlice;
  return Concat({sei, atsc, ccData, {0xFF, 0x80}, iSlice});
}

class CCaptionSource
{
public:
  // Reads an access unit, then every caption packet left, as VideoPlayer does, and returns the
  // streams of the caption packets
  std::vector<int> Read(const Bytes& accessUnit)
  {
    DemuxPacket* packet = CDVDDemuxUtils::AllocateDemuxPacket(static_cast<int>(accessUnit.size()));
    std::ranges::copy(accessUnit, packet->pData);
    packet->iSize = static_cast<int>(accessUnit.size());
    packet->pts = packet->dts = m_pts;
    m_pts += 3003;

    std::vector<int> streams;
    for (DemuxPacket* caption = m_demuxer.Read(packet); caption; caption = m_demuxer.Read(nullptr))
    {
      streams.push_back(caption->iStreamId);
      CDVDDemuxUtils::FreeDemuxPacket(caption);
    }
    CDVDDemuxUtils::FreeDemuxPacket(packet);
    return streams;
  }

  std::vector<int> StreamIds() const
  {
    std::vector<int> ids;
    for (const CDemuxStream* stream : m_demuxer.GetStreams())
      ids.push_back(stream->uniqueId);
    return ids;
  }

  CDVDDemuxCC m_demuxer{AV_CODEC_ID_H264, nullptr, 0};

private:
  double m_pts{90000};
};
} // namespace

TEST(TestDVDDemuxCC, The608StreamGoesWhen708CaptionsArrive)
{
  // The captions of an access unit are decoded when the next one is read
  CCaptionSource source;
  source.Read(AccessUnit(POP_ON_608));
  EXPECT_EQ(source.Read(AccessUnit(Packet708(0, Concat({DefineBottomWindow(1), Text("HI")})))),
            std::vector<int>{0});
  EXPECT_EQ(source.Read(AccessUnit(Packet708(1, Text("!")))), std::vector<int>{1});
  EXPECT_EQ(source.StreamIds(), (std::vector<int>{0, 1}));

  // The 608 decoder stops once 708 captions are seen, and its stream goes too
  EXPECT_EQ(source.Read(AccessUnit()), std::vector<int>{1});
  EXPECT_EQ(source.StreamIds(), std::vector<int>{1});
  EXPECT_EQ(source.m_demuxer.GetStream(0), nullptr);
}

TEST(TestDVDDemuxCC, OneReadCanReplaceThe608StreamWithThe708One)
{
  // A CR on the last row scrolls the window and reports the screen, which adds the 708 stream. The
  // text after it reports the screen again, which removes the 608 stream. So the number of streams
  // doesn't change.
  CCaptionSource source;
  source.Read(AccessUnit(POP_ON_608));
  source.Read(AccessUnit(Packet708(
      0, Concat({DefineBottomWindow(2), Text("ONE"), {CR}, Text("TWO"), {CR}, Text("SIX")}))));
  EXPECT_EQ(source.StreamIds(), std::vector<int>{0});

  EXPECT_EQ(source.Read(AccessUnit()), std::vector<int>{1});
  EXPECT_EQ(source.StreamIds(), std::vector<int>{1});
}
