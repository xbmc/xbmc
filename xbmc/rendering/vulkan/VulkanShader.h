/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VulkanDevice.h"
#include "VulkanShaders.h"
#include "windowing/GraphicContext.h"

#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include <vulkan/vulkan_raii.hpp>

namespace KODI
{
namespace RENDERING
{
namespace VULKAN
{

//! \brief The defines that select the variant of texture.vert and texture.frag
std::vector<std::string> GetDefines(VULKANSHADER method);

//! \brief The stencil bits a draw in \p layer is clipped to, none if no layer is set
uint32_t GetStencilCompareMask(STENCIL_LAYER layer);

class CVulkanShader
{
public:
  explicit CVulkanShader(CVulkanDevice& device, VULKANSHADER method);
  CVulkanShader() = delete;
  ~CVulkanShader() = default;

  void InitializeShader();

  CVulkanUnique<vk::raii::DescriptorPool> CreateUniqueDescriptorPool();

  CVulkanUnique<vk::raii::DescriptorSet> CreateUniqueDescriptorSet(
      const vk::raii::DescriptorPool& descriptorPool);

  void UpdateDescriptorWrites(const vk::raii::DescriptorSet& descriptorSet,
                              vk::ImageView imageView,
                              vk::ImageView diffuseImageView);

  //! \brief Record a draw of indexed triangles into a secondary command buffer for this frame
  //! \details The draw is clipped to the stencil layer of the graphics context. With a
  //! \p stencilWrite layer it sets that layer instead of drawing colour.
  void RecordDraw(vk::raii::CommandBuffer& commandBuffer,
                  vk::DescriptorSet descriptorSet,
                  vk::Buffer vertexBuffer,
                  vk::DeviceSize vertexOffset,
                  vk::Buffer indexBuffer,
                  uint32_t indexCount,
                  STENCIL_LAYER stencilWrite = STENCIL_LAYER::NONE);

  void SetAlpha(bool alpha) { m_alpha = alpha; }

private:
  void CreateUniqueDescriptorLayout();
  void CreateUniquePipelineLayout();
  void CreateUniqueVertexShaderModule();
  void CreateUniqueFragmentShaderModule();
  const vk::raii::Pipeline& GetPipeline(const CVulkanRenderTarget& target, bool stencilWrite);
  void CreateUniqueTextureSampler();

  CVulkanDevice& m_device;
  VULKANSHADER m_method;

  bool m_alpha = false;

  std::unique_ptr<vk::raii::DescriptorSetLayout> m_descriptorSetLayout;

  std::unique_ptr<vk::raii::PipelineLayout> m_pipelineLayout;

  std::unique_ptr<vk::raii::ShaderModule> m_vertShaderModule;
  std::unique_ptr<vk::raii::ShaderModule> m_fragShaderModule;

  // one pipeline per blend mode, target format and stencil use, created when first drawn
  std::map<std::tuple<bool, vk::Format, bool>, vk::raii::Pipeline> m_pipelines;

  std::unique_ptr<vk::raii::Sampler> m_sampler;
};

} // namespace VULKAN
} // namespace RENDERING
} // namespace KODI
