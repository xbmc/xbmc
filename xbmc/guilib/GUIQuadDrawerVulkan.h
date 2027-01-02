/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/vulkan/VulkanDevice.h"
#include "utils/ColorUtils.h"
#include "utils/Geometry.h"
#include "windowing/GraphicContext.h"

#include <memory>
#include <span>

#include <glm/glm.hpp>

class CTexture;
class CTextureVulkan;

// Draws the quads that are not part of a GUI texture, like the dimming of the screensaver or the
// debug overlays of the controls. Owned by CRenderSystemVulkan, which binds it as the
// DrawQuadFunc callback in CGUITextureVulkan::Register().
class CGUIQuadDrawerVulkan
{
public:
  CGUIQuadDrawerVulkan();
  ~CGUIQuadDrawerVulkan();

  //! \brief The channels of a color as the shaders use them
  static glm::vec4 GetChannels(KODI::UTILS::COLOR::Color color);

  //! \brief Fill a rectangle with a color
  void DrawQuad(const CRect& rect,
                KODI::UTILS::COLOR::Color color,
                CTexture* texture,
                const CRect* texCoords,
                float depth,
                bool blending);

  //! \brief Set a stencil layer where a rectangle is, for the draws that are clipped to it
  void DrawStencilQuad(const CRect& rect, STENCIL_LAYER mask);

  //! \brief Release what is kept for the quads, before the device is destroyed
  void Release();

private:
  void Draw(std::span<const float, 4> x,
            std::span<const float, 4> y,
            std::span<const float, 4> z,
            KODI::UTILS::COLOR::Color color,
            bool blending,
            STENCIL_LAYER stencilWrite);

  //! \brief The white texture that DrawQuad() draws with
  std::unique_ptr<CTextureVulkan> m_whiteTexture;
  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DescriptorPool> m_descriptorPool;
  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DescriptorSet> m_descriptorSet;
};
