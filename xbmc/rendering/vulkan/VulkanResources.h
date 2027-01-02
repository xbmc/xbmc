/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VulkanDevice.h"

#include <memory>
#include <mutex>
#include <tuple>
#include <vector>

#include <vulkan/vulkan_raii.hpp>

namespace KODI
{
namespace RENDERING
{
namespace VULKAN
{

//! \brief Creates images and buffers and uploads to them
class CVulkanResources
{
public:
  explicit CVulkanResources(CVulkanDevice& device);

  std::tuple<CVulkanUnique<vk::raii::Image>, CVulkanUnique<vk::raii::DeviceMemory>> CreateImage(
      vk::Extent2D extent,
      vk::Format format,
      vk::ImageTiling tiling,
      vk::ImageUsageFlags usage,
      vk::MemoryPropertyFlags properties);

  //! \brief True if images of the format can be sampled
  bool SupportsFormat(vk::Format format) const;

  //! \brief Upload rows, or rows of blocks, to the whole image
  //! \param rowLength the texels from one row to the next, 0 for tightly packed rows
  void UploadImage(const vk::raii::Image& image,
                   const vk::Extent2D& extent,
                   const void* pixels,
                   vk::DeviceSize size,
                   uint32_t rowLength = 0);

  CVulkanUnique<vk::raii::ImageView> CreateImageView(const vk::raii::Image& image,
                                                     vk::Format format,
                                                     vk::ComponentMapping components = {});

  std::tuple<CVulkanUnique<vk::raii::Buffer>, CVulkanUnique<vk::raii::DeviceMemory>>
  CreateUniqueIndexBuffer(size_t count);

  void UpdateIndexBuffer(vk::raii::DeviceMemory& bufferMemory,
                         const std::vector<uint16_t>& indices);

  //! \brief The number of quads of GetQuadIndexBuffer()
  static constexpr size_t MAX_INDEXED_QUADS{9};

  //! \brief The indices of quads whose corners go around them, shared by those who draw such quads
  vk::Buffer GetQuadIndexBuffer();

  std::tuple<CVulkanUnique<vk::raii::Buffer>, CVulkanUnique<vk::raii::DeviceMemory>> CreateBuffer(
      vk::DeviceSize size, vk::BufferUsageFlags usage, vk::MemoryPropertyFlags properties);

  //! \brief A command buffer that is submitted by EndSingleTimeCommands and released once done
  std::unique_ptr<vk::raii::CommandBuffer> BeginSingleTimeCommands();
  //! \param fence signaled when the commands are done, if there is one
  //! \return false if the commands were not submitted
  bool EndSingleTimeCommands(std::unique_ptr<vk::raii::CommandBuffer> commandBuffer,
                             vk::Fence fence = {});

private:
  //! \brief A mapped buffer that uploads are copied through, used again once the GPU is done
  struct StagingBuffer
  {
    CVulkanUnique<vk::raii::Buffer> buffer;
    CVulkanUnique<vk::raii::DeviceMemory> memory;
    void* mapped{nullptr};
    vk::DeviceSize size{0};
    std::unique_ptr<vk::raii::Fence> fence;
    //! \brief The fence was submitted and has not been seen signaled yet
    bool pending{false};
    bool inUse{false};
  };

  StagingBuffer* AcquireStagingBuffer(vk::DeviceSize size);
  void ReleaseStagingBuffer(StagingBuffer* staging, bool submitted);

  uint32_t FindMemoryType(uint32_t typeFilter, vk::MemoryPropertyFlags properties);

  void RecordImageLayoutTransition(const vk::raii::CommandBuffer& commandBuffer,
                                   const vk::raii::Image& image,
                                   vk::ImageLayout oldLayout,
                                   vk::ImageLayout newLayout);

  std::mutex m_stagingMutex;
  std::vector<std::unique_ptr<StagingBuffer>> m_staging;

  CVulkanUnique<vk::raii::Buffer> m_quadIndexBuffer;
  CVulkanUnique<vk::raii::DeviceMemory> m_quadIndexBufferMemory;

  CVulkanDevice& m_device;
};

} // namespace VULKAN
} // namespace RENDERING
} // namespace KODI
