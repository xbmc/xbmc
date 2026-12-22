/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "WinSystemWaylandEGLContext.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "windowing/linux/PageLayerComposed.h"

#include <memory>

#ifdef TARGET_WEBOS
#include "rendering/gles/RenderSystemGLESWebOS.h"
#endif

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

class CVaapiProxy;

#ifdef TARGET_WEBOS
using CRenderSystemGLESImpl = CRenderSystemGLESWebOS;
#else
using CRenderSystemGLESImpl = CRenderSystemGLES;
#endif

class CWinSystemWaylandEGLContextGLES : public CWinSystemWaylandEGLContext,
                                        public CRenderSystemGLESImpl
{
public:
  static void Register();
  using CWinSystemWaylandEGLContext::Register;
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  // Implementation of CWinSystemBase via CWinSystemWaylandEGLContext
  CRenderSystemBase *GetRenderSystem() override { return this; }
  bool InitWindowSystem() override;
  bool DestroyRenderSystem() override;

  PageLayerCaps GetPageLayerCaps() const override;
  std::shared_ptr<IPageLayer> CreatePageLayer(const PageSource& source) override;

protected:
  bool CreateContext() override;
  void SetContextSize(CSizeInt size) override;
  void SetVSyncImpl(bool enable) override;
  void PresentRenderImpl(bool rendered) override;
  struct delete_CVaapiProxy
  {
    void operator()(CVaapiProxy *p) const;
  };
  std::unique_ptr<CVaapiProxy, delete_CVaapiProxy> m_vaapiProxy;

private:
  std::unique_ptr<LINUX::CComposedPageLayers> m_pageLayers;
};

}
}
}
