/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "RendererShaders.h"
#include "cores/VideoPlayer/VideoRenderers/WinRenderer.h"

#include <array>
#include <cstdint>
#include <memory>

class CAddonVideoProcessor;
struct VIDEO_PROCESSOR_STREAM;
struct VIDEO_PROCESSOR_TEXTURES;
struct VideoProcessorSource;

/*!
 * \brief Uses the renderer below for the pictures of a video processor add-on.
 */
class CWinRendererVideoProcessor : public CWinRenderer
{
public:
  static void Register();

  bool ConfigChanged(const VideoPicture& picture) override;
  bool ChangePictureSize(const VideoPicture& picture) override { return false; }

protected:
  CRendererBase* SelectRenderer(const VideoPicture& picture) override;

private:
  std::shared_ptr<CAddonVideoProcessor> m_processor;
};

/*!
 * \brief Converts the textures that a video processor add-on renders to RGB.
 */
class CRendererVideoProcessor : public CRendererShaders
{
public:
  static bool Describe(const VideoPicture& picture,
                       VIDEO_PROCESSOR_STREAM& stream,
                       std::shared_ptr<void>& device);

  CRendererVideoProcessor(CVideoSettings& videoSettings,
                          std::shared_ptr<CAddonVideoProcessor> processor);
  ~CRendererVideoProcessor() override;

  bool Configure(const VideoPicture& picture, float fps, unsigned orientation) override;

protected:
  CRenderBuffer* CreateBuffer() override;
  void OnDestroyDevice(bool fatal) override;
  void OnCreateDevice() override;

private:
  class CBuffer;

  struct Source
  {
    uint64_t id{0};
    CD3DTexture planes[YuvImage::MAX_PLANES]; //!< of a picture in memory
    Microsoft::WRL::ComPtr<ID3D11Texture2D> copy; //!< of a decoder's picture
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> views[YuvImage::MAX_PLANES];
  };

  bool GetTextures(const VideoProcessorSource& source, VIDEO_PROCESSOR_TEXTURES& textures);
  bool Upload(const VideoProcessorSource& source, Source& target) const;
  static bool Copy(const VideoProcessorSource& source, Source& target);

  std::shared_ptr<CAddonVideoProcessor> m_processor;
  bool m_planar{true};
  int m_textureBits{8}; //!< depth of source textures that need scaling, otherwise 8
  std::array<Source, 2> m_sources; //!< the current and the next picture
  CBuffer* m_rendered{nullptr}; //!< the add-on only keeps the textures of its latest picture
};
