/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamBluray.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include <gtest/gtest.h>

namespace
{
// A playlist as libbluray describes it, each clip being a play item and its stream number table
class TestPlaylist
{
public:
  struct PlayItem
  {
    std::vector<uint16_t> video;
    std::vector<uint16_t> audio;
    std::vector<uint16_t> pg;
    // In and out times in the clip, at 90 kHz as libbluray gives them
    uint64_t inTime{0};
    uint64_t outTime{90000};
  };

  explicit TestPlaylist(std::initializer_list<PlayItem> playItems)
  {
    for (const PlayItem& playItem : playItems)
    {
      m_streams.push_back(
          {MakeStreams(playItem.video), MakeStreams(playItem.audio), MakeStreams(playItem.pg)});
      BLURAY_CLIP_INFO& clip{m_clips.emplace_back()};
      clip.in_time = playItem.inTime;
      clip.out_time = playItem.outTime;
    }

    for (size_t i = 0; i < m_clips.size(); ++i)
    {
      Streams& streams{m_streams[i]};
      m_clips[i].video_stream_count = static_cast<uint8_t>(streams.video.size());
      m_clips[i].video_streams = streams.video.data();
      m_clips[i].audio_stream_count = static_cast<uint8_t>(streams.audio.size());
      m_clips[i].audio_streams = streams.audio.data();
      m_clips[i].pg_stream_count = static_cast<uint8_t>(streams.pg.size());
      m_clips[i].pg_streams = streams.pg.data();
    }
    m_title.clip_count = static_cast<uint32_t>(m_clips.size());
    m_title.clips = m_clips.data();
  }

  bool Presents(int pid) const { return CDVDInputStreamBluray::IsPresentedStream(m_title, pid); }

private:
  struct Streams
  {
    std::vector<BLURAY_STREAM_INFO> video;
    std::vector<BLURAY_STREAM_INFO> audio;
    std::vector<BLURAY_STREAM_INFO> pg;
  };

  static std::vector<BLURAY_STREAM_INFO> MakeStreams(const std::vector<uint16_t>& pids)
  {
    std::vector<BLURAY_STREAM_INFO> streams(pids.size());
    for (size_t i = 0; i < pids.size(); ++i)
      streams[i].pid = pids[i];
    return streams;
  }

  std::vector<Streams> m_streams;
  std::vector<BLURAY_CLIP_INFO> m_clips;
  BLURAY_TITLE_INFO m_title{};
};
} // namespace

TEST(TestDVDInputStreamBluray, StreamTheStreamNumberTableDoesNotListIsNotPresented)
{
  // The clip of a seamless branching disc carries the audio and subtitles of both cuts
  const TestPlaylist playlist{{{0x1011}, {0x1100, 0x1101}, {0x1200, 0x12a0}}};

  EXPECT_TRUE(playlist.Presents(0x1100));
  EXPECT_TRUE(playlist.Presents(0x1101));
  EXPECT_TRUE(playlist.Presents(0x1200));
  EXPECT_TRUE(playlist.Presents(0x12a0));
  EXPECT_FALSE(playlist.Presents(0x1102));
  EXPECT_FALSE(playlist.Presents(0x1201));
  EXPECT_FALSE(playlist.Presents(0x12a1));
}

TEST(TestDVDInputStreamBluray, StreamAnyPlayItemListsIsPresented)
{
  // A seamless connection does not reopen the demuxer, so a stream only a later play item lists
  // must already be offered, and one only an earlier play item lists must not be dropped
  const TestPlaylist playlist{{{0x1011}, {0x1100}, {0x1200}},
                              {{0x1011}, {0x1100, 0x1101}, {0x1201}}};

  EXPECT_TRUE(playlist.Presents(0x1100));
  EXPECT_TRUE(playlist.Presents(0x1101));
  EXPECT_TRUE(playlist.Presents(0x1200));
  EXPECT_TRUE(playlist.Presents(0x1201));
  EXPECT_FALSE(playlist.Presents(0x1102));
  EXPECT_FALSE(playlist.Presents(0x1202));
}

TEST(TestDVDInputStreamBluray, PlaylistWithoutAStreamNumberTablePresentsEveryStream)
{
  // As the library falls back to the clip's streams for such a playlist (see CStreamParser)
  const TestPlaylist playlist{{{}, {}, {}}};

  EXPECT_TRUE(playlist.Presents(0x1100));
  EXPECT_TRUE(playlist.Presents(0x1200));
  EXPECT_TRUE(playlist.Presents(0x12a0));
}

TEST(TestDVDInputStreamBluray, LongestPlayItemDecidesWhetherThePlaylistHasAStreamNumberTable)
{
  // As in the library, which describes the playlist by its longest play item (see CStreamParser)
  const TestPlaylist longestWithout{{{}, {}, {}, 0, 900000},
                                    {{0x1011}, {0x1100}, {0x1200}, 0, 90000}};
  EXPECT_TRUE(longestWithout.Presents(0x1101));
  EXPECT_TRUE(longestWithout.Presents(0x1201));

  const TestPlaylist shorterWithout{{{0x1011}, {0x1100}, {0x1200}, 0, 900000},
                                    {{}, {}, {}, 0, 90000}};
  EXPECT_TRUE(shorterWithout.Presents(0x1100));
  EXPECT_FALSE(shorterWithout.Presents(0x1101));
  EXPECT_FALSE(shorterWithout.Presents(0x1201));
}

TEST(TestDVDInputStreamBluray, LongestPlayItemIsMeasuredAsInTheLibrary)
{
  // The library truncates each play item time to milliseconds (see CMPLSParser), so of these two
  // play items of the same length the second is the longer, at 1042 ms against 1041 ms
  const TestPlaylist playlist{{{}, {}, {}, 0, 93750}, {{0x1011}, {0x1100}, {0x1200}, 3750, 97500}};

  EXPECT_TRUE(playlist.Presents(0x1100));
  EXPECT_FALSE(playlist.Presents(0x1101));
}

TEST(TestDVDInputStreamBluray, OnlyAudioAndSubtitleStreamsAreChecked)
{
  const TestPlaylist playlist{{{0x1011}, {0x1100}, {0x1200}}};

  EXPECT_TRUE(playlist.Presents(0x1015)); // Dolby Vision enhancement layer
  EXPECT_TRUE(playlist.Presents(0x1400)); // interactive graphics
  EXPECT_TRUE(playlist.Presents(0x1800)); // text subtitles
  EXPECT_TRUE(playlist.Presents(0x1a00)); // secondary audio
}
