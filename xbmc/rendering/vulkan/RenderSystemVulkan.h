/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VulkanDebug.h"
#include "VulkanDevice.h"
#include "VulkanShader.h"
#include "VulkanShaders.h"
#include "guilib/GUIQuadDrawerVulkan.h"
#include "rendering/RenderSystem.h"
#include "utils/ColorUtils.h"

#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace KODI
{
namespace RENDERING
{
namespace VULKAN
{

class CRenderSystemVulkan : public CRenderSystemBase
{
public:
  CRenderSystemVulkan();
  ~CRenderSystemVulkan() = default;

  bool InitRenderSystem() override;
  bool DestroyRenderSystem() override;
  bool ResetRenderSystem(int width, int height) override;

  bool BeginRender() override;
  bool EndRender() override;

  //! \brief Present the frame, false if nothing was drawn
  bool Present();

  bool ClearBuffers(KODI::UTILS::COLOR::Color color) override;
  bool IsExtSupported(const char* extension) const override;

  void SetViewPort(const CRect& viewPort);
  void GetViewPort(CRect& viewPort);

  void SetScissors(const CRect& rect);
  void ResetScissors() override;

  void CaptureStateBlock() override;
  void ApplyStateBlock() override;
  void SetCameraPosition(const CPoint& camera,
                         int screenWidth,
                         int screenHeight,
                         float stereoFactor = 0.f) override;
  void Project(float& x, float& y, float& z) override;

  CVulkanDevice& GetDevice() { return *m_device; }

  CVulkanShader& GetShader(VULKANSHADER method);

protected:
  virtual bool CreateSurface() = 0;

  int m_width{0};
  int m_height{0};

  std::vector<const char*> m_instanceExtensions;
  bool m_hasDebugUtils{false};

  uint32_t m_apiVersion{VK_API_VERSION_1_0};
  std::unique_ptr<vk::raii::Context> m_context;
  std::unique_ptr<vk::raii::Instance> m_instance;
  std::unique_ptr<vk::raii::SurfaceKHR> m_nativeSurface;

private:
  struct Camera
  {
    CPoint position;
    int screenWidth;
    int screenHeight;
    float stereoFactor;
  };

  //! \brief The viewport, the scissor and the projection a state block saves
  struct StateBlock
  {
    CRect viewport;
    CRect scissor;
    glm::mat4 projection;
  };

  void UpdateProjection();

  std::optional<Camera> m_camera;
  std::vector<StateBlock> m_stateBlocks;

  std::map<VULKANSHADER, std::unique_ptr<CVulkanShader>> m_shaders;

  bool m_initialized{false};

  std::unique_ptr<CVulkanDebug> m_debug;
  std::unique_ptr<CVulkanDevice> m_device;
  CGUIQuadDrawerVulkan m_quadDrawer;
};

} // namespace VULKAN
} // namespace RENDERING
} // namespace KODI
