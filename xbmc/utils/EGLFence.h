/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_egl.h"

#include <EGL/eglext.h>

namespace KODI
{
namespace UTILS
{
namespace EGL
{

class CEGLFence
{
public:
  explicit CEGLFence(EGLDisplay display);
  CEGLFence(CEGLFence const& other) = delete;
  CEGLFence& operator=(CEGLFence const& other) = delete;

  void CreateFence();
  bool TryCreateFence();
  void DestroyFence();
  /*!
   * \brief Wait for the fence from CreateFence() to signal within the timeout
   *
   * The commands before the fence must have been flushed when called from a
   * thread that doesn't have their context current.
   */
  bool WaitFence(EGLTimeKHR timeout = EGL_FOREVER_KHR);
  bool IsSignaled();
  bool HasFence() const { return m_fence != EGL_NO_SYNC_KHR; }

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  void CreateKMSFence(int fd);
  bool CreateGPUFence();
  EGLint FlushFence();
  void WaitSyncGPU();
  void WaitSyncCPU();
#endif

private:
  EGLDisplay m_display{nullptr};
  EGLSyncKHR m_fence{nullptr};

  PFNEGLCREATESYNCKHRPROC m_eglCreateSyncKHR{nullptr};
  PFNEGLDESTROYSYNCKHRPROC m_eglDestroySyncKHR{nullptr};
  PFNEGLGETSYNCATTRIBKHRPROC m_eglGetSyncAttribKHR{nullptr};
  PFNEGLCLIENTWAITSYNCKHRPROC m_eglClientWaitSyncKHR{nullptr};

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  EGLSyncKHR CreateFence(int fd);

  EGLSyncKHR m_gpuFence{EGL_NO_SYNC_KHR};
  EGLSyncKHR m_kmsFence{EGL_NO_SYNC_KHR};

  PFNEGLDUPNATIVEFENCEFDANDROIDPROC m_eglDupNativeFenceFDANDROID{nullptr};
  PFNEGLWAITSYNCKHRPROC m_eglWaitSyncKHR{nullptr};
#endif
};

}
}
}
