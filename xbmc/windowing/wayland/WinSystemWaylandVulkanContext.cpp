/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemWaylandVulkanContext.h"

#include "ServiceBroker.h"
#include "guilib/IDirtyRegionSolver.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"
#include "windowing/wayland/Connection.h"

#include <chrono>

#include <vulkan/vulkan_raii.hpp>

using namespace KODI::WINDOWING::WAYLAND;
using namespace std::chrono_literals;

void CWinSystemWaylandVulkanContext::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandVulkanContext::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandVulkanContext>();
}

CWinSystemWaylandVulkanContext::CWinSystemWaylandVulkanContext()
  : KODI::RENDERING::VULKAN::CRenderSystemVulkan()
{
  m_instanceExtensions.emplace_back(VK_KHR_SURFACE_EXTENSION_NAME);
  m_instanceExtensions.emplace_back(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
}

bool CWinSystemWaylandVulkanContext::InitWindowSystem()
{
  if (!CWinSystemWayland::InitWindowSystem())
    return false;

  if (!CRenderSystemVulkan::InitRenderSystem())
    return false;

  return true;
}

bool CWinSystemWaylandVulkanContext::CreateNewWindow(const std::string& name,
                                                     bool fullScreen,
                                                     RESOLUTION_INFO& res)
{
  if (!CWinSystemWayland::CreateNewWindow(name, fullScreen, res))
    return false;

  // a surface only takes one color management object and the Vulkan WSI needs it
  ReleaseColorManagementSurface();

  if (!CreateSurface())
    return false;

  if (!ResetRenderSystem(res.iWidth, res.iHeight))
    return false;

  return true;
}

bool CWinSystemWaylandVulkanContext::DestroyWindow()
{
  DestroyRenderSystem();

  return CWinSystemWayland::DestroyWindow();
}

void CWinSystemWaylandVulkanContext::PresentRender(bool rendered, bool videoLayer)
{
  PrepareFramePresentation();

  if (!Present())
  {
    // For presentation feedback: Get notification of the next vblank even
    // when contents did not change
    GetMainSurface().commit();
    // Make sure it reaches the compositor
    GetConnection()->GetDisplay().flush();
  }

  FinishFramePresentation();

  // an idle GUI doesn't need the refresh rate of the display, an input event ends the wait early
  if (!rendered)
    WaitForEvent(40ms);
}

int CWinSystemWaylandVulkanContext::GetBufferAge()
{
  // The render pass clears the whole image, so the dirty region modes that draw only parts of it
  // can't be used. The GUI draws everything for an age above the 10 frames it keeps regions for.
  const int algorithm =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_guiAlgorithmDirtyRegions;
  if (algorithm == DIRTYREGION_SOLVER_UNION || algorithm == DIRTYREGION_SOLVER_COST_REDUCTION)
    return 11;

  return CWinSystemWayland::GetBufferAge();
}

void CWinSystemWaylandVulkanContext::SetContextSize(CSizeInt size)
{
  // the swapchain follows with the next frame
  m_width = size.Width();
  m_height = size.Height();
}

bool CWinSystemWaylandVulkanContext::CreateSurface()
{
  vk::WaylandSurfaceCreateInfoKHR surfaceCreateInfo({}, this->GetConnection()->GetDisplay(),
                                                    this->GetMainSurface());

  try
  {
    m_nativeSurface = std::make_unique<vk::raii::SurfaceKHR>(*m_instance, surfaceCreateInfo);
  }
  catch (const vk::SystemError& err)
  {
    CLog::LogF(LOGERROR, "{}", err.what());
    return false;
  }

  return true;
}
