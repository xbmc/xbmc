/*
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Standalone Linux test, no Kodi process or television required.
// c++ -std=c++17 -Ixbmc tools/tests/TestIncrementalAss.cpp -lass -o /tmp/test-ass
#include "cores/VideoPlayer/DVDSubtitles/IncrementalAss.h"
#include "cores/VideoPlayer/SubtitleClock.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

#define CHECK(condition) \
  do \
  { \
    if (!(condition)) \
    { \
      std::cerr << "FAIL line " << __LINE__ << ": " #condition "\n"; \
      std::abort(); \
    } \
  } while (false)

namespace
{
const std::string HEADER = R"ass([Script Info]
ScriptType: V4.00+
PlayResX: 640
PlayResY: 360
WrapStyle: 2

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,DejaVu Sans,24,&H00FFFFFF,&H00FFFFFF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,1,0,7,0,0,0,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
)ass";
const std::string PATH = "/test/unique.live.ass";

struct TestTrack
{
  ASS_Library* library{ass_library_init()};
  ASS_Renderer* renderer{ass_renderer_init(library)};
  ASS_Track* track;
  int last{0};

  explicit TestTrack(std::string seed = HEADER)
  {
    ass_set_frame_size(renderer, 640, 360);
    const char* font = std::getenv("ASS_TEST_FONT");
    ass_set_fonts(renderer, font, "DejaVu Sans",
                  font ? ASS_FONTPROVIDER_NONE : ASS_FONTPROVIDER_AUTODETECT, nullptr, 1);
    track = ass_read_memory(library, seed.data(), seed.size(), nullptr);
    CHECK(track);
  }

  ~TestTrack()
  {
    ass_free_track(track);
    ass_renderer_done(renderer);
    ass_library_done(library);
  }

  bool send(
      int id, int start, int duration, const std::string& text, const std::string& path = PATH)
  {
    return KODI::SUBTITLES::UpdateAssTrack(track, last, {path, id, start, duration, text});
  }

  // Bounding edge of the old scrolling row. New text is deliberately placed below it.
  int left(int64_t time, bool* lower = nullptr)
  {
    int x = 640;
    for (auto* im = ass_render_frame(renderer, track, time, nullptr); im; im = im->next)
    {
      if (im->w && im->h && im->dst_y < 80)
        x = std::min(x, im->dst_x);
      if (lower && im->w && im->h && im->dst_y >= 80)
        *lower = true;
    }
    return x;
  }
};

void TestPlayerClock()
{
  CSubtitleClock clock;
  TestTrack track;
  const auto visible = [&](double pts) { return track.left(clock.GetTimeMs(pts)) < 640; };
  const std::string line = R"({\pos(10,20)}live)";
  CHECK(clock.GetTimeMs(1234000) == 1234);

  // Second part of a stack, with a 60 s cut and another future cut.
  std::vector<EDL::Edit> edits{{5000, 65000}, {68000, 69000, EDL::Action::MUTE}, {70000, 72000}};
  clock.Update(0, 100000, &edits);
  edits.clear(); // the clock must own its snapshot
  CHECK(clock.GetTimeMs(5000000) == 105001);
  CHECK(clock.GetTimeMs(65001000) == 105001);
  CHECK(clock.GetTimeMs(68500000) == 108500);
  clock.Update(0, 100000, nullptr, 1000000);
  CHECK(clock.GetTimeMs(64500000) == 104500);
  clock.Update(0, 100000, nullptr, -1000000);
  CHECK(clock.GetTimeMs(5500000) == 105500);
  clock.Update(0, 100000, nullptr);
  CHECK(track.send(1, 109000, 3000, line));
  CHECK(track.send(2, 113000, 1000, line));
  CHECK(!visible(68999000));
  CHECK(visible(69000000));
  CHECK(visible(73000000)); // still visible after the second cut
  CHECK(!visible(74000000));

  // A seek changes the offset in microseconds, including for queued lines.
  clock.Update(-2000000, 100000, nullptr);
  CHECK(!visible(76999000));
  CHECK(visible(77000000));
  clock.Update(3000000, 100000, nullptr);
  CHECK(visible(72000000));
  CHECK(track.send(3, 0, 0, ""));
  CHECK(!visible(72000000));

  clock.Update(-1000000, 0, &edits);
  CHECK(clock.GetTimeMs(0) == -1000);
  CHECK(clock.GetTimeMs(76000000) == 75000);
  CHECK(track.send(4, 1000, 1000, line));
  CHECK(visible(2000000));
  clock.Update(5000000, 0, nullptr, 0, 1500);
  CHECK(visible(999000000));
  clock.Update(5000000, 0, nullptr, 0, 2000);
  CHECK(!visible(999000000));
}
} // namespace

int main()
{
  TestPlayerClock();
  std::cout << "libass=" << std::hex << ass_library_version() << std::dec << std::endl;
  TestTrack a;
  CHECK(a.left(0) == 640);
  CHECK(!a.send(1, 0, 100, "wrong suffix", "/vod.ass"));
  CHECK(!a.send(1, -1, 100, "negative"));
  CHECK(!a.send(1, 0, 60001, "long"));
  CHECK(!a.send(1, 0, 100, "two\nlines"));
  CHECK(!a.send(1, 0, 100, std::string("a\0b", 3)));
  CHECK(!a.send(1, 0, 100, std::string(4097, 'a')));
  CHECK(!a.send(1, 0, 0, "not a clear"));
  CHECK(a.last == 0 && a.track->n_events == 0);
  TestTrack vod(HEADER + "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,original\n");
  CHECK(!vod.send(1, 0, 0, ""));
  CHECK(vod.track->n_events == 1);

  const std::string old = R"({\move(480,20,20,20)}rolling, old)";
  CHECK(a.send(1, 100, 10000, old));
  CHECK(!a.send(1, 100, 10000, old));
  CHECK(a.track->n_events == 1 && a.track->events[0].Start == 100);
  CHECK(a.track->events[0].Duration == 10000 && a.track->events[0].Text == old);
  int x = 640;
  int updates = 0;
  for (int t = 100; t < 10100; t += 20)
  {
    bool lower = false;
    const int before = a.left(t, &lower);
    CHECK(lower == (t >= 600));
    CHECK(before < 640 && before <= x);
    if ((t - 100) % 1500 == 0)
    {
      const std::string next = R"({\pos(10,120)}new, event)";
      CHECK(a.send(2 + updates, t + 500, 2000, next));
      CHECK(a.left(t) == before);
      CHECK(a.track->events[0].Text == old);
      CHECK(a.track->events[a.track->n_events - 1].Text == next);
      ++updates;
    }
    x = before;
  }
  CHECK(x < 30 && updates == 7);
  CHECK(a.left(10100) == 640);
  CHECK(a.send(9, 0, 0, "") && a.track->n_events == 0);
  CHECK(!a.send(8, 10100, 1000, "stale"));
  CHECK(a.send(10, 10100, 1000, old) && a.left(10100) < 640);
  CHECK(a.send(11, 0, 0, "") && a.left(10100) == 640);
  int peak = 0;
  for (int i = 0; i < 7200; ++i)
  {
    const int t = 12000 + 500 * i;
    CHECK(a.send(12 + i, t, 10000, old));
    CHECK(a.left(t) < 640);
    peak = std::max(peak, a.track->n_events);
  }
  CHECK(peak <= 26);
  a.left(3700000);
  CHECK(a.track->n_events == 0);
  for (int i = 0; i < 512; ++i)
    CHECK(a.send(8000 + i, 3700000, 1000, "bounded"));
  CHECK(!a.send(8512, 3700000, 1000, "full"));
  CHECK(a.send(8513, 0, 0, ""));
  const std::string chinese = "弹幕, 测试";
  CHECK(a.send(8514, 3800000, 1000, chinese));
  CHECK(a.track->events[0].Text == chinese);
  std::cout << "PASS 500 frames, 7 appends, 7200 events, peak=" << peak << ", cap=512\n";
}
