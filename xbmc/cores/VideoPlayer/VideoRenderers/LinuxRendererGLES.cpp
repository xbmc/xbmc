/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LinuxRendererGLES.h"

#include "RenderFactory.h"
#include "ServiceBroker.h"
#include "VideoShaders/VideoFilterShaderGLES.h"
#include "VideoShaders/YUV2RGBShaderGLES.h"
#include "VideoShaders/dither.h"
#include "application/Application.h"
#include "cores/IPlayer.h"
#include "guilib/Texture.h"
#include "rendering/GLExtensions.h"
#include "rendering/MatrixGL.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/GLUtils.h"
#include "utils/HDRUtils.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

using namespace Shaders;
using namespace Shaders::GLES;

CLinuxRendererGLES::CLinuxRendererGLES()
{
  m_format = AV_PIX_FMT_NONE;

  m_fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();

  m_renderSystem = dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());

  std::tie(m_useDithering, m_ditherDepth) = CServiceBroker::GetWinSystem()->GetDitherSettings();
  if (m_useDithering)
  {
    if (m_renderSystem && !CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_norm16))
    {
      CLog::Log(LOGWARNING,
                "GLES: dithering requested but GL_EXT_texture_norm16 not supported, disabling");
      m_useDithering = false;
    }
    else
    {
#if defined(GL_R16_EXT)
      glGenTextures(1, &m_ditherTex);
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D, m_ditherTex);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R16_EXT, dither_size, dither_size, 0, GL_RED,
                   GL_UNSIGNED_SHORT, dither_matrix);
      glActiveTexture(GL_TEXTURE0);
      if (m_ditherDepth == 0)
        CLog::Log(LOGDEBUG, "GLES: dithering auto");
      else
        CLog::Log(LOGDEBUG, "GLES: dithering enabled, depth={}", m_ditherDepth);
#else
      // GL_EXT_texture_norm16 not exposed by this GL header (e.g. iOS):
      // no 16-bit single-channel format available for the dither texture.
      CLog::Log(LOGWARNING, "GLES: GL_R16_EXT undefined at build time; dithering disabled");
      m_useDithering = false;
#endif
    }
  }

#if defined(GL_ES_VERSION_3_0)
  int32_t intermediatePrecision = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERPRECISION);
  if (intermediatePrecision == 16)
  {
    m_intermediateFormat = GL_RGBA16F;
    m_intermediateType = GL_FLOAT;
  }
  else if (intermediatePrecision == 10)
  {
    m_intermediateFormat = GL_RGB10_A2;
    m_intermediateType = GL_UNSIGNED_INT_2_10_10_10_REV;
  }
  CLog::Log(LOGDEBUG, "GLES: HQ scaler precision={}, intermediate format={:#x}",
            intermediatePrecision, static_cast<unsigned>(m_intermediateFormat));
#endif

#if defined (GL_UNPACK_ROW_LENGTH_EXT)
  if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_unpack_subimage))
  {
    m_pixelStoreKey = GL_UNPACK_ROW_LENGTH_EXT;
  }
#endif
}

CLinuxRendererGLES::~CLinuxRendererGLES()
{
  UnInit();

  ReleaseShaders();

  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  if (m_pPostScaleShader)
  {
    delete m_pPostScaleShader;
    m_pPostScaleShader = nullptr;
  }

  if (m_ditherTex)
    glDeleteTextures(1, &m_ditherTex);

  free(m_planeBuffer);
  m_planeBuffer = nullptr;
}

CBaseRenderer* CLinuxRendererGLES::Create(CVideoBuffer *buffer)
{
  return new CLinuxRendererGLES();
}

bool CLinuxRendererGLES::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CLinuxRendererGLES::Create);
  return true;
}

bool CLinuxRendererGLES::ValidateRenderTarget()
{
  if (!m_bValidated)
  {
    // function pointer for texture might change in
    // call to LoadShaders
    glFinish();

    for (int i = 0 ; i < NUM_BUFFERS ; i++)
    {
      DeleteTexture(i);
    }

    // trigger update of video filters
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;

    // create the yuv textures
    UpdateVideoFilter();
    LoadShaders();

    if (m_renderMethod < 0)
    {
      return false;
    }

    for (int i = 0; i < m_NumYUVBuffers; i++)
    {
      CreateTexture(i);
    }

    m_bValidated = true;

    return true;
  }

  return false;
}

bool CLinuxRendererGLES::Configure(const VideoPicture &picture, float fps, unsigned int orientation)
{
  auto colorimetry = KODI::UTILS::GetColorimetry(picture);
  bool inferred = (picture.color_space == AVCOL_SPC_UNSPECIFIED);
  CLog::Log(LOGDEBUG,
            "LinuxRendererGLES::Configure: fps: {:0.3f}, {}x{}, colorimetry: {}{}, {}bit, {} range",
            fps, picture.iWidth, picture.iHeight, KODI::UTILS::ColorimetryToString(colorimetry),
            inferred ? " (inferred)" : "", picture.colorBits,
            picture.color_range == 1 ? "full" : "limited");
  m_format = picture.videoBuffer->GetFormat();

  // CPU-upload renderer: HWACCEL pix_fmts (e.g. AV_PIX_FMT_DRM_PRIME) have no host planes.
  if (GetShaderFormat() == SHADER_NONE)
  {
    CLog::Log(LOGDEBUG, "LinuxRendererGLES::Configure: refusing unsupported pix_fmt {}",
              m_format == AV_PIX_FMT_NONE ? "none" : av_get_pix_fmt_name(m_format));
    return false;
  }

  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;

  m_srcPrimaries = picture.color_primaries;
  m_srcColorBits = picture.colorBits;
  m_srcFullRange = picture.color_range == 1;
  m_toneMap = false;

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  m_bConfigured = true;
  m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  m_scalingMethod = m_videoSettings.m_ScalingMethod;

  // Ensure that textures are recreated and rendering starts only after the 1st
  // frame is loaded after every call to Configure().
  m_bValidated = false;

  if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
    CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");

  CServiceBroker::GetWinSystem()->SetColorimetry(&picture);

  m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&picture);
  CLog::Log(LOGDEBUG, "LinuxRendererGLES::Configure: HDR passthrough: {}",
            m_passthroughHDR ? "on" : "off");

  m_hdrFboActive =
      m_passthroughHDR && CServiceBroker::GetWinSystem()->SetGuiCompositing(picture.color_transfer);
  if (m_passthroughHDR && !m_hdrFboActive)
    CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: HDR passthrough active but GUI "
                          "compositing not supported by windowing system");

  return true;
}

bool CLinuxRendererGLES::ConfigChanged(const VideoPicture &picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
  {
    return true;
  }

  return false;
}

int CLinuxRendererGLES::NextYUVTexture()
{
  return (m_iYUVRenderBuffer + 1) % m_NumYUVBuffers;
}

void CLinuxRendererGLES::AddVideoPicture(const VideoPicture &picture, int index)
{
  CountOfferedPicture();
  CPictureBuffer &buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();
  buf.loaded = false;
  buf.m_srcPrimaries = picture.color_primaries;
  buf.m_srcColSpace = picture.color_space;
  buf.m_srcColTransfer = picture.color_transfer;
  buf.m_srcFullRange = picture.color_range == 1;
  buf.m_srcBits = picture.colorBits;

  buf.hasDisplayMetadata = picture.hasDisplayMetadata;
  buf.displayMetadata = picture.displayMetadata;
  buf.lightMetadata = picture.lightMetadata;
  buf.hasLightMetadata = picture.hasLightMetadata && picture.lightMetadata.MaxCLL;
}

bool CLinuxRendererGLES::SupportsLiveHDRMetadata() const
{
  return CServiceBroker::GetWinSystem()->SupportsLiveHDRMetadata();
}

bool CLinuxRendererGLES::UpdateLightMetadata(const VideoPicture& picture)
{
  // nothing to push unless the window system applies the metadata live
  if (!m_passthroughHDR || !SupportsLiveHDRMetadata())
    return true;

  return CServiceBroker::GetWinSystem()->RefreshHDRLightMetadata(&picture);
}

void CLinuxRendererGLES::ReleaseBuffer(int idx)
{
  CPictureBuffer &buf = m_buffers[idx];
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

void CLinuxRendererGLES::CalculateTextureSourceRects(int source, int num_planes)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  // calculate the source rectangle
  for(int field = 0; field < 3; field++)
  {
    for(int plane = 0; plane < num_planes; plane++)
    {
      CYuvPlane& p = buf.fields[field][plane];

      p.rect = m_sourceRect;
      p.width  = im->width;
      p.height = im->height;

      if(field != FIELD_FULL)
      {
        // correct for field offsets and chroma offsets
        float offset_y = 0.5;
        if(plane != 0)
        {
          offset_y += 0.5f;
        }

        if(field == FIELD_BOT)
        {
          offset_y *= -1;
        }

        p.rect.y1 += offset_y;
        p.rect.y2 += offset_y;

        // half the height if this is a field
        p.height  *= 0.5f;
        p.rect.y1 *= 0.5f;
        p.rect.y2 *= 0.5f;
      }

      if(plane != 0)
      {
        p.width   /= 1 << im->cshift_x;
        p.height  /= 1 << im->cshift_y;

        p.rect.x1 /= 1 << im->cshift_x;
        p.rect.x2 /= 1 << im->cshift_x;
        p.rect.y1 /= 1 << im->cshift_y;
        p.rect.y2 /= 1 << im->cshift_y;
      }

      // protect against division by zero
      if (p.texheight == 0 || p.texwidth == 0 ||
          p.pixpertex_x == 0 || p.pixpertex_y == 0)
      {
        continue;
      }

      p.height  /= p.pixpertex_y;
      p.rect.y1 /= p.pixpertex_y;
      p.rect.y2 /= p.pixpertex_y;
      p.width   /= p.pixpertex_x;
      p.rect.x1 /= p.pixpertex_x;
      p.rect.x2 /= p.pixpertex_x;

      if (m_textureTarget == GL_TEXTURE_2D)
      {
        p.height  /= p.texheight;
        p.rect.y1 /= p.texheight;
        p.rect.y2 /= p.texheight;
        p.width   /= p.texwidth;
        p.rect.x1 /= p.texwidth;
        p.rect.x2 /= p.texwidth;
      }
    }
  }
}

void CLinuxRendererGLES::LoadPlane(CYuvPlane& plane, int type,
                                   unsigned width, unsigned height,
                                   int stride, int bpp, void* data)
{
  const GLvoid *pixelData = data;
  int bps = bpp * KODI::UTILS::GL::glFormatElementByteCount(type);

  glBindTexture(m_textureTarget, plane.id);

  bool pixelStoreChanged = false;
  if (stride != static_cast<int>(width * bps))
  {
    if (m_pixelStoreKey > 0)
    {
      pixelStoreChanged = true;
      glPixelStorei(m_pixelStoreKey, stride / bps);
    }
    else
    {
      size_t planeSize = width * height * bps;
      if (m_planeBufferSize < planeSize)
      {
        m_planeBuffer = static_cast<unsigned char*>(realloc(m_planeBuffer, planeSize));
        m_planeBufferSize = planeSize;
      }

      unsigned char *src(static_cast<unsigned char*>(data)),
                    *dst(m_planeBuffer);

      for (unsigned int y = 0; y < height; ++y, src += stride, dst += width * bps)
        memcpy(dst, src, width * bps);

      pixelData = m_planeBuffer;
    }
  }
  GLenum datatype = (bpp == 2) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
  glTexSubImage2D(m_textureTarget, 0, 0, 0, width, height, type, datatype, pixelData);

  if (m_pixelStoreKey > 0 && pixelStoreChanged)
    glPixelStorei(m_pixelStoreKey, 0);

  // check if we need to load any border pixels
  if (height < plane.texheight)
  {
    glTexSubImage2D(m_textureTarget, 0, 0, height, width, 1, type, datatype,
                    static_cast<const unsigned char*>(pixelData) + stride * (height - 1));
  }

  if (width  < plane.texwidth)
  {
    glTexSubImage2D(m_textureTarget, 0, width, 0, 1, height, type, datatype,
                    static_cast<const unsigned char*>(pixelData) + bps * (width - 1));
  }

  glBindTexture(m_textureTarget, 0);
}

bool CLinuxRendererGLES::Flush(bool saveBuffers)
{
  glFinish();

  // When asked to save buffers, leave the currently held textures/picture
  // references alone so the renderer can keep presenting the last frame.
  if (!saveBuffers)
  {
    for (int i = 0; i < m_NumYUVBuffers; i++)
    {
      DeleteTexture(i);
    }

    m_iYUVRenderBuffer = 0;

    // Only invalidate the render target when we actually tore the buffers
    // down above.
    m_bValidated = false;
  }

  glFinish();
  m_fbo.fbo.Cleanup();
  m_outputFbo.fbo.Cleanup();
  m_scalingMethodGui = VS_SCALINGMETHOD_MAX;

  return saveBuffers;
}

void CLinuxRendererGLES::Update()
{
  if (!m_bConfigured)
  {
    return;
  }

  ManageRenderArea();
  ValidateRenderTarget();
}

void CLinuxRendererGLES::ClearBackBuffer()
{
  //set the entire backbuffer to black
  //if we do a two pass render, we have to draw a quad. else we might occlude OSD elements.
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
      RENDER_ORDER_ALL_BACK_TO_FRONT)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().Clear(0xff000000);
  }
  else
  {
    ClearBackBufferQuad();
  }
}

void CLinuxRendererGLES::ClearBackBufferQuad()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());

  glDisable(GL_BLEND);

  m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);
  GLint uniCol = m_renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);
  glUniform1f(depthLoc, -1);

  m_renderSystem->DrawGUIQuad(windowRect);

  m_renderSystem->DisableGUIShader();
}

void CLinuxRendererGLES::DrawBlackBars()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());

  auto quads = windowRect.SubtractRect(m_destRect);

  glDisable(GL_BLEND);

  CRenderSystemGLES* renderSystem =
      dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  if (!renderSystem)
    return;

  renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);
  GLint uniCol = renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);
  glUniform1f(depthLoc, -1);

  for (const auto& quad : quads)
    renderSystem->DrawGUIQuad(quad);

  renderSystem->DisableGUIShader();
}

void CLinuxRendererGLES::RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  m_iYUVRenderBuffer = index;

  if (!m_bConfigured)
  {
    return;
  }

  if (const bool fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();
      fullRange != m_fullRange)
  {
    m_fullRange = fullRange;
    m_reloadShaders = true;
  }

  // if its first pass, just init textures and return
  if (ValidateRenderTarget())
  {
    if (clear) //if clear is set, we're expected to overwrite all backbuffer pixels, even if we have nothing to render
      ClearBackBuffer();

    return;
  }

  if (!IsGuiLayer())
  {
    RenderUpdateVideo(clear, flags, alpha);
    return;
  }

  CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
  {
    return;
  }

  ManageRenderArea();

  if (clear)
  {
    if (alpha == 255)
      DrawBlackBars();
    else
    {
      ClearBackBuffer();
    }
  }

  m_renderAlpha = alpha / 255.0f;
  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (m_pYUVProgShader)
    {
      m_pYUVProgShader->SetAlpha(alpha / 255.0f);
    }

    if (m_pYUVBobShader)
    {
      m_pYUVBobShader->SetAlpha(alpha / 255.0f);
    }
  }
  else
  {
    glDisable(GL_BLEND);
    if (m_pYUVProgShader)
    {
      m_pYUVProgShader->SetAlpha(1.0f);
    }

    if (m_pYUVBobShader)
    {
      m_pYUVBobShader->SetAlpha(1.0f);
    }
  }

  if (!Render(flags, index) && clear)
    ClearBackBuffer();

  VerifyGLState();
  glEnable(GL_BLEND);
}

void CLinuxRendererGLES::RenderUpdateVideo(bool clear, unsigned int flags, unsigned int alpha)
{
  if (!m_bConfigured)
    return;

  if (const bool fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();
      fullRange != m_fullRange)
  {
    m_fullRange = fullRange;
    m_reloadShaders = true;
  }

  if (IsGuiLayer())
    return;

  int index = m_iYUVRenderBuffer;
  CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
    return;

  ManageRenderArea();

  if (clear)
  {
    if (alpha == 255)
      DrawBlackBars();
    else
      ClearBackBuffer();
  }

  m_renderAlpha = alpha / 255.0f;
  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (m_pYUVProgShader)
      m_pYUVProgShader->SetAlpha(alpha / 255.0f);
    if (m_pYUVBobShader)
      m_pYUVBobShader->SetAlpha(alpha / 255.0f);
  }
  else
  {
    glDisable(GL_BLEND);
    if (m_pYUVProgShader)
      m_pYUVProgShader->SetAlpha(1.0f);
    if (m_pYUVBobShader)
      m_pYUVBobShader->SetAlpha(1.0f);
  }

  if (!Render(flags, index) && clear)
    ClearBackBuffer();

  VerifyGLState();
  glEnable(GL_BLEND);
}

void CLinuxRendererGLES::InvalidateFrameBuffer()
{
#if defined(GL_ES_VERSION_3_0)
  if (!glIsEnabled(GL_BLEND))
  {
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
  }
#endif
}

bool CLinuxRendererGLES::CreateSourceFBO(int width, int height)
{
  if (!m_fbo.fbo.Initialize())
  {
    CLog::Log(LOGERROR, "GLES: Error initializing FBO");
    return false;
  }

  // m_intermediateFormat and m_intermediateType are set in the constructor from
  // hqscalerprecision setting. Try requested format first, fall back to GL_RGBA
  // if unsupported (e.g. GLES 2.0 context where GL_RGB10_A2 / GL_RGBA16F are
  // not available).
  if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, m_intermediateFormat,
                                        m_intermediateType, GL_NEAREST))
  {
    if (m_intermediateFormat != GL_RGBA)
    {
      m_intermediateFormat = GL_RGBA;
      m_intermediateType = GL_UNSIGNED_BYTE;
      if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, GL_RGBA))
      {
        CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
        return false;
      }
    }
    else
    {
      CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
      return false;
    }
  }

  return true;
}

void CLinuxRendererGLES::UpdateVideoFilter()
{
  CRect srcRect;
  CRect dstRect;
  CRect viewRect;
  GetVideoRect(srcRect, dstRect, viewRect);

  // TODO: ValidateRenderTarget runs before the display resolution is established
  // (the WHITELIST/resolution ADJUST happens ~500ms after the first RenderUpdate).
  // This causes UpdateVideoFilter to be called with a 0x0 viewport. The proper fix
  // is in CRenderManager to defer rendering until the resolution is ready.
  if (viewRect.Height() == 0 || viewRect.Width() == 0)
    return;

  // TODO: GL also checks nonLinStretchChanged and cmsChanged in the early exit
  // and the reload check below. Add when non-linear stretch and CMS are ported to GLES.
  const int hqScalers = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERS);
  if (m_scalingMethodGui == m_videoSettings.m_ScalingMethod && hqScalers == m_lastHqScalers &&
      viewRect.Height() == m_lastViewRect.Height() && viewRect.Width() == m_lastViewRect.Width() &&
      srcRect.Height() == m_lastSourceRect.Height() &&
      srcRect.Width() == m_lastSourceRect.Width() &&
      (m_scalingMethodGui != VS_SCALINGMETHOD_FSR1 ||
       (dstRect.Width() == m_lastDestRect.Width() && dstRect.Height() == m_lastDestRect.Height())))
  {
    return;
  }

  // Viewport-only change doesn't need shader reload -- only method changes do
  if (m_scalingMethod != m_videoSettings.m_ScalingMethod)
    m_reloadShaders = true;

  const ESCALINGMETHOD previousMethod = m_scalingMethod;
  m_scalingMethodGui = m_videoSettings.m_ScalingMethod;
  m_scalingMethod = m_scalingMethodGui;
  m_lastViewRect = viewRect;
  m_lastSourceRect = srcRect;
  m_lastDestRect = dstRect;
  m_lastHqScalers = hqScalers;

  // A new filter setup restarts the FSR measurement and degradation state.
  m_fsrLastIndex = -1;
  m_fsrFrames = 0;
  m_fsrElapsed = 0.0;
  m_fsrStage = 0;
  m_fsrMisses = 0;
  m_fsrObserveWindows = 0;

  if(!Supports(m_scalingMethod))
  {
    CLog::Log(LOGWARNING,
              "CLinuxRendererGLES::UpdateVideoFilter - chosen scaling method {}, is not supported "
              "by renderer",
              m_scalingMethod);
    m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }

  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  if (m_pPostScaleShader)
  {
    delete m_pPostScaleShader;
    m_pPostScaleShader = nullptr;
  }

  m_outputFbo.fbo.Cleanup();

  m_fbo.fbo.Cleanup();

  VerifyGLState();

  if (m_scalingMethod == VS_SCALINGMETHOD_AUTO)
  {
    bool scaleSD = m_sourceHeight < 720 && m_sourceWidth < 1280;
    bool scaleUp =
        (int)m_sourceHeight < m_viewRect.Height() && (int)m_sourceWidth < m_viewRect.Width();
    bool scaleFps =
        m_fps <
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoAutoScaleMaxFps +
            0.01f;

    if (Supports(VS_SCALINGMETHOD_LANCZOS3_FAST) && scaleSD && scaleUp && scaleFps)
      m_scalingMethod = VS_SCALINGMETHOD_LANCZOS3_FAST;
    else
      m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }

  if (m_scalingMethod != previousMethod)
    m_reloadShaders = true;

  switch (m_scalingMethod)
  {
  case VS_SCALINGMETHOD_NEAREST:
  case VS_SCALINGMETHOD_LINEAR:
  {
    // TODO: GL creates DefaultFilterShader here (or StretchFilterShader for
    // non-linear stretch). Add when non-linear stretch is ported to GLES.
    SetTextureFilter(m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR);
    m_renderQuality = RQ_SINGLEPASS;
    return;
  }
  case VS_SCALINGMETHOD_LANCZOS3_FAST:
  case VS_SCALINGMETHOD_SPLINE36_FAST:
  {
    // On GLES 3.1+, FAST scalers use a single-pass combined YUV+convolution shader
    // (YUV2RGBFilterShader with textureGather). On lower versions, fall through to
    // multi-pass FBO path. Matches GL 4.0+ single-pass / GL <4.0 multi-pass pattern.
    // On GLES, VAAPI maps to SHADER_NV12_RRG (GL maps it to SHADER_NV12).
    // Only patterns the filter shader implements may pass: >8-bit planar
    // (XBMC_YV12_HI) has no sampling block there and takes the multipass path.
    EShaderFormat fmt = GetShaderFormat();
    if (fmt == SHADER_NV12 || fmt == SHADER_NV12_RRG || fmt == SHADER_YV12)
    {
      uint32_t major, minor;
      m_renderSystem->GetRenderVersion(major, minor);
      if (major >= 3 && minor >= 1)
      {
        SetTextureFilter(GL_LINEAR);
        m_renderQuality = RQ_SINGLEPASS;
        return;
      }
    }

    [[fallthrough]];
  }

  case VS_SCALINGMETHOD_LANCZOS2:
  case VS_SCALINGMETHOD_SPLINE36:
  case VS_SCALINGMETHOD_LANCZOS3:
  case VS_SCALINGMETHOD_CUBIC_B_SPLINE:
  case VS_SCALINGMETHOD_CUBIC_MITCHELL:
  case VS_SCALINGMETHOD_CUBIC_CATMULL:
  case VS_SCALINGMETHOD_CUBIC_0_075:
  case VS_SCALINGMETHOD_CUBIC_0_1:
  {
    if (m_renderMethod & RENDER_GLSL)
    {
      if (!CreateSourceFBO(m_sourceWidth, m_sourceHeight))
        break;
    }

    // TODO: GL also passes m_nonLinStretch, m_intermediateGammaCorrection.
    // Add when non-linear stretch and gamma correction are ported to GLES.
    m_pVideoFilterShader = new ConvolutionFilterShader(m_scalingMethod, m_useDithering);
    if (!m_pVideoFilterShader->CompileAndLink())
    {
      CLog::Log(LOGERROR, "GLES: Error compiling and linking video filter shader");
      break;
    }

    if (m_useDithering && m_ditherTex)
    {
      bool ditherActive = true;
      unsigned int effectiveDitherDepth = m_ditherDepth;
      if (m_ditherDepth == 0)
      {
        GLint redBits = 0;
        glGetIntegerv(GL_RED_BITS, &redBits);
        // Use framebuffer depth on HDR displays; assume 8-bit on SDR displays
        // since the CRTC or display will truncate to 8-bit regardless of BO depth.
        if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
          effectiveDitherDepth = (redBits > 0) ? redBits : 8;
        else
          effectiveDitherDepth = 8;

        float scaleFactor = ScalingAboveThreshold();
        bool downscaling = scaleFactor > 0.0f && scaleFactor < 1.0f;
        ditherActive = (m_srcFullRange != m_fullRange) || m_srcColorBits > effectiveDitherDepth ||
                       m_toneMap || downscaling;
      }
      static_cast<ConvolutionFilterShader*>(m_pVideoFilterShader)
          ->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth, dither_size);
    }

    CLog::Log(LOGINFO, "GLES: FBO intermediate format {:#x}",
              static_cast<unsigned>(m_intermediateFormat));
    CLog::Log(LOGINFO, "GLES: Selecting multi pass rendering");
    SetTextureFilter(GL_LINEAR);
    m_renderQuality = RQ_MULTIPASS;
    return;
  }
  case VS_SCALINGMETHOD_FSR1:
  {
    // The intermediate holds only the active (possibly cropped) source
    // region, which EASU then upscales edge-adaptively to the destination.
    const CRect sourceRect =
        m_sourceRect.IsEmpty() ? CRect(0, 0, m_sourceWidth, m_sourceHeight) : m_sourceRect;
    const int fboWidth = static_cast<int>(std::max(1L, std::lround(sourceRect.Width())));
    const int fboHeight = static_cast<int>(std::max(1L, std::lround(sourceRect.Height())));

    if (!CreateSourceFBO(fboWidth, fboHeight))
      break;

    m_fbo.width = fboWidth;
    m_fbo.height = fboHeight;

    m_pVideoFilterShader = new FSREASUFilterShader();
    if (!m_pVideoFilterShader->CompileAndLink())
    {
      CLog::Log(LOGERROR, "GLES: Error compiling and linking FSR1 EASU shader");
      break;
    }

    // The output intermediate is sized to the destination so RCAS can
    // sharpen the upscaled image at output resolution before it hits the
    // screen. Negative sharpness disables the pass.
    int outWidth = static_cast<int>(std::max(1L, std::lround(m_destRect.Width())));
    int outHeight = static_cast<int>(std::max(1L, std::lround(m_destRect.Height())));
    if (m_renderOrientation == 90 || m_renderOrientation == 270)
      std::swap(outWidth, outHeight);
    m_outputFbo.width = outWidth;
    m_outputFbo.height = outHeight;

    const float fsrSharpness =
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFSRSharpness;
    if (fsrSharpness >= 0.0f)
    {
      if (!m_outputFbo.fbo.Initialize())
      {
        CLog::Log(LOGERROR, "GLES: Error initializing output FBO");
        break;
      }

      if (!m_outputFbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, outWidth, outHeight,
                                                  m_intermediateFormat, m_intermediateType,
                                                  GL_NEAREST))
      {
        CLog::Log(LOGERROR, "GLES: Error creating output FBO texture");
        break;
      }

      FSRRCASFilterShader* rcasShader = new FSRRCASFilterShader();
      rcasShader->SetSharpness(fsrSharpness);
      if (!rcasShader->CompileAndLink())
      {
        CLog::Log(LOGERROR, "GLES: Error compiling and linking FSR1 RCAS shader");
        delete rcasShader;
        break;
      }
      m_pPostScaleShader = rcasShader;
    }

    CLog::Log(LOGINFO, "GLES: Selecting FSR1 upscaling {}x{} -> {}x{} (rcas {})", fboWidth,
              fboHeight, outWidth, outHeight, m_pPostScaleShader ? "on" : "off");
    SetTextureFilter(GL_LINEAR);
    m_renderQuality = RQ_MULTIPASS;
    return;
  }
  case VS_SCALINGMETHOD_BICUBIC_SOFTWARE:
  case VS_SCALINGMETHOD_LANCZOS_SOFTWARE:
  case VS_SCALINGMETHOD_SINC_SOFTWARE:
  case VS_SCALINGMETHOD_SINC8:
  {
    CLog::Log(LOGERROR, "GLES: TODO: This scaler has not yet been implemented");
    break;
  }
  default:
    break;
  }

  CLog::Log(LOGERROR, "GLES: Falling back to bilinear due to failure to init scaler");
  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  if (m_pPostScaleShader)
  {
    delete m_pPostScaleShader;
    m_pPostScaleShader = nullptr;
  }

  m_outputFbo.fbo.Cleanup();

  m_fbo.fbo.Cleanup();

  m_scalingMethod = VS_SCALINGMETHOD_LINEAR;

  m_pVideoFilterShader = new DefaultFilterShader();
  if (!m_pVideoFilterShader->CompileAndLink())
  {
    CLog::Log(LOGERROR, "CLinuxRendererGLES::UpdateVideoFilter: Error compiling and linking "
                        "default video filter shader");
  }

  SetTextureFilter(GL_LINEAR);
  m_renderQuality = RQ_SINGLEPASS;
}

void CLinuxRendererGLES::LoadShaders(int field)
{
  m_reloadShaders = false;

  if (!LoadShadersHook())
  {
    int requestedMethod = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
    CLog::Log(LOGDEBUG, "GLES: Requested render method: {}", requestedMethod);

    ReleaseShaders();

    switch(requestedMethod)
    {
      case RENDER_METHOD_AUTO:
      case RENDER_METHOD_GLSL:
      {
        // Try GLSL shaders if supported and user requested auto or GLSL.
        if (glCreateProgram())
        {
          // Auto dithering (depth=0): decide per-video whether dithering is beneficial.
          // Shaders are always compiled with XBMC_DITHER when the setting is on.
          // The m_ditherEnabled uniform controls whether the shader applies dithering.
          bool ditherActive = true;
          unsigned int effectiveDitherDepth = m_ditherDepth;

          if (m_ditherDepth == 0 && m_ditherTex)
          {
            GLint redBits = 0;
            glGetIntegerv(GL_RED_BITS, &redBits);
            if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
              effectiveDitherDepth = (redBits > 0) ? redBits : 8;
            else
              effectiveDitherDepth = 8;

            float scaleFactor = ScalingAboveThreshold();
            bool downscaling = scaleFactor > 0.0f && scaleFactor < 1.0f;
            ditherActive = (m_srcFullRange != m_fullRange) ||
                           m_srcColorBits > effectiveDitherDepth || m_toneMap || downscaling;

            CLog::Log(LOGDEBUG,
                      "GLES: auto dither {} (depth={}, source={}bit, "
                      "rangeMismatch={}, toneMap={}, downscaling={})",
                      ditherActive ? "on" : "off", effectiveDitherDepth, m_srcColorBits,
                      m_srcFullRange != m_fullRange, m_toneMap, downscaling);
          }

          EShaderFormat shaderFormat = GetShaderFormat();
          m_toneMapMethod = m_videoSettings.m_ToneMapMethod;

          // Try single-pass filter shader for FAST scalers on GLES 3.1+
          if (m_renderQuality == RQ_SINGLEPASS &&
              (m_scalingMethod == VS_SCALINGMETHOD_LANCZOS3_FAST ||
               m_scalingMethod == VS_SCALINGMETHOD_SPLINE36_FAST))
          {
            m_pYUVProgShader = new YUV2RGBFilterShader(
                shaderFormat, m_passthroughHDR ? m_srcPrimaries : AVColorPrimaries::AVCOL_PRI_BT709,
                m_srcPrimaries, m_toneMap, m_toneMapMethod, m_hueSatTransfer, m_useGamma,
                m_scalingMethod, m_useDithering);
            // TODO: GL gates this on !m_cmsOn. Add when CMS is ported to GLES.
            m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);

            CLog::Log(LOGINFO, "GLES: Selecting YUV 2 RGB shader with filter");

            if (m_pYUVProgShader->CompileAndLink())
            {
              if (m_useDithering && m_ditherTex)
                m_pYUVProgShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                    dither_size);
              m_renderMethod = RENDER_GLSL;
              UpdateVideoFilter();
              break;
            }
            else
            {
              CLog::Log(LOGERROR, "GLES: Error enabling YUV2RGB GLSL shader");
              delete m_pYUVProgShader;
              m_pYUVProgShader = nullptr;
            }
          }

          // Fall back to regular progressive shader
          m_pYUVProgShader = new YUV2RGBProgressiveShader(
              shaderFormat, m_passthroughHDR ? m_srcPrimaries : AVColorPrimaries::AVCOL_PRI_BT709,
              m_srcPrimaries, m_toneMap, m_toneMapMethod, m_hueSatTransfer, m_useGamma,
              m_useDithering);
          m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);

          CLog::Log(LOGINFO, "GLES: Selecting YUV 2 RGB shader");

          m_pYUVBobShader = new YUV2RGBBobShader(
              shaderFormat, m_passthroughHDR ? m_srcPrimaries : AVColorPrimaries::AVCOL_PRI_BT709,
              m_srcPrimaries, m_toneMap, m_toneMapMethod, m_hueSatTransfer, m_useGamma,
              m_useDithering);
          m_pYUVBobShader->SetConvertFullColorRange(m_fullRange);

          if ((m_pYUVProgShader && m_pYUVProgShader->CompileAndLink())
              && (m_pYUVBobShader && m_pYUVBobShader->CompileAndLink()))
          {
            if (m_useDithering && m_ditherTex)
            {
              m_pYUVProgShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                  dither_size);
              m_pYUVBobShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                 dither_size);
            }
            m_renderMethod = RENDER_GLSL;
            UpdateVideoFilter();
            break;
          }
          else
          {
            ReleaseShaders();
            CLog::Log(LOGERROR, "GLES: Error enabling YUV2RGB GLSL shader");
            m_renderMethod = -1;
            break;
          }
        }

        break;
      }
      default:
      {
        m_renderMethod = -1 ;
        CLog::Log(LOGERROR, "GLES: render method not supported");
      }
    }
  }
}

void CLinuxRendererGLES::ReleaseShaders()
{
  if (m_pYUVProgShader)
  {
    delete m_pYUVProgShader;
    m_pYUVProgShader = nullptr;
  }

  if (m_pYUVBobShader)
  {
    delete m_pYUVBobShader;
    m_pYUVBobShader = nullptr;
  }
}

void CLinuxRendererGLES::UnInit()
{
  CLog::Log(LOGDEBUG, "LinuxRendererGLES: Cleaning up GLES resources");
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  glFinish();

  // YUV textures
  for (int i = 0; i < NUM_BUFFERS; ++i)
  {
    DeleteTexture(i);
  }

  if (m_bConfigured)
  {
    m_hdrFboActive = false;
    CServiceBroker::GetWinSystem()->SetGuiCompositing(false);
    CServiceBroker::GetWinSystem()->SetHDR(nullptr);
    m_passthroughHDR = false;
    CServiceBroker::GetWinSystem()->SetColorimetry(nullptr);
    CServiceBroker::GetWinSystem()->SetVideoOutput(nullptr);
  }

  // cleanup framebuffer object if it was in use
  m_fbo.fbo.Cleanup();
  m_outputFbo.fbo.Cleanup();
  m_bValidated = false;
  m_bConfigured = false;
}

bool CLinuxRendererGLES::CreateTexture(int index)
{
  if (m_format == AV_PIX_FMT_NV12)
    return CreateNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    return CreatePackedYUVTexture(index);
  else
    return CreatePlanarYUVTexture(index);
}

void CLinuxRendererGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);

  if (m_format == AV_PIX_FMT_NV12)
    DeleteNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    DeletePackedYUVTexture(index);
  else
    DeletePlanarYUVTexture(index);
}

bool CLinuxRendererGLES::UploadTexture(int index)
{
  if (!m_buffers[index].videoBuffer)
  {
    return false;
  }

  if (m_buffers[index].loaded)
  {
    return true;
  }

  bool ret{false};

  YuvImage &dst = m_buffers[index].image;
  m_buffers[index].videoBuffer->GetPlanes(dst.plane);
  m_buffers[index].videoBuffer->GetStrides(dst.stride);

  if (m_format == AV_PIX_FMT_NV12)
  {
    ret = UploadNV12Texture(index);
  }
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
  {
    ret = UploadPackedYUVTexture(index);
  }
  else
  {
    // default to planar YUV texture handlers
    ret = UploadPlanarYUVTexture(index);
  }

  if (ret)
  {
    m_buffers[index].loaded = true;
  }

  return ret;
}

void CLinuxRendererGLES::CountOfferedPicture()
{
  const auto now = std::chrono::steady_clock::now();
  const auto gap = now - m_fsrLastOffer.exchange(now);
  if (gap > std::chrono::milliseconds(500))
    m_fsrOfferGap.store(gap, std::memory_order_relaxed);
  m_fsrOffered.fetch_add(1, std::memory_order_relaxed);
}

void CLinuxRendererGLES::CheckFSRPerformance(int index)
{
  // Repainting a paused picture or refreshing the OSD is not a new video frame.
  if (index == m_fsrLastIndex)
    return;
  const auto now = std::chrono::steady_clock::now();
  const double interval = std::chrono::duration<double>(now - m_fsrLastFrame).count();
  m_fsrLastFrame = now;
  const bool firstFrame = m_fsrLastIndex < 0;
  m_fsrLastIndex = index;
  const unsigned int offered = m_fsrOffered.load(std::memory_order_relaxed);
  // Pictures keep being offered while the renderer falls behind, but a pause
  // or stall offers nothing: only a gap without new pictures interrupts the
  // window. Without this, sustained sub-0.5 fps rendering would reset the
  // window on every draw and never reach the degradation ladder. A quiet
  // offer period interrupts as well, but only when it clearly exceeds the
  // renderer's own pace: queue backpressure from slow rendering produces
  // similar gaps that must not reset the window.
  const bool interrupted = interval > 0.5 && offered == m_fsrOfferedPrev;
  m_fsrOfferedPrev = offered;
  const double gap = std::chrono::duration<double>(
                         m_fsrOfferGap.exchange(std::chrono::steady_clock::duration::zero(),
                                                std::memory_order_relaxed))
                         .count();
  const bool offerGap = gap > 0.5 && gap > 1.5 * m_fsrPrevInterval;
  m_fsrPrevInterval = firstFrame ? 0.0 : interval;
  if (firstFrame || interrupted || offerGap)
  {
    // A pause, seek or stall breaks the window, and slowness before the gap
    // must not pair with slowness after it.
    m_fsrElapsed = 0.0;
    m_fsrFrames = 0;
    m_fsrOfferedBase = offered;
    m_fsrMisses = 0;
    return;
  }
  m_fsrElapsed += interval;
  ++m_fsrFrames;
  if (m_fsrElapsed < 3.0)
    return;
  const double rate = m_fsrFrames / m_fsrElapsed;
  const double offeredRate = static_cast<double>(offered - m_fsrOfferedBase) / m_fsrElapsed;
  m_fsrElapsed = 0.0;
  m_fsrFrames = 0;
  m_fsrOfferedBase = offered;

  // The output cannot outrun the input or the display, so the achievable rate
  // is the lower of the two rather than the nominal stream rate. Half-rate
  // deinterlacing, variable frame rate, tempo and refresh-rate mismatch all
  // lower that ceiling without the GPU being at fault; the rate only drops
  // below it when rendering falls behind and pictures are skipped.
  double ceiling = offeredRate;
  const float displayFps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  if (displayFps > 0.0f)
    ceiling = std::min(ceiling, static_cast<double>(displayFps));

  // After the terminal bilinear fallback keep logging the rate briefly.
  if (m_fsrStage >= 4)
  {
    if (m_fsrObserveWindows++ < 8)
      CLog::Log(LOGINFO, "GLES: FSR1 render rate {:.1f} of {:.1f} fps (bilinear)", rate, ceiling);
    return;
  }

  CLog::Log(LOGINFO, "GLES: FSR1 render rate {:.1f} of {:.1f} fps (stage {})", rate, ceiling,
            m_fsrStage);
  if (rate >= ceiling * 0.9)
  {
    m_fsrMisses = 0;
    return;
  }

  // Degrade only after two consecutive slow windows: borderline content
  // dips for a few seconds at a time and would otherwise lose the chain.
  if (++m_fsrMisses < 2)
    return;
  m_fsrMisses = 0;

  // Keep the GUI preference; a new selection or geometry change retries the full chain.
  if (m_fsrStage == 0)
  {
    // Cheapest lever first: below the contrast limit EASU converges to
    // bilinear anyway, so skipping the outer taps there is visually near
    // free while cutting most of the pass cost in noisy or flat regions.
    CLog::Log(LOGWARNING,
              "GLES: FSR1 rendering {:.1f} of {:.1f} fps, raising low-contrast bilinear limit",
              rate, ceiling);
    m_pVideoFilterShader->SetBilinearLimit(4.0f / 256.0f);
    m_fsrStage = 1;
    return;
  }

  if (m_fsrStage == 1 && m_pPostScaleShader)
  {
    CLog::Log(LOGWARNING, "GLES: FSR1 rendering {:.1f} of {:.1f} fps, disabling RCAS", rate,
              ceiling);
    delete m_pPostScaleShader;
    m_pPostScaleShader = nullptr;
    m_outputFbo.fbo.Cleanup();
    m_fsrStage = 2;
    return;
  }

  if (m_fsrStage < 3 && ReduceFsrResolution())
  {
    CLog::Log(LOGWARNING,
              "GLES: FSR1 rendering {:.1f} of {:.1f} fps, reducing EASU to intermediate resolution",
              rate, ceiling);
    m_fsrStage = 3;
    return;
  }

  CLog::Log(LOGWARNING, "GLES: FSR1 rendering {:.1f} of {:.1f} fps, falling back to bilinear", rate,
            ceiling);
  delete m_pVideoFilterShader;
  m_pVideoFilterShader = nullptr;
  if (m_pPostScaleShader)
  {
    delete m_pPostScaleShader;
    m_pPostScaleShader = nullptr;
  }
  m_outputFbo.fbo.Cleanup();
  m_fbo.fbo.Cleanup();
  m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  m_renderQuality = RQ_SINGLEPASS;
  m_fsrStage = 4;
}

bool CLinuxRendererGLES::ReduceFsrResolution()
{
  // EASU at a fraction of the output resolution followed by a bilinear blit
  // keeps edge adaptation where it matters while cutting the dominant
  // per-pixel cost on tile-based GPUs.
  constexpr float kReducedScale = 0.75f;
  const int midW = std::max(static_cast<int>(m_fbo.width),
                            static_cast<int>(std::lround(m_outputFbo.width * kReducedScale)));
  const int midH = std::max(static_cast<int>(m_fbo.height),
                            static_cast<int>(std::lround(m_outputFbo.height * kReducedScale)));

  if (m_pPostScaleShader)
  {
    delete m_pPostScaleShader;
    m_pPostScaleShader = nullptr;
  }

  m_outputFbo.fbo.Cleanup();
  if (!m_outputFbo.fbo.Initialize() ||
      !m_outputFbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, midW, midH, m_intermediateFormat,
                                              m_intermediateType, GL_NEAREST))
    return false;

  auto* blit = new DefaultFilterShader();
  if (!blit->CompileAndLink())
  {
    delete blit;
    m_outputFbo.fbo.Cleanup();
    return false;
  }

  m_outputFbo.width = midW;
  m_outputFbo.height = midH;
  m_pPostScaleShader = blit;
  return true;
}

bool CLinuxRendererGLES::Render(unsigned int flags, int index)
{
  // obtain current field, if interlaced
  if( flags & RENDER_FLAG_TOP)
  {
    m_currentField = FIELD_TOP;
  }
  else if (flags & RENDER_FLAG_BOT)
  {
    m_currentField = FIELD_BOT;
  }
  else
  {
    m_currentField = FIELD_FULL;
  }

  // call texture load function
  if (!UploadTexture(index))
  {
    return false;
  }

  if ((m_scalingMethod == VS_SCALINGMETHOD_FSR1 && m_renderQuality == RQ_MULTIPASS &&
       m_videoSettings.m_ScalingMethod == VS_SCALINGMETHOD_FSR1) ||
      (m_fsrStage >= 4 && m_fsrObserveWindows < 8))
    CheckFSRPerformance(index);

  if (RenderHook(index))
  {
    ;
  }
  else if (m_renderMethod & RENDER_GLSL)
  {
    UpdateVideoFilter();
    switch(m_renderQuality)
    {
    case RQ_LOW:
    case RQ_SINGLEPASS:
    {
      RenderSinglePass(index, m_currentField);
      VerifyGLState();
      break;
    }
    case RQ_MULTIPASS:
    {
      RenderToFBO(index, m_currentField);
      RenderFromFBO();
      VerifyGLState();
      break;
    }
    default:
      break;
    }
  }
  else
  {
    return false;
  }

  AfterRenderHook(index);
  return true;
}

void CLinuxRendererGLES::RenderSinglePass(int index, int field)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  CheckVideoParameters(index);

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(field);
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  Shaders::GLES::BaseYUV2RGBGLSLShader* pYUVShader;
  if (field != FIELD_FULL && m_pYUVBobShader)
  {
    pYUVShader = m_pYUVBobShader;
  }
  else
  {
    pYUVShader = m_pYUVProgShader;
  }

  pYUVShader->SetBlack(m_videoSettings.m_Brightness * 0.01f - 0.5f);
  pYUVShader->SetContrast(m_videoSettings.m_Contrast * 0.02f);
  pYUVShader->SetHue((m_videoSettings.m_Hue - 50.0f) * 3.6f);
  pYUVShader->SetSaturation(m_videoSettings.m_Saturation * 0.02f);
  pYUVShader->SetGamma(CConvertMatrix::GetGammaExponent(m_videoSettings.m_Gamma));
  pYUVShader->SetWidth(planes[0].texwidth);
  pYUVShader->SetHeight(planes[0].texheight);
  pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                 buf.hasLightMetadata, buf.lightMetadata);
  pYUVShader->SetToneMapParam(m_videoSettings.m_ToneMapParam);

  if (field == FIELD_TOP)
  {
    pYUVShader->SetField(1);
  }
  else if(field == FIELD_BOT)
  {
    pYUVShader->SetField(0);
  }

  pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
  pYUVShader->SetQuadTransform(KODI::UTILS::GL::QuadTransform(
      m_rotatedDestCoords[0], m_rotatedDestCoords[1], m_rotatedDestCoords[3]));
  for (int i = 0; i < 3; i++)
    pYUVShader->SetTextureRect(i, planes[i].rect);
  pYUVShader->Enable();

  GLint vertLoc = pYUVShader->GetVertexLoc();
  GLint Yloc = pYUVShader->GetYcoordLoc();
  GLint Uloc = pYUVShader->GetUcoordLoc();
  GLint Vloc = pYUVShader->GetVcoordLoc();

  m_renderSystem->BindGUIUnitQuad();
  for (GLint loc : {vertLoc, Yloc, Uloc, Vloc})
  {
    glVertexAttribPointer(loc, 2, GL_FLOAT, 0, 0, 0);
    glEnableVertexAttribArray(loc);
  }

  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

  VerifyGLState();

  pYUVShader->Disable();
  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  glDisableVertexAttribArray(Vloc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);

  VerifyGLState();
}

void CLinuxRendererGLES::RenderToFBO(int index, int field)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  CheckVideoParameters(index);

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(m_currentField);
  }

  // FSR's intermediate is sized to the active source at filter init;
  // convolution scalers render into a full-source FBO instead.
  const bool fsr = m_scalingMethod == VS_SCALINGMETHOD_FSR1;
  const int fboWidth = fsr ? static_cast<int>(m_fbo.width) : static_cast<int>(m_sourceWidth);
  const int fboHeight = fsr ? static_cast<int>(m_fbo.height) : static_cast<int>(m_sourceHeight);

  //! @todo Believed dead: every FBO invalidation clears m_bValidated, and
  //! ValidateRenderTarget resets the filter cache so UpdateVideoFilter
  //! recreates the FBO before any multipass render. Kept as a failsafe
  //! against unenumerated invalidation paths.
  if (!m_fbo.fbo.IsValid())
  {
    CLog::Log(LOGWARNING, "GLES: multipass FBO invalid at render time, recreating");

    if (!m_fbo.fbo.Initialize())
    {
      CLog::Log(LOGERROR, "GLES: Error initializing FBO");
      return;
    }

    // Recreate with the format/type UpdateVideoFilter settled on, so the
    // intermediate FBO keeps the bit depth configured by hqscalerprecision.
    if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, fboWidth, fboHeight, m_intermediateFormat,
                                          m_intermediateType, GL_NEAREST))
    {
      CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
      return;
    }
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);
  VerifyGLState();

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);
  VerifyGLState();

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);
  VerifyGLState();

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  Shaders::GLES::BaseYUV2RGBGLSLShader* pYUVShader = m_pYUVProgShader;
  // make sure the yuv shader is loaded and ready to go
  if (!pYUVShader || (!pYUVShader->OK()))
  {
    CLog::Log(LOGERROR, "GLES: YUV shader not active, cannot do multipass render");
    return;
  }

  m_fbo.fbo.BeginRender();
  // the intermediate holds raw video; the requested alpha composites only
  // on the final pass to the screen in RenderFromFBO
  glDisable(GL_BLEND);
  // FSR's intermediate is exactly covered by the pass; convolution FBOs are
  // full-source sized and can be written only in the active region.
  if (fsr)
    InvalidateFrameBuffer();
  VerifyGLState();

  pYUVShader->SetBlack(m_videoSettings.m_Brightness * 0.01f - 0.5f);
  pYUVShader->SetContrast(m_videoSettings.m_Contrast * 0.02f);
  pYUVShader->SetHue((m_videoSettings.m_Hue - 50.0f) * 3.6f);
  pYUVShader->SetSaturation(m_videoSettings.m_Saturation * 0.02f);
  pYUVShader->SetGamma(CConvertMatrix::GetGammaExponent(m_videoSettings.m_Gamma));
  pYUVShader->SetWidth(planes[0].texwidth);
  pYUVShader->SetHeight(planes[0].texheight);
  pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                 buf.hasLightMetadata, buf.lightMetadata);
  pYUVShader->SetToneMapParam(m_videoSettings.m_ToneMapParam);

  if (field == FIELD_TOP)
  {
    pYUVShader->SetField(1);
  }
  else if(field == FIELD_BOT)
  {
    pYUVShader->SetField(0);
  }

  VerifyGLState();

  glMatrixModview.Push();
  glMatrixModview->LoadIdentity();
  glMatrixModview.Load();

  glMatrixProject.Push();
  glMatrixProject->LoadIdentity();
  glMatrixProject->Ortho2D(0, fboWidth, 0, fboHeight);
  glMatrixProject.Load();

  pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());

  CRect viewport;
  m_renderSystem->GetViewPort(viewport);
  glViewport(0, 0, fboWidth, fboHeight);
  glScissor(0, 0, fboWidth, fboHeight);

  if (!fsr)
  {
    m_fbo.width = planes[0].rect.x2 - planes[0].rect.x1;
    m_fbo.height = planes[0].rect.y2 - planes[0].rect.y1;

    if (m_textureTarget == GL_TEXTURE_2D)
    {
      m_fbo.width *= planes[0].texwidth;
      m_fbo.height *= planes[0].texheight;
    }

    m_fbo.width *= planes[0].pixpertex_x;
    m_fbo.height *= planes[0].pixpertex_y;
  }

  // 1st Pass to video frame size
  pYUVShader->SetQuadTransform(
      KODI::UTILS::GL::QuadTransform({0.0f, 0.0f}, {m_fbo.width, 0.0f}, {0.0f, m_fbo.height}));
  for (int i = 0; i < 3; i++)
    pYUVShader->SetTextureRect(i, planes[i].rect);

  if (!pYUVShader->Enable())
  {
    CLog::Log(LOGERROR, "GLES: Error enabling YUV shader");
  }

  GLint vertLoc = pYUVShader->GetVertexLoc();
  GLint Yloc = pYUVShader->GetYcoordLoc();
  GLint Uloc = pYUVShader->GetUcoordLoc();
  GLint Vloc = pYUVShader->GetVcoordLoc();

  m_renderSystem->BindGUIUnitQuad();
  for (GLint loc : {vertLoc, Yloc, Uloc, Vloc})
  {
    glVertexAttribPointer(loc, 2, GL_FLOAT, 0, 0, 0);
    glEnableVertexAttribArray(loc);
  }

  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

  VerifyGLState();

  pYUVShader->Disable();

  glMatrixModview.PopLoad();
  glMatrixProject.PopLoad();

  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  glDisableVertexAttribArray(Vloc);

  glBindBuffer(GL_ARRAY_BUFFER, 0);

  m_renderSystem->SetViewPort(viewport);

  m_fbo.fbo.EndRender();

  VerifyGLState();
}

void CLinuxRendererGLES::RenderFromFBO()
{
  glActiveTexture(GL_TEXTURE0);

  GLuint inputTex = m_fbo.fbo.Texture();
  BaseVideoFilterShader* finalShader = m_pVideoFilterShader;
  bool inputIsOutputFbo = false;

  const bool fsr = m_scalingMethod == VS_SCALINGMETHOD_FSR1;

  // Sets the uniforms shared by the filter passes and draws the unit quad
  // through the bound FBO texture.
  auto drawFilterPass = [&](BaseVideoFilterShader* shader, const CRect& texRect, int width,
                            int height, const std::array<GLfloat, 16>& quad, GLfloat alpha)
  {
    shader->SetSourceTexture(0);
    shader->SetWidth(width);
    shader->SetHeight(height);
    shader->SetAlpha(alpha);
    shader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
    shader->SetQuadTransform(quad);
    shader->SetTextureRect(texRect);

    if (!shader->Enable())
    {
      CLog::Log(LOGERROR, "GLES: Error enabling video filter shader");
      return;
    }

    GLint vertLoc = shader->GetVertexLoc();
    GLint loc = shader->GetcoordLoc();

    m_renderSystem->BindGUIUnitQuad();
    for (GLint attrib : {vertLoc, loc})
    {
      glVertexAttribPointer(attrib, 2, GL_FLOAT, 0, 0, 0);
      glEnableVertexAttribArray(attrib);
    }

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glDisableVertexAttribArray(loc);
    glDisableVertexAttribArray(vertLoc);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    shader->Disable();
    VerifyGLState();
  };

  if (m_pPostScaleShader && m_outputFbo.fbo.BeginRender())
  {
    InvalidateFrameBuffer();

    // With a post-scale pass active the scaler renders into an
    // output-resolution intermediate instead of the screen.
    const float outWidth = m_outputFbo.width;
    const float outHeight = m_outputFbo.height;

    glBindTexture(GL_TEXTURE_2D, m_fbo.fbo.Texture());
    VerifyGLState();

    GLint filter;
    if (!m_pVideoFilterShader->GetTextureFilter(filter))
      filter = GL_NEAREST;
    m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);

    glMatrixModview.Push();
    glMatrixModview->LoadIdentity();
    glMatrixModview.Load();
    glMatrixProject.Push();
    glMatrixProject->LoadIdentity();
    glMatrixProject->Ortho2D(0, outWidth, 0, outHeight);
    glMatrixProject.Load();

    CRect viewport;
    m_renderSystem->GetViewPort(viewport);
    glViewport(0, 0, outWidth, outHeight);
    glScissor(0, 0, outWidth, outHeight);

    VerifyGLState();

    m_pVideoFilterShader->SetOutputSize(m_outputFbo.width, m_outputFbo.height);
    drawFilterPass(
        m_pVideoFilterShader, CRect(0.0f, 0.0f, 1.0f, 1.0f), static_cast<int>(m_fbo.width),
        static_cast<int>(m_fbo.height),
        KODI::UTILS::GL::QuadTransform({0.0f, 0.0f}, {outWidth, 0.0f}, {0.0f, outHeight}), 1.0f);

    glMatrixModview.PopLoad();
    glMatrixProject.PopLoad();
    m_renderSystem->SetViewPort(viewport);
    m_outputFbo.fbo.EndRender();
    VerifyGLState();

    inputTex = m_outputFbo.fbo.Texture();
    finalShader = m_pPostScaleShader;
    inputIsOutputFbo = true;
  }

  glBindTexture(GL_TEXTURE_2D, inputTex);
  VerifyGLState();

  // Use regular normalized texture coordinates

  // Final pass to screen size with optional video filter
  if (finalShader)
  {
    GLint filter;
    if (!finalShader->GetTextureFilter(filter))
    {
      filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
    }

    if (inputIsOutputFbo)
      m_outputFbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);
    else
      m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);

    // FSR's intermediates hold exactly the sampled image; the convolution
    // FBO is full-source sized, so the active region is selected through
    // the texture rect instead.
    const CRect texRect =
        fsr ? CRect(0.0f, 0.0f, 1.0f, 1.0f)
            : CRect(0.0f, 0.0f, m_fbo.width / m_sourceWidth, m_fbo.height / m_sourceHeight);

    if (inputIsOutputFbo || fsr)
      finalShader->SetOutputSize(m_outputFbo.width, m_outputFbo.height);

    // the intermediate passes ran unblended; only this pass to the screen
    // composites at the requested alpha
    if (m_renderAlpha < 1.0f)
    {
      glEnable(GL_BLEND);
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    drawFilterPass(finalShader, texRect,
                   fsr ? static_cast<int>(m_fbo.width) : static_cast<int>(m_sourceWidth),
                   fsr ? static_cast<int>(m_fbo.height) : static_cast<int>(m_sourceHeight),
                   KODI::UTILS::GL::QuadTransform(m_rotatedDestCoords[0], m_rotatedDestCoords[1],
                                                  m_rotatedDestCoords[3]),
                   m_renderAlpha);
  }
  else
  {
    GLint filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
    m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);
  }

  VerifyGLState();

  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();
}

//********************************************************************************************************/
// YUV texture creation, deletion, copying + clearing
//********************************************************************************************************/
bool CLinuxRendererGLES::UploadPlanarYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  if (im->bpp == 2)
  {
    // >8-bit: three separate GL_R16_EXT planes
    LoadPlane(buf.fields[FIELD_FULL][0], GL_RED, im->width, im->height, im->stride[0], im->bpp,
              im->plane[0]);

    LoadPlane(buf.fields[FIELD_FULL][1], GL_RED, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[1], im->bpp, im->plane[1]);

    LoadPlane(buf.fields[FIELD_FULL][2], GL_RED, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[2], im->bpp, im->plane[2]);
  }
  else
  {
    // 8-bit: GL_LUMINANCE for Y/U, GL_ALPHA for V
    LoadPlane(buf.fields[FIELD_FULL][0], GL_LUMINANCE, im->width, im->height, im->stride[0],
              im->bpp, im->plane[0]);

    LoadPlane(buf.fields[FIELD_FULL][1], GL_LUMINANCE, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[1], im->bpp, im->plane[1]);

    LoadPlane(buf.fields[FIELD_FULL][2], GL_ALPHA, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[2], im->bpp, im->plane[2]);
  }

  VerifyGLState();

  CalculateTextureSourceRects(source, 3);

  return true;
}

void CLinuxRendererGLES::DeletePlanarYUVTexture(int index)
{
  YuvImage &im = m_buffers[index].image;

  if (m_buffers[index].fields[FIELD_FULL][0].id == 0)
  {
    return;
  }

  // finish up all textures, and delete them
  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < YuvImage::MAX_PLANES; p++)
    {
      if (m_buffers[index].fields[f][p].id)
      {
        if (glIsTexture(m_buffers[index].fields[f][p].id))
        {
          glDeleteTextures(1, &m_buffers[index].fields[f][p].id);
        }

        m_buffers[index].fields[f][p].id = 0;
      }
    }
  }

  for(int p = 0; p < YuvImage::MAX_PLANES; p++)
  {
    im.plane[p] = nullptr;
  }
}

bool CLinuxRendererGLES::CreatePlanarYUVTexture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  unsigned p;
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  DeletePlanarYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;

  // Chroma subsampling derived from libavutil's pixdesc API. Works for any
  // planar YUV pix_fmt (4:2:0 / 4:2:2 / 4:4:4) without per-format checks.
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(m_format);
  im.cshift_x = desc ? desc->log2_chroma_w : 1;
  im.cshift_y = desc ? desc->log2_chroma_h : 1;

  buf.m_srcTextureBits = desc ? desc->comp[0].depth : 8;
  im.bpp = (buf.m_srcTextureBits > 8) ? 2 : 1;

  im.stride[0] = im.bpp * im.width;
  im.stride[1] = im.bpp * (im.width >> im.cshift_x);
  im.stride[2] = im.bpp * (im.width >> im.cshift_x);

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = im.stride[1] * (im.height >> im.cshift_y);
  im.planesize[2] = im.stride[2] * (im.height >> im.cshift_y);

  for (int i = 0; i < 3; i++)
  {
    im.plane[i] = nullptr; // will be set in UploadTexture()
  }

  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(p = 0; p < YuvImage::MAX_PLANES; p++)
    {
      if (!glIsTexture(m_buffers[index].fields[f][p].id))
      {
        glGenTextures(1, &m_buffers[index].fields[f][p].id);
        VerifyGLState();
      }
    }
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT ; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[2].texheight = planes[0].texheight >> im.cshift_y;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 3; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
      {
        continue;
      }

      glBindTexture(m_textureTarget, plane.id);

      if (im.bpp == 2)
      {
#if defined(GL_R16_EXT)
        glTexImage2D(m_textureTarget, 0, GL_R16_EXT, plane.texwidth, plane.texheight, 0, GL_RED,
                     GL_UNSIGNED_SHORT, nullptr);
#else
        CLog::Log(LOGERROR, "GLES: GL_R16_EXT undefined; cannot render >8-bit YUV");
        return false;
#endif
      }
      else
      {
        GLint format;
        if (p == 2) // V plane needs an alpha texture
          format = GL_ALPHA;
        else
          format = GL_LUMINANCE;

        glTexImage2D(m_textureTarget, 0, format, plane.texwidth, plane.texheight, 0, format,
                     GL_UNSIGNED_BYTE, nullptr);
      }

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }
  return true;
}

//********************************************************************************************************
// NV12 Texture loading, creation and deletion
//********************************************************************************************************
bool CLinuxRendererGLES::UploadNV12Texture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  bool deinterlacing;
  if (m_currentField == FIELD_FULL)
  {
    deinterlacing = false;
  }
  else
  {
    deinterlacing = true;
  }

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, im->bpp);

  if (deinterlacing)
  {
    // Load Odd Y field
    LoadPlane(buf.fields[FIELD_TOP][0] , GL_LUMINANCE,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0]);

    // Load Even Y field
    LoadPlane(buf.fields[FIELD_BOT][0], GL_LUMINANCE,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0] + im->stride[0]) ;

    // Load Odd UV Fields
    LoadPlane(buf.fields[FIELD_TOP][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1]);

    // Load Even UV Fields
    LoadPlane(buf.fields[FIELD_BOT][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1] + im->stride[1]);

  }
  else
  {
    // Load Y plane
    LoadPlane(buf. fields[FIELD_FULL][0], GL_LUMINANCE,
              im->width, im->height,
              im->stride[0], im->bpp, im->plane[0]);

    // Load UV plane
    LoadPlane(buf.fields[FIELD_FULL][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> im->cshift_y,
              im->stride[1], im->bpp, im->plane[1]);
  }

  VerifyGLState();

  CalculateTextureSourceRects(source, 3);

  return true;
}

bool CLinuxRendererGLES::CreateNV12Texture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;

  // Delete any old texture
  DeleteNV12Texture(index);

  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;
  im.bpp = 1;

  im.stride[0] = im.width;
  im.stride[1] = im.width;
  im.stride[2] = 0;

  im.plane[0] = nullptr;
  im.plane[1] = nullptr;
  im.plane[2] = nullptr;

  // Y plane
  im.planesize[0] = im.stride[0] * im.height;
  // packed UV plane
  im.planesize[1] = im.stride[1] * im.height / 2;
  // third plane is not used
  im.planesize[2] = 0;

  for (int i = 0; i < 2; i++)
  {
    im.plane[i] = nullptr; // will be set in UploadTexture()
  }

  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < 2; p++)
    {
      if (!glIsTexture(buf.fields[f][p].id))
      {
        glGenTextures(1, &buf.fields[f][p].id);
        VerifyGLState();
      }
    }

    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 2; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
      {
        continue;
      }

      glBindTexture(m_textureTarget, plane.id);

      if (p == 1)
      {
        glTexImage2D(m_textureTarget, 0, GL_LUMINANCE_ALPHA, plane.texwidth, plane.texheight, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, nullptr);
      }
      else
      {
        glTexImage2D(m_textureTarget, 0, GL_LUMINANCE, plane.texwidth, plane.texheight, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
      }

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }

  return true;
}

void CLinuxRendererGLES::DeleteNV12Texture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;

  if (buf.fields[FIELD_FULL][0].id == 0)
  {
    return;
  }

  // finish up all textures, and delete them
  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < 2; p++)
    {
      if (buf.fields[f][p].id)
      {
        if (glIsTexture(buf.fields[f][p].id))
        {
          glDeleteTextures(1, &buf.fields[f][p].id);
        }

        buf.fields[f][p].id = 0;
      }
    }

    buf.fields[f][2].id = 0;
  }

  for(int p = 0; p < 2; p++)
  {
    im.plane[p] = nullptr;
  }
}

//********************************************************************************************************
// YUV422 packed Texture creation, deletion, copying + clearing
//********************************************************************************************************
bool CLinuxRendererGLES::UploadPackedYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  // Load YUYV plane
  LoadPlane(buf.fields[FIELD_FULL][0], GL_BGRA_EXT, im->width / 2, im->height, im->stride[0],
            im->bpp, im->plane[0]);

  VerifyGLState();

  CalculateTextureSourceRects(source, 3);

  return true;
}

void CLinuxRendererGLES::DeletePackedYUVTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  if (buf.fields[FIELD_FULL][0].id == 0)
    return;

  // finish up all textures, and delete them
  for (int f = 0; f < MAX_FIELDS; f++)
  {
    if (buf.fields[f][0].id)
    {
      if (glIsTexture(buf.fields[f][0].id))
      {
        glDeleteTextures(1, &buf.fields[f][0].id);
      }
      buf.fields[f][0].id = 0;
    }
    buf.fields[f][1].id = 0;
    buf.fields[f][2].id = 0;
  }

  im.plane[0] = nullptr;
}

bool CLinuxRendererGLES::CreatePackedYUVTexture(int index)
{
  if (!CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_format_BGRA8888))
  {
    CLog::Log(LOGERROR, "CLinuxRendererGLES::CreatePackedYUVTexture - "
                        "GL_EXT_texture_format_BGRA8888 not supported");
    return false;
  }

  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  // Delete any old texture
  DeletePackedYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  im.cshift_x = 0;
  im.cshift_y = 0;
  im.bpp = 1;

  im.stride[0] = im.width * 2;
  im.stride[1] = 0;
  im.stride[2] = 0;

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = 0;
  im.planesize[2] = 0;

  im.plane[0] = nullptr; // will be set in UploadTexture()
  im.plane[1] = nullptr;
  im.plane[2] = nullptr;

  for (int f = 0; f < MAX_FIELDS; f++)
  {
    if (!glIsTexture(buf.fields[f][0].id))
    {
      glGenTextures(1, &buf.fields[f][0].id);
      VerifyGLState();
    }
    buf.fields[f][1].id = buf.fields[f][0].id;
    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane(&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth = im.width / 2;
    planes[0].texheight = im.height >> fieldshift;
    planes[1].texwidth = planes[0].texwidth;
    planes[1].texheight = planes[0].texheight;
    planes[2].texwidth = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 2;
      planes[p].pixpertex_y = 1;
    }

    CYuvPlane& plane = planes[0];
    if (plane.texwidth * plane.texheight == 0)
      continue;

    glBindTexture(m_textureTarget, plane.id);

    glTexImage2D(m_textureTarget, 0, GL_RGBA, plane.texwidth, plane.texheight, 0, GL_BGRA_EXT,
                 GL_UNSIGNED_BYTE, NULL);

    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    VerifyGLState();
  }

  return true;
}

//********************************************************************************************************
// SurfaceTexture creation, deletion, copying + clearing
//********************************************************************************************************
void CLinuxRendererGLES::SetTextureFilter(GLenum method)
{
  // Custom renderers hold GL_TEXTURE_EXTERNAL_OES ids that cannot be bound
  // to GL_TEXTURE_2D for filtering.
  if (m_renderMethod == RENDER_CUSTOM)
    return;

  for (int i = 0; i < m_NumYUVBuffers; i++)
  {
    CPictureBuffer& buf = m_buffers[i];

    for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
    {
      for (int p = 0; p < 3; p++)
      {
        if(glIsTexture(buf.fields[f][p].id))
        {
          glBindTexture(m_textureTarget, buf.fields[f][p].id);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, method);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, method);
          VerifyGLState();
        }
      }
    }
  }
}

bool CLinuxRendererGLES::Supports(ERENDERFEATURE feature) const
{
  if (feature == RENDERFEATURE_NOISE || feature == RENDERFEATURE_SHARPNESS ||
      feature == RENDERFEATURE_NONLINSTRETCH)
  {
    return false;
  }

  if (feature == RENDERFEATURE_STRETCH || feature == RENDERFEATURE_ZOOM ||
      feature == RENDERFEATURE_VERTICAL_SHIFT || feature == RENDERFEATURE_PIXEL_RATIO ||
      feature == RENDERFEATURE_POSTPROCESS || feature == RENDERFEATURE_ROTATION ||
      feature == RENDERFEATURE_BRIGHTNESS || feature == RENDERFEATURE_CONTRAST ||
      feature == RENDERFEATURE_HUE || feature == RENDERFEATURE_SATURATION ||
      feature == RENDERFEATURE_TONEMAP)
  {
    return true;
  }

  if (feature == RENDERFEATURE_GAMMA)
    return !m_streamIsHDR;

  return false;
}

bool CLinuxRendererGLES::SupportsMultiPassRendering()
{
  return true;
}

float CLinuxRendererGLES::ScalingAboveThreshold() const
{
  return ScalingAboveThreshold(m_destRect.Width(), m_destRect.Height());
}

float CLinuxRendererGLES::ScalingAboveThreshold(float destWidth, float destHeight) const
{
  // Empty until ManageRenderArea has run, then the per-eye crop of a stereo source
  CRect source = m_sourceRect.IsEmpty() ? CRect(0, 0, m_sourceWidth, m_sourceHeight) : m_sourceRect;
  float scaleX = destWidth / source.Width();
  float scaleY = destHeight / source.Height();
  float scaleFactor = (scaleX + scaleY) / 2.0f;
  float scalePercent = fabs(1.0f - scaleFactor) * 100;
  int minScale = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERS);

  if (scalePercent < minScale)
    return 0.0f;

  // < 1.0 = downscale, > 1.0 = upscale
  return scaleFactor;
}

bool CLinuxRendererGLES::Supports(ESCALINGMETHOD method) const
{
  // nearest neighbor doesn't work on YUY2 and UYVY
  if (method == VS_SCALINGMETHOD_NEAREST && m_format != AV_PIX_FMT_YUYV422 &&
      m_format != AV_PIX_FMT_UYVY422)
  {
    return true;
  }

  if (method == VS_SCALINGMETHOD_LINEAR || method == VS_SCALINGMETHOD_AUTO)
  {
    return true;
  }

  if (method == VS_SCALINGMETHOD_CUBIC_B_SPLINE ||
      method == VS_SCALINGMETHOD_CUBIC_MITCHELL ||
      method == VS_SCALINGMETHOD_CUBIC_CATMULL ||
      method == VS_SCALINGMETHOD_CUBIC_0_075 ||
      method == VS_SCALINGMETHOD_CUBIC_0_1 ||
      method == VS_SCALINGMETHOD_LANCZOS2 ||
      method == VS_SCALINGMETHOD_SPLINE36_FAST ||
      method == VS_SCALINGMETHOD_LANCZOS3_FAST ||
      method == VS_SCALINGMETHOD_SPLINE36 ||
      method == VS_SCALINGMETHOD_LANCZOS3)
  {
    // if scaling is below level, avoid hq scaling
    if (ScalingAboveThreshold() == 0.0f)
      return false;

    if (m_renderMethod & RENDER_GLSL)
    {
      return true;
    }
  }

  if (method == VS_SCALINGMETHOD_FSR1)
  {
    uint32_t major, minor;
    m_renderSystem->GetRenderVersion(major, minor);
    // EASU upscales the unrotated source, so judge the upscale in the axes it
    // runs in: quarter-turn orientations swap the destination axes.
    float fsrDestWidth = m_destRect.Width();
    float fsrDestHeight = m_destRect.Height();
    if (m_renderOrientation == 90 || m_renderOrientation == 270)
      std::swap(fsrDestWidth, fsrDestHeight);
    // EASU has no downsampling prefilter, so a per-axis shrink (possible
    // under custom pixel ratios even when the mean scale is an upscale)
    // must not take this path.
    const CRect source =
        m_sourceRect.IsEmpty() ? CRect(0, 0, m_sourceWidth, m_sourceHeight) : m_sourceRect;
    const bool supported = SupportsFSRInput() && !m_passthroughHDR &&
                           (major > 3 || (major == 3 && minor >= 1)) &&
                           fsrDestWidth >= source.Width() && fsrDestHeight >= source.Height() &&
                           ScalingAboveThreshold(fsrDestWidth, fsrDestHeight) > 1.0f;
    CLog::Log(LOGDEBUG,
              "GLES: FSR1 support={} renderer={} GLES={}.{} HDR={} source={}x{} dest={}x{}",
              supported, m_renderMethod, major, minor, m_passthroughHDR, m_sourceRect.Width(),
              m_sourceRect.Height(), m_destRect.Width(), m_destRect.Height());
    return supported;
  }

  return false;
}

CRenderInfo CLinuxRendererGLES::GetRenderInfo()
{
  CRenderInfo info;
  info.max_buffer_size = NUM_BUFFERS;

  return info;
}

bool CLinuxRendererGLES::IsGuiLayer()
{
  return !m_hdrFboActive;
}

void CLinuxRendererGLES::CheckVideoParameters(int index)
{
  const CPictureBuffer& buf = m_buffers[index];
  const ETONEMAPMETHOD& toneMapMethod = m_videoSettings.m_ToneMapMethod;

  if (buf.m_srcPrimaries != m_srcPrimaries)
  {
    m_srcPrimaries = buf.m_srcPrimaries;
    m_reloadShaders = true;
  }

  bool toneMap = false;
  const bool streamIsHDRPQ =
      (buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 && buf.m_srcPrimaries == AVCOL_PRI_BT2020);
  const bool streamIsHDR =
      buf.m_srcPrimaries == AVCOL_PRI_BT2020 && (buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 ||
                                                 buf.m_srcColTransfer == AVCOL_TRC_ARIB_STD_B67);

  const bool hueSat =
      streamIsHDR && (m_videoSettings.m_Hue != 50.0f || m_videoSettings.m_Saturation != 50.0f);
  const AVColorTransferCharacteristic hueSatTransfer =
      hueSat ? buf.m_srcColTransfer : AVCOL_TRC_UNSPECIFIED;
  if (hueSatTransfer != m_hueSatTransfer)
  {
    m_hueSatTransfer = hueSatTransfer;
    m_reloadShaders = true;
  }

  m_streamIsHDR = streamIsHDR;
  const bool gamma = !streamIsHDR && m_videoSettings.m_Gamma != 50.0f;
  if (gamma != m_useGamma)
  {
    m_useGamma = gamma;
    m_reloadShaders = true;
  }

  if (streamIsHDRPQ && !m_passthroughHDR && toneMapMethod != VS_TONEMAPMETHOD_OFF)
  {
    toneMap = true;
  }

  if (toneMap != m_toneMap || toneMapMethod != m_toneMapMethod)
  {
    m_reloadShaders = true;

    //! @todo HACK for #28468; clean up properly in Piers beta 2
    if (toneMap != m_toneMap)
    {
      VideoPicture tmp{};
      tmp.color_space = toneMap ? AVCOL_SPC_UNSPECIFIED : buf.m_srcColSpace;
      tmp.iWidth = m_sourceWidth;
      tmp.iHeight = m_sourceHeight;
      CServiceBroker::GetWinSystem()->SetColorimetry(&tmp);
    }

    m_toneMap = toneMap;
    m_toneMapMethod = toneMapMethod;
  }
}
