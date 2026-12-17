/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "WinSystemGbm.h"
#include "utils/EGLFence.h"
#include "utils/EGLUtils.h"
#include "windowing/linux/WinSystemEGL.h"

#include <memory>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CVaapiProxy;

class CWinSystemGbmEGLContext : public KODI::WINDOWING::LINUX::CWinSystemEGL, public CWinSystemGbm
{
public:
  ~CWinSystemGbmEGLContext() override = default;

  bool DestroyWindowSystem() override;
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override;
  bool DestroyWindow() override;
  void SetDirtyRegions(const CDirtyRegionList& dirtyRegions) override
  {
    m_eglContext.SetDamagedRegions(dirtyRegions);
  }
  int GetBufferAge() override { return m_eglContext.GetBufferAge(); }
  int GetOutputBitDepth() const override { return m_eglContext.GetConfigAttrib(EGL_RED_SIZE); }

  bool BindTextureUploadContext() override;
  bool UnbindTextureUploadContext() override;
  bool HasContext() override;

  bool SetVideoOutput(const VideoPicture* videoPicture) override;

protected:
  CWinSystemGbmEGLContext(EGLenum platform, std::string const& platformExtension)
    : CWinSystemEGL{platform, platformExtension}
  {
  }

  /**
   * Inheriting classes should override InitWindowSystem() without parameters
   * and call this function there with appropriate parameters
   */
  bool InitWindowSystemEGL(EGLint renderableType, EGLint apiType);
  bool ChooseEGLConfig(EGLint renderableType, int bitDepth = 8, bool outputPlane = false);
  virtual bool CreateContext() = 0;

  EGLint m_renderableType{0};

  //! the roles were chosen for a different window size while the output was on another plane
  bool m_planeRolesToRechoose{false};

  std::unique_ptr<KODI::UTILS::EGL::CEGLFence> m_eglFence;

  /**
   * @brief Whether the last commit checked failed or gave no out-fence, so the next
   * LockFrontBuffer() may have released the buffer still on screen.
   */
  bool m_previousCommitUnfenced{false};

  struct delete_CVaapiProxy
  {
    void operator()(CVaapiProxy* p) const;
  };
  std::unique_ptr<CVaapiProxy, delete_CVaapiProxy> m_vaapiProxy;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
