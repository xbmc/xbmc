/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VulkanCapabilities.h"
#include "VulkanRenderTarget.h"
#include "VulkanShaderCompiler.h"
#include "utils/Geometry.h"
#include "utils/log.h"

#include <array>
#include <atomic>
#include <concepts>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <vulkan/vulkan_raii.hpp>

namespace KODI
{
namespace RENDERING
{
namespace VULKAN
{

struct Vertex;
class CVulkanDevice;
class CVulkanResources;

//! \brief The objects that the device can retire, monostate is one that is destroyed
using CVulkanRetired = std::variant<std::monostate,
                                    std::unique_ptr<vk::raii::Buffer>,
                                    std::unique_ptr<vk::raii::CommandBuffer>,
                                    std::unique_ptr<vk::raii::DescriptorPool>,
                                    std::unique_ptr<vk::raii::DescriptorSet>,
                                    std::unique_ptr<vk::raii::DeviceMemory>,
                                    std::unique_ptr<vk::raii::Image>,
                                    std::unique_ptr<vk::raii::ImageView>>;

//! \brief The types of the objects that the device can retire
template<typename T>
concept Retirable = std::constructible_from<CVulkanRetired, std::unique_ptr<T>>;

/*!
 * \brief Hands an object to the device when it is released, so that it is destroyed once the
 *        frames that can use it are done
 */
struct CVulkanRetire
{
  CVulkanDevice* device{nullptr};

  template<Retirable T>
  void operator()(T* object) const;
};

//! \brief Owns a GPU resource that is destroyed after the frames in flight are done with it
template<Retirable T>
using CVulkanUnique = std::unique_ptr<T, CVulkanRetire>;

class CVulkanDevice
{
public:
  //! \brief The number of frames the CPU can be ahead of the GPU
  static constexpr uint32_t FRAMES_IN_FLIGHT{2};

  CVulkanDevice();
  ~CVulkanDevice();

  //! \brief Wait for the GPU and destroy everything that was retired
  void WaitIdle();

  template<Retirable T, typename... Args>
  CVulkanUnique<T> MakeUnique(Args&&... args)
  {
    return CVulkanUnique<T>(new T(std::forward<Args>(args)...), CVulkanRetire{this});
  }

  //! \brief Destroy the object once no frame in flight can use it, can be called from any thread
  template<Retirable T>
  void Retire(std::unique_ptr<T> object)
  {
    AddRetired(CVulkanRetired(std::move(object)));
  }

  //! \brief Select the GPU that can draw to the surface
  //! \param instanceApiVersion the version the instance was created with
  void CreatePhysicalDevice(const vk::raii::Instance& instance,
                            const vk::raii::SurfaceKHR& surface,
                            uint32_t instanceApiVersion);
  void CreateLogicalDevice(const vk::raii::SurfaceKHR& surface);
  void CreateSwapChain(const vk::raii::SurfaceKHR& surface, const vk::Extent2D& extent);
  void CreateRenderTarget();

  void CreateCommandPool();
  CVulkanResources& GetResources() { return *m_resources; }

  /*!
   * \brief Copy vertices to a per frame buffer that is recycled once the frame is presented
   * \return false if there is no image to draw to, the buffer for this frame is full or the
   *         driver has no memory for it
   */
  bool AllocateFrameVertices(const std::vector<Vertex>& vertices,
                             vk::Buffer& buffer,
                             vk::DeviceSize& offset);

  //! \brief A secondary command buffer that is recycled once the frame is presented
  vk::raii::CommandBuffer& AcquireFrameCommandBuffer();
  void ClearColor(const std::array<float, 4>& color);

  void CreateSyncObjects();

  /*!
   * \brief Acquire the image of the frame
   *
   * Returns false if there is none to draw to: the swapchain has to be recreated, no image
   * became free in time, the driver had no memory for it, or the device was lost during the call. Once the device is lost it
   * returns true, so that the GUI still runs its frames.
   */
  bool Begin();
  void End();
  //! \brief Present the frame, false if no frame was submitted
  bool Present();

  //! \brief The GPU stopped responding: frames still run but what is drawn is dropped, and the
  //!        device does not recover
  bool IsDeviceLost() const { return m_deviceLost; }
  void OnDeviceLost(const vk::DeviceLostError& err);

  /*!
   * \brief Set when the swapchain has to be made again: it no longer matches the surface, the
   *        compositor prefers other buffers, or the driver had no memory for a frame, whose fence
   *        and semaphores can't be used again
   */
  bool NeedsSwapchainRecreate() const { return m_swapchainOutOfDate; }

  void AddFrameCommandBuffer(const vk::raii::CommandBuffer& commandBuffer)
  {
    m_passes.back().buffers.emplace_back(*commandBuffer);
  }

  CVulkanCapabilities& GetCapabilities() { return *m_capabilities; }
  CVulkanShaderCompiler& GetShaderCompiler() { return *m_shaderCompiler; }
  vk::raii::PipelineCache& GetPipelineCache() { return *m_pipelineCache; }

  vk::raii::Device& GetDevice() { return *m_device; }
  vk::raii::PhysicalDevice& GetPhysicalDevice() { return *m_physicalDevice; }
  vk::raii::Queue& GetGraphicsQueue() { return *m_graphicsQueue; }
  vk::raii::CommandPool& GetCommandPool() { return *m_commandPool; }

  //! \brief The viewport and the scissor rectangle the draws are recorded with
  //! \param rect in pixels, with the origin at the top left
  void SetViewport(const CRect& rect);
  void GetViewport(CRect& rect) const;
  void SetScissor(const CRect& rect);
  void ResetScissor();
  const vk::Viewport& GetViewport() const { return m_viewport; }
  const vk::Rect2D& GetScissor() const { return m_scissor; }

  //! \brief The projection the draws are recorded with, as a push constant
  void SetProjection(const glm::mat4& projection) { m_projection = projection; }
  const glm::mat4& GetProjection() const { return m_projection; }

  //! \brief The size of the swapchain images
  const vk::Extent2D& GetExtent() const { return m_extent; }

  //! \brief The target that draws are recorded for
  const CVulkanRenderTarget& GetRenderTarget() const { return *m_passes.back().target; }
  //! \brief The framebuffer of the current target that draws are recorded for
  uint32_t GetFramebufferIndex() const { return m_passes.back().framebufferIndex; }

private:
  //! \brief The format and color space of the swapchain, none if the surface has no usable one
  static std::optional<vk::SurfaceFormatKHR> ChooseSurfaceFormat(
      const std::vector<vk::SurfaceFormatKHR>& available);

  std::unique_ptr<vk::raii::CommandPool> CreateUniqueCommandPool();
  void LoadPipelineCache();
  void SavePipelineCache();
  bool BeginFrame();
  void EndFrame();
  bool PresentFrame();
  void RecordFrameCommandBuffer();

  std::unique_ptr<vk::raii::PhysicalDevice> m_physicalDevice;
  std::unique_ptr<CVulkanCapabilities> m_capabilities;
  std::unique_ptr<CVulkanShaderCompiler> m_shaderCompiler;
  std::vector<vk::QueueFamilyProperties> m_queueFamilyProperties;

  uint32_t m_graphicsQueueFamilyIndex{0};
  uint32_t m_presentQueueFamilyIndex{0};

  std::unique_ptr<vk::raii::Device> m_device;
  std::unique_ptr<vk::raii::PipelineCache> m_pipelineCache;

  std::unique_ptr<vk::raii::Queue> m_graphicsQueue;
  std::unique_ptr<vk::raii::Queue> m_presentQueue;

  vk::SurfaceFormatKHR m_surfaceFormat;

  std::unique_ptr<vk::raii::SwapchainKHR> m_swapChain;
  std::vector<vk::Image> m_images;
  std::vector<vk::raii::ImageView> m_imageViews;

  //! \brief The stencil attachment of the render target, shared by the swapchain images
  struct StencilAttachment
  {
    CVulkanUnique<vk::raii::Image> image;
    CVulkanUnique<vk::raii::DeviceMemory> memory;
    CVulkanUnique<vk::raii::ImageView> view;
  };
  std::optional<StencilAttachment> m_stencilAttachment;

  std::unique_ptr<CVulkanRenderTarget> m_renderTarget;

  std::unique_ptr<vk::raii::CommandPool> m_commandPool;
  std::unique_ptr<CVulkanResources> m_resources;

  //! \brief The draws of a frame that go to one target, recorded as secondary command buffers
  struct FramePass
  {
    const CVulkanRenderTarget* target;
    uint32_t framebufferIndex;
    std::vector<vk::CommandBuffer> buffers;
  };
  //! \brief The passes of the frame in the order they run, the last is the one draws are added to
  std::vector<FramePass> m_passes;
  //! \brief Start the passes of the next frame with the swapchain pass
  void ResetFramePasses();
  std::vector<vk::raii::CommandBuffer> m_frameCommandBuffers;

  struct RetiredObject
  {
    uint64_t frame;
    CVulkanRetired object;
  };
  std::mutex m_retiredMutex;
  std::vector<RetiredObject> m_retired;
  void AddRetired(CVulkanRetired object);

  enum class ReleaseMode
  {
    FramesDone, //!< only what the frames that are done with it could use
    All, //!< everything, when nothing runs on the GPU
  };
  void ReleaseRetired(ReleaseMode mode);

  // recorded and written by one frame, reused once its fence has signaled
  struct FrameResources
  {
    std::vector<vk::raii::CommandBuffer> secondaryCommandBuffers;
    size_t secondaryCommandBuffersUsed{0};

    CVulkanUnique<vk::raii::Buffer> vertexBuffer;
    CVulkanUnique<vk::raii::DeviceMemory> vertexMemory;
    uint8_t* vertexData{nullptr};
    vk::DeviceSize vertexOffset{0};
  };
  std::array<FrameResources, FRAMES_IN_FLIGHT> m_frameResources;
  FrameResources& CurrentFrameResources() { return m_frameResources[m_currentFrame]; }

  std::atomic<uint64_t> m_frameNumber{0};

  std::array<std::unique_ptr<vk::raii::Fence>, FRAMES_IN_FLIGHT> m_inFlightFences;
  std::map<uint32_t, vk::raii::Fence*> m_imagesInFlightFences;
  std::vector<vk::raii::Semaphore> m_imageAvailableSemaphores;
  std::vector<vk::raii::Semaphore> m_renderFinishedSemaphores;

  glm::mat4 m_projection{1.0f};

  vk::Extent2D m_extent;
  vk::Viewport m_viewport;
  vk::Rect2D m_scissor;

  uint32_t m_imageIndex = 0;
  bool m_imageAcquired{false};
  bool m_swapchainOutOfDate{false};
  bool m_acquiredSuboptimal{false};
  bool m_rebuiltForSuboptimal{false};
  uint32_t m_imageCount{0};
  bool m_frameSubmitted{false};
  bool m_deviceLost{false};
  uint32_t m_currentFrame = 0;
};

template<Retirable T>
void CVulkanRetire::operator()(T* object) const
{
  if (!device)
  {
    delete object;
    return;
  }

  device->Retire(std::unique_ptr<T>(object));
}

/*!
 * \brief Run \p allocate, only logging it if the driver refuses it memory
 *
 * Returns false if it did, for the caller to leave out what needed the memory.
 */
template<typename F>
bool TryAllocate(const char* what, F&& allocate)
{
  const auto refused = [what](const vk::SystemError& err)
  { CLog::Log(LOGERROR, "[VULKAN] no memory for {}: {}", what, err.what()); };

  try
  {
    std::forward<F>(allocate)();
    return true;
  }
  catch (const vk::OutOfDeviceMemoryError& err)
  {
    refused(err);
  }
  catch (const vk::OutOfHostMemoryError& err)
  {
    refused(err);
  }
  catch (const vk::MemoryMapFailedError& err)
  {
    refused(err);
  }
  return false;
}

} // namespace VULKAN
} // namespace RENDERING
} // namespace KODI
