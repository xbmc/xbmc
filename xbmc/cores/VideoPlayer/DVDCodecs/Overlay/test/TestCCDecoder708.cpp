/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Overlay/contrib/cc_decoder708.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using Bytes = std::vector<uint8_t>;

// The last row of the screen grid, as the vertical anchor of a window
constexpr uint8_t BOTTOM{74};

// A DefineWindow command for a window with its rows and columns locked
Bytes DefineWindow(COMMANDS_C1_CODES command,
                   bool visible,
                   eAnchorPoints anchorPoint,
                   uint8_t anchorVertical,
                   int rows,
                   uint8_t anchorHorizontal = 0,
                   int columns = 32)
{
  return {static_cast<uint8_t>(command),
          static_cast<uint8_t>((visible ? 0x20 : 0x00) | 0x18),
          anchorVertical,
          anchorHorizontal,
          static_cast<uint8_t>(anchorPoint << 4 | (rows - 1)),
          static_cast<uint8_t>(columns - 1),
          0x00};
}

Bytes Command(COMMANDS_C1_CODES command, std::initializer_list<uint8_t> parameters)
{
  Bytes bytes{static_cast<uint8_t>(command)};
  bytes.insert(bytes.end(), parameters);
  return bytes;
}

const Bytes CarriageReturn{CR};

Bytes Text(const std::string& text)
{
  return {text.begin(), text.end()};
}

Bytes Concat(std::initializer_list<Bytes> parts)
{
  Bytes all;
  for (const Bytes& part : parts)
    all.insert(all.end(), part.begin(), part.end());
  return all;
}

// Service 1 of a caption channel, and the screens its decoder reports
class CService1
{
public:
  CService1() { m_decoder.Init(OnScreen, this); }

  // Sends commands as one service block, in one caption channel packet of cc_data triplets
  void Send(const Bytes& block)
  {
    ASSERT_LE(block.size(), 31u);
    // The packet header (sequence number, size in pairs) and the service block header
    Bytes packet{0x00, static_cast<uint8_t>(1 << 5 | block.size())};
    packet.insert(packet.end(), block.begin(), block.end());
    if (packet.size() % 2)
      packet.push_back(0x00); // a null service block header
    packet[0] = static_cast<uint8_t>(m_sequence << 6 | packet.size() / 2);
    m_sequence = (m_sequence + 1) % 4;

    Bytes ccData;
    for (size_t i = 0; i < packet.size(); i += 2)
      ccData.insert(ccData.end(), {static_cast<uint8_t>(i == 0 ? 0xFF : 0xFE), packet[i],
                                   packet[i + 1]}); // packet start, packet data
    ccData.insert(ccData.end(), {0xFA, 0x00, 0x00}); // a triplet that isn't valid ends the packet
    m_decoder.Decode(ccData.data(), static_cast<int>(ccData.size()));
  }

  // Every screen reported
  std::vector<std::string> m_reports;
  // The screens that differ from the one before, which are what the overlay shows: a report with
  // the same text as the last one only keeps that caption up
  std::vector<std::string> m_screens;

private:
  static void OnScreen(int service, void* userdata)
  {
    auto* self = static_cast<CService1*>(userdata);
    if (service != 1)
      return;
    const std::string text{self->m_decoder.m_cc708decoders[1].text};
    if (text != self->m_last)
      self->m_screens.push_back(text);
    self->m_last = text;
    self->m_reports.push_back(text);
  }

  CDecoderCC708 m_decoder;
  int m_sequence{0};
  std::string m_last;
};
} // namespace

TEST(TestCCDecoder708, AScreenThatStaysEmptyIsNotReported)
{
  // CDVDDemuxCC adds a stream for a service on its first report, and stops decoding 608 once a
  // 708 service has one. A window with nothing in it leaves the screen empty.
  CService1 service;
  service.Send(DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1));
  service.Send(Command(SPL, {0x00, 0x00}));
  EXPECT_EQ(service.m_reports, std::vector<std::string>{});
}

TEST(TestCCDecoder708, AnEmptyScreenIsReportedWithoutText)
{
  CService1 service;
  service.Send(
      Concat({DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1), Text("HELLO")}));
  service.Send(Command(DLW, {0x01}));
  EXPECT_EQ(service.m_screens, (std::vector<std::string>{"HELLO\r\n", ""}));
}

TEST(TestCCDecoder708, BothRowsOfABottomWindowAreShown)
{
  // A CR on the first of two rows moves the pen to the second; it doesn't scroll the window
  CService1 service;
  service.Send(Concat({DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 2),
                       Text("LINE ONE"), CarriageReturn, Text("LINE TWO")}));
  EXPECT_EQ(service.m_screens, std::vector<std::string>{"LINE ONE\r\nLINE TWO\r\n"});
}

TEST(TestCCDecoder708, ACarriageReturnOnTheLastRowScrolls)
{
  // The CR on the second row scrolls the window and reports the screen
  CService1 service;
  service.Send(Concat({DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 2), Text("ONE"),
                       CarriageReturn, Text("TWO"), CarriageReturn, Text("THREE")}));
  EXPECT_EQ(service.m_screens, (std::vector<std::string>{"TWO\r\n", "TWO\r\nTHREE\r\n"}));
}

TEST(TestCCDecoder708, ARepeatedDefinitionMakesItsWindowCurrent)
{
  // Deleting the current window leaves none. Defining window 0 again as it was makes it current,
  // as any DefineWindow does, so the text after it goes into window 0.
  CService1 service;
  service.Send(DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1));
  service.Send(DefineWindow(DF1, false, anchorpoint_top_left, 0, 1));
  service.Send(Command(DLW, {0x02}));
  service.Send(
      Concat({DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1), Text("HELLO")}));
  EXPECT_EQ(service.m_screens, std::vector<std::string>{"HELLO\r\n"});
}

TEST(TestCCDecoder708, ARepeatedDefinitionSetsWhetherItsWindowIsVisible)
{
  // ToggleWindows hides window 0; defining it again as it was, visible, shows it again
  CService1 service;
  service.Send(
      Concat({DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1), Text("HELLO")}));
  service.Send(Command(TGW, {0x01}));
  service.Send(DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1));
  EXPECT_EQ(service.m_screens, (std::vector<std::string>{"HELLO\r\n", "", "HELLO\r\n"}));
}

TEST(TestCCDecoder708, AWindowAnchoredPastTheBottomIsShown)
{
  // A window anchored at its top, 123% of the way down the screen, is moved up to show
  CService1 service;
  constexpr uint8_t RELATIVE_123{0x80 | 123};
  service.Send(
      Concat({DefineWindow(DF0, false, anchorpoint_top_left, RELATIVE_123, 1), Text("HELLO")}));
  service.Send(Command(DSW, {0x01}));
  EXPECT_EQ(service.m_screens, std::vector<std::string>{"HELLO\r\n"});
}

TEST(TestCCDecoder708, AWindowAnchoredPastTheRightIsShown)
{
  // The screen grid has 210 columns
  CService1 service;
  service.Send(
      Concat({DefineWindow(DF0, true, anchorpoint_bottom_center, BOTTOM, 1, 240), Text("HELLO")}));
  EXPECT_EQ(service.m_screens, std::vector<std::string>{"HELLO\r\n"});
}

TEST(TestCCDecoder708, TextShowsAsItIsWrittenIntoAVisibleWindow)
{
  // Text written into a window already visible, here anchored at the top, needs no other command
  CService1 service;
  service.Send(DefineWindow(DF0, true, anchorpoint_top_left, 0, 15));
  service.Send(Text("HEL"));
  service.Send(Text("LO"));
  EXPECT_EQ(service.m_screens, (std::vector<std::string>{"HEL\r\n", "HELLO\r\n"}));
}

TEST(TestCCDecoder708, AnUnchangedScreenIsReportedAgain)
{
  // The overlay shows a caption for 20 s after each report of it, so a block that changes
  // nothing on the screen, here one that only moves the pen, reports the screen again
  CService1 service;
  service.Send(Concat({DefineWindow(DF0, true, anchorpoint_top_left, 0, 1), Text("HELLO")}));
  service.m_reports.clear();
  service.Send(Command(SPL, {0x00, 0x00}));
  EXPECT_EQ(service.m_reports, std::vector<std::string>{"HELLO\r\n"});
}
