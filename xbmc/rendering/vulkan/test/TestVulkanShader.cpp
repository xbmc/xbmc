/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "rendering/vulkan/VulkanShader.h"
#include "rendering/vulkan/VulkanShaderCompiler.h"

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
constexpr uint32_t SPIRV_MAGIC = 0x07230203;
}

TEST(TestVulkanShader, CompilesEveryVariant)
{
  CVulkanShaderCompiler compiler(VK_API_VERSION_1_1);
  std::set<std::vector<uint32_t>> fragmentShaders;
  size_t variants{0};

  for (const VULKANSHADER method : {VULKANSHADER::TEXTURE, VULKANSHADER::MULTI, VULKANSHADER::FONTS,
                                    VULKANSHADER::TEXTURE_NOBLEND, VULKANSHADER::MULTI_BLENDCOLOR})
  {
    SCOPED_TRACE(static_cast<int>(method));
    const std::vector<std::string> defines = GetDefines(method);

    const auto vertex = compiler.Compile("texture.vert", vk::ShaderStageFlagBits::eVertex, defines);
    const auto fragment =
        compiler.Compile("texture.frag", vk::ShaderStageFlagBits::eFragment, defines);
    ASSERT_FALSE(vertex.empty());
    ASSERT_FALSE(fragment.empty());
    EXPECT_EQ(SPIRV_MAGIC, vertex.front());
    EXPECT_EQ(SPIRV_MAGIC, fragment.front());

    fragmentShaders.insert(fragment);
    ++variants;
  }

  // a define the shader doesn't know would silently select another variant
  EXPECT_EQ(variants, fragmentShaders.size());
}

TEST(TestVulkanShader, VertexShaderPassesSecondTexture)
{
  CVulkanShaderCompiler compiler(VK_API_VERSION_1_1);
  const auto single = compiler.Compile("texture.vert", vk::ShaderStageFlagBits::eVertex,
                                       GetDefines(VULKANSHADER::TEXTURE));
  const auto multi = compiler.Compile("texture.vert", vk::ShaderStageFlagBits::eVertex,
                                      GetDefines(VULKANSHADER::MULTI));
  EXPECT_NE(single, multi);
}

TEST(TestVulkanShader, StencilCompareMask)
{
  EXPECT_EQ(0U, GetStencilCompareMask(STENCIL_LAYER::NONE));
  EXPECT_EQ(0U, GetStencilCompareMask(STENCIL_LAYER::INVALID));
  EXPECT_EQ(0x01U, GetStencilCompareMask(STENCIL_LAYER::LAYER0));
  EXPECT_EQ(0x40U, GetStencilCompareMask(STENCIL_LAYER::LAYER6));
}
