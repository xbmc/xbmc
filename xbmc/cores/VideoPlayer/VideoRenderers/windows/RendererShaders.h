/*
 *  Copyright (C) 2017-2019 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
#pragma once

#include "RendererHQ.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"

#include <map>
#include <memory>

#include <d3d11_4.h>

extern "C"
{
#include <libavutil/pixfmt.h>
}

#define PLANE_Y 0
#define PLANE_U 1
#define PLANE_V 2
#define PLANE_UV 1

enum RenderMethod;
class CDolbyVisionEffect;

class CRendererShaders : public CRendererHQ, private ID3DResource
{
  class CRenderBufferImpl;
  struct PlaneCache;

public:
  ~CRendererShaders() override;

  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;
  bool Configure(const VideoPicture& picture, float fps, unsigned orientation) override;
  bool ChangePictureSize(const VideoPicture& picture) override;

  static CRendererBase* Create(CVideoSettings& videoSettings);
  static void GetWeight(std::map<RenderMethod, int>& weights, const VideoPicture& picture);

  /*!
   * \brief The formats the renderer draws as they are, which a decoder need not convert first.
   */
  static std::vector<AVPixelFormat> GetRenderFormats();

protected:
  explicit CRendererShaders(CVideoSettings& videoSettings);
  void RenderImpl(CD3DTexture& target, CRect& sourceRect, CPoint(&destPoints)[4], uint32_t flags) override;
  void CheckVideoParameters() override;
  bool HueSaturationInConversion() const override { return true; }
  void UpdateVideoFilters() override;
  CRenderBuffer* CreateBuffer() override;
  static bool IsHWPicSupported(const VideoPicture& picture);

private:
  void OnDestroyDevice(bool fatal) override { ResetShaderResources(); }
  void OnCreateDevice() override {}
  void ResetShaderResources();
  static AVColorPrimaries GetSrcPrimaries(AVColorPrimaries srcPrimaries, unsigned int width, unsigned int height);
  DXGI_FORMAT CalcIntermediateTargetFormat() const;
#if defined(TARGET_WINDOWS_STORE)
  void ResetDolbyVisionEffect();
  bool RenderDolbyVision(CD3DTexture& target, CRenderBuffer* buf);
  void DisableDolbyVisionEffect(const char* reason);
  bool UploadDolbyVisionFrame(CRenderBuffer* buf);

  std::unique_ptr<CDolbyVisionEffect> m_dvEffect;
  ID3D11Texture2D* m_dvOutput = nullptr;
  ID3D11Texture2D* m_dvCopiedTarget{nullptr}; // holds the current m_dvOutput
  uint64_t m_dvFrameIdx = UINT64_MAX; // last frame fed to the effect
  bool m_dvEffectDolbyVisionOutput = false; // m_DolbyVisionOutput when the effect was opened
  int m_dvEffectProfile = -1;
  int m_dvEffectCompatibilityId = -1;
  CD3DTexture m_dvUpload; // P010 copy of a software decoded frame
#endif

  // The render buffers own the cache so Flush(false) releases it with the last buffer.
  std::weak_ptr<PlaneCache> m_planeCache;
  AVColorPrimaries m_srcPrimaries = AVCOL_PRI_BT709;
  std::unique_ptr<CYUV2RGBShader> m_colorShader;
  AVColorTransferCharacteristic m_colorShaderHueSat = AVCOL_TRC_UNSPECIFIED;
};

class CRendererShaders::CRenderBufferImpl : public CRenderBuffer
{
public:
  explicit CRenderBufferImpl(CRendererShaders& renderer);
  ~CRenderBufferImpl();

  void AppendPicture(const VideoPicture& picture) override;
  bool UploadBuffer() override;
  HRESULT GetResource(ID3D11Resource** ppResource, unsigned* index) const override;
  unsigned GetViewCount() const override;
  ID3D11View* GetView(unsigned viewIdx) override;
  void ReleasePicture() override;
  void ResetViews();

private:
  bool UploadFromGPU();
  bool UploadFromBuffer() const;

  unsigned m_viewCount = 0;
  CD3DTexture m_textures[YuvImage::MAX_PLANES];
  std::shared_ptr<PlaneCache> m_planeCache;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_planes[2];
};
