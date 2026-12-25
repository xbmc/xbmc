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
#include "threads/SingleLock.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"

#include "platform/android/activity/XBMCApp.h"

#include <memory>
#include <mutex>

#include <android/native_window.h>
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

  if (!m_pGLContext.CreateDisplay(m_nativeDisplay))
  {
    return false;
  }

  if (!m_pGLContext.InitializeDisplay(EGL_OPENGL_ES_API))
  {
    return false;
  }

  if (!m_pGLContext.ChooseConfig(EGL_OPENGL_ES2_BIT))
  {
    return false;
  }

  m_hasHDRConfig = m_pGLContext.ChooseConfig(EGL_OPENGL_ES2_BIT, 0, true);

  m_hasEGL_BT2020_PQ_Colorspace_Extension =
      CEGLUtils::HasExtension(m_pGLContext.GetEGLDisplay(), "EGL_EXT_gl_colorspace_bt2020_pq");
  m_hasEGL_ST2086_Extension =
      CEGLUtils::HasExtension(m_pGLContext.GetEGLDisplay(), "EGL_EXT_surface_SMPTE2086_metadata");

  bool hasEGLHDRExtensions = m_hasEGL_BT2020_PQ_Colorspace_Extension && m_hasEGL_ST2086_Extension;

  CLog::Log(LOGDEBUG,
            "CWinSystemAndroidGLESContext::InitWindowSystem: HDRConfig: {}, HDRExtensions: {}",
            static_cast<int>(m_hasHDRConfig), static_cast<int>(hasEGLHDRExtensions));

  CEGLAttributesVec contextAttribs;
  contextAttribs.Add({{EGL_CONTEXT_CLIENT_VERSION, 2}});

  if (!m_pGLContext.CreateContext(contextAttribs))
  {
    return false;
  }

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

  if (rendered)
    PresentTopLayer();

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
  if (!m_pGLContext.CreateSurface(static_cast<EGLNativeWindowType>(m_nativeWindow->GetWindow()),
                                  m_HDRColorSpace))
  {
    if (m_HDRColorSpace != EGL_NONE)
    {
      m_HDRColorSpace = EGL_NONE;
      m_displayMetadata = nullptr;
      m_lightMetadata = nullptr;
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
    if (m_displayMetadata->has_primaries)
    {
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_DISPLAY_PRIMARY_RX_EXT,
          static_cast<int>(
              av_q2d(m_displayMetadata->display_primaries[0][0]) * EGL_METADATA_SCALING_EXT + 0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_DISPLAY_PRIMARY_RY_EXT,
          static_cast<int>(
              av_q2d(m_displayMetadata->display_primaries[0][1]) * EGL_METADATA_SCALING_EXT + 0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_DISPLAY_PRIMARY_GX_EXT,
          static_cast<int>(
              av_q2d(m_displayMetadata->display_primaries[1][0]) * EGL_METADATA_SCALING_EXT + 0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_DISPLAY_PRIMARY_GY_EXT,
          static_cast<int>(
              av_q2d(m_displayMetadata->display_primaries[1][1]) * EGL_METADATA_SCALING_EXT + 0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_DISPLAY_PRIMARY_BX_EXT,
          static_cast<int>(
              av_q2d(m_displayMetadata->display_primaries[2][0]) * EGL_METADATA_SCALING_EXT + 0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_DISPLAY_PRIMARY_BY_EXT,
          static_cast<int>(
              av_q2d(m_displayMetadata->display_primaries[2][1]) * EGL_METADATA_SCALING_EXT + 0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_WHITE_POINT_X_EXT,
          static_cast<int>(av_q2d(m_displayMetadata->white_point[0]) * EGL_METADATA_SCALING_EXT +
                           0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_WHITE_POINT_Y_EXT,
          static_cast<int>(av_q2d(m_displayMetadata->white_point[1]) * EGL_METADATA_SCALING_EXT +
                           0.5));
    }
    if (m_displayMetadata->has_luminance)
    {
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_MAX_LUMINANCE_EXT,
          static_cast<int>(av_q2d(m_displayMetadata->max_luminance) * EGL_METADATA_SCALING_EXT +
                           0.5));
      m_pGLContext.SurfaceAttrib(
          EGL_SMPTE2086_MIN_LUMINANCE_EXT,
          static_cast<int>(av_q2d(m_displayMetadata->min_luminance) * EGL_METADATA_SCALING_EXT +
                           0.5));
    }
  }
  if (m_lightMetadata)
  {
    m_pGLContext.SurfaceAttrib(EGL_CTA861_3_MAX_CONTENT_LIGHT_LEVEL_EXT, static_cast<int>(m_lightMetadata->MaxCLL * EGL_METADATA_SCALING_EXT));
    m_pGLContext.SurfaceAttrib(EGL_CTA861_3_MAX_FRAME_AVERAGE_LEVEL_EXT, static_cast<int>(m_lightMetadata->MaxFALL * EGL_METADATA_SCALING_EXT));
  }
#endif
  return true;
}

void CWinSystemAndroidGLESContext::SetTopLayerWindow(ANativeWindow* window)
{
  // The surface is only current while the lock is held, so it is gone when this returns.
  std::unique_lock lock(m_topLayerLock);
  if (m_topLayerSurface != EGL_NO_SURFACE)
  {
    eglDestroySurface(m_pGLContext.GetEGLDisplay(), m_topLayerSurface);
    m_topLayerSurface = EGL_NO_SURFACE;
  }
  if (m_topLayerWindow)
    ANativeWindow_release(m_topLayerWindow);
  m_topLayerWindow = window;
}

bool CWinSystemAndroidGLESContext::BeginTopLayer()
{
  {
    std::unique_lock lock(m_topLayerLock);
    if (!m_topLayerWindow)
      return false;
  }
  if (m_RenderVersionMajor < 3)
    return false;

  return m_topLayer.Begin(m_width, m_height, GetEnabledFrontToBackRendering());
}

void CWinSystemAndroidGLESContext::EndTopLayer()
{
  m_topLayer.End();
}

bool CWinSystemAndroidGLESContext::SuspendTopLayer()
{
  return m_topLayer.Suspend();
}

void CWinSystemAndroidGLESContext::ResumeTopLayer()
{
  m_topLayer.Resume();
}

void CWinSystemAndroidGLESContext::PresentTopLayer()
{
  std::unique_lock lock(m_topLayerLock);
  if (!m_topLayerWindow)
  {
    if (m_topLayer.IsCreated())
      m_topLayer.Release();
    return;
  }
  if (!m_topLayer.TakeDirty())
    return;

  const EGLDisplay display = m_pGLContext.GetEGLDisplay();
  const int width = m_topLayer.GetWidth();
  const int height = m_topLayer.GetHeight();
  if (m_topLayerSurface != EGL_NO_SURFACE &&
      (m_topLayerSurfaceWidth != width || m_topLayerSurfaceHeight != height))
  {
    eglDestroySurface(display, m_topLayerSurface);
    m_topLayerSurface = EGL_NO_SURFACE;
  }
  if (m_topLayerSurface == EGL_NO_SURFACE)
  {
    ANativeWindow_setBuffersGeometry(m_topLayerWindow, width, height, 0);
    m_topLayerSurface =
        eglCreateWindowSurface(display, m_pGLContext.GetEGLConfig(), m_topLayerWindow, nullptr);
    if (m_topLayerSurface == EGL_NO_SURFACE)
    {
      CEGLUtils::Log(LOGERROR, "cannot create the top layer surface");
      return;
    }
    m_topLayerSurfaceWidth = width;
    m_topLayerSurfaceHeight = height;
  }

  if (eglMakeCurrent(display, m_topLayerSurface, m_topLayerSurface, m_pGLContext.GetEGLContext()) !=
      EGL_TRUE)
  {
    CEGLUtils::Log(LOGERROR, "cannot bind the top layer surface");
    return;
  }
  eglSwapInterval(display, 0);

  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, m_topLayer.GetFramebuffer());
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
  glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  eglSwapBuffers(display, m_topLayerSurface);

  m_pGLContext.BindContext();
}

bool CWinSystemAndroidGLESContext::SetHDR(const VideoPicture* videoPicture)
{
  if (!CServiceBroker::GetWinSystem()->IsHDRDisplaySettingEnabled())
    return false;

  EGLint HDRColorSpace = 0;

#if EGL_EXT_gl_colorspace_bt2020_linear
  if (m_hasHDRConfig && m_hasEGL_BT2020_PQ_Colorspace_Extension && m_hasEGL_ST2086_Extension)
  {
    // Mastering display / content light level metadata is optional and does not describe the
    // transfer function, so the tagging is decided from the transfer characteristic. SDR and
    // HLG (ARIB STD-B67 or BT.2020 10-bit) are never PQ, which also covers Dolby Vision with
    // an SDR or HLG base layer. FFmpeg can report HDR10 with an unspecified transfer, in that
    // case use the HDR type inferred by the demuxer (see CDVDDemuxFFmpeg::DetermineHdrType).
    const bool isPQ =
        videoPicture && (videoPicture->color_transfer == AVCOL_TRC_SMPTE2084 ||
                         (videoPicture->color_transfer == AVCOL_TRC_UNSPECIFIED &&
                          (videoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
                           videoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS)));
    HDRColorSpace = isPQ ? EGL_GL_COLORSPACE_BT2020_PQ_EXT : EGL_NONE;

    const bool hasDisplayMetadata = isPQ && videoPicture->hasDisplayMetadata;
    bool displayMetadataChanged = static_cast<bool>(m_displayMetadata) != hasDisplayMetadata;
    if (!displayMetadataChanged && hasDisplayMetadata)
    {
      VideoPicture currentPic{};
      currentPic.hasDisplayMetadata = true;
      currentPic.displayMetadata = *m_displayMetadata;
      displayMetadataChanged = !currentPic.CompareDisplayMetadata(*videoPicture, false);
    }

    if (!hasDisplayMetadata)
    {
      m_displayMetadata = nullptr;
      m_lightMetadata = nullptr;
    }

    if (HDRColorSpace != m_HDRColorSpace || displayMetadataChanged)
    {
      CLog::Log(LOGDEBUG, "CWinSystemAndroidGLESContext::SetHDR: ColorSpace: {}", HDRColorSpace);

      m_HDRColorSpace = HDRColorSpace;
      m_displayMetadata = nullptr;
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
  }
#endif

  return m_HDRColorSpace == HDRColorSpace;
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
