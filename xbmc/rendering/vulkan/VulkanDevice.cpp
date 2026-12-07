/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VulkanDevice.h"

#include "VertexBuffer.h"
#include "VulkanResources.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "utils/MathUtils.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

using namespace std::chrono_literals;
using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr std::string_view PIPELINE_CACHE_PATH = "special://temp/shaders/vulkan/pipeline.cache";
}

CVulkanDevice::CVulkanDevice() = default;

CVulkanDevice::~CVulkanDevice()
{
  WaitIdle();

  SavePipelineCache();

  // the resources, the frame vertex buffers and the stencil attachment retire their GPU objects
  for (auto& frame : m_frameResources)
  {
    frame.vertexBuffer.reset();
    frame.vertexMemory.reset();
  }
  m_resources.reset();
  m_stencilAttachment.reset();
  ReleaseRetired(ReleaseMode::All);
}

void CVulkanDevice::WaitIdle()
{
  try
  {
    if (m_device)
      m_device->waitIdle();
  }
  catch (const vk::DeviceLostError& err)
  {
    OnDeviceLost(err);
  }

  ReleaseRetired(ReleaseMode::All);
}

void CVulkanDevice::OnDeviceLost(const vk::DeviceLostError& err)
{
  if (!m_deviceLost)
    CLog::Log(LOGERROR, "[VULKAN] the device was lost, nothing is drawn from now on: {}",
              err.what());

  m_deviceLost = true;
  m_imageAcquired = false;
  m_frameSubmitted = false;
  ResetFramePasses();
}

void CVulkanDevice::AddRetired(CVulkanRetired object)
{
  std::lock_guard lock(m_retiredMutex);
  m_retired.push_back({m_frameNumber, std::move(object)});
}

void CVulkanDevice::ReleaseRetired(ReleaseMode mode)
{
  // the frames of the same number and the ones before them are done with their resources
  // once the fence of the frame slot was waited on, which the frame after the next one does
  const uint64_t frameNumber = m_frameNumber;
  auto done = [&](const RetiredObject& retired)
  { return mode == ReleaseMode::All || retired.frame + FRAMES_IN_FLIGHT <= frameNumber; };

  // destroy in the order the objects were retired, a set goes before its pool, and outside
  // of the lock since the destruction of an object can retire others
  std::vector<RetiredObject> released;
  {
    std::lock_guard lock(m_retiredMutex);
    for (auto it = m_retired.begin(); it != m_retired.end();)
    {
      if (done(*it))
      {
        released.push_back(std::move(*it));
        it = m_retired.erase(it);
      }
      else
        ++it;
    }
  }
  for (auto& retired : released)
    retired.object = std::monostate{};
}

void CVulkanDevice::CreatePhysicalDevice(const vk::raii::Instance& instance,
                                         const vk::raii::SurfaceKHR& surface,
                                         uint32_t instanceApiVersion)
{
  // a discrete GPU is preferred over an integrated one, then the order of the driver decides
  const auto rank = [](vk::PhysicalDeviceType type)
  {
    switch (type)
    {
      case vk::PhysicalDeviceType::eDiscreteGpu:
        return 3;
      case vk::PhysicalDeviceType::eIntegratedGpu:
        return 2;
      case vk::PhysicalDeviceType::eVirtualGpu:
        return 1;
      default:
        return 0;
    }
  };

  const vk::raii::PhysicalDevice* best{nullptr};
  auto physicalDevices = instance.enumeratePhysicalDevices();
  for (const auto& candidate : physicalDevices)
  {
    const auto extensions = candidate.enumerateDeviceExtensionProperties();
    const bool swapchain = std::any_of(
        extensions.begin(), extensions.end(), [](const auto& extension)
        { return std::string_view(extension.extensionName) == VK_KHR_SWAPCHAIN_EXTENSION_NAME; });

    const auto families = candidate.getQueueFamilyProperties();
    bool graphics = false;
    bool present = false;
    for (uint32_t i = 0; i < families.size(); i++)
    {
      graphics = graphics || (families[i].queueFlags & vk::QueueFlagBits::eGraphics);
      present = present || candidate.getSurfaceSupportKHR(i, *surface);
    }

    if (!swapchain || !graphics || !present)
      continue;

    if (!best ||
        rank(candidate.getProperties().deviceType) > rank(best->getProperties().deviceType))
      best = &candidate;
  }

  if (!best)
    throw std::runtime_error("no GPU can draw to the surface");

  m_physicalDevice = std::make_unique<vk::raii::PhysicalDevice>(instance, **best);

  m_capabilities = std::make_unique<CVulkanCapabilities>(*m_physicalDevice, instanceApiVersion);
  m_shaderCompiler = std::make_unique<CVulkanShaderCompiler>(m_capabilities->GetApiVersion());
  const vk::PhysicalDeviceProperties& properties = m_capabilities->GetProperties();

  CLog::Log(LOGDEBUG, "[VULKAN] API Version: {}.{}.{}", VK_VERSION_MAJOR(properties.apiVersion),
            VK_VERSION_MINOR(properties.apiVersion), VK_VERSION_PATCH(properties.apiVersion));
  CLog::Log(LOGDEBUG, "[VULKAN] Driver Version: {}.{}.{}",
            VK_VERSION_MAJOR(properties.driverVersion), VK_VERSION_MINOR(properties.driverVersion),
            VK_VERSION_PATCH(properties.driverVersion));
  CLog::Log(LOGDEBUG, "[VULKAN] Vendor ID: {:#4x}", properties.vendorID);
  CLog::Log(LOGDEBUG, "[VULKAN] Device ID: {:#4x}", properties.deviceID);
  CLog::Log(LOGDEBUG, "[VULKAN] Device Type: {}", vk::to_string(properties.deviceType));
  CLog::Log(LOGDEBUG, "[VULKAN] Device Name: {}", properties.deviceName.data());
}

void CVulkanDevice::CreateLogicalDevice(const vk::raii::SurfaceKHR& surface)
{
  m_queueFamilyProperties = m_physicalDevice->getQueueFamilyProperties();

  m_graphicsQueueFamilyIndex =
      std::distance(m_queueFamilyProperties.begin(),
                    std::find_if(m_queueFamilyProperties.begin(), m_queueFamilyProperties.end(),
                                 [](const vk::QueueFamilyProperties& qfp)
                                 { return qfp.queueFlags & vk::QueueFlagBits::eGraphics; }));

  // one queue for both is preferred
  m_presentQueueFamilyIndex = m_graphicsQueueFamilyIndex;
  if (!m_physicalDevice->getSurfaceSupportKHR(m_presentQueueFamilyIndex, *surface))
  {
    for (uint32_t i = 0; i < m_queueFamilyProperties.size(); i++)
    {
      if (m_physicalDevice->getSurfaceSupportKHR(i, *surface))
      {
        m_presentQueueFamilyIndex = i;
        break;
      }
    }
  }

  // the selection only takes a GPU that has it
  m_capabilities->Enable(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

  float queuePriority{0.0f};

  std::set<uint32_t> queueFamilyIndices = {m_graphicsQueueFamilyIndex, m_presentQueueFamilyIndex};

  std::vector<vk::DeviceQueueCreateInfo> queueCreateInfos;
  for (const auto& queueFamilyIndex : queueFamilyIndices)
  {
    vk::DeviceQueueCreateInfo deviceQueueCreateInfo;
    deviceQueueCreateInfo.setQueueFamilyIndex(queueFamilyIndex).setQueuePriorities(queuePriority);

    queueCreateInfos.emplace_back(deviceQueueCreateInfo);
  }

  vk::DeviceCreateInfo deviceCreateInfo;
  deviceCreateInfo.setQueueCreateInfos(queueCreateInfos)
      .setPEnabledExtensionNames(m_capabilities->GetEnabledExtensions());

  m_device = std::make_unique<vk::raii::Device>(*m_physicalDevice, deviceCreateInfo);

  m_graphicsQueue =
      std::make_unique<vk::raii::Queue>(m_device->getQueue(m_graphicsQueueFamilyIndex, 0));
  m_presentQueue =
      std::make_unique<vk::raii::Queue>(m_device->getQueue(m_presentQueueFamilyIndex, 0));

  LoadPipelineCache();
}

void CVulkanDevice::LoadPipelineCache()
{
  // the driver ignores data that is not from this device and driver version
  std::vector<uint8_t> data;
  if (XFILE::CFile file; file.LoadFile(std::string(PIPELINE_CACHE_PATH), data) < 0)
    data.clear();

  vk::PipelineCacheCreateInfo createInfo;
  createInfo.setInitialDataSize(data.size()).setPInitialData(data.empty() ? nullptr : data.data());
  m_pipelineCache = std::make_unique<vk::raii::PipelineCache>(*m_device, createInfo);
}

void CVulkanDevice::SavePipelineCache()
{
  if (!m_pipelineCache)
    return;

  try
  {
    const std::vector<uint8_t> data = m_pipelineCache->getData();

    const std::string path{PIPELINE_CACHE_PATH};
    XFILE::CDirectory::Create(URIUtils::GetDirectory(path));
    if (XFILE::CFile file; file.OpenForWrite(path, true))
    {
      if (file.Write(data.data(), data.size()) != static_cast<ssize_t>(data.size()))
      {
        file.Close();
        XFILE::CFile::Delete(path);
      }
    }
  }
  catch (const vk::SystemError& err)
  {
    CLog::LogF(LOGWARNING, "the pipeline cache is not saved: {}", err.what());
  }
}

std::optional<vk::SurfaceFormatKHR> CVulkanDevice::ChooseSurfaceFormat(
    const std::vector<vk::SurfaceFormatKHR>& available)
{
  const auto format =
      std::ranges::find_if(available,
                           [](const vk::SurfaceFormatKHR& candidate)
                           {
                             return candidate.format == vk::Format::eB8G8R8A8Unorm &&
                                    candidate.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear;
                           });

  if (format == available.end())
    return std::nullopt;

  return *format;
}

void CVulkanDevice::CreateSwapChain(const vk::raii::SurfaceKHR& surface, const vk::Extent2D& extent)
{
  const auto format = ChooseSurfaceFormat(m_physicalDevice->getSurfaceFormatsKHR(*surface));
  if (!format)
    throw std::runtime_error("no format available");

  // stays set until CreateSyncObjects(), so that a failed rebuild is retried
  m_swapchainOutOfDate = true;
  // nothing is drawn to a held image while the rebuild is failing
  m_imageAcquired = false;

  m_surfaceFormat.format = format->format;
  m_surfaceFormat.colorSpace = format->colorSpace;
  const vk::SurfaceCapabilitiesKHR surfaceCapabilities =
      m_physicalDevice->getSurfaceCapabilitiesKHR(*surface);

  vk::SharingMode sharingMode{vk::SharingMode::eExclusive};
  std::vector<uint32_t> queueFamilyIndices{m_graphicsQueueFamilyIndex, m_presentQueueFamilyIndex};

  if (m_graphicsQueueFamilyIndex != m_presentQueueFamilyIndex)
  {
    sharingMode = vk::SharingMode::eConcurrent;
  }

  // Kodi paces its own frames. Mailbox never blocks the acquire, the always supported FIFO
  // can stall it on compositors that do not release buffers while the surface is idle.
  const auto presentModes = m_physicalDevice->getSurfacePresentModesKHR(*surface);
  const vk::PresentModeKHR presentMode =
      std::ranges::find(presentModes, vk::PresentModeKHR::eMailbox) != presentModes.end()
          ? vk::PresentModeKHR::eMailbox
          : vk::PresentModeKHR::eFifo;

  vk::SwapchainCreateInfoKHR swapChainCreateInfo;
  swapChainCreateInfo.setSurface(*surface)
      .setMinImageCount(m_imageCount != 0 ? m_imageCount : surfaceCapabilities.minImageCount)
      .setImageFormat(m_surfaceFormat.format)
      .setImageColorSpace(m_surfaceFormat.colorSpace)
      .setImageExtent(extent)
      .setImageArrayLayers(1)
      .setImageUsage(vk::ImageUsageFlagBits::eColorAttachment)
      .setImageSharingMode(sharingMode)
      .setQueueFamilyIndices(queueFamilyIndices)
      .setPreTransform(surfaceCapabilities.currentTransform)
      .setCompositeAlpha(vk::CompositeAlphaFlagBitsKHR::eOpaque)
      .setPresentMode(presentMode)
      .setClipped(true);

  // a swapchain is retired even when creating its replacement fails
  const auto oldSwapchain = std::move(m_swapChain);
  if (oldSwapchain)
    swapChainCreateInfo.setOldSwapchain(*(*oldSwapchain));

  m_swapChain = std::make_unique<vk::raii::SwapchainKHR>(*m_device, swapChainCreateInfo);

  m_images = m_swapChain->getImages();

  // the image count of the first swapchain is asked for again
  if (m_imageCount != 0 && m_images.size() != m_imageCount)
    CLog::Log(LOGWARNING, "[VULKAN] the swapchain has {} images instead of {}", m_images.size(),
              m_imageCount);
  m_imageCount = static_cast<uint32_t>(m_images.size());

  m_imageViews.clear();
  m_imageViews.reserve(m_images.size());

  vk::ComponentMapping componentMapping;
  componentMapping.setR(vk::ComponentSwizzle::eR)
      .setG(vk::ComponentSwizzle::eG)
      .setB(vk::ComponentSwizzle::eB)
      .setA(vk::ComponentSwizzle::eA);

  vk::ImageSubresourceRange subResourceRange;
  subResourceRange.setAspectMask(vk::ImageAspectFlagBits::eColor)
      .setBaseMipLevel(0)
      .setLevelCount(1)
      .setBaseArrayLayer(0)
      .setLayerCount(1);

  for (auto image : m_images)
  {
    vk::ImageViewCreateInfo imageViewCreateInfo;
    imageViewCreateInfo.setImage(image)
        .setViewType(vk::ImageViewType::e2D)
        .setFormat(m_surfaceFormat.format)
        .setComponents(componentMapping)
        .setSubresourceRange(subResourceRange);

    m_imageViews.emplace_back(m_device->createImageView(imageViewCreateInfo));
  }

  m_extent = extent;
  m_projection = glm::orthoLH(0.0f, extent.width - 1.0f, 0.0f, extent.height - 1.0f, -1.0f, 1.0f);
  SetViewport(CRect(0, 0, extent.width, extent.height));
}

void CVulkanDevice::SetViewport(const CRect& rect)
{
  m_viewport = vk::Viewport(rect.x1, rect.y1, rect.Width(), rect.Height(), 0.0f, 1.0f);

  // the viewport also limits drawing, as it does with OpenGL
  SetScissor(rect);
}

void CVulkanDevice::GetViewport(CRect& rect) const
{
  rect = CRect(m_viewport.x, m_viewport.y, m_viewport.x + m_viewport.width,
               m_viewport.y + m_viewport.height);
}

void CVulkanDevice::SetScissor(const CRect& rect)
{
  // a scissor outside of the framebuffer is invalid
  const int x1 = std::clamp(MathUtils::round_int(static_cast<double>(rect.x1)), 0,
                            static_cast<int>(m_extent.width));
  const int y1 = std::clamp(MathUtils::round_int(static_cast<double>(rect.y1)), 0,
                            static_cast<int>(m_extent.height));
  const int x2 = std::clamp(MathUtils::round_int(static_cast<double>(rect.x2)), x1,
                            static_cast<int>(m_extent.width));
  const int y2 = std::clamp(MathUtils::round_int(static_cast<double>(rect.y2)), y1,
                            static_cast<int>(m_extent.height));

  m_scissor =
      vk::Rect2D({x1, y1}, {static_cast<uint32_t>(x2 - x1), static_cast<uint32_t>(y2 - y1)});
}

void CVulkanDevice::ResetScissor()
{
  SetScissor(CRect(0, 0, m_extent.width, m_extent.height));
}

void CVulkanDevice::CreateSyncObjects()
{
  // a semaphore that was waited on by a failed present cannot be reused
  m_imageAvailableSemaphores.clear();
  m_renderFinishedSemaphores.clear();
  m_imagesInFlightFences.clear();
  m_imageAcquired = false;
  m_frameSubmitted = false;

  vk::FenceCreateInfo fenceCreateInfo{vk::FenceCreateFlagBits::eSignaled};

  for (auto& fence : m_inFlightFences)
  {
    m_imageAvailableSemaphores.emplace_back(m_device->createSemaphore(vk::SemaphoreCreateInfo()));
    fence = std::make_unique<vk::raii::Fence>(m_device->createFence(fenceCreateInfo));
  }

  // the presentation of an image waits for it, so there is one for every image
  for (size_t i = 0; i < m_images.size(); i++)
    m_renderFinishedSemaphores.emplace_back(m_device->createSemaphore(vk::SemaphoreCreateInfo()));

  m_swapchainOutOfDate = false;
}

void CVulkanDevice::CreateCommandPool()
{
  if (!m_commandPool)
    m_commandPool = CreateUniqueCommandPool();

  if (!m_resources)
    m_resources = std::make_unique<CVulkanResources>(*this);
}

std::unique_ptr<vk::raii::CommandPool> CVulkanDevice::CreateUniqueCommandPool()
{
  vk::CommandPoolCreateInfo commandPoolCreateInfo;
  commandPoolCreateInfo.setFlags(vk::CommandPoolCreateFlagBits::eResetCommandBuffer)
      .setQueueFamilyIndex(m_graphicsQueueFamilyIndex);

  return std::make_unique<vk::raii::CommandPool>(*m_device, commandPoolCreateInfo);
}

void CVulkanDevice::CreateRenderTarget()
{
  vk::Format stencilFormat = vk::Format::eUndefined;
  for (const auto candidate :
       {vk::Format::eS8Uint, vk::Format::eD24UnormS8Uint, vk::Format::eD32SfloatS8Uint})
  {
    if (m_physicalDevice->getFormatProperties(candidate).optimalTilingFeatures &
        vk::FormatFeatureFlagBits::eDepthStencilAttachment)
    {
      stencilFormat = candidate;
      break;
    }
  }
  if (stencilFormat == vk::Format::eUndefined)
    throw std::runtime_error("no stencil format available");

  vk::ImageAspectFlags aspect = vk::ImageAspectFlagBits::eStencil;
  if (stencilFormat != vk::Format::eS8Uint)
    aspect |= vk::ImageAspectFlagBits::eDepth;

  // the stencil is only used within the render pass, so all frames share one image
  m_stencilAttachment.reset();
  StencilAttachment& attachment = m_stencilAttachment.emplace();
  std::tie(attachment.image, attachment.memory) = m_resources->CreateImage(
      m_extent, stencilFormat, vk::ImageTiling::eOptimal,
      vk::ImageUsageFlagBits::eDepthStencilAttachment, vk::MemoryPropertyFlagBits::eDeviceLocal);

  vk::ImageViewCreateInfo viewCreateInfo;
  viewCreateInfo.setImage(**attachment.image)
      .setViewType(vk::ImageViewType::e2D)
      .setFormat(stencilFormat)
      .setSubresourceRange(vk::ImageSubresourceRange(aspect, 0, 1, 0, 1));
  attachment.view = MakeUnique<vk::raii::ImageView>(*m_device, viewCreateInfo);

  std::vector<vk::ImageView> views;
  for (const auto& view : m_imageViews)
    views.emplace_back(*view);

  m_renderTarget = std::make_unique<CVulkanRenderTarget>(
      *m_device, m_surfaceFormat.format, m_extent, views, stencilFormat, **attachment.view,
      vk::ImageLayout::ePresentSrcKHR);
  ResetFramePasses();
}

void CVulkanDevice::ResetFramePasses()
{
  m_passes.clear();
  m_passes.push_back({m_renderTarget.get(), m_imageIndex, {}});
}

bool CVulkanDevice::Begin()
{
  // the GUI still has to run its frames, so that animations and window changes complete
  if (m_deviceLost)
  {
    auto& frame = CurrentFrameResources();
    frame.secondaryCommandBuffersUsed = 0;
    frame.vertexOffset = 0;
    // nothing runs on the GPU any more and the frame number no longer advances
    ReleaseRetired(ReleaseMode::All);
    return true;
  }

  try
  {
    bool begun = false;
    if (!TryAllocate("acquiring the image of the frame", [&] { begun = BeginFrame(); }))
    {
      m_swapchainOutOfDate = true;
      // nothing else waits when nothing is rendered
      KODI::TIME::Sleep(100ms);
    }
    return begun;
  }
  catch (const vk::DeviceLostError& err)
  {
    OnDeviceLost(err);
    return false;
  }
}

bool CVulkanDevice::BeginFrame()
{
  // A frame that drew nothing is not presented, so its image is still held
  if (m_imageAcquired)
    return true;

  vk::Result res = m_device->waitForFences(**m_inFlightFences[m_currentFrame], VK_TRUE,
                                           std::numeric_limits<uint64_t>::max());
  if (res != vk::Result::eSuccess)
    throw std::runtime_error("waitForFences failed");

  ReleaseRetired(ReleaseMode::FramesDone);

  auto& frame = CurrentFrameResources();
  frame.secondaryCommandBuffersUsed = 0;
  frame.vertexOffset = 0;

  try
  {
    auto [result, index] =
        m_swapChain->acquireNextImage(1000000000, *m_imageAvailableSemaphores[m_currentFrame]);

    // a timeout is not an error but acquired nothing, the semaphore will not be signaled
    if (result != vk::Result::eSuccess && result != vk::Result::eSuboptimalKHR)
    {
      CLog::LogF(LOGWARNING, "acquiring a swapchain image failed: {}", vk::to_string(result));
      return false;
    }

    m_acquiredSuboptimal = result == vk::Result::eSuboptimalKHR;
    m_imageIndex = index;
    m_passes.front().framebufferIndex = index;
    m_imageAcquired = true;
  }
  catch (const vk::OutOfDateKHRError&)
  {
    m_swapchainOutOfDate = true;
    return false;
  }

  return true;
}

void CVulkanDevice::End()
{
  if (m_deviceLost)
  {
    ResetFramePasses();
    return;
  }

  try
  {
    if (!TryAllocate("finishing the frame", [this] { EndFrame(); }))
    {
      // the fence of the dropped frame may never signal, rebuilding the swapchain replaces it
      ResetFramePasses();
      m_swapchainOutOfDate = true;
      m_imageAcquired = false;
    }
  }
  catch (const vk::DeviceLostError& err)
  {
    OnDeviceLost(err);
  }
}

void CVulkanDevice::EndFrame()
{
  // Nothing can be drawn to an image that was not acquired
  if (!m_imageAcquired)
  {
    ResetFramePasses();
    return;
  }

  // Nothing was drawn: the image is in an undefined layout and cannot be presented
  if (std::ranges::all_of(m_passes, [](const FramePass& pass) { return pass.buffers.empty(); }))
    return;

  auto it = m_imagesInFlightFences.find(m_imageIndex);
  if (it != m_imagesInFlightFences.end())
  {
    vk::Result res = m_device->waitForFences(**m_imagesInFlightFences[m_imageIndex], VK_TRUE,
                                             std::numeric_limits<uint64_t>::max());

    if (res != vk::Result::eSuccess)
      throw std::runtime_error("waitForFences failed");
  }

  m_imagesInFlightFences[m_imageIndex] = &*m_inFlightFences[m_currentFrame];

  RecordFrameCommandBuffer();

  vk::PipelineStageFlags pipelineStageFlags(vk::PipelineStageFlagBits::eColorAttachmentOutput);

  vk::SubmitInfo submitInfo;
  submitInfo.setWaitSemaphores(*m_imageAvailableSemaphores[m_currentFrame])
      .setWaitDstStageMask(pipelineStageFlags)
      .setCommandBuffers(*m_frameCommandBuffers[m_imageIndex])
      .setSignalSemaphores(*m_renderFinishedSemaphores[m_imageIndex]);

  m_device->resetFences(**m_inFlightFences[m_currentFrame]);

  m_graphicsQueue->submit(submitInfo, **m_inFlightFences[m_currentFrame]);
  m_imageAcquired = false;
  m_frameSubmitted = true;
}

void CVulkanDevice::RecordFrameCommandBuffer()
{
  // the swapchain can come back with another number of images
  if (m_frameCommandBuffers.size() != m_images.size())
  {
    vk::CommandBufferAllocateInfo commandBufferAllocateInfo;
    commandBufferAllocateInfo.setCommandPool(*(*m_commandPool))
        .setLevel(vk::CommandBufferLevel::ePrimary)
        .setCommandBufferCount(m_images.size());

    m_frameCommandBuffers = m_device->allocateCommandBuffers(commandBufferAllocateInfo);
  }

  auto& commandBuffer = m_frameCommandBuffers[m_imageIndex];
  commandBuffer.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));

  const std::array<vk::ClearValue, 2> clearValues{};
  for (const auto& pass : m_passes)
  {
    if (pass.buffers.empty())
      continue;

    vk::RenderPassBeginInfo renderPassBeginInfo(
        *pass.target->GetRenderPass(), *pass.target->GetFramebuffer(pass.framebufferIndex),
        vk::Rect2D({0, 0}, pass.target->GetExtent()), clearValues);

    // all draws of a pass are recorded as secondary buffers, so that it is a single render pass
    commandBuffer.beginRenderPass(renderPassBeginInfo,
                                  vk::SubpassContents::eSecondaryCommandBuffers);
    commandBuffer.executeCommands(pass.buffers);
    commandBuffer.endRenderPass();
  }
  commandBuffer.end();
}

bool CVulkanDevice::Present()
{
  if (m_deviceLost)
    return false;

  try
  {
    return PresentFrame();
  }
  catch (const vk::DeviceLostError& err)
  {
    OnDeviceLost(err);
    return false;
  }
}

bool CVulkanDevice::PresentFrame()
{
  if (!m_frameSubmitted)
    return false;

  m_frameSubmitted = false;

  vk::PresentInfoKHR presentInfo;
  presentInfo.setWaitSemaphores(*m_renderFinishedSemaphores[m_imageIndex])
      .setSwapchains(*(*m_swapChain))
      .setImageIndices(m_imageIndex);

  const auto present = [&]
  {
    // Suboptimal still shows the frame. The compositor may prefer other buffers, so the
    // swapchain is rebuilt, but only once as it can stay suboptimal
    const vk::Result result = m_presentQueue->presentKHR(presentInfo);
    const bool suboptimal = m_acquiredSuboptimal || result == vk::Result::eSuboptimalKHR;
    if (suboptimal && !m_rebuiltForSuboptimal)
      m_swapchainOutOfDate = true;
    m_rebuiltForSuboptimal = suboptimal;
  };

  try
  {
    if (!TryAllocate("presenting the frame", present))
      m_swapchainOutOfDate = true;
  }
  catch (const vk::OutOfDateKHRError&)
  {
    m_swapchainOutOfDate = true;
  }

  m_currentFrame = (m_currentFrame + 1) % FRAMES_IN_FLIGHT;

  ResetFramePasses();
  m_frameNumber++;

  return true;
}

bool CVulkanDevice::AllocateFrameVertices(const std::vector<Vertex>& vertices,
                                          vk::Buffer& buffer,
                                          vk::DeviceSize& offset)
{
  constexpr vk::DeviceSize frameVertexBufferSize = 8 * 1024 * 1024;

  // the splash draws even if BeginRender() failed
  if (!m_imageAcquired)
    return false;

  auto& frame = CurrentFrameResources();

  if (!frame.vertexBuffer &&
      !TryAllocate("the vertex buffer of the frame",
                   [&]
                   {
                     auto [newBuffer, memory] = m_resources->CreateBuffer(
                         frameVertexBufferSize, vk::BufferUsageFlagBits::eVertexBuffer,
                         vk::MemoryPropertyFlagBits::eHostVisible |
                             vk::MemoryPropertyFlagBits::eHostCoherent);
                     frame.vertexData =
                         static_cast<uint8_t*>(memory->mapMemory(0, frameVertexBufferSize));
                     frame.vertexBuffer = std::move(newBuffer);
                     frame.vertexMemory = std::move(memory);
                   }))
    return false;

  const vk::DeviceSize size = sizeof(Vertex) * vertices.size();
  if (frame.vertexOffset + size > frameVertexBufferSize)
  {
    CLog::LogF(LOGWARNING, "the vertex buffer of the frame is full");
    return false;
  }

  std::ranges::copy(vertices, reinterpret_cast<Vertex*>(frame.vertexData + frame.vertexOffset));

  buffer = **frame.vertexBuffer;
  offset = frame.vertexOffset;
  frame.vertexOffset += size;

  return true;
}

vk::raii::CommandBuffer& CVulkanDevice::AcquireFrameCommandBuffer()
{
  auto& frame = CurrentFrameResources();

  if (frame.secondaryCommandBuffersUsed == frame.secondaryCommandBuffers.size())
  {
    vk::CommandBufferAllocateInfo commandBufferAllocateInfo;
    commandBufferAllocateInfo.setCommandPool(*(*m_commandPool))
        .setLevel(vk::CommandBufferLevel::eSecondary)
        .setCommandBufferCount(1);

    auto buffers = m_device->allocateCommandBuffers(commandBufferAllocateInfo);
    frame.secondaryCommandBuffers.emplace_back(std::move(buffers.front()));
  }

  return frame.secondaryCommandBuffers[frame.secondaryCommandBuffersUsed++];
}

void CVulkanDevice::ClearColor(const std::array<float, 4>& color)
{
  if (!m_imageAcquired)
    return;

  TryAllocate("clearing the background",
              [&]
              {
                auto& commandBuffer = AcquireFrameCommandBuffer();

                const auto& target = GetRenderTarget();
                vk::CommandBufferInheritanceInfo inheritanceInfo(
                    *target.GetRenderPass(), 0, *target.GetFramebuffer(GetFramebufferIndex()));
                commandBuffer.begin(
                    vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eRenderPassContinue |
                                                   vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
                                               &inheritanceInfo));

                const vk::ClearAttachment attachment(vk::ImageAspectFlagBits::eColor, 0,
                                                     vk::ClearValue(vk::ClearColorValue(color)));
                const vk::ClearRect rect(m_scissor, 0, 1);
                commandBuffer.clearAttachments(attachment, rect);
                commandBuffer.end();

                AddFrameCommandBuffer(commandBuffer);
              });
}
