/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TextureVulkan.h"

#include "ServiceBroker.h"
#include "rendering/vulkan/VulkanResources.h"
#include "utils/MemUtils.h"
#include "utils/log.h"

#include <atomic>

using namespace KODI::RENDERING::VULKAN;

vk::Format KODI::RENDERING::VULKAN::GetVulkanFormat(KD_TEX_FMT format)
{
  switch (format)
  {
    case KD_TEX_FMT_SDR_R8:
      return vk::Format::eR8Unorm;
    case KD_TEX_FMT_SDR_RG8:
      return vk::Format::eR8G8Unorm;
    case KD_TEX_FMT_SDR_R5G6B5:
      return vk::Format::eR5G6B5UnormPack16;
    case KD_TEX_FMT_SDR_RGB5_A1:
      return vk::Format::eR5G5B5A1UnormPack16;
    case KD_TEX_FMT_SDR_RGBA4:
      return vk::Format::eR4G4B4A4UnormPack16;
    case KD_TEX_FMT_SDR_RGBA8:
      return vk::Format::eR8G8B8A8Unorm;
    case KD_TEX_FMT_SDR_BGRA8:
      return vk::Format::eB8G8R8A8Unorm;
    case KD_TEX_FMT_HDR_R16f:
      return vk::Format::eR16Sfloat;
    case KD_TEX_FMT_HDR_RG16f:
      return vk::Format::eR16G16Sfloat;
    case KD_TEX_FMT_HDR_R11F_G11F_B10F:
      return vk::Format::eB10G11R11UfloatPack32;
    case KD_TEX_FMT_HDR_RGB9_E5:
      return vk::Format::eE5B9G9R9UfloatPack32;
    case KD_TEX_FMT_HDR_RGB10_A2:
      return vk::Format::eA2B10G10R10UnormPack32;
    case KD_TEX_FMT_HDR_RGBA16f:
      return vk::Format::eR16G16B16A16Sfloat;
    case KD_TEX_FMT_S3TC_RGB8:
      return vk::Format::eBc1RgbUnormBlock;
    case KD_TEX_FMT_S3TC_RGB8_A1:
      return vk::Format::eBc1RgbaUnormBlock;
    case KD_TEX_FMT_S3TC_RGB8_A4:
      return vk::Format::eBc2UnormBlock;
    case KD_TEX_FMT_S3TC_RGBA8:
      return vk::Format::eBc3UnormBlock;
    case KD_TEX_FMT_RGTC_R11:
      return vk::Format::eBc4UnormBlock;
    case KD_TEX_FMT_RGTC_RG11:
      return vk::Format::eBc5UnormBlock;
    case KD_TEX_FMT_BPTC_RGB16F:
      return vk::Format::eBc6HUfloatBlock;
    case KD_TEX_FMT_BPTC_RGBA8:
      return vk::Format::eBc7UnormBlock;
    case KD_TEX_FMT_ETC1_RGB8:
    case KD_TEX_FMT_ETC2_RGB8:
      return vk::Format::eEtc2R8G8B8UnormBlock;
    case KD_TEX_FMT_ETC2_RGB8_A1:
      return vk::Format::eEtc2R8G8B8A1UnormBlock;
    case KD_TEX_FMT_ETC2_RGBA8:
      return vk::Format::eEtc2R8G8B8A8UnormBlock;
    case KD_TEX_FMT_ETC2_R11:
      return vk::Format::eEacR11UnormBlock;
    case KD_TEX_FMT_ETC2_RG11:
      return vk::Format::eEacR11G11UnormBlock;
    default:
      // RGB8 has no 24 bit format that has to be supported, and CTexture can't convert it, so
      // such a texture can't be loaded
      return vk::Format::eUndefined;
  }
}

namespace
{
vk::ComponentMapping GetComponentMapping(KD_TEX_SWIZ swizzle)
{
  using S = vk::ComponentSwizzle;
  switch (swizzle)
  {
    case KD_TEX_SWIZ_RGB1:
      return {S::eR, S::eG, S::eB, S::eOne};
    case KD_TEX_SWIZ_RRR1:
      return {S::eR, S::eR, S::eR, S::eOne};
    case KD_TEX_SWIZ_111R:
      return {S::eOne, S::eOne, S::eOne, S::eR};
    case KD_TEX_SWIZ_RRRG:
      return {S::eR, S::eR, S::eR, S::eG};
    case KD_TEX_SWIZ_RRRR:
      return {S::eR, S::eR, S::eR, S::eR};
    case KD_TEX_SWIZ_GGG1:
      return {S::eG, S::eG, S::eG, S::eOne};
    case KD_TEX_SWIZ_111G:
      return {S::eOne, S::eOne, S::eOne, S::eG};
    case KD_TEX_SWIZ_GGGA:
      return {S::eG, S::eG, S::eG, S::eA};
    case KD_TEX_SWIZ_GGGG:
      return {S::eG, S::eG, S::eG, S::eG};
    default:
      // the SDF encodings are decoded by shaders that the Vulkan backend doesn't have yet
      return {};
  }
}
} // namespace

std::unique_ptr<CTexture> CTexture::CreateTexture(unsigned int width,
                                                  unsigned int height,
                                                  XB_FMT format)
{
  return std::make_unique<CTextureVulkan>(width, height, format);
}

CTextureVulkan::CTextureVulkan(unsigned int width, unsigned int height, XB_FMT format)
  : CTexture(width, height, format),
    m_renderSystem(static_cast<KODI::RENDERING::VULKAN::CRenderSystemVulkan*>(
        CServiceBroker::GetRenderSystem()))
{
}

CTextureVulkan::~CTextureVulkan() = default;

void CTextureVulkan::LoadToGPU()
{
  // there are pixels when the texture is new or was changed
  if (!m_pixels)
    return;

  auto& resources = m_renderSystem->GetDevice().GetResources();
  vk::Format format = GetVulkanFormat(m_textureFormat);
  const vk::Extent2D extent(m_textureWidth, m_textureHeight);

  std::vector<uint8_t> blank;
  const void* pixels = m_pixels;
  vk::DeviceSize size = static_cast<vk::DeviceSize>(GetPitch()) * GetRows();

  if (format == vk::Format::eUndefined || !resources.SupportsFormat(format))
  {
    CLog::LogF(LOGERROR, "unsupported texture format {:#x}", static_cast<int>(m_textureFormat));
    format = vk::Format::eB8G8R8A8Unorm;
    blank.resize(static_cast<size_t>(m_textureWidth) * m_textureHeight * 4);
    pixels = blank.data();
    size = blank.size();
  }

  // without an image view the texture isn't drawn, which is left so if there is no memory
  m_imageView.reset();
  m_imageViewId = 0;

  TryAllocate("a texture",
              [&]
              {
                std::tie(m_image, m_deviceMemory) = resources.CreateImage(
                    extent, format, vk::ImageTiling::eOptimal,
                    vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
                    vk::MemoryPropertyFlagBits::eDeviceLocal);

                resources.UploadImage(*m_image, extent, pixels, size);

                m_imageView = resources.CreateImageView(*m_image, format,
                                                        GetComponentMapping(m_textureSwizzle));
                static std::atomic<uint64_t> lastImageViewId{0};
                m_imageViewId = ++lastImageViewId;
              });

  if (!m_bCacheMemory)
  {
    KODI::MEMORY::AlignedFree(m_pixels);
    m_pixels = nullptr;
  }

  m_loadedToGPU = true;
}

bool CTextureVulkan::SupportsFormat(KD_TEX_FMT textureFormat, KD_TEX_SWIZ textureSwizzle)
{
  const vk::Format format = GetVulkanFormat(textureFormat);
  return format != vk::Format::eUndefined &&
         m_renderSystem->GetDevice().GetResources().SupportsFormat(format);
}
