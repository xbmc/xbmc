/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "peripherals/devices/PeripheralCecPlayback.h"
#include "web/test/FakeWebBackend.h"

#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace PERIPHERALS;
using KODI::WEB::CFakeWebBackend;
using KODI::WEB::WebMediaState;

namespace
{
constexpr KODI::WEB::WebViewId VIEW = 1;
constexpr WebMediaState PLAYING{true, true, true};
constexpr WebMediaState PAUSED{true, true, false};

CecPageRequest Deactivate(CecPageLatch& latch, const WebMediaState& page, CFakeWebBackend& engine)
{
  const CecPageRequest request = PageRequestOnSourceActivated(latch, false, page);
  if (request == CecPageRequest::PAUSE)
    PageRequestAnswered(latch, engine.SetViewMediaPaused(VIEW, true));
  return request;
}
} // unnamed namespace

TEST(TestPeripheralCecPlayback, AWebAppPlaysForStandbyWhileItsPagePlays)
{
  EXPECT_TRUE(PlaysForStandby(WebMediaState{false, true, true}, false, true));
  EXPECT_TRUE(PlaysForStandby(WebMediaState{true, false, true}, false, true));
  EXPECT_FALSE(PlaysForStandby(WebMediaState{true, true, false}, false, true));
  EXPECT_FALSE(PlaysForStandby(WebMediaState{}, false, true));
}

TEST(TestPeripheralCecPlayback, AnyOtherPlayerPlaysForStandbyWhileItPlaysUnpaused)
{
  EXPECT_TRUE(PlaysForStandby(std::nullopt, true, false));
  EXPECT_FALSE(PlaysForStandby(std::nullopt, true, true));
  EXPECT_FALSE(PlaysForStandby(std::nullopt, false, false));
}

TEST(TestPeripheralCecPlayback, ResumesAPageTheEnginePausedOnRequest)
{
  CFakeWebBackend engine;
  engine.m_pausesMedia = true;
  CecPageLatch latch;

  EXPECT_EQ(CecPageRequest::PAUSE, Deactivate(latch, PLAYING, engine));
  EXPECT_EQ((CecPageLatch{true, false}), latch);

  PageMediaChanged(latch, PAUSED);
  EXPECT_EQ((CecPageLatch{false, true}), latch);

  EXPECT_EQ(CecPageRequest::RESUME, PageRequestOnSourceActivated(latch, true, PAUSED));
  EXPECT_EQ(CecPageLatch{}, latch);
  const std::vector<std::pair<KODI::WEB::WebViewId, bool>> requests = {{VIEW, true}};
  EXPECT_EQ(requests, engine.m_mediaPauses);
}

TEST(TestPeripheralCecPlayback, LatchesNothingForAnEngineThatCannotPause)
{
  CFakeWebBackend engine;
  CecPageLatch latch;

  EXPECT_EQ(CecPageRequest::PAUSE, Deactivate(latch, PLAYING, engine));
  EXPECT_EQ(CecPageLatch{}, latch);

  PageMediaChanged(latch, PAUSED);
  EXPECT_EQ(CecPageLatch{}, latch);
  EXPECT_EQ(CecPageRequest::NONE, PageRequestOnSourceActivated(latch, true, PAUSED));
}

TEST(TestPeripheralCecPlayback, LatchesOnlyThePausesThatFollowTheRequest)
{
  CFakeWebBackend engine;
  engine.m_pausesMedia = true;
  CecPageLatch latch;

  EXPECT_EQ(CecPageRequest::NONE, Deactivate(latch, PAUSED, engine));
  EXPECT_EQ(CecPageLatch{}, latch);
  EXPECT_EQ(CecPageRequest::NONE, PageRequestOnSourceActivated(latch, true, PAUSED));

  Deactivate(latch, PLAYING, engine);
  EXPECT_EQ(CecPageRequest::NONE, PageRequestOnSourceActivated(latch, true, PLAYING));
  EXPECT_EQ(CecPageLatch{}, latch);
  PageMediaChanged(latch, PAUSED);
  EXPECT_EQ(CecPageLatch{}, latch);
}

TEST(TestPeripheralCecPlayback, LeavesAPageResumedSinceThePauseAlone)
{
  CFakeWebBackend engine;
  engine.m_pausesMedia = true;
  CecPageLatch latch;

  Deactivate(latch, PLAYING, engine);
  PageMediaChanged(latch, PAUSED);
  PageMediaChanged(latch, PLAYING);
  PageMediaChanged(latch, PAUSED);
  EXPECT_EQ(CecPageRequest::NONE, PageRequestOnSourceActivated(latch, true, PAUSED));
}
