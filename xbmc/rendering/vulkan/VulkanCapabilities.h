/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string_view>
#include <vector>

#include <vulkan/vulkan_raii.hpp>

namespace KODI
{
namespace RENDERING
{
namespace VULKAN
{

/*!
 \brief What a physical device offers, and the extensions that are enabled on its device

 Extensions and features have to be chosen when the device is created, so whatever a later
 feature needs is requested here: Enable() before CVulkanDevice::CreateLogicalDevice() uses the list.
 */
class CVulkanCapabilities
{
public:
  //! \param instanceApiVersion the version the instance was created with
  CVulkanCapabilities(const vk::raii::PhysicalDevice& physicalDevice, uint32_t instanceApiVersion);

  //! \brief The version both the instance and the device support
  uint32_t GetApiVersion() const { return m_apiVersion; }
  const vk::PhysicalDeviceProperties& GetProperties() const { return m_properties; }
  const vk::PhysicalDeviceLimits& GetLimits() const { return m_properties.limits; }

  bool IsExtensionAvailable(std::string_view extension) const;

  //! \brief Enable an extension of the device if it is available, true if it is enabled
  bool Enable(const char* extension);
  bool IsEnabled(std::string_view extension) const;
  const std::vector<const char*>& GetEnabledExtensions() const { return m_enabled; }

private:
  uint32_t m_apiVersion{VK_API_VERSION_1_0};
  vk::PhysicalDeviceProperties m_properties;
  std::vector<vk::ExtensionProperties> m_extensions;
  std::vector<const char*> m_enabled;
};

} // namespace VULKAN
} // namespace RENDERING
} // namespace KODI
