/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/TextureVulkan.h"

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

TEST(TestTextureVulkan, Format)
{
  EXPECT_EQ(vk::Format::eB8G8R8A8Unorm, GetVulkanFormat(KD_TEX_FMT_SDR_BGRA8));
  EXPECT_EQ(vk::Format::eR5G6B5UnormPack16, GetVulkanFormat(KD_TEX_FMT_SDR_R5G6B5));
  // there is no format for it
  EXPECT_EQ(vk::Format::eUndefined, GetVulkanFormat(KD_TEX_FMT_SDR_RGB8));
}
