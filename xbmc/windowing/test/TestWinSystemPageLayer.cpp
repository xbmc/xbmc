/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/test/TestGUIStubs.h"
#include "windowing/PageLayer.h"

#include <utility>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;

TEST(TestWinSystemPageLayer, TheBaseOffersNoPageLayer)
{
  KODI::GUILIB::TEST::CTestWinSystem winSystem;

  const PageLayerCaps caps = winSystem.GetPageLayerCaps();
  EXPECT_TRUE(caps.nativeViews.empty());
  EXPECT_TRUE(caps.buffers.empty());
  EXPECT_EQ(caps.topLayer, TopLayerKind::NONE);
  EXPECT_EQ(winSystem.CreatePageLayer({{}, {PageBufferKind::DMA_BUF}}), nullptr);
  EXPECT_EQ(winSystem.CreatePageLayer({NativeViewKind::NSVIEW, {}}), nullptr);
}

TEST(TestWinSystemPageLayer, TakesWhatItsCapsName)
{
  PageLayerCaps caps;
  caps.buffers = {PageBufferKind::DMA_BUF};
  caps.nativeViews = {NativeViewKind::ANDROID_VIEW};

  EXPECT_TRUE(caps.Takes({{}, {PageBufferKind::CPU, PageBufferKind::DMA_BUF}}));
  EXPECT_FALSE(caps.Takes({{}, {PageBufferKind::IOSURFACE}}));
  EXPECT_TRUE(caps.Takes({NativeViewKind::ANDROID_VIEW, {}}));
  EXPECT_FALSE(caps.Takes({NativeViewKind::NSVIEW, {PageBufferKind::DMA_BUF}}));
  EXPECT_FALSE(caps.Takes({}));
}

TEST(TestWinSystemPageLayer, ABufferReleasesOnce)
{
  int released = 0;
  {
    PageBuffer buffer;
    buffer.release = [&released] { ++released; };
    PageBuffer kept = std::move(buffer);
    EXPECT_EQ(released, 0);
    kept.Release();
    EXPECT_EQ(released, 1);
  }
  EXPECT_EQ(released, 1);

  PageBuffer replaced;
  replaced.release = [&released] { ++released; };
  replaced = PageBuffer();
  EXPECT_EQ(released, 2);
}
