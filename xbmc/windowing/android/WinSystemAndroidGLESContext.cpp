/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemAndroidGLESContext.h"

#include "ServiceBroker.h"
#include "VideoSyncAndroid.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecAndroidMediaCodec.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "threads/SingleLock.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"

#include "platform/android/activity/XBMCApp.h"

#include <memory>

#include <unistd.h>

#include "PlatformDefs.h"

#include <EGL/eglext.h>

CWinSystemAndroidGLESContext::~CWinSystemAndroidGLESContext() = default;

void CWinSystemAndroidGLESContext::Register()
{
  KODI::WINDOWING::CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem);
}

std::unique_ptr<CWinSystemBase> CWinSystemAndroidGLESContext::CreateWinSystem()
{
  return std::make_unique<CWinSystemAndroidGLESContext>();
}

bool CWinSystemAndroidGLESContext::InitWindowSystem()
{
  if (!CWinSystemAndroid::InitWindowSystem())
  {
    return false;
  }

  // GLES 3.0 required for sized texture formats (GL_R16F, GL_RGB10_A2, etc.)
  // Fall back to GLES 2.0 for devices that don't support GLES 3.0
  if (!InitWindowSystemEGL(EGL_OPENGL_ES3_BIT) && !InitWindowSystemEGL(EGL_OPENGL_ES2_BIT))
  {
    return false;
  }

  m_hasHDRConfig = m_pGLContext.ChooseConfig(m_renderableType, 0, true);

  m_hasEGL_BT2020_PQ_Colorspace_Extension =
      CEGLUtils::HasExtension(m_pGLContext.GetEGLDisplay(), "EGL_EXT_gl_colorspace_bt2020_pq");
  m_hasEGL_ST2086_Extension =
      CEGLUtils::HasExtension(m_pGLContext.GetEGLDisplay(), "EGL_EXT_surface_SMPTE2086_metadata");

  bool hasEGLHDRExtensions = m_hasEGL_BT2020_PQ_Colorspace_Extension && m_hasEGL_ST2086_Extension;

  CLog::Log(LOGDEBUG,
            "CWinSystemAndroidGLESContext::InitWindowSystem: HDRConfig: {}, HDRExtensions: {}",
            static_cast<int>(m_hasHDRConfig), static_cast<int>(hasEGLHDRExtensions));

  return true;
}

bool CWinSystemAndroidGLESContext::InitWindowSystemEGL(EGLint renderableType)
{
  if (!m_pGLContext.CreateDisplay(m_nativeDisplay))
  {
    return false;
  }

  if (!m_pGLContext.InitializeDisplay(EGL_OPENGL_ES_API))
  {
    return false;
  }

  if (!m_pGLContext.ChooseConfig(renderableType))
  {
    m_pGLContext.Destroy();
    return false;
  }

  const EGLint version = (renderableType == EGL_OPENGL_ES3_BIT) ? 3 : 2;

  CEGLAttributesVec contextAttribs;
  contextAttribs.Add({{EGL_CONTEXT_CLIENT_VERSION, version}});

  if (!m_pGLContext.CreateContext(contextAttribs))
  {
    m_pGLContext.Destroy();
    return false;
  }

  m_renderableType = renderableType;
  return true;
}

bool CWinSystemAndroidGLESContext::CreateNewWindow(const std::string& name,
                                               bool fullScreen,
                                               RESOLUTION_INFO& res)
{
  m_pGLContext.DestroySurface();

  while (CWinSystemAndroid::CreateNewWindow(name, fullScreen, res))
  {
    if (CreateSurface() && m_pGLContext.BindContext())
      return true;

    // Drop the window and its surface, so that the next display setup tries again
    const bool taken = !HasCurrentWindow();
    m_pGLContext.DestroySurface();
    DestroyWindow();

    // Before Kodi runs, the activity doesn't wait for it to let go of a window. If it took this one
    // back meanwhile, go on with its next one.
    if (!taken)
      break;
  }

  return false;
}

bool CWinSystemAndroidGLESContext::ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop)
{
  CRenderSystemGLES::ResetRenderSystem(newWidth, newHeight);
  return true;
}

bool CWinSystemAndroidGLESContext::SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays)
{
  CreateNewWindow("", fullScreen, res);
  CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
  return true;
}

void CWinSystemAndroidGLESContext::SetVSyncImpl(bool enable)
{
  // We use Choreographer for timing
  m_pGLContext.SetVSync(false);
}

void CWinSystemAndroidGLESContext::PresentRenderImpl(bool rendered)
{
  if (!m_nativeWindow)
  {
    usleep(10000);
    return;
  }

  // Mode change finalization was triggered by timer
  if (IsHdmiModeTriggered())
    SetHdmiState(true);

  // Ignore EGL_BAD_SURFACE: It seems to happen during/after mode changes, but
  // we can't actually do anything about it
  if (rendered && !m_pGLContext.TrySwapBuffers())
    CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");

  CXBMCApp::Get().WaitVSync(1000);
}

float CWinSystemAndroidGLESContext::GetFrameLatencyAdjustment()
{
  return CXBMCApp::Get().GetFrameLatencyMs();
}

EGLDisplay CWinSystemAndroidGLESContext::GetEGLDisplay() const
{
  return m_pGLContext.GetEGLDisplay();
}

EGLSurface CWinSystemAndroidGLESContext::GetEGLSurface() const
{
  return m_pGLContext.GetEGLSurface();
}

EGLContext CWinSystemAndroidGLESContext::GetEGLContext() const
{
  return m_pGLContext.GetEGLContext();
}

EGLConfig  CWinSystemAndroidGLESContext::GetEGLConfig() const
{
  return m_pGLContext.GetEGLConfig();
}

std::unique_ptr<CVideoSync> CWinSystemAndroidGLESContext::GetVideoSync(CVideoReferenceClock* clock)
{
  std::unique_ptr<CVideoSync> pVSync(new CVideoSyncAndroid(clock));
  return pVSync;
}

bool CWinSystemAndroidGLESContext::CreateSurface()
{
  // A PQ colorspace needs the float config on every surface: NVIDIA's EGL
  // refuses EGL_GL_COLORSPACE_BT2020_PQ_EXT on an RGBA8 config (EGL_BAD_MATCH)
  // and offers no 10-bit window config.
  const bool hdrConfig = m_HDRColorSpace != EGL_NONE;

  // Destroying a surface, or failing to create one, disconnects EGL from the
  // window, which resets its buffer size, e.g. a 4K GUI to the 1080p default.
  m_nativeWindow->SetBuffersGeometry(m_nWidth, m_nHeight, 0);

  if (!m_pGLContext.CreateSurface(static_cast<EGLNativeWindowType>(m_nativeWindow->GetWindow()),
                                  m_HDRColorSpace, hdrConfig))
  {
    if (m_HDRColorSpace != EGL_NONE)
    {
      m_HDRColorSpace = EGL_NONE;
      m_displayMetadata = nullptr;
      m_lightMetadata = nullptr;
      m_nativeWindow->SetBuffersGeometry(m_nWidth, m_nHeight, 0);
      if (!m_pGLContext.CreateSurface(
              static_cast<EGLNativeWindowType>(m_nativeWindow->GetWindow())))
        return false;
    }
    else
      return false;
  }

#if EGL_EXT_surface_SMPTE2086_metadata
  if (m_displayMetadata)
  {
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_DISPLAY_PRIMARY_RX_EXT, static_cast<int>(av_q2d(m_displayMetadata->display_primaries[0][0]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_DISPLAY_PRIMARY_RY_EXT, static_cast<int>(av_q2d(m_displayMetadata->display_primaries[0][1]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_DISPLAY_PRIMARY_GX_EXT, static_cast<int>(av_q2d(m_displayMetadata->display_primaries[1][0]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_DISPLAY_PRIMARY_GY_EXT, static_cast<int>(av_q2d(m_displayMetadata->display_primaries[1][1]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_DISPLAY_PRIMARY_BX_EXT, static_cast<int>(av_q2d(m_displayMetadata->display_primaries[2][0]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_DISPLAY_PRIMARY_BY_EXT, static_cast<int>(av_q2d(m_displayMetadata->display_primaries[2][1]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_WHITE_POINT_X_EXT, static_cast<int>(av_q2d(m_displayMetadata->white_point[0]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_WHITE_POINT_Y_EXT, static_cast<int>(av_q2d(m_displayMetadata->white_point[1]) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_MAX_LUMINANCE_EXT, static_cast<int>(av_q2d(m_displayMetadata->max_luminance) * EGL_METADATA_SCALING_EXT + 0.5));
    m_pGLContext.SurfaceAttrib(EGL_SMPTE2086_MIN_LUMINANCE_EXT, static_cast<int>(av_q2d(m_displayMetadata->min_luminance) * EGL_METADATA_SCALING_EXT + 0.5));
  }
  if (m_lightMetadata)
  {
    m_pGLContext.SurfaceAttrib(EGL_CTA861_3_MAX_CONTENT_LIGHT_LEVEL_EXT, static_cast<int>(m_lightMetadata->MaxCLL * EGL_METADATA_SCALING_EXT));
    m_pGLContext.SurfaceAttrib(EGL_CTA861_3_MAX_FRAME_AVERAGE_LEVEL_EXT, static_cast<int>(m_lightMetadata->MaxFALL * EGL_METADATA_SCALING_EXT));
  }
#endif
  return true;
}

bool CWinSystemAndroidGLESContext::SetVideoOutput(const VideoPicture* videoPicture)
{
  // The MediaCodec surface renderer posts frames to its own SurfaceView, which
  // the system compositor blends the GUI surface over; every other renderer
  // draws the video into the GUI surface.
  const CMediaCodecVideoBuffer* buffer =
      videoPicture ? dynamic_cast<CMediaCodecVideoBuffer*>(videoPicture->videoBuffer) : nullptr;
  m_videoOnSeparateSurface = buffer && !buffer->HasSurfaceTexture();
  return true;
}

bool CWinSystemAndroidGLESContext::SetHDR(const VideoPicture* videoPicture)
{
  EGLint HDRColorSpace = EGL_NONE;
  bool hasDisplayMetadata = false;

#if EGL_EXT_gl_colorspace_bt2020_pq
  // A GUI surface over a separate video surface only declares its colorspace;
  // the video's mastering metadata reached MediaCodec as KEY_HDR_STATIC_INFO.
  // A surface the video is drawn into needs the float config and also carries
  // the SMPTE2086 attributes.
  const bool supported =
      m_hasEGL_BT2020_PQ_Colorspace_Extension &&
      (m_videoOnSeparateSurface || (m_hasHDRConfig && m_hasEGL_ST2086_Extension));

  if (videoPicture && supported && IsHDRDisplaySettingEnabled())
  {
    // Mastering display / content light level metadata is optional and does not describe the
    // transfer function, so the tagging is decided from the transfer characteristic. SDR and
    // HLG (ARIB STD-B67 or BT.2020 10-bit) are never PQ, which also covers Dolby Vision with
    // an SDR or HLG base layer. FFmpeg can report HDR10 with an unspecified transfer, in that
    // case use the HDR type inferred by the demuxer (see CDVDDemuxFFmpeg::DetermineHdrType).
    const bool isPQ = videoPicture->color_transfer == AVCOL_TRC_SMPTE2084 ||
                      (videoPicture->color_transfer == AVCOL_TRC_UNSPECIFIED &&
                       (videoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
                        videoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS));

    // Over a separate video surface, HLG and Dolby Vision also get a PQ GUI surface
    const bool separateHDR =
        m_videoOnSeparateSurface &&
        (videoPicture->color_transfer == AVCOL_TRC_ARIB_STD_B67 ||
         (videoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION &&
          GetDisplayHDRCapabilities().SupportsDolbyVision()));

    if (isPQ || separateHDR)
    {
      HDRColorSpace = EGL_GL_COLORSPACE_BT2020_PQ_EXT;
      hasDisplayMetadata = !m_videoOnSeparateSurface && videoPicture->hasDisplayMetadata;
    }
  }
#endif

  // The metadata is applied at surface creation, so a change in its presence needs a new
  // surface just like a colourspace change does
  const bool displayMetadataChanged = static_cast<bool>(m_displayMetadata) != hasDisplayMetadata;

  if (HDRColorSpace != m_HDRColorSpace || displayMetadataChanged)
  {
    CLog::Log(LOGDEBUG, "CWinSystemAndroidGLESContext::SetHDR: ColorSpace: {}", HDRColorSpace);

    m_HDRColorSpace = HDRColorSpace;
    m_displayMetadata = nullptr;
    m_lightMetadata = nullptr;
    if (hasDisplayMetadata)
      m_displayMetadata =
          std::make_unique<AVMasteringDisplayMetadata>(videoPicture->displayMetadata);
    // TODO: discuss with NVIDIA why this prevent turning HDR display off
    //m_lightMetadata = !videoPicture || m_HDRColorSpace == EGL_NONE ? nullptr : std::unique_ptr<AVContentLightMetadata>(new AVContentLightMetadata(videoPicture->lightMetadata));
    // Without a window, the next one gets its surface in this colourspace
    if (m_nativeWindow)
    {
      m_pGLContext.DestroySurface();
      CreateSurface();
      m_pGLContext.BindContext();
    }
  }

  return m_HDRColorSpace != EGL_NONE;
}

bool CWinSystemAndroidGLESContext::SetGuiCompositing(int colorTransfer)
{
  //! @todo The EGL headers define no HLG colorspace, so SetHDR declares the GUI
  //! surface PQ for HLG video too; composite the GUI to PQ to match it.
  if (colorTransfer == AVCOL_TRC_ARIB_STD_B67)
    colorTransfer = AVCOL_TRC_SMPTE2084;

  return m_guiComposite.Enable(colorTransfer, UseLimitedColor());
}

bool CWinSystemAndroidGLESContext::BeginGuiComposite(bool guiWillRender)
{
  return m_guiComposite.Begin(guiWillRender, m_nWidth, m_nHeight, true);
}

void CWinSystemAndroidGLESContext::EndGuiComposite()
{
  m_guiComposite.End(m_videoOnSeparateSurface);
}

void CWinSystemAndroidGLESContext::CompositeGui()
{
  m_guiComposite.Composite(*this, m_videoOnSeparateSurface, GetGUIElementCount());
}

bool CWinSystemAndroidGLESContext::DestroyRenderSystem()
{
  m_guiComposite.Disable();
  return CRenderSystemGLES::DestroyRenderSystem();
}

int CWinSystemAndroidGLESContext::GetOutputBitDepth() const
{
  return m_pGLContext.GetConfigAttrib(EGL_RED_SIZE, m_HDRColorSpace != EGL_NONE);
}

KODI::UTILS::Eotf CWinSystemAndroidGLESContext::GetEotf() const
{
  return m_HDRColorSpace == EGL_GL_COLORSPACE_BT2020_PQ_EXT ? KODI::UTILS::Eotf::PQ
                                                            : KODI::UTILS::Eotf::TRADITIONAL_SDR;
}

KODI::UTILS::Colorimetry CWinSystemAndroidGLESContext::GetColorimetry() const
{
  return m_HDRColorSpace == EGL_GL_COLORSPACE_BT2020_PQ_EXT ? KODI::UTILS::Colorimetry::BT2020_RGB
                                                            : KODI::UTILS::Colorimetry::DEFAULT;
}
