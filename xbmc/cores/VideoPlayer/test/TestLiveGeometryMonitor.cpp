/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationContentGeometry.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDMessage.h"
#include "cores/VideoPlayer/DVDMessageQueue.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/LiveGeometryMonitor.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "test/TestUtils.h"

#include <algorithm>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{

/*!
 * \brief A picture whose planes are ordinary memory, which is what the monitor reads.
 *
 * The decoder path this stands in for is the only one live detection reads directly; a
 * hardware buffer with no planes takes the reduction path instead, which needs a device.
 */
class CTestVideoBuffer : public CVideoBuffer
{
public:
  CTestVideoBuffer(unsigned int width, unsigned int height) : CVideoBuffer(0), m_width(width)
  {
    m_pixFormat = AV_PIX_FMT_YUV420P;
    m_y.assign(static_cast<size_t>(width) * height, 16);
    m_u.assign(static_cast<size_t>(width / 2) * (height / 2), 128);
    m_v.assign(static_cast<size_t>(width / 2) * (height / 2), 128);
  }

  void GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES]) override
  {
    planes[0] = m_y.data();
    planes[1] = m_u.data();
    planes[2] = m_v.data();
  }

  void GetStrides(int (&strides)[YuvImage::MAX_PLANES]) override
  {
    strides[0] = static_cast<int>(m_width);
    strides[1] = static_cast<int>(m_width / 2);
    strides[2] = static_cast<int>(m_width / 2);
  }

  //! \brief Fill rows [y0, y1) of columns [x0, x1) with picture: mid grey, textured enough
  //! that the detector reads range in it rather than another bar.
  void Picture(unsigned int x0, unsigned int y0, unsigned int x1, unsigned int y1)
  {
    for (unsigned int y = y0; y < y1; ++y)
    {
      for (unsigned int x = x0; x < x1; ++x)
        m_y[static_cast<size_t>(y) * m_width + x] = static_cast<uint8_t>(60 + ((x + y * 7) % 160));
    }
  }

private:
  unsigned int m_width;
  std::vector<uint8_t> m_y;
  std::vector<uint8_t> m_u;
  std::vector<uint8_t> m_v;
};

/*!
 * \brief Describe \p picture as \p stereoMode carrying \p buffer, displayed at \p displayWidth
 *        by \p displayHeight.
 *
 * Filled in place because a VideoPicture cannot be copied - it owns a reference to its buffer,
 * and handing one out by value would release the buffer twice.
 */
void Describe(VideoPicture& picture,
              CTestVideoBuffer& buffer,
              unsigned int width,
              unsigned int height,
              const std::string& stereoMode,
              unsigned int displayWidth,
              unsigned int displayHeight)
{
  picture.iWidth = width;
  picture.iHeight = height;
  picture.iDisplayWidth = displayWidth;
  picture.iDisplayHeight = displayHeight;
  picture.stereoMode = stereoMode;
  picture.pixelFormat = AV_PIX_FMT_YUV420P;
  picture.color_range = 0;
  picture.colorBits = 8;

  // Held rather than owned: ~VideoPicture releases it, and a buffer with no pool is content to
  // be released as often as it is acquired.
  buffer.Acquire();
  picture.videoBuffer = &buffer;
}

class TestLiveGeometryMonitor : public ::testing::Test
{
protected:
  void SetUp() override
  {
    CServiceBroker::GetDataCacheCore().GetPlayTimes(m_startWas, m_currentWas, m_minWas, m_maxWas);

    m_queue.Init();
    m_processInfo.reset(CProcessInfo::CreateInstance());
    m_monitor = std::make_unique<CLiveGeometryMonitor>(m_queue, *m_processInfo);
  }

  void TearDown() override
  {
    CServiceBroker::GetDataCacheCore().SetPlayTimes(m_startWas, m_currentWas, m_minWas, m_maxWas);
  }

  //! \brief Turn live detection off the way a viewer does, before the stream is opened - the
  //! settings are re-read on a cadence, and opening a stream is what forces the first read.
  void TurnLiveDetectionOff()
  {
    ASSERT_TRUE(CServiceBroker::GetSettingsComponent()->GetSettings()->SetBool(
        CSettings::SETTING_VIDEOSCREEN_LIVECONTENTGEOMETRY, false));
  }

  void OpenStream() { m_monitor->OnStreamOpened(); }

  //! \brief The suite's standard frame: a mono 1080p picture letterboxed to its 2.35 body.
  //! Owned by the fixture, because a VideoPicture cannot be copied out.
  VideoPicture& LetterboxedMono()
  {
    m_frameBuffer.Picture(0, 132, 1920, 948);
    Describe(m_framePicture, m_frameBuffer, 1920, 1080, "mono", 1920, 1080);
    return m_framePicture;
  }

  CRectInt Feed(const VideoPicture& picture)
  {
    CDVDStreamInfo hints;
    return m_monitor->OnPicture(picture, hints, DVD_PLAYSPEED_NORMAL);
  }

  //! \brief Everything the monitor has posted since this was last called, in order. Draining,
  //! so a test that reads the queue between two frames sees only what the second one sent.
  std::vector<LiveGeometryUpdate> Drain()
  {
    std::vector<LiveGeometryUpdate> updates;
    std::shared_ptr<CDVDMsg> message;
    while (m_queue.Get(message, std::chrono::milliseconds(0)) == MSGQ_OK)
    {
      if (message->IsType(CDVDMsg::PLAYER_CONTENT_GEOMETRY))
        updates.push_back(
            std::static_pointer_cast<CDVDMsgType<LiveGeometryUpdate>>(message)->m_value);
    }
    return updates;
  }

  //! \brief The last shape the monitor posted, ignoring the withdrawals a stream change sends.
  std::optional<LiveGeometryUpdate> LastPosted()
  {
    std::optional<LiveGeometryUpdate> last;
    for (const LiveGeometryUpdate& update : Drain())
    {
      if (!update.clear)
        last = update;
    }
    return last;
  }

  const CScopedSetting m_extract{CSettings::SETTING_VIDEOSCREEN_EXTRACTCONTENTGEOMETRY, true};
  const CScopedSetting m_live{CSettings::SETTING_VIDEOSCREEN_LIVECONTENTGEOMETRY, true};

  CDVDMessageQueue m_queue{"test"};
  std::unique_ptr<CProcessInfo> m_processInfo;
  std::unique_ptr<CLiveGeometryMonitor> m_monitor;

  //! \brief The buffer before the picture, so the picture releases its hold first.
  CTestVideoBuffer m_frameBuffer{1920, 1080};
  VideoPicture m_framePicture;

  // The data cache is the suite's, not this fixture's, and the playhead is read from it.
  time_t m_startWas{0};
  int64_t m_currentWas{0};
  int64_t m_minWas{0};
  int64_t m_maxWas{0};
};

//! \brief The ratio a served rectangle names, which is what the room is driven from - the
//! rectangle is in coded pixels and those are not square on a packed stereoscopic frame.
float DisplayRatio(const CRectInt& rect, float par)
{
  return rect.Height() > 0 ? static_cast<float>(rect.Width()) * par / rect.Height() : 0.0f;
}

} // namespace

//! Zoom is offered on this, so it holds whether or not live detection is on.
TEST_F(TestLiveGeometryMonitor, SaysWhetherThePicturesCanBeRead)
{
  class COpaqueBuffer : public CVideoBuffer
  {
  public:
    explicit COpaqueBuffer(bool reduces) : CVideoBuffer(0), m_reduces(reduces)
    {
      m_pixFormat = AV_PIX_FMT_MEDIACODEC;
    }
    bool CanReduceForAnalysis() const override { return m_reduces; }

  private:
    bool m_reduces;
  };

  TurnLiveDetectionOff();
  OpenStream();
  EXPECT_TRUE(m_processInfo->IsVideoReadable()) << "nothing is known yet";

  Feed(LetterboxedMono());
  EXPECT_TRUE(m_processInfo->IsVideoReadable()) << "a software picture";

  for (const bool reduces : {false, true})
  {
    COpaqueBuffer buffer{reduces};
    VideoPicture picture;
    picture.iWidth = 1920;
    picture.iHeight = 1080;
    buffer.Acquire();
    picture.videoBuffer = &buffer;
    Feed(picture);
    EXPECT_EQ(reduces, m_processInfo->IsVideoReadable());
  }
}

//! A device that refuses the reduction leaves the pictures unread, whatever the buffer offers.
TEST_F(TestLiveGeometryMonitor, SaysThePicturesCannotBeReadOnceTheReductionFails)
{
  class CRefusingBuffer : public CVideoBuffer
  {
  public:
    CRefusingBuffer() : CVideoBuffer(0) { m_pixFormat = AV_PIX_FMT_D3D11VA_VLD; }
    bool CanReduceForAnalysis() const override { return true; }
  };

  CRefusingBuffer buffer;
  VideoPicture picture;
  picture.iWidth = 1920;
  picture.iHeight = 1080;
  buffer.Acquire();
  picture.videoBuffer = &buffer;

  OpenStream();
  Feed(picture);
  Feed(picture);
  EXPECT_FALSE(m_processInfo->IsVideoReadable());

  OpenStream();
  EXPECT_TRUE(m_processInfo->IsVideoReadable()) << "a new stream is judged afresh";
}

//! The baseline, and the proof that the harness reads a frame at all: a plainly letterboxed
//! 16:9 frame with square pixels is served as the scope shape it is.
TEST_F(TestLiveGeometryMonitor, ALetterboxedFrameIsServedAsItsRatio)
{
  VideoPicture& picture = LetterboxedMono();

  OpenStream();
  const CRectInt inForce = Feed(picture);

  const std::optional<LiveGeometryUpdate> posted = LastPosted();
  ASSERT_TRUE(posted.has_value()) << "nothing was served for a frame that plainly has bars";
  EXPECT_EQ(posted->rect, inForce) << "the picture was stamped with something else";
  EXPECT_EQ(1920, posted->rect.Width());
  EXPECT_NEAR(2.35f, DisplayRatio(posted->rect, 1.0f), 0.01f);
}

/*!
 * On a half side-by-side frame the region measured is one 960-wide view, displayed at the whole
 * frame's 16:9, so its pixels are twice as wide and a 960x816 picture in it is 2.35, not 1.18.
 */
TEST_F(TestLiveGeometryMonitor, AHalfSideBySideViewIsReadAtItsOwnPixelAspect)
{
  CTestVideoBuffer buffer(1920, 1080);
  buffer.Picture(0, 132, 960, 948); // left view
  buffer.Picture(960, 132, 1920, 948); // right view

  VideoPicture picture;
  Describe(picture, buffer, 1920, 1080, "left_right", 1920, 1080);

  OpenStream();
  const CRectInt inForce = Feed(picture);

  const std::optional<LiveGeometryUpdate> posted = LastPosted();
  ASSERT_TRUE(posted.has_value()) << "nothing was served for one view of a packed frame";
  EXPECT_EQ(posted->rect, inForce);
  EXPECT_EQ(960, posted->rect.Width()) << "the packing was measured rather than the view";
  EXPECT_NEAR(2.35f, DisplayRatio(posted->rect, 2.0f), 0.01f)
      << "the view was read at the packing's pixel aspect";
}

//! Trick play scrubs across the timeline, and the shape must not chase it.
TEST_F(TestLiveGeometryMonitor, NothingIsReadDuringTrickPlay)
{
  VideoPicture& picture = LetterboxedMono();

  OpenStream();

  CDVDStreamInfo hints;
  EXPECT_TRUE(m_monitor->OnPicture(picture, hints, DVD_PLAYSPEED_NORMAL * 4).IsEmpty());
  EXPECT_FALSE(LastPosted().has_value());
}

TEST_F(TestLiveGeometryMonitor, PlaybackWithAChangedTempoIsRead)
{
  VideoPicture& picture = LetterboxedMono();

  OpenStream();

  CDVDStreamInfo hints;
  EXPECT_FALSE(m_monitor->OnPicture(picture, hints, DVD_PLAYSPEED_NORMAL * 11 / 10).IsEmpty());
  EXPECT_TRUE(LastPosted().has_value());
}

TEST_F(TestLiveGeometryMonitor, APictureShownWhilePausedIsRead)
{
  VideoPicture& picture = LetterboxedMono();

  OpenStream();

  CDVDStreamInfo hints;
  EXPECT_FALSE(m_monitor->OnPicture(picture, hints, DVD_PLAYSPEED_PAUSE).IsEmpty());
  EXPECT_TRUE(LastPosted().has_value());
}

//! The stream permits reading and the viewer has said not to. Distinct from the hint above:
//! that one is a property of the item, this one is the setting behind the whole feature, and
//! it is read on a cadence rather than at the call - so what is being pinned is that opening a
//! stream forces the read rather than inheriting whatever the last title left behind.
TEST_F(TestLiveGeometryMonitor, NothingIsReadWhileTheViewerHasLiveDetectionOff)
{
  VideoPicture& picture = LetterboxedMono();

  TurnLiveDetectionOff();
  OpenStream();

  EXPECT_TRUE(Feed(picture).IsEmpty());
  EXPECT_FALSE(LastPosted().has_value());
}

//! A ratio declared by hand outranks every measurement, so a reading could not change what is
//! served - and taking one anyway spends a frame access on a value nothing will look at.
TEST_F(TestLiveGeometryMonitor, NothingIsReadWhileADeclaredRatioPinsTheShape)
{
  VideoPicture& picture = LetterboxedMono();

  CVideoSettings settings;
  settings.m_declaredAspect = 2.35f;
  m_processInfo->SetVideoSettings(settings);

  OpenStream();

  EXPECT_TRUE(Feed(picture).IsEmpty());
  EXPECT_FALSE(LastPosted().has_value());
}

//! A shape once served is stamped onto every picture that follows it, including the ones no
//! reading was taken from - that is what carries it to the renderer.
TEST_F(TestLiveGeometryMonitor, TheShapeInForceIsStampedOnEveryPicture)
{
  VideoPicture& picture = LetterboxedMono();

  OpenStream();
  const CRectInt served = Feed(picture);
  ASSERT_FALSE(served.IsEmpty());

  CDVDStreamInfo hints;
  EXPECT_EQ(served, m_monitor->OnPicture(picture, hints, DVD_PLAYSPEED_NORMAL * 4))
      << "a picture read from nothing still carries what is in force";
}

/*!
 * A shape is measured against the frame it was found in, so when the frame changes underneath
 * it - a resolution switch, or a stereoscopic stream changing packing - what was served stops
 * describing anything. It has to be withdrawn rather than left standing until a new reading
 * happens to replace it, because in between it is driving the room to the old stream's shape.
 */
TEST_F(TestLiveGeometryMonitor, AResolutionChangeWithdrawsWhatTheOldStreamServed)
{
  CTestVideoBuffer wide(1920, 1080);
  wide.Picture(0, 132, 1920, 948);

  VideoPicture first;
  Describe(first, wide, 1920, 1080, "mono", 1920, 1080);

  OpenStream();
  ASSERT_FALSE(Feed(first).IsEmpty()) << "nothing was served to withdraw";
  Drain();

  CTestVideoBuffer narrow(1280, 720);
  narrow.Picture(0, 88, 1280, 632);

  VideoPicture second;
  Describe(second, narrow, 1280, 720, "mono", 1280, 720);

  Feed(second);

  const std::vector<LiveGeometryUpdate> updates = Drain();
  EXPECT_TRUE(std::any_of(updates.begin(), updates.end(),
                          [](const LiveGeometryUpdate& update) { return update.clear; }))
      << "the old stream's shape was left standing over the new one";
}

/*!
 * An SD broadcast switches between 16:9 and 4:3 at the same 720x576 coded size, so only the
 * display aspect says the pixels changed shape. A 2.40 picture in the 4:3 frame is 720x320; read
 * at the 16:9 frame's pixel aspect it would be 3.20, which no real ratio is.
 */
TEST_F(TestLiveGeometryMonitor, ADisplayAspectChangeAtTheSameSizeReadsTheNewPixelAspect)
{
  CTestVideoBuffer wide(720, 576);
  wide.Picture(0, 0, 720, 576);

  VideoPicture first;
  Describe(first, wide, 720, 576, "mono", 1024, 576);

  OpenStream();
  ASSERT_FALSE(Feed(first).IsEmpty()) << "nothing was served for the 16:9 frame";
  Drain();

  CTestVideoBuffer narrow(720, 576);
  narrow.Picture(0, 128, 720, 448);

  VideoPicture second;
  Describe(second, narrow, 720, 576, "mono", 768, 576);

  Feed(second);

  const std::optional<LiveGeometryUpdate> posted = LastPosted();
  ASSERT_TRUE(posted.has_value()) << "the 4:3 frame was read at the 16:9 frame's pixel aspect";
  EXPECT_EQ(720, posted->rect.Width());
  EXPECT_NEAR(2.40f, DisplayRatio(posted->rect, 768.0f / 720.0f), 0.01f);
}

/*!
 * 1920x810 is 2.3704, within tolerance of 2.35 and 2.40 both, and the shape the room rests at
 * settles which. A raster stated for the playback is that shape for as long as it stands.
 */
TEST_F(TestLiveGeometryMonitor, AnAmbiguousReadingResolvesTowardAStatedRaster)
{
  CTestVideoBuffer buffer(1920, 1080);
  buffer.Picture(0, 135, 1920, 945);

  VideoPicture picture;
  Describe(picture, buffer, 1920, 1080, "mono", 1920, 1080);

  OpenStream();
  Feed(picture);

  std::optional<LiveGeometryUpdate> posted = LastPosted();
  ASSERT_TRUE(posted.has_value());
  EXPECT_NEAR(2.35f, DisplayRatio(posted->rect, 1.0f), 0.01f);

  const auto geometry =
      CServiceBroker::GetAppComponents().GetComponent<CApplicationContentGeometry>();
  KODI::VIDEO::GEOMETRY::GeometryOverrides stated;
  stated.rasterAspect = 2.40f;
  geometry->SetOverrides(stated);

  OpenStream();
  Feed(picture);
  geometry->Clear();

  posted = LastPosted();
  ASSERT_TRUE(posted.has_value());
  EXPECT_NEAR(2.40f, DisplayRatio(posted->rect, 1.0f), 0.01f);
}
