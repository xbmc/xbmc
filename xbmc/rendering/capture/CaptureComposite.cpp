/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureComposite.h"

#include "rendering/capture/CaptureConvert.h"
#include "rendering/capture/CapturePixels.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

namespace
{

// premultiplied source over destination, both 8-bit BGRA
void BlendOver(uint8_t* dst, const uint8_t* src)
{
  for (unsigned int channel = 0; channel < 3; ++channel)
    dst[channel] = static_cast<uint8_t>(
        std::min(255U, src[channel] + (dst[channel] * (255U - src[3]) + 127U) / 255U));
}

bool IsHDR(const ImageColorMetadata& color)
{
  return color.transfer == AVCOL_TRC_SMPTE2084 || color.transfer == AVCOL_TRC_ARIB_STD_B67;
}

void BlendLayer(uint8_t* canvas,
                unsigned int canvasWidth,
                unsigned int canvasHeight,
                const CaptureLayer& layer,
                bool coded)
{
  const CaptureResult& capture = layer.capture;
  std::vector<uint8_t> pixels(static_cast<size_t>(capture.width) * capture.height * 4);
  const bool converted =
      coded ? CaptureCopyBGRA8(capture, capture.width, capture.height, pixels.data())
            : CaptureToBGRA(capture, capture.width, capture.height, pixels.data());
  if (!converted)
    return;

  const int x0 = std::max(layer.x, 0);
  const int y0 = std::max(layer.y, 0);
  const auto x1 =
      static_cast<int>(std::min<int64_t>(int64_t{layer.x} + capture.width, canvasWidth));
  const auto y1 =
      static_cast<int>(std::min<int64_t>(int64_t{layer.y} + capture.height, canvasHeight));

  for (int y = y0; y < y1; ++y)
  {
    for (int x = x0; x < x1; ++x)
    {
      uint8_t* dst = canvas + (static_cast<size_t>(y) * canvasWidth + x) * 4;
      const uint8_t* src =
          pixels.data() +
          (static_cast<size_t>(y - layer.y) * capture.width + static_cast<size_t>(x - layer.x)) * 4;
      BlendOver(dst, src);
    }
  }
}

class CCompositeCapturePixels : public ICapturePixels
{
public:
  CCompositeCapturePixels(CaptureResult gui, std::vector<CaptureLayer> layers, bool coded)
    : m_gui(std::move(gui)),
      m_layers(std::move(layers)),
      m_coded(coded)
  {
  }

  const uint8_t* Lock() override
  {
    // The inputs own their pixels; defer tonemapping and blending to the consumer.
    std::call_once(m_once,
                   [this]
                   {
                     const size_t size = static_cast<size_t>(m_gui.width) * m_gui.height * 4;
                     auto canvas = std::make_unique<uint8_t[]>(size);
                     std::vector<uint8_t> gui(size);
                     if (!CaptureCopyBGRA8(m_gui, m_gui.width, m_gui.height, gui.data()))
                       return;

                     for (size_t i = 3; i < size; i += 4)
                       canvas[i] = 255;
                     for (const auto& layer : m_layers)
                       BlendLayer(canvas.get(), m_gui.width, m_gui.height, layer, m_coded);
                     for (size_t i = 0; i < size; i += 4)
                       BlendOver(canvas.get() + i, gui.data() + i);

                     m_pixels = std::move(canvas);
                   });
    return m_pixels.get();
  }

private:
  CaptureResult m_gui;
  std::vector<CaptureLayer> m_layers;
  bool m_coded;
  std::once_flag m_once;
  std::unique_ptr<uint8_t[]> m_pixels;
};

} // namespace

CRectGen<int> CaptureScaleRect(const CaptureResult& capture,
                               const CRect& rect,
                               int guiWidth,
                               int guiHeight)
{
  const double sx = static_cast<double>(capture.width) / guiWidth;
  const double sy = static_cast<double>(capture.height) / guiHeight;
  return {static_cast<int>(std::lround(static_cast<double>(rect.x1) * sx)),
          static_cast<int>(std::lround(static_cast<double>(rect.y1) * sy)),
          static_cast<int>(std::lround(static_cast<double>(rect.x2) * sx)),
          static_cast<int>(std::lround(static_cast<double>(rect.y2) * sy))};
}

bool CaptureComposite(CaptureResult& result, std::vector<CaptureLayer> layers)
{
  if (!result.pixels || !result.width || !result.height ||
      result.width > std::numeric_limits<int>::max() / 4)
    return false;

  // an HDR output scans the planes out in its own coding, blended as coded
  const bool coded = IsHDR(result.color);
  result.hasDisplayMetadata = false;
  result.displayMetadata = {};
  result.hasLightMetadata = false;
  result.lightMetadata = {};
  for (const auto& layer : layers)
  {
    if (!coded || !IsHDR(layer.capture.color))
      continue;
    if (!result.hasDisplayMetadata && layer.capture.hasDisplayMetadata)
    {
      result.hasDisplayMetadata = true;
      result.displayMetadata = layer.capture.displayMetadata;
    }
    if (!result.hasLightMetadata && layer.capture.hasLightMetadata)
    {
      result.hasLightMetadata = true;
      result.lightMetadata = layer.capture.lightMetadata;
    }
  }

  result.pixels = std::make_shared<CCompositeCapturePixels>(result, std::move(layers), coded);
  result.stride = static_cast<int>(result.width * 4);
  result.format = AV_PIX_FMT_BGRA;
  if (!coded)
    result.color = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_RANGE_JPEG};
  result.content = CaptureContent::COMPOSITE;
  return true;
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
