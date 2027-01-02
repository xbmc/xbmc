/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "ServiceBroker.h"
#include "cores/IPlayerCallback.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemux.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStream.h"
#if defined(HAVE_LIBBLURAY)
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamBluray.h"
#endif
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamNavigator.h"
#include "cores/VideoPlayer/DVDOverlayContainer.h"
#include "cores/VideoPlayer/Interface/InputStreamConstants.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#include "filesystem/File.h"
#include "filesystem/dvd/IFOReader.h"
#include "interfaces/AnnouncementEvents.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "language/Language.h"
#include "language/LanguageTag.h"
#include "media/MediaType.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestAnnouncements.h"
#include "test/TestUtils.h"
#include "threads/Event.h"
#include "utils/ItemProperties.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "video/VideoInfoTag.h"

#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

class CTestPlayerCallback : public IPlayerCallback
{
public:
  void OnPlayBackEnded() override {}
  void OnPlayBackStarted(const CFileItem& file) override {}
  void OnPlayBackStopped() override {}
  void OnPlayBackError() override {}
  void OnQueueNextItem() override {}
};

enum class TestSeekStep
{
  NORMAL,
  LARGE,
};

class CTestVideoPlayer : public CVideoPlayer
{
public:
  explicit CTestVideoPlayer(IPlayerCallback& c) : CVideoPlayer(c) {}
  virtual ~CTestVideoPlayer() {}

  bool InvokeShouldDeferSync(bool ready,
                             bool timestampPending,
                             double audioPts,
                             double videoPts,
                             std::chrono::steady_clock::time_point now)
  {
    m_CurrentAudio.starttime = audioPts;
    m_CurrentVideo.starttime = videoPts;
    m_CurrentVideo.starttimePending = timestampPending;
    return ShouldDeferSync(ready, now);
  }

  int InvokeGetPreviousBookmark(std::chrono::milliseconds ts) { return GetPreviousBookmark(ts); }
  int InvokeGetNextBookmark(std::chrono::milliseconds ts) { return GetNextBookmark(ts); }
  std::optional<std::chrono::milliseconds> InvokeGetBookmarkPos(int idx)
  {
    return GetBookmarkPos(idx);
  }
  bool InvokeEvaluateIsStreaming() const { return EvaluateIsStreaming(); }
  void InvokeUpdatePlayState() { UpdatePlayState(0); }

  bool ReadEdits(const CFileItem& item) { return m_Edl.ReadEditDecisionLists(item, 0, 0ms); }

  /*!
   * \brief Checks for an edit to skip while both streams play
   * \param timeInFile where playback is, cuts included
   * \param sinceUpdate how long ago the state was updated
   * \return where the player is told to seek to, if an edit is skipped
   */
  std::optional<std::chrono::milliseconds> InvokeCheckAutoSceneSkip(
      std::chrono::milliseconds timeInFile, std::chrono::milliseconds sinceUpdate)
  {
    for (CCurrentStream* stream : {&m_CurrentAudio, &m_CurrentVideo})
    {
      stream->id = 0;
      stream->inited = true;
      stream->syncState = IDVDStreamPlayer::SYNC_INSYNC;
    }
    m_messenger.Init();
    m_Edl.ResetLastEditTime();
    m_clock.Discontinuity(DVD_MSEC_TO_TIME((timeInFile - sinceUpdate).count()));
    UpdatePlayState(0);
    m_clock.Discontinuity(DVD_MSEC_TO_TIME(timeInFile.count()));
    CheckAutoSceneSkip();

    std::shared_ptr<CDVDMsg> msg;
    if (m_messenger.Get(msg, 0ms) != MSGQ_OK || !msg->IsType(CDVDMsg::PLAYER_SEEK))
      return std::nullopt;
    const double time{std::static_pointer_cast<CDVDMsgPlayerSeek>(msg)->GetTime()};
    EXPECT_EQ(MSGQ_TIMEOUT, m_messenger.Get(msg, 0ms)) << "more than one message";
    return std::chrono::milliseconds{std::lround(time)};
  }

  static CVideoPlayer::SpeedChangeNotifications InvokeGetSpeedChangeNotifications(int previousSpeed,
                                                                                  int newSpeed,
                                                                                  bool isTempo)
  {
    return GetSpeedChangeNotifications(previousSpeed, newSpeed, isTempo);
  }

  void SetCurrentVideoId(int id) { m_CurrentVideo.id = id; }
  void SetCurrentAudioId(int id) { m_CurrentAudio.id = id; }

  void AddStream(StreamType type, StreamFlags flags)
  {
    SelectionStream stream;
    stream.type = type;
    stream.id = m_SelectionStreams.CountType(type);
    stream.source = STREAM_SOURCE_DEMUX;
    stream.language = KODI::LANGUAGE::CLanguageTag::Parse("en");
    stream.flags = flags;
    m_SelectionStreams.Update(stream);
    UpdateContent();
  }

  void AddSubtitleStream(int typeIndex, int id, int source)
  {
    SelectionStream s;
    s.type = StreamType::SUBTITLE;
    s.type_index = typeIndex;
    s.id = id;
    s.source = source;
    m_SelectionStreams.m_Streams.emplace_back(s);
  }
  void AddDVDStream(StreamType type, const char* language, StreamFlags flags = FLAG_NONE)
  {
    SelectionStream s;
    s.type = type;
    s.type_index = m_SelectionStreams.CountType(type);
    s.id = s.type_index;
    s.source = STREAM_SOURCE_NAV;
    s.language = KODI::LANGUAGE::CLanguageTag::Parse(language);
    s.flags = flags;
    m_SelectionStreams.m_Streams.emplace_back(s);
  }
  void InvokeOpenDefaultStreams() { OpenDefaultStreams(); }
  int InvokeAddSubtitleFile(const std::string& path) { return AddSubtitleFile(path); }
  void InvokeUpdateContent()
  {
    UpdateContent();
    UpdateContentState();
  }
  void SetStateTime(double time, double timeMax = 0.0)
  {
    m_State.time = time;
    m_State.timeMax = timeMax;
  }
  double GetStateTime() const { return m_State.time; }
  void SetCurrentSubtitle(int id, int source)
  {
    m_CurrentSubtitle.id = id;
    m_CurrentSubtitle.source = source;
    m_CurrentSubtitle.demuxerId = -1;
  }
  int GetCurrentSubtitleId() const { return m_CurrentSubtitle.id; }
  void InvokeUpdateContentState() { UpdateContentState(); }
  void InvokeForgetSubtitleSelection() { ForgetSubtitleSelection(); }
  void SetHasVideo(bool hasVideo) { m_HasVideo = hasVideo; }
  void SetHasAudio(bool hasAudio) { m_HasAudio = hasAudio; }
  bool GetHasVideo() const { return m_HasVideo; }
  bool GetHasAudio() const { return m_HasAudio; }
  void InvokeUpdateHasVideoAudio() { UpdateHasVideoAudio(); }

  void SetItem(const CFileItem& item) { m_item = item; }
  void SetInputStream(std::shared_ptr<CDVDInputStream> inputStream)
  {
    m_pInputStream = inputStream;
  }
  void SetDemuxer(std::unique_ptr<CDVDDemux> demuxer) { m_pDemuxer = std::move(demuxer); }

  //! Opens \p next in place, as when a video is started while one plays
  void InvokeOpenFileInPlace(const CFileItem& next)
  {
    m_messenger.Init();
    m_messenger.Put(std::make_shared<CDVDMsgOpenFile>(CDVDMsgOpenFile::FileParams{next, {}}), 1);
    HandleMessages();
  }

  //! Whether settings are kept for \p item as it closes
  bool InvokeUpdateClosingItem(CFileItem& item, bool closed = true)
  {
    return UpdateClosingItem(item, closed);
  }

  constexpr static SeekStep ConvertTestSeekStep(TestSeekStep step)
  {
    if (step == TestSeekStep::NORMAL)
      return SeekStep::NORMAL;
    else if (step == TestSeekStep::LARGE)
      return SeekStep::LARGE;
    throw std::out_of_range("missing mapping");
  }

  static int64_t InvokeCalcTimeOrPercentSeekTarget(int64_t time,
                                                   int64_t maxTime,
                                                   Direction direction,
                                                   TestSeekStep step)
  {
    return CalcTimeOrPercentSeekTarget(time, maxTime, direction, ConvertTestSeekStep(step));
  }
};

class TestVideoPlayer : public testing::Test
{
protected:
  static void SetUpTestSuite()
  {
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
    // The player is closed on the application thread in Kodi; without that, CRenderManager
    // waits for a message nothing in the tests processes.
    CServiceBroker::GetAppMessenger()->SetProcessThread(std::this_thread::get_id());
  }
  static void TearDownTestSuite()
  {
    CServiceBroker::GetAppMessenger()->SetProcessThread({});
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::UnregisterJobManager();
  }
};

TEST_F(TestVideoPlayer, GetPreviousBookmark)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  std::vector<std::chrono::milliseconds> bookmarks{100s, 200s};
  player.SetBookmarks(bookmarks);

  std::chrono::milliseconds ts{0s};
  int idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(-1, idx);
  ts = 100s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(-1, idx);
  // 5-second grade delay
  ts = 105s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(-1, idx);
  ts = 106s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(0, idx);
  ts = 200s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(0, idx);
  // 5-second grade delay
  ts = 205s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(0, idx);
  ts = 206s;
  idx = player.InvokeGetPreviousBookmark(ts);
  EXPECT_EQ(1, idx);
}

TEST_F(TestVideoPlayer, GetNextBookmark)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  std::vector<std::chrono::milliseconds> bookmarks{100s, 200s};
  player.SetBookmarks(bookmarks);

  std::chrono::milliseconds ts{0s};
  int idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(0, idx);
  ts = 100s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(1, idx);
  ts = 101s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(1, idx);
  ts = 200s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(-1, idx);
  ts = 201s;
  idx = player.InvokeGetNextBookmark(ts);
  EXPECT_EQ(-1, idx);
}

TEST_F(TestVideoPlayer, GetBookmarkPos)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  std::vector<std::chrono::milliseconds> bookmarks{100s, 200s};
  player.SetBookmarks(bookmarks);

  std::optional<std::chrono::milliseconds> pos = player.InvokeGetBookmarkPos(-1);

  EXPECT_FALSE(pos.has_value());

  pos = player.InvokeGetBookmarkPos(0);
  EXPECT_TRUE(pos.has_value());
  if (pos.has_value())
  {
    // braces to quiet clang warning
    EXPECT_EQ(100s, pos.value());
  }

  pos = player.InvokeGetBookmarkPos(1);
  EXPECT_TRUE(pos.has_value());
  if (pos.has_value())
  {
    // braces to quiet clang warning
    EXPECT_EQ(200s, pos.value());
  }

  pos = player.InvokeGetBookmarkPos(2);
  EXPECT_FALSE(pos.has_value());
}

TEST_F(TestVideoPlayer, UpdateHasVideoAudioClearsStaleVideoFlag)
{
  // simulates a mixed playlist transition from a music video to an audio-only
  // track: the previous item left m_HasVideo true, but the new item has no
  // video stream (m_CurrentVideo.id < 0), so the stale flag must be cleared
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.SetHasVideo(true);
  player.SetHasAudio(true);
  player.SetCurrentVideoId(-1);
  player.SetCurrentAudioId(0);

  player.InvokeUpdateHasVideoAudio();

  EXPECT_FALSE(player.GetHasVideo());
  EXPECT_TRUE(player.GetHasAudio());
}

TEST_F(TestVideoPlayer, UpdateHasVideoAudioKeepsFlagsWhenStreamsOpen)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.SetHasVideo(true);
  player.SetHasAudio(true);
  player.SetCurrentVideoId(0);
  player.SetCurrentAudioId(0);

  player.InvokeUpdateHasVideoAudio();

  EXPECT_TRUE(player.GetHasVideo());
  EXPECT_TRUE(player.GetHasAudio());
}

TEST_F(TestVideoPlayer, SubtitleSelectionSurvivesTheStreamBeingClosed)
{
  // Hiding a bitmap subtitle closes its stream while it stays the selected one;
  // recomputing indices on the next open must not drop that selection.
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.AddSubtitleStream(0, 7, STREAM_SOURCE_DEMUX);
  player.AddSubtitleStream(1, 8, STREAM_SOURCE_DEMUX);

  player.SetCurrentSubtitle(8, STREAM_SOURCE_DEMUX);
  player.InvokeUpdateContentState();
  ASSERT_EQ(1, player.GetSubtitle());

  player.SetCurrentSubtitle(-1, STREAM_SOURCE_NONE);
  player.InvokeUpdateContentState();

  EXPECT_EQ(1, player.GetSubtitle());
}

TEST_F(TestVideoPlayer, SubtitleSelectionDoesNotLeakIntoTheNextPlayback)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.AddSubtitleStream(0, 7, STREAM_SOURCE_DEMUX);
  player.SetCurrentSubtitle(7, STREAM_SOURCE_DEMUX);
  player.InvokeUpdateContentState();
  ASSERT_EQ(0, player.GetSubtitle());

  // a new item, whether in a new player or opened in place, has no subtitle open when its first
  // stream opens; the previous item's selection must not be reported against it
  player.InvokeForgetSubtitleSelection();
  player.SetCurrentSubtitle(-1, STREAM_SOURCE_NONE);
  player.InvokeUpdateContentState();

  EXPECT_EQ(-1, player.GetSubtitle());
}

#if defined(HAVE_LIBBLURAY)
TEST_F(TestVideoPlayer, OnlyNativeBlurayNavigationChangesStoredSubtitleVisibility)
{
  class BlurayStream : public CDVDInputStreamBluray
  {
  public:
    explicit BlurayStream(bool native)
      : CDVDInputStreamBluray(nullptr, CFileItem{"/movies/Film/BDMV/index.bdmv", false})
    {
      m_navmode = native;
    }
  };

  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  auto settings = player.GetVideoSettings();
  settings.m_SubtitleOn = true;
  player.SetVideoSettings(settings);

  int visible{0};
  player.SetInputStream(std::make_shared<BlurayStream>(false));
  player.OnDiscNavResult(&visible, BD_EVENT_PG_TEXTST);
  EXPECT_TRUE(player.GetVideoSettings().m_SubtitleOn);

  player.SetInputStream(std::make_shared<BlurayStream>(true));
  player.OnDiscNavResult(&visible, BD_EVENT_PG_TEXTST);
  EXPECT_FALSE(player.GetVideoSettings().m_SubtitleOn);
  visible = 1;
  player.OnDiscNavResult(&visible, BD_EVENT_PG_TEXTST);
  EXPECT_TRUE(player.GetVideoSettings().m_SubtitleOn);
}
#endif

TEST_F(TestVideoPlayer, CalcTimeOrPercentSeekTargetCompat)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  ASSERT_TRUE(advancedSettings != nullptr);

  // Back compatibility mode
  // time based jumps allowed
  advancedSettings->m_videoSmoothPercentToTimeSeeking = false;
  advancedSettings->m_videoUseTimeSeeking = true;

  // ensure video long enough to engage time jumps
  int64_t maxTime = 2000 * advancedSettings->m_videoTimeSeekForwardBig + 1000;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));

  // video not long enough => percent based jumps
  maxTime = 2000 * advancedSettings->m_videoTimeSeekForwardBig - 1000;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));
}

TEST_F(TestVideoPlayer, CalcTimeOrPercentSeekTargetPercent)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  ASSERT_TRUE(advancedSettings != nullptr);

  // Percent based only
  advancedSettings->m_videoSmoothPercentToTimeSeeking = false;
  advancedSettings->m_videoUseTimeSeeking = false;

  // duration that would have engaged time based jumps otherwise
  int64_t maxTime = 2000 * advancedSettings->m_videoTimeSeekForwardBig + 1000;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));
}

TEST_F(TestVideoPlayer, CalcTimeOrPercentSeekTargetSmooth)
{
  const std::shared_ptr<CAdvancedSettings> advancedSettings =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  ASSERT_TRUE(advancedSettings != nullptr);

  // Smooth percent to time based jumps
  advancedSettings->m_videoSmoothPercentToTimeSeeking = true;

  // Tests pattern: find the threshold between percent-based and time-based using
  // the advanced settings, then try a maxTime under and over the threshold

  int64_t threshold = advancedSettings->m_videoTimeSeekForwardBig * 1000 * 100 /
                      advancedSettings->m_videoPercentSeekForwardBig;

  // percent based for small durations
  int64_t maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));
  // time based for large durations
  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::LARGE));

  // Repeat for the other types of jumps
  threshold = advancedSettings->m_videoTimeSeekForward * 1000 * 100 /
              advancedSettings->m_videoPercentSeekForward;

  maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekForward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekForward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::FORWARD,
                                                                TestSeekStep::NORMAL));

  threshold = advancedSettings->m_videoTimeSeekBackwardBig * 1000 * 100 /
              advancedSettings->m_videoPercentSeekBackwardBig;

  maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackwardBig / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackwardBig * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::LARGE));

  threshold = advancedSettings->m_videoTimeSeekBackward * 1000 * 100 /
              advancedSettings->m_videoPercentSeekBackward;

  maxTime = threshold / 2;

  EXPECT_EQ(maxTime * advancedSettings->m_videoPercentSeekBackward / 100,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));

  maxTime = threshold * 2;

  EXPECT_EQ(advancedSettings->m_videoTimeSeekBackward * 1000,
            CTestVideoPlayer::InvokeCalcTimeOrPercentSeekTarget(0, maxTime, Direction::BACKWARD,
                                                                TestSeekStep::NORMAL));
}

TEST_F(TestVideoPlayer, AudioFormatHoldIsWaitingForAudioNotCaching)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int delay = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_DELAYFORMATCHANGE);
  ASSERT_TRUE(settings->SetInt(CSettings::SETTING_AUDIOOUTPUT_DELAYFORMATCHANGE, 50));

  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  player.InvokeUpdatePlayState();
  const int cacheLevel = player.GetCacheLevel();

  player.HoldForAudioFormatChange();
  player.InvokeUpdatePlayState();
  EXPECT_TRUE(player.IsWaitingForAudio());
  EXPECT_GT(player.GetWaitingForAudioRemaining(), 90);
  EXPECT_LE(player.GetWaitingForAudioRemaining(), 100);
  EXPECT_FALSE(player.IsCaching());
  EXPECT_EQ(cacheLevel, player.GetCacheLevel());

  player.ReleaseAudioFormatHold();
  player.InvokeUpdatePlayState();
  EXPECT_FALSE(player.IsWaitingForAudio());
  EXPECT_EQ(0, player.GetWaitingForAudioRemaining());

  settings->SetInt(CSettings::SETTING_AUDIOOUTPUT_DELAYFORMATCHANGE, delay);
}

TEST_F(TestVideoPlayer, SyncWaitOnlyForPendingTimestamp)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, false, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, true, 1000000.0, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, 1000000.0, now));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
}

TEST_F(TestVideoPlayer, SyncWaitStartsWhenAnchorReady)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_FALSE(player.InvokeShouldDeferSync(false, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
  EXPECT_TRUE(
      player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 6999ms));
  EXPECT_FALSE(
      player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 7s));
  EXPECT_TRUE(
      player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 10s));
}

TEST_F(TestVideoPlayer, SyncWaitClearsWhenTimestampArrives)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(player.InvokeShouldDeferSync(true, false, DVD_NOPTS_VALUE, 1000000.0, now + 1s));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
}

TEST_F(TestVideoPlayer, SyncWaitClearsWhenReadinessIsLost)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(
      player.InvokeShouldDeferSync(false, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 1s));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
}

TEST_F(TestVideoPlayer, SyncWaitEndsForOrdinaryNoptsOutput)
{
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  const std::chrono::steady_clock::time_point now{};
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now));
  EXPECT_FALSE(
      player.InvokeShouldDeferSync(true, false, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 1s));
  EXPECT_TRUE(player.InvokeShouldDeferSync(true, true, DVD_NOPTS_VALUE, DVD_NOPTS_VALUE, now + 5s));
}

namespace
{
class CTestInputStream : public CDVDInputStream
{
public:
  CTestInputStream(DVDStreamType type, const CFileItem& item) : CDVDInputStream(type, item) {}
  int Read(uint8_t* buf, int buf_size) override { return 0; }
  int64_t Seek(int64_t offset, int whence) override { return 0; }
  int64_t GetLength() override { return 0; }
  bool IsEOF() override { return false; }
};

class CTestDemux : public CDVDDemux
{
public:
  explicit CTestDemux(bool streaming = false) : m_isStreaming(streaming) {}
  bool Reset() override { return true; }
  void Flush() override {}
  void Abort() override {}
  DemuxPacket* Read() override { return nullptr; }
  bool SeekTime(double time, bool backwards = false, double* startpts = nullptr) override
  {
    return true;
  }
  CDemuxStream* GetStream(int iStreamId) const override { return nullptr; }
  std::vector<CDemuxStream*> GetStreams() const override { return {}; }
  int GetNrOfStreams() const override { return 0; }
  bool IsStreaming() const override { return m_isStreaming; }

private:
  bool m_isStreaming{false};
};
} // namespace

TEST_F(TestVideoPlayer, EditsAreSkippedBetweenUpdatesOfTheState)
{
  XFILE::CFile* edits{XBMC_CREATETEMPFILE(".edl")};
  ASSERT_NE(nullptr, edits);
  const std::string path{XBMC_TEMPFILEPATH(edits)};
  // A cut, and a commercial break right after it
  constexpr std::string_view lines{"10 30 0\n30.04 90 3\n"};
  edits->Write(lines.data(), lines.size());
  edits->Close();

  // Commercial breaks are kept as they are in the file
  const auto advancedSettings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const int autowait{std::exchange(advancedSettings->m_iEdlCommBreakAutowait, 0)};
  const int autowind{std::exchange(advancedSettings->m_iEdlCommBreakAutowind, 0)};
  const bool merge{std::exchange(advancedSettings->m_bEdlMergeShortCommBreaks, false)};

  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);
  player.SetDemuxer(std::make_unique<CTestDemux>());
  const bool found{player.ReadEdits(CFileItem{URIUtils::ReplaceExtension(path, ".mkv"), false})};
  EXPECT_TRUE(XBMC_DELETETEMPFILE(edits));
  advancedSettings->m_iEdlCommBreakAutowait = autowait;
  advancedSettings->m_iEdlCommBreakAutowind = autowind;
  advancedSettings->m_bEdlMergeShortCommBreaks = merge;
  ASSERT_TRUE(found);

  EXPECT_EQ(std::nullopt, player.InvokeCheckAutoSceneSkip(5s, 100ms));
  // The state is from before the cut
  EXPECT_EQ(30s, player.InvokeCheckAutoSceneSkip(10050ms, 100ms));
  // The state is from inside the cut, where the time without the cuts stands still
  EXPECT_EQ(30s, player.InvokeCheckAutoSceneSkip(20s, 0ms));
  EXPECT_EQ(30s, player.InvokeCheckAutoSceneSkip(20s, 100ms));
  // The state is from the end of the cut, which has the same time without the cuts as its start
  EXPECT_EQ(90s, player.InvokeCheckAutoSceneSkip(30010ms, 10ms));
  EXPECT_EQ(std::nullopt, player.InvokeCheckAutoSceneSkip(100s, 100ms));
}

TEST_F(TestVideoPlayer, IsStreamingLocalFileReturnsFalse)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  // Local files
  player.SetItem(CFileItem("C:\\Videos\\movie.mkv", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("/home/user/video.mp4", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  // Network shares
  player.SetItem(CFileItem("smb://192.168.1.1/movies/video.mkv", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  // Direct HTTP file playback
  player.SetItem(CFileItem("http://example.com/video.mp4", false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingManifestExtensionsReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  player.SetItem(CFileItem("http://example.com/playlist.m3u8", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("https://example.com/manifest.ism", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("https://example.com/path1/path2.ism/manifest?query=foo", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  player.SetItem(CFileItem("http://example.com/PLAYLIST.MPD", false));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingMimeTypesReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  CFileItem itemHls("http://example.com/stream", false);
  itemHls.SetMimeType("application/vnd.apple.mpegurl");
  player.SetItem(itemHls);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  CFileItem itemDash("http://example.com/stream", false);
  itemDash.SetMimeType("application/dash+xml");
  player.SetItem(itemDash);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  itemDash.SetMimeType("APPLICATION/DASH+XML");
  player.SetItem(itemDash);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingItemPropertiesReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);

  CFileItem itemAddon("http://example.com/stream", false);
  itemAddon.SetProperty(STREAM_PROPERTY_INPUTSTREAM, "inputstream.adaptive");
  player.SetItem(itemAddon);
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingInputStreamTypes)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);
  CFileItem item("http://example.com/generic", false);
  player.SetItem(item);

  //! @todo should partially move into InputStream unit tests and leave the test of IsStreaming here

  // File inputstream -> false
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FILE, item));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  // Addon inputstream (ex. inputstream.adaptive)
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_ADDON, item));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());

  // FFmpeg inputstream
  player.SetInputStream(std::make_shared<CTestInputStream>(DVDSTREAM_TYPE_FFMPEG, item));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, IsStreamingDemuxerReturnsTrue)
{
  CTestPlayerCallback playercallback;
  CTestVideoPlayer player(playercallback);
  CFileItem item("http://example.com/generic", false);
  player.SetItem(item);

  player.SetDemuxer(std::make_unique<CTestDemux>(false));
  EXPECT_FALSE(player.InvokeEvaluateIsStreaming());

  player.SetDemuxer(std::make_unique<CTestDemux>(true));
  EXPECT_TRUE(player.InvokeEvaluateIsStreaming());
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_ResumeToNormalFromPause)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      DVD_PLAYSPEED_PAUSE, DVD_PLAYSPEED_NORMAL, false);
  EXPECT_FALSE(notifications.resumed);
  EXPECT_FALSE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_ResumeToTempoFromPause)
{
  const auto notifications =
      CTestVideoPlayer::InvokeGetSpeedChangeNotifications(DVD_PLAYSPEED_PAUSE, 1200, true);
  EXPECT_FALSE(notifications.resumed);
  EXPECT_FALSE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_FFFromPause)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      DVD_PLAYSPEED_PAUSE, 2 * DVD_PLAYSPEED_NORMAL, false);
  EXPECT_TRUE(notifications.resumed);
  EXPECT_TRUE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_RWFromPause)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      DVD_PLAYSPEED_PAUSE, -2 * DVD_PLAYSPEED_NORMAL, false);
  EXPECT_TRUE(notifications.resumed);
  EXPECT_TRUE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_SpeedChangeWhilePlaying)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      2 * DVD_PLAYSPEED_NORMAL, 4 * DVD_PLAYSPEED_NORMAL, false);
  EXPECT_FALSE(notifications.resumed);
  EXPECT_TRUE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_ReturnToNormalFromFF)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      2 * DVD_PLAYSPEED_NORMAL, DVD_PLAYSPEED_NORMAL, false);
  EXPECT_FALSE(notifications.resumed);
  EXPECT_TRUE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_PauseFromPlaying)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      DVD_PLAYSPEED_NORMAL, DVD_PLAYSPEED_PAUSE, false);
  EXPECT_FALSE(notifications.resumed);
  EXPECT_FALSE(notifications.speedChanged);
}

TEST_F(TestVideoPlayer, GetSpeedChangeNotifications_NoActualChange)
{
  const auto notifications = CTestVideoPlayer::InvokeGetSpeedChangeNotifications(
      2 * DVD_PLAYSPEED_NORMAL, 2 * DVD_PLAYSPEED_NORMAL, false);
  EXPECT_FALSE(notifications.resumed);
  EXPECT_FALSE(notifications.speedChanged);
}

TEST(TestDVDOverlayContainer, DiscMenusHaveIndependentLifetimes)
{
  for (const bool forced : {false, true})
  {
    CDVDOverlayContainer container;
    auto menu = std::make_shared<CDVDOverlayGroup>();
    menu->bForced = true;
    menu->SetDiscMenu(true);
    menu->SetOverlayContainerFlushable(false);
    container.ProcessAndAddOverlayIfValid(menu);

    auto subtitle = std::make_shared<CDVDOverlay>(DVDOVERLAY_TYPE_IMAGE);
    subtitle->bForced = forced;
    subtitle->iPTSStartTime = 1000000;
    subtitle->iPTSStopTime = 4000000;
    container.ProcessAndAddOverlayIfValid(subtitle);
    EXPECT_EQ(menu->iPTSStopTime, 0.0);

    container.CleanUp(1500000);
    ASSERT_EQ(container.GetSize(), 2u);
    EXPECT_EQ(container.GetSubtitleSize(), 1u);
    EXPECT_EQ(container.GetOverlays()->front(), subtitle);
    EXPECT_EQ(container.GetOverlays()->back(), menu);

    auto replacement = std::make_shared<CDVDOverlayGroup>();
    replacement->bForced = true;
    replacement->iPTSStartTime = 2000000;
    replacement->SetDiscMenu(true);
    replacement->SetOverlayContainerFlushable(false);
    container.ProcessAndAddOverlayIfValid(replacement);
    EXPECT_EQ(menu->iPTSStopTime, 2000000.0);
    EXPECT_EQ(subtitle->iPTSStopTime, 4000000.0);

    container.CleanUp(2500000);
    ASSERT_EQ(container.GetSize(), 2u);
    EXPECT_EQ(container.GetOverlays()->front(), subtitle);

    container.ClearSubtitles();
    ASSERT_EQ(container.GetSize(), 1u);
    EXPECT_EQ(container.GetOverlays()->front(), replacement);
    container.Flush();
    ASSERT_EQ(container.GetSize(), 1u);
    EXPECT_EQ(container.GetOverlays()->front(), replacement);
    container.Clear();
    EXPECT_EQ(container.GetSize(), 0u);
  }
}

namespace
{
//! A disc played through its menu, which played \p title as its main title and was left before
//! its end, or no title long enough to be one if empty
class CTestDiscInputStream : public CTestInputStream
{
public:
  CTestDiscInputStream(const CFileItem& item,
                       std::string title,
                       DVDStreamType type = DVDSTREAM_TYPE_FILE)
    : CTestInputStream(type, item),
      m_title(std::move(title))
  {
  }
  UpdateState UpdateItemFromSavedStates(CFileItem& item, double time, bool& closed) override
  {
    if (m_title.empty())
      return UpdateState::NOT_PLAYED;
    item.SetDynPath(m_title);
    item.SetProperty(KODI::ITEM::PROPERTY::STOPPED_BEFORE_END, true);
    return UpdateState::NONE;
  }

private:
  std::string m_title;
};

//! Records what the player saves for the file it closes
class CClosedFileCallback : public CTestPlayerCallback
{
public:
  void StoreVideoSettings(const CFileItem& file, const CVideoSettings& vs) override
  {
    m_settingsFor = file.GetDynPath();
  }
  void OnPlayerCloseFile(const CFileItem& file, const CBookmark& bookmark) override
  {
    if (m_closed.empty())
    {
      m_closed = file.GetDynPath();
      m_stoppedBeforeEnd =
          file.GetProperty(KODI::ITEM::PROPERTY::STOPPED_BEFORE_END).asBoolean(false);
      m_closedEvent.Set();
    }
  }

  std::string m_settingsFor;
  std::string m_closed;
  bool m_stoppedBeforeEnd{false};
  CEvent m_closedEvent;
};
} // namespace

// A video started while a disc plays opens in place, which saves the disc as when it is stopped
TEST_F(TestVideoPlayer, ADiscClosedByOpeningAnotherFileIsSavedAsTheTitleItPlayed)
{
  const std::string disc{"/movies/Film/Film.iso"};
  const std::string title{URIUtils::GetBlurayPlaylistPath(disc, 2)};
  CClosedFileCallback callback;
  CTestVideoPlayer player(callback);
  CFileItem item{disc, false};
  item.SetDynPath(URIUtils::GetDiscMenuPath(disc));
  player.SetItem(item);
  player.SetInputStream(std::make_shared<CTestDiscInputStream>(item, title));

  player.InvokeOpenFileInPlace(CFileItem{"/movies/Other/Other.mkv", false});

  ASSERT_TRUE(callback.m_closedEvent.Wait(5s));
  EXPECT_EQ(title, callback.m_closed);
  EXPECT_EQ(title, callback.m_settingsFor);
}

// A seek into another part of a disc stack opens it in place, which doesn't end the part left
TEST_F(TestVideoPlayer, ABlurayPlaylistClosedInPlaceIsSavedAsOpened)
{
  const std::string playlist{URIUtils::GetBlurayPlaylistPath("/movies/Film/Film CD1.iso", 800)};
  CClosedFileCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem item{playlist, false};
  player.SetItem(item);
  player.SetInputStream(std::make_shared<CTestDiscInputStream>(item, playlist));

  player.InvokeOpenFileInPlace(
      CFileItem{URIUtils::GetBlurayPlaylistPath("/movies/Film/Film CD2.iso", 800), false});

  ASSERT_TRUE(callback.m_closedEvent.Wait(5s));
  EXPECT_EQ(playlist, callback.m_closed);
  EXPECT_FALSE(callback.m_stoppedBeforeEnd);
  EXPECT_EQ(playlist, callback.m_settingsFor);
}

// A DVD's title may open no subtitle of its own, so that of the video before it would stay open
TEST_F(TestVideoPlayer, ASubtitleIsClosedWhenAnotherItemOpensInPlace)
{
  CClosedFileCallback callback;
  CTestVideoPlayer player(callback);
  const CFileItem item{"/movies/Film/Film.mkv", false};
  player.SetItem(item);
  player.SetInputStream(std::make_shared<CTestDiscInputStream>(item, ""));
  player.SetCurrentSubtitle(3, STREAM_SOURCE_DEMUX_SUB);

  player.InvokeOpenFileInPlace(CFileItem{"dvd://%2fmovies%2fFilm%2f/title/04", false});

  ASSERT_TRUE(callback.m_closedEvent.Wait(5s));
  EXPECT_EQ(-1, player.GetCurrentSubtitleId());
}

// What a disc's menu would play isn't known, so no settings are kept for a disc closed in it
TEST_F(TestVideoPlayer, NoSettingsAreSavedForADiscClosedBeforeATitlePlayed)
{
  const std::string disc{"/movies/Film/Film.iso"};
  CClosedFileCallback callback;
  CTestVideoPlayer player(callback);
  CFileItem item{disc, false};
  item.SetDynPath(URIUtils::GetDiscMenuPath(disc));
  player.SetItem(item);
  player.SetInputStream(std::make_shared<CTestDiscInputStream>(item, ""));

  player.InvokeOpenFileInPlace(CFileItem{"/movies/Other/Other.mkv", false});

  ASSERT_TRUE(callback.m_closedEvent.Wait(5s));
  EXPECT_EQ("", callback.m_settingsFor);
}

// A playlist opened on its own, eg. a short extra, is what played, so it keeps its settings
TEST_F(TestVideoPlayer, AShortBlurayPlaylistOpenedOnItsOwnKeepsItsSettings)
{
  for (const std::string& path : {URIUtils::GetBlurayPlaylistPath("/movies/Film/Film.iso", 10),
                                  std::string{"/movies/Film/BDMV/PLAYLIST/00010.mpls"}})
  {
    SCOPED_TRACE(path);
    const CFileItem item{path, false};
    CTestPlayerCallback callback;
    CTestVideoPlayer player(callback);
    player.SetItem(item);
    player.SetInputStream(std::make_shared<CTestDiscInputStream>(item, ""));

    CFileItem closing{item};
    EXPECT_TRUE(player.InvokeUpdateClosingItem(closing));
  }
}

// A DVD's settings are always its own file's, whatever its menu played
TEST_F(TestVideoPlayer, ADvdClosedBeforeALongTitlePlayedKeepsItsSettings)
{
  const CFileItem item{"/movies/Film/VIDEO_TS/VIDEO_TS.IFO", false};
  CTestPlayerCallback callback;
  CTestVideoPlayer player(callback);
  player.SetItem(item);
  player.SetInputStream(std::make_shared<CTestDiscInputStream>(item, "", DVDSTREAM_TYPE_DVD));

  CFileItem closing{item};
  EXPECT_TRUE(player.InvokeUpdateClosingItem(closing));
}

namespace
{
//! A disc of half an hour, a length that only the input stream knows
class CTestTimedInputStream : public CTestInputStream, public CDVDInputStream::IDisplayTime
{
public:
  using CTestInputStream::CTestInputStream;
  CDVDInputStream::IDisplayTime* GetIDisplayTime() override { return this; }
  int GetTotalTime() override { return 1800000; }
  int GetTime() override { return 0; }
};

class CTestChapterDemux : public CTestDemux
{
public:
  explicit CTestChapterDemux(std::vector<std::chrono::milliseconds> chapters)
    : m_chapters(std::move(chapters))
  {
  }
  int GetChapterCount() override { return static_cast<int>(m_chapters.size()); }
  std::chrono::milliseconds GetChapterPos(int chapter) override { return m_chapters[chapter - 1]; }

private:
  std::vector<std::chrono::milliseconds> m_chapters;
};
} // namespace

// Such as an episode of several in a title, followed by the others
TEST_F(TestVideoPlayer, TheLastChapterOfADiscIsCutWithTheRestOfIt)
{
  struct Case
  {
    std::string cut;
    std::vector<std::chrono::milliseconds> chapters;
    int left;
  };
  const std::vector<Case> cases{
      {"600 1800 0\n", {0min, 10min, 20min}, 1},
      // Playback ends at a cut that stops just before the end
      {"600 1799.99 0\n", {0min, 10min, 20min}, 1},
      {"600 1799 0\n", {0min, 10min, 20min}, 2},
      // A chapter that starts where the disc ends holds nothing
      {"600 1800 0\n", {0min, 10min, 20min, 30min}, 1},
      {"600 1799.99 0\n", {0min, 10min, 20min, 30min}, 1},
      {"600 1200 0\n", {0min, 10min, 20min}, 2},
  };

  for (const auto& [cut, chapters, left] : cases)
  {
    SCOPED_TRACE(cut + std::to_string(chapters.size()));
    XFILE::CFile* cuts{XBMC_CREATETEMPFILE(".edl")};
    ASSERT_NE(nullptr, cuts);
    EXPECT_EQ(static_cast<ssize_t>(cut.size()), cuts->Write(cut.data(), cut.size()));
    cuts->Close();
    CFileItem item{URIUtils::GetBlurayPlaylistPath("/movies/Film/Film.iso", 800), false};
    item.SetProperty("edlpath", XBMC_TEMPFILEPATH(cuts));

    CTestPlayerCallback callback;
    CTestVideoPlayer player(callback);
    player.SetItem(item);
    player.SetInputStream(std::make_shared<CTestTimedInputStream>(DVDSTREAM_TYPE_FILE, item));
    player.SetDemuxer(std::make_unique<CTestChapterDemux>(chapters));
    ASSERT_TRUE(player.ReadEdits(item));
    player.InvokeUpdatePlayState();

    EXPECT_EQ(left, player.GetChapterCount());
    EXPECT_TRUE(XBMC_DELETETEMPFILE(cuts));
  }
}

namespace
{
//! A DVD's title opened on its own, which records the streams chosen and lacks one of its audio
class CTestDVDTitle : public CDVDInputStreamNavigator
{
public:
  explicit CTestDVDTitle(int missingAudio = -1)
    : CDVDInputStreamNavigator(nullptr, CFileItem{"dvd://%2fmovies%2fFilm%2f/title/04", false}),
      m_missingAudio(missingAudio)
  {
    m_title.emplace(OpenedTitle{.number = 4,
                                .follower = {1, {1}},
                                .titleSet = {},
                                .timeline = {XFILE::DVD::TitleSet{}, XFILE::DVD::Title{}}});
  }
  bool SetActiveAudioStream(int id) override
  {
    if (id == m_missingAudio)
      return false;
    m_audio = id;
    return true;
  }
  bool SetActiveSubtitleStream(int id) override
  {
    m_subtitle = id;
    return true;
  }
  void EnableSubtitleStream(bool enable) override { m_subtitleOn = enable; }

  int m_audio{-1};
  int m_subtitle{-1};
  std::optional<bool> m_subtitleOn;

private:
  int m_missingAudio;
};

class TestVideoPlayerDVDTitle : public TestVideoPlayer
{
protected:
  void SetUp() override
  {
    m_player.AddDVDStream(StreamType::AUDIO, "fr");
    m_player.AddDVDStream(StreamType::AUDIO, "en");
    m_player.AddDVDStream(StreamType::AUDIO, "en");
    m_player.AddDVDStream(StreamType::SUBTITLE, "fr");
    m_player.AddDVDStream(StreamType::SUBTITLE, "en");
  }
  void TearDown() override { SetLanguages("mediadefault", "forced_only"); }

  static void SetLanguages(const char* audio, const char* subtitle)
  {
    KODI::LANGUAGE::CLanguage::GetInstance().SetAudio(audio);
    KODI::LANGUAGE::CLanguage::GetInstance().SetSubtitle(subtitle);
  }
  void Open(const std::shared_ptr<CTestDVDTitle>& title)
  {
    m_player.SetInputStream(title);
    m_player.InvokeOpenDefaultStreams();
  }

  CTestPlayerCallback m_callback;
  CTestVideoPlayer m_player{m_callback};
};
} // namespace

TEST_F(TestVideoPlayerDVDTitle, StreamsAreChosenByTheLanguageSettings)
{
  SetLanguages("en", "fr");
  const auto title{std::make_shared<CTestDVDTitle>()};
  Open(title);

  EXPECT_EQ(1, title->m_audio);
  EXPECT_EQ(0, title->m_subtitle);
  EXPECT_EQ(true, title->m_subtitleOn);
}

// Subtitles show by default, which is for the settings to narrow
TEST_F(TestVideoPlayerDVDTitle, SubtitlesNotWantedAreHidden)
{
  for (const char* subtitle : {"forced_only", "none"})
  {
    SCOPED_TRACE(subtitle);
    SetLanguages("en", subtitle);
    const auto title{std::make_shared<CTestDVDTitle>()};
    Open(title);

    EXPECT_EQ(1, title->m_audio);
    EXPECT_EQ(false, title->m_subtitleOn);
  }
}

TEST_F(TestVideoPlayerDVDTitle, AForcedSubtitleIsShownWhenOnlyThoseAreWanted)
{
  m_player.AddDVDStream(StreamType::SUBTITLE, "en", FLAG_FORCED);
  SetLanguages("en", "forced_only");
  const auto title{std::make_shared<CTestDVDTitle>()};
  Open(title);

  EXPECT_EQ(2, title->m_subtitle);
  EXPECT_EQ(true, title->m_subtitleOn);
}

TEST_F(TestVideoPlayerDVDTitle, StreamsChosenBeforeAreKept)
{
  SetLanguages("en", "forced_only");
  CVideoSettings settings{m_player.GetVideoSettings()};
  settings.m_isDefaultVideoSettings = false;
  settings.m_AudioStream = 0;
  settings.m_SubtitleStream = 1;
  settings.m_SubtitleOn = true;
  m_player.SetVideoSettings(settings);
  const auto title{std::make_shared<CTestDVDTitle>()};
  Open(title);

  EXPECT_EQ(0, title->m_audio);
  EXPECT_EQ(1, title->m_subtitle);
  EXPECT_EQ(true, title->m_subtitleOn);
}

// A disc lists the streams of all the titles that share its files
TEST_F(TestVideoPlayerDVDTitle, AStreamTheTitleLacksIsPassedOver)
{
  SetLanguages("en", "none");
  const auto title{std::make_shared<CTestDVDTitle>(1)};
  Open(title);

  EXPECT_EQ(2, title->m_audio);
}

// The five minutes a title must last to be taken for the main one are for those a menu plays
TEST_F(TestVideoPlayerDVDTitle, AShortTitleKeepsWhereItWasLeft)
{
  const auto title{std::make_shared<CTestDVDTitle>()};
  m_player.SetInputStream(title);
  m_player.SetStateTime(50000.0, 90000.0);

  const std::string path{"dvd://%2fmovies%2fFilm%2f/title/04"};
  CFileItem closing{path, false};
  EXPECT_TRUE(m_player.InvokeUpdateClosingItem(closing));
  EXPECT_EQ(50000.0, m_player.GetStateTime());
  EXPECT_EQ(path, closing.GetDynPath());
}

// As for a Blu-ray, a trailer picked from a movie's disc doesn't make the movie watched. It is saved
// as the movie's file, so the movie plays it from then on.
TEST_F(TestVideoPlayerDVDTitle, AShortTitleOfAMovieIsNotItsMainTitle)
{
  const std::string path{"dvd://%2fmovies%2fFilm%2f/title/04"};
  CFileItem picked{"/movies/Film/VIDEO_TS/VIDEO_TS.IFO", false};
  picked.SetDynPath(path);
  picked.SetProperty(KODI::ITEM::PROPERTY::UNRESOLVED_PATH, picked.GetPath());
  CFileItem movie{path, false};
  movie.GetVideoInfoTag()->SetMediaType(KODI::MEDIA::TYPE::MOVIE);
  CFileItem episode{path, false};
  episode.GetVideoInfoTag()->SetMediaType(KODI::MEDIA::TYPE::EPISODE);

  constexpr double SHORT{90000.0};
  constexpr double LONG{5400000.0};
  const auto timeKept{[this](CFileItem item, double timeMax)
                      {
                        m_player.SetInputStream(std::make_shared<CTestDVDTitle>());
                        m_player.SetStateTime(timeMax, timeMax);
                        EXPECT_TRUE(m_player.InvokeUpdateClosingItem(item));
                        return m_player.GetStateTime();
                      }};
  EXPECT_EQ(0.0, timeKept(picked, SHORT));
  EXPECT_EQ(0.0, timeKept(movie, SHORT));
  EXPECT_EQ(SHORT, timeKept(episode, SHORT));
  EXPECT_EQ(LONG, timeKept(picked, LONG));
  EXPECT_EQ(LONG, timeKept(movie, LONG));
}

// A stack goes on to its next part, or is watched, once a part of it has ended
TEST_F(TestVideoPlayerDVDTitle, ATitleStoppedIsNotTakenForOneThatEnded)
{
  m_player.SetInputStream(std::make_shared<CTestDVDTitle>());
  m_player.SetStateTime(2000000.0, 5400000.0);
  const auto stoppedBeforeEnd{
      [this](bool closed)
      {
        CFileItem item{"dvd://%2fmovies%2fFilm%2f/title/04", false};
        EXPECT_TRUE(m_player.InvokeUpdateClosingItem(item, closed));
        return item.GetProperty(KODI::ITEM::PROPERTY::STOPPED_BEFORE_END).asBoolean(false);
      }};
  EXPECT_TRUE(stoppedBeforeEnd(true));
  EXPECT_FALSE(stoppedBeforeEnd(false));
}

namespace
{
class TestVideoPlayerDVDTitleSubtitleFile : public TestVideoPlayerDVDTitle
{
protected:
  void SetUp() override
  {
    m_file = XBMC_CREATETEMPFILE(".en.srt");
    ASSERT_NE(nullptr, m_file);
    const std::string text{"1\n00:00:01,000 --> 00:00:02,000\nText\n\n"};
    EXPECT_EQ(static_cast<ssize_t>(text.size()), m_file->Write(text.data(), text.size()));
    m_file->Close();
    // Found as the disc is opened, so before its streams are known
    m_index = m_player.InvokeAddSubtitleFile(XBMC_TEMPFILEPATH(m_file));
    TestVideoPlayerDVDTitle::SetUp();
  }
  void TearDown() override
  {
    TestVideoPlayerDVDTitle::TearDown();
    EXPECT_TRUE(XBMC_DELETETEMPFILE(m_file));
  }

  XFILE::CFile* m_file{nullptr};
  int m_index{-1};
};
} // namespace

TEST_F(TestVideoPlayerDVDTitleSubtitleFile, IsChosenBeforeTheDiscsOwn)
{
  SetLanguages("en", "en");
  const auto title{std::make_shared<CTestDVDTitle>()};
  Open(title);
  m_player.InvokeUpdateContent();

  EXPECT_EQ(m_index, m_player.GetSubtitle());
  EXPECT_EQ(-1, title->m_subtitle);
  EXPECT_EQ(true, title->m_subtitleOn);
  EXPECT_TRUE(m_player.GetSubtitleVisible());
}

// The disc's streams are reported at each seek, and one that has no subtitles has them hidden. One
// that has some may hide them as well.
TEST_F(TestVideoPlayerDVDTitleSubtitleFile, IsNotHiddenByTheDisc)
{
  SetLanguages("en", "en");
  const auto title{std::make_shared<CTestDVDTitle>()};
  Open(title);
  m_player.InvokeUpdateContent();

  for (const int stream : {-1, 0x80})
  {
    SCOPED_TRACE(stream);
    dvdnav_spu_stream_change_event_t hidden{};
    hidden.physical_wide = stream;
    m_player.OnDiscNavResult(&hidden, DVDNAV_SPU_STREAM_CHANGE);
    EXPECT_EQ(true, title->m_subtitleOn);
    EXPECT_TRUE(m_player.GetSubtitleVisible());
  }
}

TEST_F(TestVideoPlayerDVDTitle, TheDiscHidesItsOwnSubtitles)
{
  SetLanguages("en", "en");
  const auto title{std::make_shared<CTestDVDTitle>()};
  Open(title);
  ASSERT_EQ(true, title->m_subtitleOn);

  dvdnav_spu_stream_change_event_t hidden{};
  hidden.physical_wide = 0x80;
  m_player.OnDiscNavResult(&hidden, DVDNAV_SPU_STREAM_CHANGE);
  EXPECT_EQ(false, title->m_subtitleOn);
}

// Whereas a disc opened by its file keeps its state there
TEST(TestDVDPlayedThroughItsMenu, OneOpenedByItsUrlIsSavedAsTheTitlePlayed)
{
  const std::string disc{"dvd://%2fmovies%2fFilm%2f/"};
  const std::string file{"/movies/Film/VIDEO_TS/VIDEO_TS.IFO"};
  for (const auto& [opened, saved] : {std::pair{disc + "menu", disc + "title/03"}, {file, file}})
  {
    SCOPED_TRACE(opened);
    std::vector<CDVDInputStream::PlaylistInformation> played{
        {.playlist = 3, .duration = 90min, .watchedTime = 10min, .details = {}}};
    CFileItem item{opened, false};
    bool closed{true};
    EXPECT_EQ(CDVDInputStream::UpdateState::NONE,
              CDVDInputStream::UpdateItemFromPlaylistDetails(DVDSTREAM_TYPE_DVD, played, item,
                                                             600000.0, closed));
    EXPECT_EQ(saved, item.GetDynPath());
  }
}

namespace
{
SelectionStream CaptionSelection(int id)
{
  SelectionStream s;
  s.type = StreamType::SUBTITLE;
  s.source = STREAM_SOURCE_VIDEOMUX;
  s.id = id;
  return s;
}

CDemuxStreamSubtitle CaptionStream(int id)
{
  CDemuxStreamSubtitle stream;
  stream.uniqueId = id;
  return stream;
}
} // namespace

TEST(TestSelectionStreams, MatchesTheSameStreams)
{
  CSelectionStreams selection;
  selection.m_Streams = {CaptionSelection(0), CaptionSelection(1)};
  CDemuxStreamSubtitle cc0{CaptionStream(0)};
  CDemuxStreamSubtitle cc1{CaptionStream(1)};
  EXPECT_TRUE(selection.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX, {&cc1, &cc0}));
}

TEST(TestSelectionStreams, DoesNotMatchAStreamReplacedByAnother)
{
  CSelectionStreams selection;
  selection.m_Streams = {CaptionSelection(0)};
  CDemuxStreamSubtitle cc1{CaptionStream(1)};
  EXPECT_FALSE(selection.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX, {&cc1}));
}

TEST(TestSelectionStreams, DoesNotMatchAnotherNumberOfStreams)
{
  CSelectionStreams selection;
  selection.m_Streams = {CaptionSelection(0)};
  CDemuxStreamSubtitle cc0{CaptionStream(0)};
  CDemuxStreamSubtitle cc1{CaptionStream(1)};
  EXPECT_FALSE(selection.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX, {&cc0, &cc1}));
  EXPECT_FALSE(selection.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX, {}));
}

TEST(TestSelectionStreams, MatchesOnlyTheStreamsOfTheSource)
{
  CSelectionStreams selection;
  SelectionStream fileSubtitle{CaptionSelection(1)};
  fileSubtitle.source = STREAM_SOURCE_DEMUX;
  selection.m_Streams = {CaptionSelection(0), fileSubtitle};
  CDemuxStreamSubtitle cc1{CaptionStream(1)};
  EXPECT_FALSE(selection.Matches(StreamType::SUBTITLE, STREAM_SOURCE_VIDEOMUX, {&cc1}));
}

namespace
{
class CPlayerPropertiesAnnouncements : public ANNOUNCEMENT::CAnnouncementManager
{
public:
  std::optional<ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged> LastPropertiesChanged() const
  {
    std::optional<ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged> result;
    for (const ANNOUNCEMENT::Announcement& announcement : m_announcementQueue)
    {
      if (const auto* player{std::get_if<ANNOUNCEMENT::PlayerEvent>(&announcement)})
      {
        if (const auto* changed{
                std::get_if<ANNOUNCEMENT::EVENT::PLAYER::PropertiesChanged>(player)})
          result = *changed;
      }
    }
    return result;
  }
};
} // namespace

TEST_F(TestVideoPlayer, AnnouncedSubtitleUsesHearingImpairedFlag)
{
  auto announcements{std::make_shared<CPlayerPropertiesAnnouncements>()};
  CScopedAnnouncementManager scoped{announcements};
  CTestPlayerCallback callback;

  {
    CTestVideoPlayer player{callback};
    player.AddStream(StreamType::SUBTITLE, StreamFlags::FLAG_HEARING_IMPAIRED);
    player.SetSubtitle(0);
    const auto changed{announcements->LastPropertiesChanged()};
    ASSERT_TRUE(changed && changed->currentSubtitle);
    EXPECT_TRUE((*changed->currentSubtitle)["isimpaired"].asBoolean());
  }

  {
    CTestVideoPlayer player{callback};
    player.AddStream(StreamType::SUBTITLE, StreamFlags::FLAG_VISUAL_IMPAIRED);
    player.SetSubtitle(0);
    const auto changed{announcements->LastPropertiesChanged()};
    ASSERT_TRUE(changed && changed->currentSubtitle);
    EXPECT_FALSE((*changed->currentSubtitle)["isimpaired"].asBoolean());
  }
}

TEST_F(TestVideoPlayer, AnnouncedAudioUsesVisualImpairedFlag)
{
  auto announcements{std::make_shared<CPlayerPropertiesAnnouncements>()};
  CScopedAnnouncementManager scoped{announcements};
  CTestPlayerCallback callback;

  {
    CTestVideoPlayer player{callback};
    player.AddStream(StreamType::AUDIO, StreamFlags::FLAG_VISUAL_IMPAIRED);
    player.SetAudioStream(0);
    const auto changed{announcements->LastPropertiesChanged()};
    ASSERT_TRUE(changed && changed->currentAudioStream);
    EXPECT_TRUE((*changed->currentAudioStream)["isimpaired"].asBoolean());
  }

  {
    CTestVideoPlayer player{callback};
    player.AddStream(StreamType::AUDIO, StreamFlags::FLAG_HEARING_IMPAIRED);
    player.SetAudioStream(0);
    const auto changed{announcements->LastPropertiesChanged()};
    ASSERT_TRUE(changed && changed->currentAudioStream);
    EXPECT_FALSE((*changed->currentAudioStream)["isimpaired"].asBoolean());
  }
}
