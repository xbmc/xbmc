/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VulkanDebug.h"

#include "utils/log.h"

#include <fmt/format.h>
#include <vulkan/vulkan_raii.hpp>

using namespace KODI::RENDERING::VULKAN;

namespace
{
VkBool32 debugUtilsMessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                                     VkDebugUtilsMessageTypeFlagsEXT messageTypes,
                                     VkDebugUtilsMessengerCallbackDataEXT const* callbackData,
                                     void* /*pUserData*/)
{
  std::string message =
      fmt::format("\nMessageIDName: {}\nMessageIDNumber: {}\nMessage: {}",
                  callbackData->pMessageIdName ? callbackData->pMessageIdName : "",
                  callbackData->messageIdNumber, callbackData->pMessage);

  if (callbackData->queueLabelCount > 0)
  {
    message += "\n\tQueue Labels:";
    for (uint32_t i = 0; i < callbackData->queueLabelCount; i++)
      message += fmt::format("\n\t\tlabelName = <{}>", callbackData->pQueueLabels[i].pLabelName);
  }

  if (callbackData->cmdBufLabelCount > 0)
  {
    message += "\n\tCommandBuffer Labels:";
    for (uint32_t i = 0; i < callbackData->cmdBufLabelCount; i++)
      message += fmt::format("\n\t\tlabelName = <{}>", callbackData->pCmdBufLabels[i].pLabelName);
  }

  if (callbackData->objectCount > 0)
  {
    message += "\n\tObjects:";
    for (uint32_t i = 0; i < callbackData->objectCount; i++)
    {
      const VkDebugUtilsObjectNameInfoEXT& object = callbackData->pObjects[i];
      message += fmt::format("\n\t\tObject: {}\n\t\t\tobjectType: {}\n\t\t\tobjectHandle: {}", i,
                             vk::to_string(static_cast<vk::ObjectType>(object.objectType)),
                             object.objectHandle);
      if (object.pObjectName)
        message += fmt::format("\n\t\t\tobjectName: <{}>", object.pObjectName);
    }
  }

  CLog::Log(LOGDEBUG, "VULKAN: [{}] {}{}",
            vk::to_string(static_cast<vk::DebugUtilsMessageSeverityFlagBitsEXT>(messageSeverity)),
            vk::to_string(static_cast<vk::DebugUtilsMessageTypeFlagsEXT>(messageTypes)), message);

  return VK_FALSE;
}
} // namespace

CVulkanDebug::CVulkanDebug(const vk::raii::Instance& instance)
{
  vk::DebugUtilsMessageSeverityFlagsEXT messageSeverityFlags(
      vk::DebugUtilsMessageSeverityFlagBitsEXT::eError |
      vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning);

  vk::DebugUtilsMessageTypeFlagsEXT messageTypeFlags(
      vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
      vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
      vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance);

  vk::DebugUtilsMessengerCreateInfoEXT createInfo;
  createInfo.setMessageSeverity(messageSeverityFlags)
      .setMessageType(messageTypeFlags)
      .setPfnUserCallback(&debugUtilsMessengerCallback);

  m_debug = std::make_unique<vk::raii::DebugUtilsMessengerEXT>(instance, createInfo);
}
