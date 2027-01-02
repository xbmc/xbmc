/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VulkanShader.h"

#include "ServiceBroker.h"
#include "VertexBuffer.h"
#include "VulkanDevice.h"
#include "VulkanShaderCompiler.h"
#include "windowing/WinSystem.h"

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using namespace KODI::RENDERING::VULKAN;

std::vector<std::string> KODI::RENDERING::VULKAN::GetDefines(VULKANSHADER method)
{
  switch (method)
  {
    case VULKANSHADER::FONTS:
      return {"XBMC_FONTS"};
    case VULKANSHADER::TEXTURE_NOBLEND:
      return {"XBMC_NOBLEND"};
    case VULKANSHADER::MULTI:
      return {"XBMC_MULTI"};
    case VULKANSHADER::MULTI_BLENDCOLOR:
      return {"XBMC_MULTI", "XBMC_BLENDCOLOR"};
    default:
      return {};
  }
}

uint32_t KODI::RENDERING::VULKAN::GetStencilCompareMask(STENCIL_LAYER layer)
{
  if (layer == STENCIL_LAYER::NONE || layer == STENCIL_LAYER::INVALID)
    return 0;

  return 1U << static_cast<unsigned int>(layer);
}

CVulkanShader::CVulkanShader(CVulkanDevice& device, VULKANSHADER method)
  : m_device(device),
    m_method(method)
{
}

void CVulkanShader::InitializeShader()
{
  if (!m_descriptorSetLayout)
    CreateUniqueDescriptorLayout();

  if (!m_pipelineLayout)
    CreateUniquePipelineLayout();

  if (!m_vertShaderModule)
    CreateUniqueVertexShaderModule();

  if (!m_fragShaderModule)
    CreateUniqueFragmentShaderModule();

  if (!m_sampler)
    CreateUniqueTextureSampler();
}

void CVulkanShader::CreateUniqueDescriptorLayout()
{
  std::vector<vk::DescriptorSetLayoutBinding> descriptorSetLayoutBindings;

  vk::DescriptorSetLayoutBinding descriptorSetLayoutBinding;
  descriptorSetLayoutBinding.setBinding(1)
      .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
      .setDescriptorCount(1)
      .setStageFlags(vk::ShaderStageFlagBits::eFragment);

  descriptorSetLayoutBindings.emplace_back(descriptorSetLayoutBinding);

  if (m_method == VULKANSHADER::MULTI || m_method == VULKANSHADER::MULTI_BLENDCOLOR)
  {
    descriptorSetLayoutBinding.setBinding(2)
        .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
        .setDescriptorCount(1)
        .setStageFlags(vk::ShaderStageFlagBits::eFragment);

    descriptorSetLayoutBindings.emplace_back(descriptorSetLayoutBinding);
  }

  vk::DescriptorSetLayoutCreateInfo descriptorSetLayoutCreateInfo;
  descriptorSetLayoutCreateInfo.setBindings(descriptorSetLayoutBindings);

  m_descriptorSetLayout = std::make_unique<vk::raii::DescriptorSetLayout>(
      m_device.GetDevice(), descriptorSetLayoutCreateInfo);
}

void CVulkanShader::CreateUniquePipelineLayout()
{
  vk::PipelineLayoutCreateInfo pipelineLayoutCreateInfo;
  pipelineLayoutCreateInfo.setSetLayouts(*(*m_descriptorSetLayout));

  // the projection of the draw
  const vk::PushConstantRange pushConstantRange(vk::ShaderStageFlagBits::eVertex, 0,
                                                sizeof(glm::mat4));
  pipelineLayoutCreateInfo.setPushConstantRanges(pushConstantRange);

  m_pipelineLayout =
      std::make_unique<vk::raii::PipelineLayout>(m_device.GetDevice(), pipelineLayoutCreateInfo);
}

void CVulkanShader::CreateUniqueVertexShaderModule()
{
  vk::ShaderModuleCreateInfo vertShaderModuleCreateInfo;
  const auto code = m_device.GetShaderCompiler().Compile(
      "texture.vert", vk::ShaderStageFlagBits::eVertex, GetDefines(m_method));
  if (code.empty())
    throw std::runtime_error("the vertex shader doesn't compile");

  vertShaderModuleCreateInfo.setCode(code);
  m_vertShaderModule =
      std::make_unique<vk::raii::ShaderModule>(m_device.GetDevice(), vertShaderModuleCreateInfo);
}

void CVulkanShader::CreateUniqueFragmentShaderModule()
{
  vk::ShaderModuleCreateInfo fragShaderModuleCreateInfo;
  const auto code = m_device.GetShaderCompiler().Compile(
      "texture.frag", vk::ShaderStageFlagBits::eFragment, GetDefines(m_method));
  if (code.empty())
    throw std::runtime_error("the fragment shader doesn't compile");

  fragShaderModuleCreateInfo.setCode(code);
  m_fragShaderModule =
      std::make_unique<vk::raii::ShaderModule>(m_device.GetDevice(), fragShaderModuleCreateInfo);
}

const vk::raii::Pipeline& CVulkanShader::GetPipeline(const CVulkanRenderTarget& target,
                                                     bool stencilWrite)
{
  const auto key = std::make_tuple(m_alpha, target.GetFormat(), stencilWrite);
  if (const auto it = m_pipelines.find(key); it != m_pipelines.end())
    return it->second;

  vk::PipelineShaderStageCreateInfo vertShaderStageInfo;
  vertShaderStageInfo.setStage(vk::ShaderStageFlagBits::eVertex)
      .setModule(*(*m_vertShaderModule))
      .setPName("main");

  vk::PipelineShaderStageCreateInfo fragShaderStageInfo;
  fragShaderStageInfo.setStage(vk::ShaderStageFlagBits::eFragment)
      .setModule(*(*m_fragShaderModule))
      .setPName("main");

  std::vector<vk::PipelineShaderStageCreateInfo> pipelineShaderStages{vertShaderStageInfo,
                                                                      fragShaderStageInfo};

  auto bindingDescription = Vertex::GetBindingDescription();
  auto attributeDescriptions = Vertex::GetAttributeDescriptions();

  if (m_method == VULKANSHADER::MULTI || m_method == VULKANSHADER::MULTI_BLENDCOLOR)
    attributeDescriptions = Vertex::GetMultiAttributeDescriptions();

  vk::PipelineVertexInputStateCreateInfo vertexInputInfo;
  vertexInputInfo.setVertexBindingDescriptions(bindingDescription)
      .setVertexAttributeDescriptions(attributeDescriptions);

  vk::PipelineInputAssemblyStateCreateInfo inputAssembly;
  inputAssembly.setTopology(vk::PrimitiveTopology::eTriangleList).setPrimitiveRestartEnable(false);

  // viewport and scissor are set when drawing, so the pipelines do not depend on the size
  vk::PipelineViewportStateCreateInfo viewportState;
  viewportState.setViewportCount(1).setScissorCount(1);

  std::array<vk::DynamicState, 5> dynamicStates = {
      vk::DynamicState::eViewport, vk::DynamicState::eScissor,
      vk::DynamicState::eStencilCompareMask, vk::DynamicState::eStencilWriteMask,
      vk::DynamicState::eStencilReference};
  vk::PipelineDynamicStateCreateInfo dynamicState;
  dynamicState.setDynamicStates(dynamicStates);

  vk::PipelineRasterizationStateCreateInfo rasterizer;
  rasterizer.setDepthClampEnable(false)
      .setRasterizerDiscardEnable(false)
      .setPolygonMode(vk::PolygonMode::eFill)
      .setCullMode({})
      .setFrontFace(vk::FrontFace::eCounterClockwise)
      .setLineWidth(1.0f);

  vk::PipelineMultisampleStateCreateInfo multisampling;
  multisampling.setRasterizationSamples(vk::SampleCountFlagBits::e1)
      .setSampleShadingEnable(false)
      .setMinSampleShading(1.0);

  vk::PipelineColorBlendAttachmentState colorBlendAttachmentAlpha;
  colorBlendAttachmentAlpha.setBlendEnable(true)
      .setSrcColorBlendFactor(vk::BlendFactor::eSrcAlpha)
      .setDstColorBlendFactor(vk::BlendFactor::eOneMinusSrcAlpha)
      .setColorBlendOp(vk::BlendOp::eAdd)
      .setSrcAlphaBlendFactor(vk::BlendFactor::eOneMinusDstAlpha)
      .setDstAlphaBlendFactor(vk::BlendFactor::eOne)
      .setAlphaBlendOp(vk::BlendOp::eAdd)
      .setColorWriteMask(vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                         vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA);

  vk::PipelineColorBlendAttachmentState colorBlendAttachment;
  colorBlendAttachment.setBlendEnable(false)
      .setSrcColorBlendFactor({})
      .setDstColorBlendFactor({})
      .setColorBlendOp({})
      .setSrcAlphaBlendFactor({})
      .setDstAlphaBlendFactor({})
      .setAlphaBlendOp({})
      .setColorWriteMask(vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                         vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA);

  // a mask only sets the stencil
  vk::PipelineColorBlendAttachmentState colorBlendAttachmentMask;
  colorBlendAttachmentMask.setBlendEnable(false).setColorWriteMask({});

  vk::PipelineColorBlendStateCreateInfo colorBlending;
  colorBlending.setLogicOpEnable(false)
      .setLogicOp(vk::LogicOp::eCopy)
      .setAttachments(stencilWrite ? colorBlendAttachmentMask
                                   : (m_alpha ? colorBlendAttachmentAlpha : colorBlendAttachment));

  // the masks and the reference are set when drawing
  vk::StencilOpState stencilState;
  stencilState.setFailOp(vk::StencilOp::eKeep)
      .setPassOp(stencilWrite ? vk::StencilOp::eReplace : vk::StencilOp::eKeep)
      .setDepthFailOp(vk::StencilOp::eKeep)
      .setCompareOp(vk::CompareOp::eEqual);

  vk::PipelineDepthStencilStateCreateInfo depthStencil;
  depthStencil.setDepthTestEnable(false)
      .setDepthWriteEnable(false)
      .setStencilTestEnable(true)
      .setFront(stencilState)
      .setBack(stencilState);

  vk::GraphicsPipelineCreateInfo pipelineCreateInfo;
  pipelineCreateInfo.setStages(pipelineShaderStages)
      .setPVertexInputState(&vertexInputInfo)
      .setPInputAssemblyState(&inputAssembly)
      .setPViewportState(&viewportState)
      .setPRasterizationState(&rasterizer)
      .setPMultisampleState(&multisampling)
      .setPColorBlendState(&colorBlending)
      .setPDepthStencilState(&depthStencil)
      .setPDynamicState(&dynamicState)
      .setLayout(*(*m_pipelineLayout))
      .setRenderPass(*target.GetRenderPass())
      .setSubpass(0);

  return m_pipelines
      .emplace(key, vk::raii::Pipeline(m_device.GetDevice(), m_device.GetPipelineCache(),
                                       pipelineCreateInfo))
      .first->second;
}

void CVulkanShader::CreateUniqueTextureSampler()
{
  vk::SamplerCreateInfo samplerCreateInfo;
  samplerCreateInfo.setMagFilter(vk::Filter::eLinear)
      .setMinFilter(vk::Filter::eLinear)
      .setMipmapMode(vk::SamplerMipmapMode::eNearest)
      .setAddressModeU(vk::SamplerAddressMode::eClampToEdge)
      .setAddressModeV(vk::SamplerAddressMode::eClampToEdge)
      .setAddressModeW(vk::SamplerAddressMode::eRepeat)
      .setAnisotropyEnable(false)
      .setCompareEnable(false)
      .setCompareOp(vk::CompareOp::eAlways)
      .setBorderColor(vk::BorderColor::eIntOpaqueBlack)
      .setUnnormalizedCoordinates(false);

  m_sampler = std::make_unique<vk::raii::Sampler>(m_device.GetDevice(), samplerCreateInfo);
}

CVulkanUnique<vk::raii::DescriptorPool> CVulkanShader::CreateUniqueDescriptorPool()
{
  uint32_t samplers = 1;
  if (m_method == VULKANSHADER::MULTI || m_method == VULKANSHADER::MULTI_BLENDCOLOR)
    samplers = 2;

  const vk::DescriptorPoolSize descriptorPoolSize(vk::DescriptorType::eCombinedImageSampler,
                                                  samplers);

  vk::DescriptorPoolCreateInfo descriptorPoolCreateInfo;
  descriptorPoolCreateInfo.setFlags(vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet)
      .setMaxSets(1)
      .setPoolSizes(descriptorPoolSize);

  return m_device.MakeUnique<vk::raii::DescriptorPool>(m_device.GetDevice(),
                                                       descriptorPoolCreateInfo);
}

CVulkanUnique<vk::raii::DescriptorSet> CVulkanShader::CreateUniqueDescriptorSet(
    const vk::raii::DescriptorPool& descriptorPool)
{
  vk::DescriptorSetAllocateInfo descriptorSetAllocateInfo;
  descriptorSetAllocateInfo.setDescriptorPool(*descriptorPool)
      .setSetLayouts(*(*m_descriptorSetLayout));

  auto descriptorSets = m_device.GetDevice().allocateDescriptorSets(descriptorSetAllocateInfo);
  return m_device.MakeUnique<vk::raii::DescriptorSet>(std::move(descriptorSets.front()));
}

void CVulkanShader::UpdateDescriptorWrites(const vk::raii::DescriptorSet& descriptorSet,
                                           vk::ImageView imageView,
                                           vk::ImageView diffuseImageView)
{
  const vk::Sampler sampler = **m_sampler;

  vk::DescriptorImageInfo descriptorImageInfo;
  descriptorImageInfo.setSampler(sampler).setImageView(imageView).setImageLayout(
      vk::ImageLayout::eShaderReadOnlyOptimal);

  vk::DescriptorImageInfo diffuseImageInfo;
  diffuseImageInfo.setSampler(sampler)
      .setImageView(diffuseImageView)
      .setImageLayout(vk::ImageLayout::eShaderReadOnlyOptimal);

  std::vector<vk::WriteDescriptorSet> descriptorWrites;

  vk::WriteDescriptorSet writeDescriptorSet;
  writeDescriptorSet.setDstSet(*descriptorSet)
      .setDstBinding(1)
      .setDstArrayElement(0)
      .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
      .setImageInfo(descriptorImageInfo);

  descriptorWrites.emplace_back(writeDescriptorSet);

  if (m_method == VULKANSHADER::MULTI || m_method == VULKANSHADER::MULTI_BLENDCOLOR)
  {
    writeDescriptorSet.setDstBinding(2).setImageInfo(diffuseImageInfo);

    descriptorWrites.emplace_back(writeDescriptorSet);
  }

  m_device.GetDevice().updateDescriptorSets(descriptorWrites, {});
}

void CVulkanShader::RecordDraw(vk::raii::CommandBuffer& commandBuffer,
                               vk::DescriptorSet descriptorSet,
                               vk::Buffer vertexBuffer,
                               vk::DeviceSize vertexOffset,
                               vk::Buffer indexBuffer,
                               uint32_t indexCount,
                               STENCIL_LAYER stencilWrite)
{
  const auto& target = m_device.GetRenderTarget();
  vk::CommandBufferInheritanceInfo inheritanceInfo(
      *target.GetRenderPass(), 0, *target.GetFramebuffer(m_device.GetFramebufferIndex()));
  const bool writing = stencilWrite != STENCIL_LAYER::NONE;
  const STENCIL_LAYER layer = CServiceBroker::GetWinSystem()->GetGfxContext().GetStencilLayer();
  // creating it can fail, which must not leave the command buffer recording
  const vk::Pipeline pipeline = *GetPipeline(target, writing);

  commandBuffer.begin(
      vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eRenderPassContinue |
                                     vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
                                 &inheritanceInfo));

  commandBuffer.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
  commandBuffer.setViewport(0, m_device.GetViewport());
  // a fully clipped draw has no pixels
  commandBuffer.setScissor(0,
                           layer == STENCIL_LAYER::INVALID ? vk::Rect2D{} : m_device.GetScissor());
  // with no layer set the comparison passes everywhere, as no bit is compared
  commandBuffer.setStencilCompareMask(vk::StencilFaceFlagBits::eFrontAndBack,
                                      GetStencilCompareMask(layer));
  commandBuffer.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, 0xFF);
  commandBuffer.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack,
                                    writing ? 1U << static_cast<unsigned int>(stencilWrite) : 0);
  commandBuffer.bindVertexBuffers(0, vertexBuffer, vertexOffset);
  commandBuffer.bindIndexBuffer(indexBuffer, 0, vk::IndexType::eUint16);
  commandBuffer.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *(*m_pipelineLayout), 0,
                                   descriptorSet, {});
  commandBuffer.pushConstants<glm::mat4>(*(*m_pipelineLayout), vk::ShaderStageFlagBits::eVertex, 0,
                                         m_device.GetProjection());
  commandBuffer.drawIndexed(indexCount, 1, 0, 0, 0);
  commandBuffer.end();
}
