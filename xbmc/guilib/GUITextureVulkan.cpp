/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUITextureVulkan.h"

#include "GUIQuadDrawerVulkan.h"
#include "ServiceBroker.h"
#include "TextureVulkan.h"
#include "rendering/vulkan/VulkanResources.h"
#include "rendering/vulkan/VulkanShader.h"
#include "utils/log.h"

#include <array>
#include <utility>

using namespace KODI::RENDERING::VULKAN;

void CGUITextureVulkan::Register(CGUIQuadDrawerVulkan& quadDrawer)
{
  CGUITexture::Register(
      CGUITextureVulkan::CreateTexture,
      [&quadDrawer](const CRect& coords, KODI::UTILS::COLOR::Color color, CTexture* texture,
                    const CRect* texCoords, const float depth, const bool blending)
      { quadDrawer.DrawQuad(coords, color, texture, texCoords, depth, blending); },
      [&quadDrawer](const CRect& coords, const STENCIL_LAYER mask)
      { quadDrawer.DrawStencilQuad(coords, mask); });
}

CGUITexture* CGUITextureVulkan::CreateTexture(
    float posX, float posY, float width, float height, const CTextureInfo& texture)
{
  return new CGUITextureVulkan(posX, posY, width, height, texture);
}

CGUITextureVulkan::CGUITextureVulkan(
    float posX, float posY, float width, float height, const CTextureInfo& texture)
  : CGUITexture(posX, posY, width, height, texture),
    m_renderSystem(static_cast<KODI::RENDERING::VULKAN::CRenderSystemVulkan*>(
        CServiceBroker::GetRenderSystem())),
    m_device(m_renderSystem->GetDevice())
{
}

CGUITextureVulkan::CGUITextureVulkan(const CGUITextureVulkan& texture)
  : CGUITexture(texture),
    m_renderSystem(texture.m_renderSystem),
    m_device(texture.m_device)
{
}

CGUITextureVulkan::~CGUITextureVulkan() = default;

CGUITextureVulkan* CGUITextureVulkan::Clone() const
{
  return new CGUITextureVulkan(*this);
}

void CGUITextureVulkan::Begin(KODI::UTILS::COLOR::Color color)
{
  auto texture = static_cast<CTextureVulkan*>(m_texture.m_textures[m_currentFrame].get());
  texture->LoadToGPU();

  if (m_diffuse.size())
    m_diffuse.m_textures[0]->LoadToGPU();

  m_vertices.clear();

  auto channels = CGUIQuadDrawerVulkan::GetChannels(color);
  m_color = channels;

  bool hasAlpha = m_texture.m_textures[m_currentFrame]->HasAlpha() || channels.a < 1.0f;

  if (m_diffuse.size() > 0)
  {
    if (channels.r == 1.0f && channels.g == 1.0f && channels.b == 1.0f && channels.a == 1.0f)
      m_shaderMethod = KODI::RENDERING::VULKAN::VULKANSHADER::MULTI;
    else
      m_shaderMethod = KODI::RENDERING::VULKAN::VULKANSHADER::MULTI_BLENDCOLOR;

    hasAlpha |= m_diffuse.m_textures[0]->HasAlpha();
  }
  else
  {
    if (channels.r == 1.0f && channels.g == 1.0f && channels.b == 1.0f && channels.a == 1.0f)
      m_shaderMethod = KODI::RENDERING::VULKAN::VULKANSHADER::TEXTURE_NOBLEND;
    else
      m_shaderMethod = KODI::RENDERING::VULKAN::VULKANSHADER::TEXTURE;
  }

  auto& shader = m_renderSystem->GetShader(m_shaderMethod);

  shader.SetAlpha(hasAlpha);

  // the texture can be reloaded, which destroys the view the descriptors were written with
  CTextureVulkan* diffuse =
      m_diffuse.size() > 0 ? static_cast<CTextureVulkan*>(m_diffuse.m_textures[0].get()) : nullptr;

  // a texture without pixels has nothing to draw
  if (!texture->GetImageViewId() || (diffuse && !diffuse->GetImageViewId()))
  {
    m_descriptorSet.reset();
    return;
  }

  const uint64_t imageViewId = texture->GetImageViewId();
  const uint64_t diffuseViewId = diffuse ? diffuse->GetImageViewId() : 0;

  if (!m_descriptorSet || m_imageViewId != imageViewId || m_diffuseViewId != diffuseViewId)
  {
    // the previous set can still be used by the frames in flight
    m_descriptorSet.reset();
    TryAllocate("the descriptors of an image",
                [&]
                {
                  m_descriptorPool = shader.CreateUniqueDescriptorPool();
                  m_descriptorSet = shader.CreateUniqueDescriptorSet(*m_descriptorPool);

                  m_imageViewId = imageViewId;
                  m_diffuseViewId = diffuseViewId;
                  const vk::ImageView imageView = *texture->GetImageView();
                  shader.UpdateDescriptorWrites(*m_descriptorSet, imageView,
                                                diffuse ? *diffuse->GetImageView() : imageView);
                });
  }
}

void CGUITextureVulkan::Free()
{
  // a texture can be destroyed after the device, so nothing of it is held once freed
  m_descriptorSet.reset();
  m_descriptorPool.reset();
}

void CGUITextureVulkan::End()
{
  if (m_vertices.empty() || !m_descriptorSet)
    return;

  auto& shader = m_renderSystem->GetShader(m_shaderMethod);

  // the same texture can be drawn more than once per frame, so every draw has its own
  // vertices and command buffer
  vk::Buffer vertexBuffer;
  vk::DeviceSize vertexOffset{0};
  if (!m_device.AllocateFrameVertices(m_vertices, vertexBuffer, vertexOffset))
    return;

  TryAllocate("drawing an image",
              [&]
              {
                auto& commandBuffer = m_device.AcquireFrameCommandBuffer();
                shader.RecordDraw(commandBuffer, **m_descriptorSet, vertexBuffer, vertexOffset,
                                  m_device.GetResources().GetQuadIndexBuffer(),
                                  static_cast<uint32_t>(m_vertices.size() / 4 * 6));
                m_device.AddFrameCommandBuffer(commandBuffer);
              });
}

void CGUITextureVulkan::Draw(
    float* x, float* y, float* z, const CRect& texture, const CRect& diffuse, int orientation)
{
  // a texture with borders is drawn as several quads between Begin() and End()
  if (m_vertices.size() >= KODI::RENDERING::VULKAN::CVulkanResources::MAX_INDEXED_QUADS * 4)
    return;

  std::array<KODI::RENDERING::VULKAN::Vertex, 4> quad;
  for (int i = 0; i < 4; i++)
  {
    quad[i].pos = glm::vec3(x[i], y[i], z[i]);
    quad[i].color = m_color;
  }

  quad[0].texCoord0 = glm::vec2(texture.x1, texture.y1);
  quad[1].texCoord0 = glm::vec2(texture.x2, texture.y1);
  quad[2].texCoord0 = glm::vec2(texture.x2, texture.y2);
  quad[3].texCoord0 = glm::vec2(texture.x1, texture.y2);
  if (orientation & 4)
    std::swap(quad[1].texCoord0, quad[3].texCoord0);

  if (m_diffuse.size() > 0)
  {
    quad[0].texCoord1 = glm::vec2(diffuse.x1, diffuse.y1);
    quad[1].texCoord1 = glm::vec2(diffuse.x2, diffuse.y1);
    quad[2].texCoord1 = glm::vec2(diffuse.x2, diffuse.y2);
    quad[3].texCoord1 = glm::vec2(diffuse.x1, diffuse.y2);
    if (m_info.orientation & 4)
      std::swap(quad[1].texCoord1, quad[3].texCoord1);
  }

  m_vertices.insert(m_vertices.end(), quad.begin(), quad.end());
}
