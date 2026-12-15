/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BaseRenderer.h"
#include "FrameBufferObject.h"
#include "RenderFlags.h"
#include "RenderInfo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoSettings.h"
#include "guilib/Shader.h"
#include "windowing/GraphicContext.h"

#include <atomic>
#include <chrono>
#include <vector>

#include "system_gl.h"

extern "C" {
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
}

class CRenderSystemGLES;

class CTexture;
namespace Shaders
{
namespace GLES
{
class BaseYUV2RGBGLSLShader;
class BaseVideoFilterShader;
}
} // namespace Shaders

enum RenderMethod
{
  RENDER_GLSL = 0x01,
  RENDER_CUSTOM = 0x02,
};

enum RenderQuality
{
  RQ_LOW = 1,
  RQ_SINGLEPASS,
  RQ_MULTIPASS,
  RQ_SOFTWARE
};

class CEvent;

class CLinuxRendererGLES : public CBaseRenderer
{
public:
  CLinuxRendererGLES();
  ~CLinuxRendererGLES() override;

  // Registration
  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  // Player functions
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  void SetBufferSize(int numBuffers) override { m_NumYUVBuffers = numBuffers; }
  bool IsGuiLayer() override;
  bool VideoBypassesFramebuffer() override { return false; }
  void ReleaseBuffer(int idx) override;
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  void Update() override;
  CRenderInfo GetRenderInfo() override;
  bool ConfigChanged(const VideoPicture& picture) override;
  bool UpdateLightMetadata(const VideoPicture& picture) override;
  bool SupportsLiveHDRMetadata() const override;

  // Feature support
  bool SupportsMultiPassRendering() override;
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

protected:
  // Returns 0 if scaling is below hqscalers threshold.
  // Otherwise returns the scale factor: < 1.0 = downscale, > 1.0 = upscale.
  float ScalingAboveThreshold() const;
  float ScalingAboveThreshold(float destWidth, float destHeight) const;
  static const int FIELD_FULL{0};
  static const int FIELD_TOP{1};
  static const int FIELD_BOT{2};

  virtual bool Render(unsigned int flags, int index);
  virtual void RenderUpdateVideo(bool clear, unsigned int flags = 0, unsigned int alpha = 255);

  int NextYUVTexture();
  virtual bool ValidateRenderTarget();
  virtual void LoadShaders(int field=FIELD_FULL);
  virtual void ReleaseShaders();
  void SetTextureFilter(GLenum method);
  void UpdateVideoFilter();
  void CheckVideoParameters(int index);
  AVColorPrimaries GetSrcPrimaries(AVColorPrimaries srcPrimaries, unsigned int width, unsigned int height);

  // textures
  virtual bool UploadTexture(int index);
  virtual void DeleteTexture(int index);
  virtual bool CreateTexture(int index);

  bool UploadPlanarYUVTexture(int index);
  void DeletePlanarYUVTexture(int index);
  bool CreatePlanarYUVTexture(int index);
  virtual bool SkipUploadYUV(int index) { return false; }

  bool UploadNV12Texture(int index);
  void DeleteNV12Texture(int index);
  bool CreateNV12Texture(int index);

  bool UploadPackedYUVTexture(int index);
  void DeletePackedYUVTexture(int index);
  bool CreatePackedYUVTexture(int index);

  void CalculateTextureSourceRects(int source, int num_planes);

  // renderers
  void RenderToFBO(int index, int field);
  void RenderFromFBO();
  void RenderSinglePass(int index, int field); // single pass glsl renderer
  bool CreateSourceFBO(int width, int height);
  void CheckFSRPerformance(int index);
  bool ReduceFsrResolution();
  void CountOfferedPicture();
  // Hints that the bound framebuffer's contents need not be read back on
  // tile-based GPUs. Only for passes that overwrite every pixel; skipped
  // while blending is enabled, since blending reads the contents.
  static void InvalidateFrameBuffer();

  // hooks for HwDec rendering
  virtual bool LoadShadersHook() { return false; }
  virtual bool RenderHook(int idx) { return false; }
  virtual void AfterRenderHook(int idx) {}
  virtual bool SupportsFSRInput() const { return m_renderMethod == RENDER_GLSL; }

  struct
  {
    CFrameBufferObject fbo;
    float width{0.0};
    float height{0.0};
  } m_fbo;

  // Output-resolution intermediate, used when post-scale passes (e.g. FSR1
  // RCAS sharpening) must run on the upscaled image before it hits the screen.
  struct
  {
    CFrameBufferObject fbo;
    float width{0.0};
    float height{0.0};
  } m_outputFbo;

  std::chrono::steady_clock::time_point m_fsrLastFrame{};
  double m_fsrElapsed{0.0};
  unsigned int m_fsrFrames{0};
  double m_fsrPrevInterval{0.0};
  int m_fsrLastIndex{-1};
  // Pictures committed on the player thread, read on the render thread.
  // Fed by CountOfferedPicture from every AddVideoPicture implementation.
  std::atomic<unsigned int> m_fsrOffered{0};
  unsigned int m_fsrOfferedBase{0};
  unsigned int m_fsrOfferedPrev{0};
  // Length of the latest offer quiet period; the resumed picture's own
  // offer would otherwise hide the pause from CheckFSRPerformance's
  // offered==prev check.
  std::atomic<std::chrono::steady_clock::time_point> m_fsrLastOffer{};
  std::atomic<std::chrono::steady_clock::duration> m_fsrOfferGap{};
  // FSR degradation ladder: 0 full chain, 1 raised low-contrast bilinear
  // limit, 2 without RCAS, 3 reduced-resolution EASU + bilinear,
  // 4 terminal bilinear.
  int m_fsrStage{0};
  int m_fsrMisses{0};
  int m_fsrObserveWindows{0};

  int m_iYUVRenderBuffer{0};
  int m_NumYUVBuffers{0};

  bool m_bConfigured{false};
  bool m_bValidated{false};
  GLenum m_textureTarget = GL_TEXTURE_2D;
  int m_renderMethod{RENDER_GLSL};
  RenderQuality m_renderQuality{RQ_SINGLEPASS};
  float m_renderAlpha{1.0f};

  // Dithering
  bool m_useDithering{false};
  unsigned int m_ditherDepth{0};
  unsigned int m_srcColorBits{8};
  bool m_srcFullRange{false};
  GLuint m_ditherTex{0};

  // Raw data used by renderer
  int m_currentField{FIELD_FULL};
  bool m_reloadShaders{false};
  CRenderSystemGLES *m_renderSystem{nullptr};
  GLenum m_pixelStoreKey{0};

  struct CYuvPlane
  {
    GLuint id{0};
    CRect rect{0, 0, 0, 0};

    float width{0.0};
    float height{0.0};

    unsigned texwidth{0};
    unsigned texheight{0};

    //pixels per texel
    unsigned pixpertex_x{0};
    unsigned pixpertex_y{0};
  };

  struct CPictureBuffer
  {
    CYuvPlane fields[MAX_FIELDS][YuvImage::MAX_PLANES];
    YuvImage image;

    CVideoBuffer *videoBuffer{nullptr};
    bool loaded{false};

    AVColorPrimaries m_srcPrimaries;
    AVColorSpace m_srcColSpace;
    AVColorTransferCharacteristic m_srcColTransfer;

    int m_srcBits{8};
    int m_srcTextureBits{8};
    bool m_srcFullRange;

    bool hasDisplayMetadata{false};
    AVMasteringDisplayMetadata displayMetadata;
    bool hasLightMetadata{false};
    AVContentLightMetadata lightMetadata;
  };

  // YUV decoder textures
  // field index 0 is full image, 1 is odd scanlines, 2 is even scanlines
  CPictureBuffer m_buffers[NUM_BUFFERS];

  void LoadPlane(CYuvPlane& plane, int type,
                 unsigned width,  unsigned height,
                 int stride, int bpp, void* data);

  Shaders::GLES::BaseYUV2RGBGLSLShader* m_pYUVProgShader{nullptr};
  Shaders::GLES::BaseYUV2RGBGLSLShader* m_pYUVBobShader{nullptr};
  Shaders::GLES::BaseVideoFilterShader* m_pVideoFilterShader{nullptr};
  Shaders::GLES::BaseVideoFilterShader* m_pPostScaleShader{nullptr};
  ESCALINGMETHOD m_scalingMethod{VS_SCALINGMETHOD_LINEAR};
  ESCALINGMETHOD m_scalingMethodGui{VS_SCALINGMETHOD_MAX};
  bool m_fullRange;
  AVColorPrimaries m_srcPrimaries;
  bool m_toneMap = false;
  ETONEMAPMETHOD m_toneMapMethod = VS_TONEMAPMETHOD_OFF;
  // PQ/HLG streams get hue and saturation from the YUV shader in linear light
  AVColorTransferCharacteristic m_hueSatTransfer{AVCOL_TRC_UNSPECIFIED};
  // SDR streams get gamma from the YUV shader
  bool m_useGamma{false};
  bool m_streamIsHDR{false};
  bool m_passthroughHDR = false;
  GLint m_intermediateFormat{GL_RGBA};
  GLint m_intermediateType{GL_UNSIGNED_BYTE};
  // TODO: GL has m_intermediateGammaCorrection -- add when ported to GLES
  unsigned char* m_planeBuffer = nullptr;
  size_t m_planeBufferSize = 0;

  CRect m_lastViewRect;
  CRect m_lastSourceRect;
  CRect m_lastDestRect;
  int m_lastHqScalers{-1};

  // HDR FBO compositing: when active, IsGuiLayer() returns false so
  // video renders separately from GUI via RenderUpdateVideo()
  bool m_hdrFboActive{false};

private:
  void ClearBackBuffer();
  void ClearBackBufferQuad();
  void DrawBlackBars();
};
