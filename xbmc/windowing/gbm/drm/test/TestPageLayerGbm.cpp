/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/gbm/PageLayerGbm.h"
#include "windowing/test/TestPageLayerHelpers.h"

#include <memory>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::GBM;
using namespace KODI::WINDOWING::TEST;

namespace
{
class TestPageLayerGbm : public CTestPageLayer
{
};
} // unnamed namespace

TEST_F(TestPageLayerGbm, WithoutPagePlaneDoesNotProcessForAVideoControl)
{
  const auto layers = std::make_shared<CPageLayersGbm>(
      nullptr, [calls = m_calls] { return std::make_unique<CFakeDrawer>(calls); },
      PageAllocation{});
  const std::shared_ptr<IPageLayer> layer = layers->Create({{}, {PageBufferKind::DMA_BUF}});
  ASSERT_NE(layer, nullptr);
  int frames = 0;
  layer->SetVisible(true);
  layer->SetFrameCallback([&frames] { ++frames; });

  layers->ProcessVideoControl(0);

  EXPECT_EQ(frames, 0);
  EXPECT_TRUE(m_calls->draws.empty());
}
