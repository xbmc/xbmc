/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AndroidUtils.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "threads/CriticalSection.h"
#include "threads/Timer.h"
#include "utils/HDRCapabilities.h"
#include "windowing/WinSystem.h"
#include "windowing/android/PageLayerAndroid.h"

#include <memory>

#include "system_egl.h"

class CDecoderFilterManager;
class IDispResource;
class CNativeWindow;

class CWinSystemAndroid : public CWinSystemBase, public ITimerCallback
{
public:
  CWinSystemAndroid();
  ~CWinSystemAndroid() override;

  bool InitWindowSystem() override;
  bool DestroyWindowSystem() override;

  bool CreateNewWindow(const std::string& name,
                       bool fullScreen,
                       RESOLUTION_INFO& res) override;

  bool DestroyWindow() override;
  /*!
   * \brief Whether Kodi uses the main window the activity has now.
   */
  bool HasCurrentWindow() const;
  void UpdateResolutions() override;

  void InitiateModeChange();
  bool IsHdmiModeTriggered() const { return m_HdmiModeTriggered; }
  void SetHdmiState(bool connected);

  void UpdateDisplayModes();

  bool HasCursor() override { return false; }
  bool UseNativeKeyboard() override;

  bool Minimize() override;
  bool Hide() override;
  bool Show(bool raise = true) override;
  void Register(IDispResource *resource) override;
  void Unregister(IDispResource *resource) override;

  void MessagePush(XBMC_Event *newEvent);

  // winevents override
  bool MessagePump() override;
  bool IsHDRDisplay() override;

  CHDRCapabilities GetDisplayHDRCapabilities() const override;
  float GetGuiSdrPeakLuminance() const override;

  KODI::WINDOWING::PageLayerCaps GetPageLayerCaps() const override;
  std::shared_ptr<KODI::WINDOWING::IPageLayer> CreatePageLayer(
      const KODI::WINDOWING::PageSource& source) override;
  //! UI thread: the surface the shown page layer has above its page for Kodi's GUI, or nullptr
  //! once it goes. Takes over the caller's reference.
  void SetTopLayerSurface(ANativeWindow* window);

protected:
  std::unique_ptr<KODI::WINDOWING::IOSScreenSaver> GetOSScreenSaverImpl() override;
  void OnTimeout() override;

  //! Render Kodi's GUI into a layer of its own above a page the platform shows, presented on
  //! \p window, or into the main window again with nullptr. Takes over the caller's reference.
  virtual void SetTopLayerWindow(ANativeWindow* window);

  CAndroidUtils *m_android;

  EGLDisplay m_nativeDisplay = EGL_NO_DISPLAY;
  std::shared_ptr<CNativeWindow> m_nativeWindow;

  int m_displayWidth;
  int m_displayHeight;

  RenderStereoMode m_stereo_mode;

  CTimer *m_dispResetTimer;

  CCriticalSection m_resourceSection;
  std::vector<IDispResource*> m_resources;
  CDecoderFilterManager *m_decoderFilterManager;

private:
  bool m_HdmiModeTriggered = false;
  void UpdateResolutions(bool bUpdateDesktopRes);

  const std::unique_ptr<KODI::WINDOWING::CPageLayersAndroid> m_pageLayers;
};
