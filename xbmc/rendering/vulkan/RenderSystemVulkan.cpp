/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderSystemVulkan.h"

#include "CompileInfo.h"
#include "VulkanShader.h"
#include "guilib/GUIImage.h"
#include "guilib/GUITextureVulkan.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <glm/gtc/matrix_transform.hpp>
#include <vulkan/vulkan_raii.hpp>

using namespace KODI::RENDERING::VULKAN;
using namespace std::chrono_literals;

namespace
{
constexpr std::string_view VALIDATION_LAYER = "VK_LAYER_KHRONOS_validation";

//! The validation layer is used unless KODI_VULKAN_VALIDATION is set to 0
bool ValidationWanted()
{
  const char* value = std::getenv("KODI_VULKAN_VALIDATION");
  return value == nullptr || std::string_view(value) != "0";
}

std::string GetVendorName(uint32_t vendorId)
{
  switch (vendorId)
  {
    case 0x1002:
      return "AMD";
    case 0x10DE:
      return "NVIDIA";
    case 0x8086:
      return "Intel";
    case 0x13B5:
      return "ARM";
    case 0x5143:
      return "Qualcomm";
    default:
      return fmt::format("{:#06x}", vendorId);
  }
}
} // namespace

CRenderSystemVulkan::CRenderSystemVulkan() = default;

bool CRenderSystemVulkan::InitRenderSystem()
{
  if (m_initialized)
    return true;

  // a missing loader, driver or extension is reported by an exception
  try
  {
    m_context = std::make_unique<vk::raii::Context>();

    // the newest version the loader has, up to 1.3: what the device offers beyond 1.0 can only be
    // asked for by an instance that has that version
    m_apiVersion = std::min(m_context->enumerateInstanceVersion(), VK_API_VERSION_1_3);

    vk::ApplicationInfo appInfo;
    appInfo.setPApplicationName(CCompileInfo::GetAppName())
        .setApplicationVersion(0)
        .setPEngineName(nullptr)
        .setEngineVersion(0)
        .setApiVersion(m_apiVersion);

    std::vector<const char*> layers;
    if (ValidationWanted())
    {
      const auto available = m_context->enumerateInstanceLayerProperties();
      if (std::ranges::any_of(available, [](const vk::LayerProperties& layer)
                              { return layer.layerName.data() == VALIDATION_LAYER; }))
        layers.emplace_back(VALIDATION_LAYER.data());
      else
        CLog::Log(LOGWARNING, "[VULKAN] The validation layer {} is not installed",
                  VALIDATION_LAYER);
    }

    const auto availableExtensions = m_context->enumerateInstanceExtensionProperties();
    m_hasDebugUtils = std::ranges::any_of(
        availableExtensions, [](const vk::ExtensionProperties& extension)
        { return std::string_view(extension.extensionName) == VK_EXT_DEBUG_UTILS_EXTENSION_NAME; });
    if (m_hasDebugUtils)
      m_instanceExtensions.emplace_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    vk::InstanceCreateInfo instanceCreateInfo;
    instanceCreateInfo.setPApplicationInfo(&appInfo)
        .setPEnabledLayerNames(layers)
        .setPEnabledExtensionNames(m_instanceExtensions);

    m_instance = std::make_unique<vk::raii::Instance>(*m_context, instanceCreateInfo);
  }
  catch (const std::exception& err)
  {
    CLog::LogF(LOGERROR, "{}", err.what());
    return false;
  }

  CGUITextureVulkan::Register(m_quadDrawer);

  m_initialized = true;

  return true;
}

bool CRenderSystemVulkan::DestroyRenderSystem()
{
  m_splashImage.reset();
  CGUITexture::UnregisterDrawQuad();
  m_quadDrawer.Release();

  // the shaders own pipelines and samplers that submitted frames can still use
  if (m_device)
    m_device->WaitIdle();
  m_shaders.clear();

  m_device.reset();
  m_nativeSurface.reset();

  return true;
}

bool CRenderSystemVulkan::ResetRenderSystem(int width, int height)
{
  m_width = width;
  m_height = height;

  auto extent = vk::Extent2D(width, height);

  try
  {
    if (!m_debug && m_hasDebugUtils)
    {
      m_debug = std::make_unique<CVulkanDebug>(*m_instance);
    }

    if (!m_device)
    {
      m_device = std::make_unique<CVulkanDevice>();
      m_device->CreatePhysicalDevice(*m_instance, *m_nativeSurface, m_apiVersion);
      m_device->CreateLogicalDevice(*m_nativeSurface);

      const auto& capabilities = m_device->GetCapabilities();
      const auto& properties = capabilities.GetProperties();
      m_RenderRenderer = properties.deviceName.data();
      m_RenderVendor = GetVendorName(properties.vendorID);
      m_RenderVersionMajor = VK_VERSION_MAJOR(capabilities.GetApiVersion());
      m_RenderVersionMinor = VK_VERSION_MINOR(capabilities.GetApiVersion());
      m_RenderVersion = fmt::format("{}.{}.{}", VK_VERSION_MAJOR(properties.apiVersion),
                                    VK_VERSION_MINOR(properties.apiVersion),
                                    VK_VERSION_PATCH(properties.apiVersion));
      m_maxTextureSize = capabilities.GetLimits().maxImageDimension2D;
    }

    m_device->WaitIdle();

    m_device->CreateSwapChain(*m_nativeSurface, extent);
    m_device->CreateCommandPool();
    m_device->CreateRenderTarget();
    m_device->CreateSyncObjects();
    // a state saved for the previous swapchain must not bring back its viewport
    m_stateBlocks.clear();
    UpdateProjection();

    constexpr std::array<VULKANSHADER, 5> shaders = {
        VULKANSHADER::TEXTURE,
        VULKANSHADER::MULTI,
        VULKANSHADER::FONTS,
        VULKANSHADER::TEXTURE_NOBLEND,
        VULKANSHADER::MULTI_BLENDCOLOR,
    };

    for (VULKANSHADER shader : shaders)
    {
      auto it = m_shaders.find(shader);
      if (it == m_shaders.end())
      {
        m_shaders[shader] = std::make_unique<CVulkanShader>(*m_device, shader);
        m_shaders[shader]->InitializeShader();
      }
    }
  }
  catch (vk::SystemError& err)
  {
    CLog::LogF(LOGERROR, "vk::SystemError: {}", err.what());
    return false;
  }
  catch (std::runtime_error& err)
  {
    CLog::LogF(LOGERROR, "std::runtime_error: {}", err.what());
    return false;
  }
  catch (...)
  {
    CLog::LogF(LOGERROR, "unknown error");
    return false;
  }

  return true;
}

bool CRenderSystemVulkan::BeginRender()
{
  // the window can have been resized since the swapchain was made
  const vk::Extent2D size(m_width, m_height);
  if (!m_device->IsDeviceLost() &&
      (m_device->NeedsSwapchainRecreate() || m_device->GetExtent() != size) &&
      !ResetRenderSystem(m_width, m_height))
  {
    // nothing else waits when nothing is rendered, and the rebuild is tried again next frame
    KODI::TIME::Sleep(100ms);
    return false;
  }

  return m_device->Begin();
}

bool CRenderSystemVulkan::EndRender()
{
  m_device->End();

  return true;
}

bool CRenderSystemVulkan::Present()
{
  return m_device->Present();
}

bool CRenderSystemVulkan::ClearBuffers(KODI::UTILS::COLOR::Color color)
{
  if (!m_device)
    return false;

  m_device->ClearColor({((color >> 16) & 0xFF) / 255.0f, ((color >> 8) & 0xFF) / 255.0f,
                        (color & 0xFF) / 255.0f, ((color >> 24) & 0xFF) / 255.0f});
  return true;
}

bool CRenderSystemVulkan::IsExtSupported(const char* extension) const
{
  return m_device && m_device->GetCapabilities().IsEnabled(extension);
}

void CRenderSystemVulkan::SetViewPort(const CRect& viewPort)
{
  if (m_device)
    m_device->SetViewport(viewPort);
}

void CRenderSystemVulkan::GetViewPort(CRect& viewPort)
{
  if (m_device)
    m_device->GetViewport(viewPort);
}

void CRenderSystemVulkan::SetScissors(const CRect& rect)
{
  if (m_device)
    m_device->SetScissor(rect);
}

void CRenderSystemVulkan::ResetScissors()
{
  if (m_device)
    m_device->ResetScissor();
}

void CRenderSystemVulkan::CaptureStateBlock()
{
  if (!m_device)
    return;

  StateBlock state;
  m_device->GetViewport(state.viewport);
  const vk::Rect2D scissor = m_device->GetScissor();
  state.scissor = CRect(scissor.offset.x, scissor.offset.y, scissor.offset.x + scissor.extent.width,
                        scissor.offset.y + scissor.extent.height);
  state.projection = m_device->GetProjection();
  m_stateBlocks.emplace_back(state);
}

void CRenderSystemVulkan::ApplyStateBlock()
{
  if (!m_device || m_stateBlocks.empty())
    return;

  const StateBlock& state = m_stateBlocks.back();
  m_device->SetViewport(state.viewport);
  m_device->SetScissor(state.scissor);
  m_device->SetProjection(state.projection);
  m_stateBlocks.pop_back();
}

void CRenderSystemVulkan::SetCameraPosition(const CPoint& camera,
                                            int screenWidth,
                                            int screenHeight,
                                            float stereoFactor)
{
  m_camera = Camera{camera, screenWidth, screenHeight, stereoFactor};
  UpdateProjection();
}

void CRenderSystemVulkan::UpdateProjection()
{
  if (!m_device || !m_camera)
    return;

  CRect viewport;
  m_device->GetViewport(viewport);

  const float w = viewport.Width() * 0.5f;
  const float h = viewport.Height() * 0.5f;
  const CPoint offset =
      m_camera->position - CPoint(m_camera->screenWidth * 0.5f, m_camera->screenHeight * 0.5f);

  // the same view and frustum as OpenGL, the GUI is drawn at z = 0 with y pointing down
  const glm::mat4 view =
      glm::translate(glm::mat4(1.0f),
                     glm::vec3(-(w + offset.x - m_camera->stereoFactor), h + offset.y, 0.0f)) *
      glm::lookAt(glm::vec3(0.0f, 0.0f, -2.0f * h), glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
  const glm::mat4 frustum =
      glm::frustum((-w - offset.x) * 0.5f, (w - offset.x) * 0.5f, (-h + offset.y) * 0.5f,
                   (h + offset.y) * 0.5f, h, 100.0f * h);

  // OpenGL clip space has y up and z from -w to w, Vulkan has y down and z from 0 to w
  const glm::mat4 clip(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f,
                       0.0f, 0.0f, 0.5f, 1.0f);

  m_device->SetProjection(clip * frustum * view);
}

void CRenderSystemVulkan::Project(float& x, float& y, float& z)
{
  if (!m_device)
    return;

  CRect viewport;
  m_device->GetViewport(viewport);

  const glm::vec4 clip = m_device->GetProjection() * glm::vec4(x, y, z, 1.0f);
  if (clip.w == 0.0f)
    return;

  const glm::vec3 ndc = glm::vec3(clip) / clip.w;
  x = viewport.x1 + (ndc.x * 0.5f + 0.5f) * viewport.Width();
  y = viewport.y1 + (ndc.y * 0.5f + 0.5f) * viewport.Height();
  z = 0;
}

CVulkanShader& CRenderSystemVulkan::GetShader(VULKANSHADER method)
{
  return *m_shaders[method];
}
