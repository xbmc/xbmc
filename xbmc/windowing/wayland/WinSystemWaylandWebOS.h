/*
*  Copyright (C) 2023 Team Kodi
*  This file is part of Kodi - https://kodi.tv
*
*  SPDX-License-Identifier: GPL-2.0-or-later
*  See LICENSES/README.md for more information.
*/

#pragma once

#include "Registry.h"
#include "WinSystemWayland.h"

#include <wayland-webos-protocols.hpp>
#include <webos-helpers/libhelpers.h>

namespace KODI::WINDOWING::WAYLAND
{

class CWinSystemWaylandWebOS : public CWinSystemWayland
{

public:
  bool InitWindowSystem() override;

  bool DestroyWindowSystem() override;

  /**
   * Gets the exported window name. May return an empty string on non wayland-webos-foreign devices (pre webOS 5)
   * @return Exported window name
   */
  std::string GetExportedWindowName();

  /**
   * Sets up the an exported window for display. The display engine will merge the exported window with the UI layer.
   * Therefore any UI element must be transparent for the exported window to punch through. Not available on non
   * wayland-webos-foreign devices (pre webOS 5)
   * @param src Original source window rect (video size)
   * @param src Source window rect crop window
   * @param dst Destination rect
   * @return True on success, else false
   */
  bool SetExportedWindow(CRect orig, CRect src, CRect dest);

  bool SupportsExportedWindow();

  IShellSurface* CreateShellSurface(const std::string& name) override;
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override;
  bool HasCursor() override;
  bool UseNativeKeyboard() override;
  void OnConfigure(std::uint32_t serial, CSizeInt size, IShellSurface::StateBitset state) override;
  void UpdateResolutions() override;

  float GetGuiSdrPeakLuminance() const override;
  bool IsHDRDisplay() override;

  bool HasTextInput() const;
  wayland::text_model_t CreateTextModel();
  bool ActivateTextModel(wayland::text_model_t& textModel);
  void DeactivateTextModel(wayland::text_model_t& textModel);
  /*!
   * \brief Wait until the message pump has left the text model events that it is dispatching.
   */
  void WaitForTextModelEvents();

protected:
  std::unique_ptr<KODI::WINDOWING::IOSScreenSaver> GetOSScreenSaverImpl() override;
  std::unique_ptr<CSeat> CreateSeat(std::uint32_t name, wayland::seat_t& seat) override;

private:
  static bool OnAppLifecycleEventWrapper(LSHandle* sh, LSMessage* reply, void* ctx);
  bool OnAppLifecycleEvent(LSHandle* sh, LSMessage* reply);

  std::unique_ptr<CRegistry> m_webosRegistry;

  // WebOS foreign surface
  std::string m_exportedWindowName;
  wayland::compositor_t m_compositor;
  wayland::webos_exported_t m_exportedSurface;
  wayland::webos_foreign_t m_webosForeign;

  // On-screen keyboard support
  wayland::text_model_factory_t m_textModelFactory;
  wayland::seat_t m_textInputSeat;
  std::uint32_t m_textModelSerial{0};

  std::unique_ptr<HContext, int (*)(HContext*)> m_requestContext{new HContext(),
                                                                 HUnregisterServiceCallback};
};

} // namespace KODI::WINDOWING::WAYLAND
