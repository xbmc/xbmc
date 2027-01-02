/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIFontTTFVulkan.h"

#include "GUIFont.h"
#include "ServiceBroker.h"
#include "Texture.h"
#include "rendering/vulkan/VulkanResources.h"
#include "rendering/vulkan/VulkanShader.h"
#include "rendering/vulkan/VulkanShaders.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

using namespace KODI::RENDERING::VULKAN;

namespace
{
// glyph quads are ordered top left, bottom left, top right, bottom right
constexpr std::array<uint16_t, 6> QUAD_INDICES = {0, 1, 2, 1, 3, 2};
constexpr size_t MAX_CHARS_PER_DRAW = 1000;

using KODI::RENDERING::VULKAN::Vertex;
} // namespace

struct CGUIFontTTFVulkan::GpuTexture
{
  unsigned int width{0};
  unsigned int height{0};
  bool color{false};

  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::Image> image;
  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DeviceMemory> memory;
  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::ImageView> view;

  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DescriptorPool> descriptorPool;
  KODI::RENDERING::VULKAN::CVulkanUnique<vk::raii::DescriptorSet> descriptorSet;
};

CGUIFontTTF* CGUIFontTTF::CreateGUIFontTTF(const std::string& fileName)
{
  return new CGUIFontTTFVulkan(fileName);
}

CGUIFontTTFVulkan::CGUIFontTTFVulkan(const std::string& strFileName)
  : CGUIFontTTF(strFileName),
    m_renderSystem(static_cast<KODI::RENDERING::VULKAN::CRenderSystemVulkan*>(
        CServiceBroker::GetRenderSystem())),
    m_device(m_renderSystem->GetDevice())
{
}

CGUIFontTTFVulkan::~CGUIFontTTFVulkan()
{
  // the cache entries destroy their vertex buffers through this object
  m_dynamicCache.Flush();
}

KODI::RENDERING::VULKAN::CVulkanShader& CGUIFontTTFVulkan::GetShader() const
{
  return m_renderSystem->GetShader(m_colorTexture ? KODI::RENDERING::VULKAN::VULKANSHADER::TEXTURE
                                                  : KODI::RENDERING::VULKAN::VULKANSHADER::FONTS);
}

bool CGUIFontTTFVulkan::UpdateGpuTexture()
{
  if (!m_texture)
    return false;

  if (!TryAllocate(
          "the glyph texture",
          [&]
          {
            auto& shader = GetShader();

            const unsigned int width = m_texture->GetWidth();
            const unsigned int height = m_texture->GetHeight();

            if (!m_gpuTexture || m_gpuTexture->width != width || m_gpuTexture->height != height ||
                m_gpuTexture->color != m_colorTexture)
            {
              m_gpuTexture.reset();

              const vk::Format format =
                  m_colorTexture ? vk::Format::eR8G8B8A8Unorm : vk::Format::eR8Unorm;

              // the shader reads the coverage from alpha, an alpha only texture holds it in red
              vk::ComponentMapping components;
              if (!m_colorTexture)
                components.setA(vk::ComponentSwizzle::eR);

              m_gpuTexture = std::make_unique<GpuTexture>();
              m_gpuTexture->width = width;
              m_gpuTexture->height = height;
              m_gpuTexture->color = m_colorTexture;

              std::tie(m_gpuTexture->image, m_gpuTexture->memory) =
                  m_device.GetResources().CreateImage(
                      vk::Extent2D(width, height), format, vk::ImageTiling::eOptimal,
                      vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
                      vk::MemoryPropertyFlagBits::eDeviceLocal);
              m_gpuTexture->view =
                  m_device.GetResources().CreateImageView(*m_gpuTexture->image, format, components);

              m_gpuTexture->descriptorPool = shader.CreateUniqueDescriptorPool();
              m_gpuTexture->descriptorSet =
                  shader.CreateUniqueDescriptorSet(*m_gpuTexture->descriptorPool);
              shader.UpdateDescriptorWrites(*m_gpuTexture->descriptorSet, **m_gpuTexture->view,
                                            **m_gpuTexture->view);

              m_textureDirty = true;
            }

            if (m_textureDirty)
            {
              const unsigned int bytesPerPixel = m_colorTexture ? 4 : 1;

              m_device.GetResources().UploadImage(
                  *m_gpuTexture->image, vk::Extent2D(width, height), m_texture->GetPixels(),
                  static_cast<vk::DeviceSize>(m_texture->GetPitch()) * height,
                  m_texture->GetPitch() / bytesPerPixel);

              m_textureDirty = false;
            }
          }))
  {
    // the next call starts over
    m_gpuTexture.reset();
    return false;
  }

  return true;
}

bool CGUIFontTTFVulkan::FirstBegin()
{
  // LastEnd() uploads the glyphs, once there is something to draw
  return true;
}

void CGUIFontTTFVulkan::LastEnd()
{
  if (m_vertexTrans.empty())
    return;

  // glyphs can be added to the texture while drawing
  if (!UpdateGpuTexture())
    return;

  CGraphicContext& context = CServiceBroker::GetWinSystem()->GetGfxContext();

  const float scaleX = context.GetGUIScaleX();
  const float scaleY = context.GetGUIScaleY();
  const TransformMatrix& guiMatrix = context.GetGUIMatrix();

  std::vector<Vertex> vertices;

  for (const auto& trans : m_vertexTrans)
  {
    const auto* buffer =
        static_cast<const std::vector<Vertex>*>(trans.m_vertexBuffer->bufferHandle);
    if (!buffer)
      continue;

    // the position the translation ends up at is moved to the pixel grid
    float fractX = context.ScaleFinalXCoord(trans.m_translateX, trans.m_translateY);
    float fractY = context.ScaleFinalYCoord(trans.m_translateX, trans.m_translateY);
    fractX = -fractX + std::round(fractX);
    fractY = -fractY + std::round(fractY);

    // the clip region in the space of the vertices
    const float clipX1 = (trans.m_clip.x1 - trans.m_translateX - trans.m_offsetX) / scaleX;
    const float clipY1 = (trans.m_clip.y1 - trans.m_translateY - trans.m_offsetY) / scaleY;
    const float clipX2 = (trans.m_clip.x2 - trans.m_translateX - trans.m_offsetX) / scaleX;
    const float clipY2 = (trans.m_clip.y2 - trans.m_translateY - trans.m_offsetY) / scaleY;

    for (size_t i = 0; i + 4 <= buffer->size(); i += 4)
    {
      auto quad = std::to_array<Vertex>(
          {(*buffer)[i], (*buffer)[i + 1], (*buffer)[i + 2], (*buffer)[i + 3]});

      const float x1 = quad[0].pos.x;
      const float x2 = quad[2].pos.x;
      const float y1 = quad[0].pos.y;
      const float y2 = quad[1].pos.y;

      const float newX1 = std::max(x1, clipX1);
      const float newX2 = std::min(x2, clipX2);
      const float newY1 = std::max(y1, clipY1);
      const float newY2 = std::min(y2, clipY2);

      if (newX1 >= newX2 || newY1 >= newY2)
        continue;

      // cut the texture coordinates with the quad
      const float u1 = quad[0].texCoord0.x;
      const float u2 = quad[2].texCoord0.x;
      const float v1 = quad[0].texCoord0.y;
      const float v2 = quad[1].texCoord0.y;
      const float du = (u2 - u1) / (x2 - x1);
      const float dv = (v2 - v1) / (y2 - y1);

      const auto xs = std::to_array({newX1, newX2});
      const auto ys = std::to_array({newY1, newY2});
      const auto us = std::to_array({u1 + (newX1 - x1) * du, u1 + (newX2 - x1) * du});
      const auto vs = std::to_array({v1 + (newY1 - y1) * dv, v1 + (newY2 - y1) * dv});

      // top left, bottom left, top right, bottom right
      constexpr auto xi = std::to_array({0, 0, 1, 1});
      constexpr auto yi = std::to_array({0, 1, 0, 1});

      for (int j = 0; j < 4; j++)
      {
        const float x = trans.m_offsetX + trans.m_translateX + scaleX * (xs[xi[j]] + fractX);
        const float y = trans.m_offsetY + trans.m_translateY + scaleY * (ys[yi[j]] + fractY);

        quad[j].pos =
            glm::vec3(guiMatrix.TransformXCoord(x, y, 0.0f), guiMatrix.TransformYCoord(x, y, 0.0f),
                      guiMatrix.TransformZCoord(x, y, 0.0f));
        quad[j].texCoord0 = glm::vec2(us[xi[j]], vs[yi[j]]);
        // the cached vertices do not have the fade of the GUI in their alpha
        quad[j].color.a *= guiMatrix.alpha;
      }

      vertices.insert(vertices.end(), std::begin(quad), std::end(quad));
    }
  }

  if (vertices.empty())
    return;

  if (!m_indexBuffer)
  {
    std::vector<uint16_t> indices;
    indices.reserve(MAX_CHARS_PER_DRAW * QUAD_INDICES.size());
    for (size_t i = 0; i < MAX_CHARS_PER_DRAW; i++)
      for (uint16_t index : QUAD_INDICES)
        indices.emplace_back(static_cast<uint16_t>(4 * i + index));

    if (!TryAllocate("the index buffer of the text",
                     [&]
                     {
                       // kept only once it is filled
                       auto [buffer, memory] =
                           m_device.GetResources().CreateUniqueIndexBuffer(indices.size());
                       m_device.GetResources().UpdateIndexBuffer(*memory, indices);
                       m_indexBuffer = std::move(buffer);
                       m_indexBufferMemory = std::move(memory);
                     }))
      return;
  }

  auto& shader = GetShader();
  shader.SetAlpha(true);

  const size_t verticesPerDraw = MAX_CHARS_PER_DRAW * 4;
  for (size_t first = 0; first < vertices.size(); first += verticesPerDraw)
  {
    const size_t count = std::min(verticesPerDraw, vertices.size() - first);
    const std::vector<Vertex> chunk(vertices.begin() + first, vertices.begin() + first + count);

    vk::Buffer vertexBuffer;
    vk::DeviceSize vertexOffset{0};
    if (!m_device.AllocateFrameVertices(chunk, vertexBuffer, vertexOffset))
      return;

    TryAllocate("drawing text",
                [&]
                {
                  auto& commandBuffer = m_device.AcquireFrameCommandBuffer();
                  shader.RecordDraw(commandBuffer, **m_gpuTexture->descriptorSet, vertexBuffer,
                                    vertexOffset, **m_indexBuffer,
                                    static_cast<uint32_t>(count / 4 * QUAD_INDICES.size()));
                  m_device.AddFrameCommandBuffer(commandBuffer);
                });
  }
}

CVertexBuffer CGUIFontTTFVulkan::CreateVertexBuffer(const std::vector<SVertex>& vertices) const
{
  if (vertices.empty())
    return CVertexBuffer(nullptr, 0, this);

  auto* buffer = new std::vector<Vertex>();
  buffer->reserve(vertices.size());

  for (const auto& v : vertices)
  {
    Vertex vertex{};
    vertex.pos = glm::vec3(v.x, v.y, v.z);
    vertex.color = glm::vec4(v.r, v.g, v.b, v.a) / 255.0f;
    vertex.texCoord0 = glm::vec2(v.u, v.v);
    buffer->emplace_back(vertex);
  }

  return CVertexBuffer(buffer, vertices.size() / 4, this);
}

void CGUIFontTTFVulkan::DestroyVertexBuffer(CVertexBuffer& buffer) const
{
  delete static_cast<std::vector<Vertex>*>(buffer.bufferHandle);
  buffer.bufferHandle = nullptr;
}

std::unique_ptr<CTexture> CGUIFontTTFVulkan::ReallocTexture(unsigned int& newHeight)
{
  newHeight = CTexture::PadPow2(newHeight);

  std::unique_ptr<CTexture> newTexture =
      CTexture::CreateTexture(m_textureWidth, newHeight, m_colorTexture ? XB_FMT_RGBA8 : XB_FMT_A8);

  if (!newTexture || !newTexture->GetPixels())
  {
    CLog::LogF(LOGERROR, "Error creating new cache texture for size {:f}", m_height);
    return nullptr;
  }

  m_textureHeight = newTexture->GetHeight();
  m_textureScaleY = 1.0f / m_textureHeight;
  m_textureWidth = newTexture->GetWidth();
  m_textureScaleX = 1.0f / m_textureWidth;
  m_staticCache.Flush();
  m_dynamicCache.Flush();

  FillNewTexture(*newTexture);
  m_textureDirty = true;

  return newTexture;
}

bool CGUIFontTTFVulkan::CopyCharToTexture(const uint8_t* pixels,
                                          unsigned int pitch,
                                          unsigned int x1,
                                          unsigned int y1,
                                          unsigned int x2,
                                          unsigned int y2)
{
  WriteCharPixels(pixels, pitch, x1, y1, x2, y2);
  m_textureDirty = true;

  return true;
}

void CGUIFontTTFVulkan::DeleteHardwareTexture()
{
  m_gpuTexture.reset();
  m_textureDirty = true;
}
