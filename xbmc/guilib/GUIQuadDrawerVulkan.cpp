/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIQuadDrawerVulkan.h"

#include "ServiceBroker.h"
#include "TextureVulkan.h"
#include "rendering/vulkan/RenderSystemVulkan.h"
#include "rendering/vulkan/VertexBuffer.h"
#include "rendering/vulkan/VulkanResources.h"
#include "rendering/vulkan/VulkanShader.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <array>
#include <span>
#include <vector>

using namespace KODI::RENDERING::VULKAN;

CGUIQuadDrawerVulkan::CGUIQuadDrawerVulkan() = default;
CGUIQuadDrawerVulkan::~CGUIQuadDrawerVulkan() = default;

glm::vec4 CGUIQuadDrawerVulkan::GetChannels(KODI::UTILS::COLOR::Color color)
{
  return glm::vec4(static_cast<float>((color >> 16) & 0xFF) / 255.0f,
                   static_cast<float>((color >> 8) & 0xFF) / 255.0f,
                   static_cast<float>((color >> 0) & 0xFF) / 255.0f,
                   static_cast<float>((color >> 24) & 0xFF) / 255.0f);
}

void CGUIQuadDrawerVulkan::DrawQuad(const CRect& rect,
                                    KODI::UTILS::COLOR::Color color,
                                    CTexture* texture,
                                    const CRect* texCoords,
                                    const float depth,
                                    const bool blending)
{
  if (texture)
  {
    CLog::LogF(LOGDEBUG, "drawing a texture is not supported");
    return;
  }

  const auto x = std::to_array({rect.x1, rect.x2, rect.x2, rect.x1});
  const auto y = std::to_array({rect.y1, rect.y1, rect.y2, rect.y2});
  // as with OpenGL the quad is at z = 0, the depth only orders draws that have a depth buffer
  const std::array<float, 4> z{};
  Draw(x, y, z, color, blending, STENCIL_LAYER::NONE);
}

void CGUIQuadDrawerVulkan::DrawStencilQuad(const CRect& rect, const STENCIL_LAYER mask)
{
  if (mask == STENCIL_LAYER::INVALID || mask == STENCIL_LAYER::NONE)
    return;

  // the rectangle is in the coordinates of the control, so it follows the transformation of the GUI
  const CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();
  const auto rx = std::to_array({rect.x1, rect.x2, rect.x2, rect.x1});
  const auto ry = std::to_array({rect.y1, rect.y1, rect.y2, rect.y2});
  std::array<float, 4> x;
  std::array<float, 4> y;
  std::array<float, 4> z;
  for (int i = 0; i < 4; i++)
  {
    x[i] = context.ScaleFinalXCoord(rx[i], ry[i]);
    y[i] = context.ScaleFinalYCoord(rx[i], ry[i]);
    z[i] = context.ScaleFinalZCoord(rx[i], ry[i]);
  }
  Draw(x, y, z, 0xFFFFFFFF, false, mask);
}

void CGUIQuadDrawerVulkan::Draw(std::span<const float, 4> x,
                                std::span<const float, 4> y,
                                std::span<const float, 4> z,
                                KODI::UTILS::COLOR::Color color,
                                const bool blending,
                                const STENCIL_LAYER stencilWrite)
{
  auto* renderSystem = static_cast<CRenderSystemVulkan*>(CServiceBroker::GetRenderSystem());
  auto& device = renderSystem->GetDevice();
  auto& shader = renderSystem->GetShader(VULKANSHADER::TEXTURE);

  if (!m_descriptorSet)
  {
    m_whiteTexture = std::make_unique<CTextureVulkan>(1, 1, XB_FMT_A8R8G8B8);
    const auto white = std::to_array<uint8_t>({0xFF, 0xFF, 0xFF, 0xFF});
    m_whiteTexture->LoadFromMemory(1, 1, 4, XB_FMT_A8R8G8B8, true, white.data());
    m_whiteTexture->LoadToGPU();
    if (!m_whiteTexture->GetImageViewId())
      return;

    if (!TryAllocate("the descriptors of a quad",
                     [&]
                     {
                       m_descriptorPool = shader.CreateUniqueDescriptorPool();
                       m_descriptorSet = shader.CreateUniqueDescriptorSet(*m_descriptorPool);
                     }))
      return;

    const vk::ImageView view = *m_whiteTexture->GetImageView();
    shader.UpdateDescriptorWrites(*m_descriptorSet, view, view);
  }

  const glm::vec4 channels = GetChannels(color);
  std::array<Vertex, 4> quad;
  for (int i = 0; i < 4; i++)
  {
    quad[i].pos = glm::vec3(x[i], y[i], z[i]);
    quad[i].color = channels;
    quad[i].texCoord0 = glm::vec2(0.0f);
    quad[i].texCoord1 = glm::vec2(0.0f);
  }
  const std::vector<Vertex> vertices(quad.begin(), quad.end());

  vk::Buffer vertexBuffer;
  vk::DeviceSize vertexOffset{0};
  if (!device.AllocateFrameVertices(vertices, vertexBuffer, vertexOffset))
    return;

  shader.SetAlpha(blending);

  TryAllocate("drawing a quad",
              [&]
              {
                auto& commandBuffer = device.AcquireFrameCommandBuffer();
                shader.RecordDraw(commandBuffer, **m_descriptorSet, vertexBuffer, vertexOffset,
                                  device.GetResources().GetQuadIndexBuffer(), 6, stencilWrite);
                device.AddFrameCommandBuffer(commandBuffer);
              });
}

void CGUIQuadDrawerVulkan::Release()
{
  // the set is freed to the pool
  m_descriptorSet.reset();
  m_descriptorPool.reset();
  m_whiteTexture.reset();
}
