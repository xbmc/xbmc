/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TestPageLayerHelpers.h"
#include "utils/Geometry.h"
#include "windowing/PageLayer.h"
#include "windowing/linux/PageLayerComposed.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::WINDOWING;
using namespace KODI::WINDOWING::LINUX;
using namespace KODI::WINDOWING::TEST;

namespace
{
class TestPageLayerComposed : public CTestPageLayer
{
protected:
  PageBuffer Picture(unsigned int name)
  {
    PageBuffer picture;
    picture.width = name;
    picture.height = name;
    picture.planeCount = 1;
    picture.release = [this, name] { m_released.push_back(name); };
    return picture;
  }

  //! One frame of the window manager while a media window is active; true if the GUI is dirty
  bool Frame()
  {
    CDirtyRegionList dirty;
    m_composition->Process(0, dirty);
    m_composition->Render();
    return !dirty.empty();
  }

  std::vector<unsigned int> m_released;
  std::shared_ptr<CPageComposition> m_composition{std::make_shared<CPageComposition>(
      [calls = m_calls] { return std::make_unique<CFakeDrawer>(calls); })};
};
} // unnamed namespace

TEST_F(TestPageLayerComposed, ShowsNothingOfAHiddenLayer)
{
  const std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  int frames = 0;
  layer->SetFrameCallback([&frames] { ++frames; });
  layer->SetBuffer(Picture(1));
  Frame();
  EXPECT_EQ(frames, 0);
  EXPECT_TRUE(m_calls->draws.empty());
  EXPECT_EQ(m_released, std::vector<unsigned int>{1});

  layer->SetVisible(true);
  layer->SetBuffer(Picture(2));
  Frame();
  EXPECT_EQ(frames, 1);
  EXPECT_EQ(m_calls->draws.size(), 1U);

  layer->SetVisible(false);
  Frame();
  EXPECT_EQ(frames, 1);
  EXPECT_EQ(m_calls->draws.size(), 1U);
  EXPECT_EQ(m_released, (std::vector<unsigned int>{1, 2}));
  EXPECT_EQ(m_calls->calls, (std::vector<std::string>{"set 2", "clear"}));
}

TEST_F(TestPageLayerComposed, KeepsAPictureUntilALaterOneWasDrawn)
{
  const std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  layer->SetVisible(true);
  layer->SetBuffer(Picture(1));
  Frame();
  EXPECT_TRUE(m_released.empty());

  layer->SetBuffer(Picture(2));
  EXPECT_TRUE(m_released.empty());
  Frame();
  EXPECT_EQ(m_released, std::vector<unsigned int>{1});

  // a picture replaced before it was drawn goes back at once
  layer->SetBuffer(Picture(3));
  layer->SetBuffer(Picture(4));
  EXPECT_EQ(m_released, (std::vector<unsigned int>{1, 3}));
  Frame();
  EXPECT_EQ(m_released, (std::vector<unsigned int>{1, 3, 2}));
  EXPECT_EQ(m_calls->draws.size(), 3U);
}

TEST_F(TestPageLayerComposed, TellsItsEngineOfEveryFrameItIsShownIn)
{
  const std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  int frames = 0;
  layer->SetFrameCallback([&frames] { ++frames; });
  layer->SetVisible(true);
  Frame();
  Frame();
  Frame();
  EXPECT_EQ(frames, 3);
  EXPECT_TRUE(m_calls->draws.empty());
}

TEST_F(TestPageLayerComposed, DoesNotProcessForAVideoControl)
{
  const std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  int frames = 0;
  layer->SetFrameCallback([&frames] { ++frames; });
  layer->SetVisible(true);

  m_composition->ProcessVideoControl(0);

  EXPECT_EQ(frames, 0);
  EXPECT_TRUE(m_calls->draws.empty());
}

TEST_F(TestPageLayerComposed, DrawsThePageAtItsDestination)
{
  const CRect pillarbox(240.0f, 0.0f, 1680.0f, 1080.0f);
  const CRect screen(0.0f, 0.0f, 1920.0f, 1080.0f);
  const std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  layer->SetVisible(true);
  layer->SetDestination(pillarbox);
  layer->SetBuffer(Picture(1));
  EXPECT_TRUE(Frame());
  EXPECT_FALSE(Frame());

  layer->SetDestination(screen);
  EXPECT_TRUE(Frame());
  EXPECT_EQ(m_calls->draws, (std::vector<CRect>{pillarbox, pillarbox, screen}));
}

TEST_F(TestPageLayerComposed, GivesBackWhatALayerThatWentHeld)
{
  std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  int frames = 0;
  layer->SetFrameCallback([&frames] { ++frames; });
  layer->SetVisible(true);
  layer->SetBuffer(Picture(1));
  Frame();
  layer->SetBuffer(Picture(2));

  layer.reset();
  EXPECT_EQ(m_released, std::vector<unsigned int>{2});
  Frame();
  EXPECT_EQ(m_released, (std::vector<unsigned int>{2, 1}));
  EXPECT_EQ(frames, 1);
  EXPECT_EQ(m_calls->calls, (std::vector<std::string>{"set 1", "clear"}));
}

TEST_F(TestPageLayerComposed, DrawsNoPictureTheDrawerCannotTake)
{
  const std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  layer->SetVisible(true);
  layer->SetBuffer(Picture(1));
  Frame();
  layer->SetBuffer(Picture(0));
  Frame();
  EXPECT_EQ(m_released, (std::vector<unsigned int>{1, 0}));
}

// a display plane of the GUI shows the composed page also in frames the GUI did not render
TEST_F(TestPageLayerComposed, IsVisibleWhileALayerIsShown)
{
  EXPECT_FALSE(m_composition->IsVisible());
  std::shared_ptr<IPageLayer> layer = m_composition->CreateLayer();
  EXPECT_FALSE(m_composition->IsVisible());

  layer->SetVisible(true);
  EXPECT_TRUE(m_composition->IsVisible());
  layer->SetBuffer(Picture(1));
  Frame();
  EXPECT_FALSE(Frame());
  EXPECT_TRUE(m_composition->IsVisible());

  layer->SetVisible(false);
  EXPECT_FALSE(m_composition->IsVisible());
  layer->SetVisible(true);
  layer.reset();
  EXPECT_FALSE(m_composition->IsVisible());
}

TEST_F(TestPageLayerComposed, TheWindowSystemsLayersTakeDmaBufBuffersAndComposeThem)
{
  CComposedPageLayers layers([] { return std::unique_ptr<KODI::RENDERING::IPageDrawer>(); });
  const PageLayerCaps caps = layers.GetCaps();
  EXPECT_EQ(caps.buffers, std::vector<PageBufferKind>{PageBufferKind::DMA_BUF});
  EXPECT_TRUE(caps.nativeViews.empty());
  EXPECT_FALSE(caps.planes);
  EXPECT_FALSE(caps.pageVideoOnVideoLayer);
  EXPECT_EQ(caps.topLayer, TopLayerKind::NONE);

  EXPECT_EQ(layers.Create({NativeViewKind::NSVIEW, {}}), nullptr);
  EXPECT_NE(layers.Create({{}, {PageBufferKind::DMA_BUF}}), nullptr);
}
