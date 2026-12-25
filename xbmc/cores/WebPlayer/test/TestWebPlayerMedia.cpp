/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/IPlayerCallback.h"
#include "cores/WebPlayer/WebPlayerMedia.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WEB;

namespace
{
using Change = std::pair<WebMediaState, WebMediaState>;

class CFakeCallback : public IPlayerCallback
{
public:
  void OnPlayBackEnded() override { m_calls.emplace_back("ended"); }
  void OnPlayBackStarted(const CFileItem& file) override { m_calls.emplace_back("started"); }
  void OnPlayBackPaused() override { m_calls.emplace_back("paused"); }
  void OnPlayBackResumed() override { m_calls.emplace_back("resumed"); }
  void OnPlayBackStopped() override { m_calls.emplace_back("stopped"); }
  void OnPlayBackError() override { m_calls.emplace_back("error"); }
  void OnQueueNextItem() override { m_calls.emplace_back("next"); }
  void OnPlayBackSpeedChanged(int iSpeed) override { m_calls.emplace_back("speed"); }
  void OnAVChange() override { m_calls.emplace_back("av change"); }
  void OnPageMediaChanged(const WebMediaState& before, const WebMediaState& now) override
  {
    m_changes.emplace_back(before, now);
  }

  std::vector<std::string> m_calls;
  std::vector<Change> m_changes;
};

// keeps the page's reports until they are handled, as the GUI thread's queue does
class CFakeQueue : public CFakeCallback
{
public:
  void OnPageMediaChanged(const WebMediaState& before, const WebMediaState& now) override
  {
    m_queued.emplace_back(before, now);
  }
  void OnPageMediaReset() override { m_queued.clear(); }

  std::vector<Change> m_queued;
};

class TestWebPlayerMedia : public ::testing::Test
{
protected:
  void Clear()
  {
    m_callback.m_calls.clear();
    m_callback.m_changes.clear();
  }

  CFakeCallback m_callback;
  CWebPlayerMedia m_media{m_callback};
};

constexpr WebMediaState NONE{false, false, false};
constexpr WebMediaState VIDEO_PLAYING{true, false, true};
constexpr WebMediaState VIDEO_PAUSED{true, false, false};
constexpr WebMediaState SOUND_PLAYING{false, true, true};
constexpr WebMediaState BOTH_PLAYING{true, true, true};
constexpr WebMediaState BOTH_PAUSED{true, true, false};
} // unnamed namespace

TEST_F(TestWebPlayerMedia, ReportsWhatThePageHoldsAtTheStart)
{
  m_media.Update(SOUND_PLAYING);
  EXPECT_TRUE(m_callback.m_changes.empty());
  EXPECT_EQ(m_media.GetReported(), NONE);

  m_media.Start();
  EXPECT_EQ(m_callback.m_changes, (std::vector<Change>{{NONE, SOUND_PLAYING}}));
  EXPECT_EQ(m_media.GetReported(), SOUND_PLAYING);
}

TEST_F(TestWebPlayerMedia, ReportsNothingAtAStartWithoutMedia)
{
  m_media.Start();
  EXPECT_TRUE(m_callback.m_changes.empty());
  EXPECT_EQ(m_media.GetReported(), NONE);
}

TEST_F(TestWebPlayerMedia, ReportsEachChangeOfThePage)
{
  m_media.Start();
  const std::vector<WebMediaState> states = {BOTH_PLAYING,  BOTH_PAUSED,  BOTH_PLAYING,
                                             SOUND_PLAYING, VIDEO_PAUSED, NONE};
  for (const WebMediaState& state : states)
    m_media.Update(state);

  const std::vector<Change> expected = {
      {NONE, BOTH_PLAYING},          {BOTH_PLAYING, BOTH_PAUSED},   {BOTH_PAUSED, BOTH_PLAYING},
      {BOTH_PLAYING, SOUND_PLAYING}, {SOUND_PLAYING, VIDEO_PAUSED}, {VIDEO_PAUSED, NONE}};
  EXPECT_EQ(m_callback.m_changes, expected);
  EXPECT_EQ(m_media.GetReported(), NONE);
}

TEST_F(TestWebPlayerMedia, ReportsNothingWhenTheStateRepeats)
{
  m_media.Start();
  m_media.Update(VIDEO_PLAYING);
  Clear();

  m_media.Update(VIDEO_PLAYING);
  EXPECT_TRUE(m_callback.m_changes.empty());
  EXPECT_EQ(m_media.GetReported(), VIDEO_PLAYING);
}

TEST_F(TestWebPlayerMedia, CountsNoPlayingWithoutMedia)
{
  m_media.Start();
  m_media.Update({false, false, true});
  EXPECT_TRUE(m_callback.m_changes.empty());
  EXPECT_EQ(m_media.GetReported(), NONE);

  m_media.Update(VIDEO_PLAYING);
  m_media.Update({false, false, true});
  ASSERT_FALSE(m_callback.m_changes.empty());
  EXPECT_EQ(m_callback.m_changes.back(), (Change{VIDEO_PLAYING, NONE}));
}

TEST_F(TestWebPlayerMedia, ReportsNothingBetweenPlays)
{
  m_media.Start();
  m_media.Update(BOTH_PLAYING);
  m_media.Reset();
  Clear();

  m_media.Update(VIDEO_PAUSED);
  m_media.Update(SOUND_PLAYING);
  EXPECT_TRUE(m_callback.m_changes.empty());
  EXPECT_EQ(m_media.GetReported(), NONE);

  m_media.Start();
  EXPECT_EQ(m_callback.m_changes, (std::vector<Change>{{NONE, SOUND_PLAYING}}));
}

TEST_F(TestWebPlayerMedia, GivesWhatItReportedAndNothingAfterAReset)
{
  m_media.Start();
  m_media.Update(BOTH_PAUSED);
  EXPECT_EQ(m_media.GetReported(), BOTH_PAUSED);

  Clear();
  m_media.Reset();
  EXPECT_EQ(m_media.GetReported(), NONE);
  EXPECT_TRUE(m_callback.m_changes.empty());
}

TEST_F(TestWebPlayerMedia, LeavesThePlayersOwnCallbacksAlone)
{
  m_media.Start();
  const std::vector<WebMediaState> states = {BOTH_PLAYING, BOTH_PAUSED, VIDEO_PLAYING,
                                             SOUND_PLAYING, NONE};
  for (const WebMediaState& state : states)
    m_media.Update(state);
  m_media.Reset();
  m_media.Update(VIDEO_PLAYING);
  m_media.Start();

  EXPECT_EQ(m_callback.m_calls, std::vector<std::string>{});
}

TEST(TestWebPlayerMediaQueue, LeavesNoReportOfAnEndedPlayToTheNextPlay)
{
  CFakeQueue queue;
  CWebPlayerMedia media{queue};
  media.Start();
  media.Update(VIDEO_PLAYING);
  media.Reset();
  media.Update(SOUND_PLAYING);
  media.Start();

  EXPECT_EQ(queue.m_queued, (std::vector<Change>{{NONE, SOUND_PLAYING}}));
}
