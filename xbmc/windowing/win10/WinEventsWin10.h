/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/IAnnouncer.h"
#include "threads/SystemClock.h"
#include "utils/Observer.h"
#include "windowing/WinEvents.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

#include <concurrent_queue.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Graphics.Display.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.UI.Core.h>

class CRemoteControlXbox;

class CWinEventsWin10 : public IWinEvents, public ANNOUNCEMENT::IAnnouncer, public Observer
{
public:
  CWinEventsWin10();
  virtual ~CWinEventsWin10();

  void MessagePush(XBMC_Event *newEvent);
  bool MessagePump() override;
  virtual size_t GetQueueSize();

  // initialization
  void InitEventHandlers(const winrt::Windows::UI::Core::CoreWindow&);
  static void InitOSKeymap(void);

  // Window event handlers.
  void OnWindowSizeChanged(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::WindowSizeChangedEventArgs&);
  void OnWindowResizeStarted(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::Foundation::IInspectable&);
  void OnWindowResizeCompleted(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::Foundation::IInspectable&);
  void OnWindowClosed(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::CoreWindowEventArgs&);
  void OnWindowActivationChanged(const winrt::Windows::UI::Core::CoreWindow&,
                                 const winrt::Windows::UI::Core::WindowActivatedEventArgs&);
  void OnVisibilityChanged(const winrt::Windows::UI::Core::CoreWindow&,
                           const winrt::Windows::UI::Core::VisibilityChangedEventArgs&);
  // touch mouse and pen
  void OnPointerPressed(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::PointerEventArgs&);
  void OnPointerMoved(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::PointerEventArgs&);
  void OnPointerReleased(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::PointerEventArgs&);
  void OnPointerExited(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::PointerEventArgs&);
  void OnPointerWheelChanged(const winrt::Windows::UI::Core::CoreWindow&, const winrt::Windows::UI::Core::PointerEventArgs&);
  // keyboard
  void OnAcceleratorKeyActivated(const winrt::Windows::UI::Core::CoreDispatcher& sender,
                                 const winrt::Windows::UI::Core::AcceleratorKeyEventArgs&);

  // DisplayInformation event handlers.
  void OnDpiChanged(const winrt::Windows::Graphics::Display::DisplayInformation&,
                    const winrt::Windows::Foundation::IInspectable&);
  void OnOrientationChanged(const winrt::Windows::Graphics::Display::DisplayInformation&,
                            const winrt::Windows::Foundation::IInspectable&);
  void OnDisplayContentsInvalidated(const winrt::Windows::Graphics::Display::DisplayInformation&,
                                    const winrt::Windows::Foundation::IInspectable&);
  // system
  void OnBackRequested(const winrt::Windows::Foundation::IInspectable&,
                       const winrt::Windows::UI::Core::BackRequestedEventArgs&);
  // system media handlers
  void OnSystemMediaButtonPressed(
      const winrt::Windows::Media::SystemMediaTransportControls&,
      const winrt::Windows::Media::SystemMediaTransportControlsButtonPressedEventArgs&);
  // IAnnouncer overrides
  void OnPlayerEvent(const ANNOUNCEMENT::PlayerEvent& event) override;

  //! Lets the view's thread dispatch the window's pending events and runs the work they hand over
  void ProcessPendingWindowEvents();

private:
  void PushPointerEvent(XBMC_Event event, winrt::Windows::Foundation::Point position);
  friend class CWinSystemWin10;

  void OnResize(float width, float height);
  void UpdateWindowSize();
  void Kodi_KeyEvent(unsigned int vkey, uint32_t scancode, unsigned keycode, bool isDown);
  void HandleWindowSizeChanged();
  void Notify(const Observable& obs, const ObservableMessage msg) override;
  bool HasJoystickPeripheral() const;
  void TriggerGamepadScan();

  Concurrency::concurrent_queue<XBMC_Event> m_events;
  //! Work for the thread that pumps Kodi's events, which owns the window system and the device,
  //! handed over by the window's event handlers that run on the view's thread.
  Concurrency::concurrent_queue<std::function<void()>> m_pumpWork;
  winrt::Windows::Media::SystemMediaTransportControls m_smtc{ nullptr };
  bool m_bResized{ false };
  bool m_bMoved{ false };
  bool m_sizeChanging{ false };
  float m_logicalWidth{ 0 };
  float m_logicalHeight{ 0 };
  float m_logicalPosX{ 0 };
  float m_logicalPosY{ 0 };
  std::unique_ptr<CRemoteControlXbox> m_remote;
  std::shared_ptr<std::atomic<bool>> m_gamepadScanRequested;
  //! Whether a joystick peripheral is registered, for the key handler on the view's thread, which
  //! must not use the peripherals itself
  std::atomic<bool> m_hasJoystickPeripheral{false};
  std::atomic<bool> m_peripheralsChanged{true};
  bool m_observingPeripherals{false};
  XbmcThreads::EndTime<> m_gamepadInputScanTimeout;
  winrt::Windows::Gaming::Input::Gamepad::GamepadAdded_revoker m_gamepadAddedRevoker;
  winrt::Windows::Gaming::Input::Gamepad::GamepadRemoved_revoker m_gamepadRemovedRevoker;

  //! The handlers that call into this object. The view's thread dispatches them, so
  //! they are revoked there before this object goes away.
  struct WindowHandlers
  {
    winrt::Windows::UI::Core::CoreWindow::SizeChanged_revoker sizeChanged;
    winrt::Windows::UI::Core::CoreWindow::ResizeStarted_revoker resizeStarted;
    winrt::Windows::UI::Core::CoreWindow::ResizeCompleted_revoker resizeCompleted;
    winrt::Windows::UI::Core::CoreWindow::Closed_revoker closed;
    winrt::Windows::UI::Core::CoreWindow::VisibilityChanged_revoker visibilityChanged;
    winrt::Windows::UI::Core::CoreWindow::Activated_revoker activated;
    winrt::Windows::UI::Core::CoreWindow::PointerPressed_revoker pointerPressed;
    winrt::Windows::UI::Core::CoreWindow::PointerMoved_revoker pointerMoved;
    winrt::Windows::UI::Core::CoreWindow::PointerReleased_revoker pointerReleased;
    winrt::Windows::UI::Core::CoreWindow::PointerExited_revoker pointerExited;
    winrt::Windows::UI::Core::CoreWindow::PointerWheelChanged_revoker pointerWheelChanged;
    winrt::Windows::UI::Core::CoreDispatcher::AcceleratorKeyActivated_revoker
        acceleratorKeyActivated;
    winrt::Windows::Graphics::Display::DisplayInformation::DpiChanged_revoker dpiChanged;
    winrt::Windows::Graphics::Display::DisplayInformation::OrientationChanged_revoker
        orientationChanged;
    winrt::Windows::Graphics::Display::DisplayInformation::DisplayContentsInvalidated_revoker
        displayContentsInvalidated;
    winrt::Windows::UI::Core::SystemNavigationManager::BackRequested_revoker backRequested;
    winrt::Windows::Media::SystemMediaTransportControls::ButtonPressed_revoker
        systemMediaButtonPressed;
  };
  std::optional<WindowHandlers> m_windowHandlers;
};
