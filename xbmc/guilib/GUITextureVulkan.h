/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GUITexture.h"
#include "rendering/vulkan/RenderSystemVulkan.h"
#include "rendering/vulkan/VertexBuffer.h"
#include "rendering/vulkan/VulkanDevice.h"
#include "rendering/vulkan/VulkanShaders.h"
#include "utils/ColorUtils.h"
#include "vulkan/vulkan.hpp"

class CGUIQuadDrawerVulkan;

class CGUITextureVulkan : public CGUITexture
{
public:
  static void Register(CGUIQuadDrawerVulkan& quadDrawer);
  static CGUITexture* CreateTexture(
      float posX, float posY, float width, float height, const CTextureInfo& texture);

  CGUITextureVulkan(float posX, float posY, float width, float height, const CTextureInfo& texture);
  ~CGUITextureVulkan() override;

  CGUITextureVulkan* Clone() const override;

protected:
  void Begin(KODI::UTILS::COLOR::Color color) override;
  void Draw(float* x,
            float* y,
            float* z,
            const CRect& texture,
            const CRect& diffuse,
            int orientation) override;
  void End() override;
  void Free() override;

private:
  CGUITextureVulkan(const CGUITextureVulkan& texture);

  KODI::RENDERING::VULKAN::CRenderSystemVulkan* m_renderSystem;
  KODI::RENDERING::VULKAN::CVulkanDevice& m_device;

  KODI::RENDERING::VULKAN::VULKANSHADER m_shaderMethod;

  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DescriptorPool> m_descriptorPool;
  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DescriptorSet> m_descriptorSet;

  std::vector<KODI::RENDERING::VULKAN::Vertex> m_vertices;

  glm::vec4 m_color{1.0f};

  uint64_t m_imageViewId{0};
  uint64_t m_diffuseViewId{0};
};
