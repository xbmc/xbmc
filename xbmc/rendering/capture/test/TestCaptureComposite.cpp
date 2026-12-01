/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "rendering/capture/CaptureComposite.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureTypes.h"

#include <array>
#include <cstring>
#include <memory>

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <gtest/gtest.h>

using namespace KODI::RENDERING::CAPTURE;

namespace
{

using Pixel = std::array<uint8_t, 4>;

// an 8-bit BGRA capture filled with one pixel value
CaptureResult MakeFilled(unsigned int width, unsigned int height, const Pixel& pixel)
{
  auto pixels = std::make_unique<uint8_t[]>(static_cast<size_t>(width) * height * 4);
  for (size_t i = 0; i < static_cast<size_t>(width) * height; i++)
    std::memcpy(pixels.get() + i * 4, pixel.data(), 4);

  CaptureResult result;
  result.width = width;
  result.height = height;
  result.stride = static_cast<int>(width * 4);
  result.format = AV_PIX_FMT_BGRA;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels));
  result.color.primaries = AVCOL_PRI_BT709;
  result.color.transfer = AVCOL_TRC_IEC61966_2_1;
  result.color.range = AVCOL_RANGE_JPEG;
  return result;
}

Pixel At(const CaptureResult& result, unsigned int x, unsigned int y)
{
  CScopedCapturePixels lock(*result.pixels);
  Pixel pixel;
  std::memcpy(pixel.data(), lock.data() + (static_cast<size_t>(y) * result.width + x) * 4, 4);
  return pixel;
}

} // namespace

TEST(TestCaptureComposite, TransparentGuiShowsLayerOverBlack)
{
  CaptureResult result = MakeFilled(4, 4, {0, 0, 0, 0});
  ASSERT_TRUE(CaptureComposite(result, {{MakeFilled(2, 2, {10, 20, 30, 255}), 1, 1}}));

  ASSERT_TRUE(result.pixels);
  EXPECT_EQ(result.format, AV_PIX_FMT_BGRA);
  EXPECT_EQ(result.stride, 16);
  EXPECT_EQ(result.content, CaptureContent::COMPOSITE);
  EXPECT_EQ(At(result, 0, 0), (Pixel{0, 0, 0, 255}));
  EXPECT_EQ(At(result, 1, 1), (Pixel{10, 20, 30, 255}));
  EXPECT_EQ(At(result, 2, 2), (Pixel{10, 20, 30, 255}));
  EXPECT_EQ(At(result, 3, 3), (Pixel{0, 0, 0, 255}));
}

TEST(TestCaptureComposite, PremultipliedGuiOverLayer)
{
  // half-covered GUI pixel: 100 premultiplied over a layer value of 200
  CaptureResult result = MakeFilled(2, 1, {100, 100, 100, 128});
  ASSERT_TRUE(CaptureComposite(result, {{MakeFilled(1, 1, {200, 200, 200, 255}), 0, 0}}));

  EXPECT_EQ(At(result, 0, 0), (Pixel{200, 200, 200, 255}));
  EXPECT_EQ(At(result, 1, 0), (Pixel{100, 100, 100, 255}));
}

TEST(TestCaptureComposite, LayersBlendBottomFirst)
{
  CaptureResult result = MakeFilled(1, 1, {0, 0, 0, 0});
  ASSERT_TRUE(CaptureComposite(result, {{MakeFilled(1, 1, {200, 0, 0, 255}), 0, 0},
                                        {MakeFilled(1, 1, {0, 50, 0, 128}), 0, 0}}));

  EXPECT_EQ(At(result, 0, 0), (Pixel{100, 50, 0, 255}));
}

TEST(TestCaptureComposite, LayerClippedAtEdges)
{
  CaptureResult result = MakeFilled(2, 2, {0, 0, 0, 0});
  ASSERT_TRUE(CaptureComposite(result, {{MakeFilled(2, 2, {1, 2, 3, 255}), -1, 1}}));

  EXPECT_EQ(At(result, 0, 0), (Pixel{0, 0, 0, 255}));
  EXPECT_EQ(At(result, 0, 1), (Pixel{1, 2, 3, 255}));
  EXPECT_EQ(At(result, 1, 1), (Pixel{0, 0, 0, 255}));
}

TEST(TestCaptureComposite, ScaleRectToCaptureSize)
{
  const CaptureResult capture = MakeFilled(960, 540, {0, 0, 0, 0});
  const CRectGen<int> area =
      CaptureScaleRect(capture, {-10.0f, 100.0f, 1930.0f, 980.0f}, 1920, 1080);

  EXPECT_EQ(area.x1, -5);
  EXPECT_EQ(area.y1, 50);
  EXPECT_EQ(area.x2, 965);
  EXPECT_EQ(area.y2, 490);
}

TEST(TestCaptureComposite, HDROutputBlendsAsCoded)
{
  CaptureResult result = MakeFilled(2, 1, {0, 0, 0, 0});
  result.color = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_RANGE_JPEG};
  CaptureResult video = MakeFilled(1, 1, {100, 150, 200, 255});
  video.color = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_RANGE_JPEG};
  video.hasLightMetadata = true;
  video.lightMetadata.MaxCLL = 1000;
  ASSERT_TRUE(CaptureComposite(result, {{std::move(video), 0, 0}}));

  EXPECT_EQ(result.color.transfer, AVCOL_TRC_SMPTE2084);
  EXPECT_EQ(result.color.primaries, AVCOL_PRI_BT2020);
  EXPECT_TRUE(result.hasLightMetadata);
  EXPECT_EQ(result.lightMetadata.MaxCLL, 1000U);
  EXPECT_FALSE(result.hasDisplayMetadata);
  EXPECT_EQ(At(result, 0, 0), (Pixel{100, 150, 200, 255}));
  EXPECT_EQ(At(result, 1, 0), (Pixel{0, 0, 0, 255}));
}

TEST(TestCaptureComposite, SDROutputIsTaggedSDR)
{
  CaptureResult result = MakeFilled(1, 1, {0, 0, 0, 0});
  CaptureResult video = MakeFilled(1, 1, {100, 150, 200, 255});
  video.color = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_RANGE_JPEG};
  video.hasLightMetadata = true;
  ASSERT_TRUE(CaptureComposite(result, {{std::move(video), 0, 0}}));

  EXPECT_EQ(result.color.transfer, AVCOL_TRC_BT709);
  EXPECT_EQ(result.color.primaries, AVCOL_PRI_BT709);
  EXPECT_FALSE(result.hasLightMetadata);
}

TEST(TestCaptureComposite, RejectsEmptyCapture)
{
  CaptureResult result;
  EXPECT_FALSE(CaptureComposite(result, {}));
}
