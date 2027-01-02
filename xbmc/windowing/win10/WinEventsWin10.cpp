/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinEventsWin10.h"

#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/mouse/MouseStat.h"
#include "input/touch/generic/GenericTouchInputHandler.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/ApplicationMessenger.h"
#include "peripherals/Peripherals.h"
#include "rendering/dx/DeviceResources.h"
#include "rendering/dx/RenderContext.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/SystemInfo.h"
#include "utils/log.h"
#include "windowing/windows/WinKeyMap.h"

#include "platform/win10/ViewThread.h"
#include "platform/win10/input/RemoteControlXbox.h"

#include <functional>

#include <winrt/Windows.Devices.Input.h>

namespace winrt
{
  using namespace Windows::Foundation;
}
using namespace winrt::Windows::ApplicationModel::Core;
using namespace winrt::Windows::Devices::Input;
using namespace winrt::Windows::Graphics::Display;
using namespace winrt::Windows::Media;
using namespace winrt::Windows::System;
using namespace winrt::Windows::UI::Core;
using namespace winrt::Windows::UI::Input;
using namespace winrt::Windows::UI::ViewManagement;

using namespace PERIPHERALS;
using KODI::PLATFORM::WINDOWS10::RunOnViewThread;

static winrt::Point GetScreenPoint(winrt::Point point)
{
  auto dpi = DX::DeviceResources::Get()->GetDpi();
  return winrt::Point(DX::ConvertDipsToPixels(point.X, dpi), DX::ConvertDipsToPixels(point.Y, dpi));
}

CWinEventsWin10::CWinEventsWin10() = default;
CWinEventsWin10::~CWinEventsWin10()
{
  if (const auto announcementManager = CServiceBroker::GetAnnouncementManager())
    announcementManager->RemoveAnnouncer(this);
  if (m_observingPeripherals && CServiceBroker::IsServiceManagerUp())
    CServiceBroker::GetPeripherals().UnregisterObserver(this);

  if (!m_windowHandlers)
    return;

  try
  {
    RunOnViewThread([this] { m_windowHandlers.reset(); });
  }
  catch (const winrt::hresult_error&)
  {
    // the view's thread stopped, so nothing dispatches the handlers any more
    m_windowHandlers.reset();
  }
}

void CWinEventsWin10::InitOSKeymap(void)
{
  KODI::WINDOWING::WINDOWS::DIB_InitOSKeymap();
}

void CWinEventsWin10::MessagePush(XBMC_Event *newEvent)
{
  // push input events in the queue they may init modal dialog which init
  // deeper message loop and call the deeper MessagePump from there.
  if ( newEvent->type == XBMC_KEYDOWN
    || newEvent->type == XBMC_KEYUP
    || newEvent->type == XBMC_MOUSEMOTION
    || newEvent->type == XBMC_MOUSEBUTTONDOWN
    || newEvent->type == XBMC_MOUSEBUTTONUP
    || newEvent->type == XBMC_TOUCH)
  {
    m_events.push(*newEvent);
  }
  else
  {
    std::shared_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();
    if (appPort)
      appPort->OnEvent(*newEvent);
  }
}

bool CWinEventsWin10::MessagePump()
{
  bool ret = false;
  std::shared_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();

  // processes all pending events and exits immediately, unless the view's thread dispatches them
  const CoreDispatcher dispatcher = CoreApplication::MainView().Dispatcher();
  if (dispatcher.HasThreadAccess())
    dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);

  std::function<void()> work;
  while (m_pumpWork.try_pop(work))
    work();

  TriggerGamepadScan();
  if (m_remote && CServiceBroker::IsServiceManagerUp())
  {
    if (!m_observingPeripherals)
    {
      CServiceBroker::GetPeripherals().RegisterObserver(this);
      m_observingPeripherals = true;
    }
    if (m_peripheralsChanged.exchange(false))
      m_hasJoystickPeripheral = HasJoystickPeripheral();
    m_remote->UpdateRemoteDelay();
  }

  XBMC_Event pumpEvent;
  while (m_events.try_pop(pumpEvent))
  {
    if (appPort)
      ret |= appPort->OnEvent(pumpEvent);

    if (pumpEvent.type == XBMC_MOUSEBUTTONUP)
      CServiceBroker::GetGUI()->GetWindowManager().SendMessage(GUI_MSG_UNFOCUS_ALL, 0, 0, 0, 0);
  }
  return ret;
}

void CWinEventsWin10::ProcessPendingWindowEvents()
{
  const CoreDispatcher dispatcher = CoreApplication::MainView().Dispatcher();
  if (dispatcher.HasThreadAccess())
    dispatcher.ProcessEvents(CoreProcessEventsOption::ProcessAllIfPresent);
  else // work of low priority runs after the events that are already pending
    Wait(dispatcher.RunAsync(CoreDispatcherPriority::Low, [] {}));

  std::function<void()> work;
  while (m_pumpWork.try_pop(work))
    work();
}

size_t CWinEventsWin10::GetQueueSize()
{
  return m_events.unsafe_size();
}

void CWinEventsWin10::InitEventHandlers(const CoreWindow& window)
{
  CWinEventsWin10::InitOSKeymap();

  //window->SetPointerCapture();

  auto& handlers = m_windowHandlers.emplace();
  // window
  handlers.sizeChanged =
      window.SizeChanged(winrt::auto_revoke, {this, &CWinEventsWin10::OnWindowSizeChanged});
  handlers.resizeStarted =
      window.ResizeStarted(winrt::auto_revoke, {this, &CWinEventsWin10::OnWindowResizeStarted});
  handlers.resizeCompleted =
      window.ResizeCompleted(winrt::auto_revoke, {this, &CWinEventsWin10::OnWindowResizeCompleted});
  handlers.closed = window.Closed(winrt::auto_revoke, {this, &CWinEventsWin10::OnWindowClosed});
  handlers.visibilityChanged =
      window.VisibilityChanged(winrt::auto_revoke, {this, &CWinEventsWin10::OnVisibilityChanged});
  handlers.activated =
      window.Activated(winrt::auto_revoke, {this, &CWinEventsWin10::OnWindowActivationChanged});
  // mouse, touch and pen
  handlers.pointerPressed =
      window.PointerPressed(winrt::auto_revoke, {this, &CWinEventsWin10::OnPointerPressed});
  handlers.pointerMoved =
      window.PointerMoved(winrt::auto_revoke, {this, &CWinEventsWin10::OnPointerMoved});
  handlers.pointerReleased =
      window.PointerReleased(winrt::auto_revoke, {this, &CWinEventsWin10::OnPointerReleased});
  handlers.pointerExited =
      window.PointerExited(winrt::auto_revoke, {this, &CWinEventsWin10::OnPointerExited});
  handlers.pointerWheelChanged = window.PointerWheelChanged(
      winrt::auto_revoke, {this, &CWinEventsWin10::OnPointerWheelChanged});
  // keyboard
  handlers.acceleratorKeyActivated = window.Dispatcher().AcceleratorKeyActivated(
      winrt::auto_revoke, {this, &CWinEventsWin10::OnAcceleratorKeyActivated});
  // display
  DisplayInformation currentDisplayInformation = DisplayInformation::GetForCurrentView();
  handlers.dpiChanged = currentDisplayInformation.DpiChanged(
      winrt::auto_revoke, {this, &CWinEventsWin10::OnDpiChanged});
  handlers.orientationChanged = currentDisplayInformation.OrientationChanged(
      winrt::auto_revoke, {this, &CWinEventsWin10::OnOrientationChanged});
  handlers.displayContentsInvalidated = DisplayInformation::DisplayContentsInvalidated(
      winrt::auto_revoke, {this, &CWinEventsWin10::OnDisplayContentsInvalidated});
  // system
  SystemNavigationManager sysNavManager = SystemNavigationManager::GetForCurrentView();
  handlers.backRequested =
      sysNavManager.BackRequested(winrt::auto_revoke, {this, &CWinEventsWin10::OnBackRequested});

  // requirement for backgroup playback
  m_smtc = SystemMediaTransportControls::GetForCurrentView();
  if (m_smtc)
  {
    m_smtc.IsPlayEnabled(true);
    m_smtc.IsPauseEnabled(true);
    m_smtc.IsStopEnabled(true);
    m_smtc.IsRecordEnabled(true);
    m_smtc.IsNextEnabled(true);
    m_smtc.IsPreviousEnabled(true);
    m_smtc.IsFastForwardEnabled(true);
    m_smtc.IsRewindEnabled(true);
    m_smtc.IsChannelUpEnabled(true);
    m_smtc.IsChannelDownEnabled(true);
    if (CSysInfo::GetWindowsDeviceFamily() != CSysInfo::WindowsDeviceFamily::Xbox)
    {
      handlers.systemMediaButtonPressed = m_smtc.ButtonPressed(
          winrt::auto_revoke, {this, &CWinEventsWin10::OnSystemMediaButtonPressed});
    }
    m_smtc.IsEnabled(true);;
    CServiceBroker::GetAnnouncementManager()->AddAnnouncer(this, ANNOUNCEMENT::Player);
  }
  if (CSysInfo::GetWindowsDeviceFamily() == CSysInfo::WindowsDeviceFamily::Xbox)
  {
    using winrt::Windows::Gaming::Input::Gamepad;

    m_gamepadScanRequested = std::make_shared<std::atomic<bool>>(false);
    // WinRT callbacks can outlive unsubscription; defer service access to the UI thread.
    const auto onGamepadChanged =
        [scanRequested = m_gamepadScanRequested](const winrt::IInspectable&, const Gamepad&)
    { scanRequested->store(true); };
    m_gamepadAddedRevoker = Gamepad::GamepadAdded(winrt::auto_revoke, onGamepadChanged);
    m_gamepadRemovedRevoker = Gamepad::GamepadRemoved(winrt::auto_revoke, onGamepadChanged);
    if (Gamepad::Gamepads().Size() != 0)
      m_gamepadScanRequested->store(true);

    m_remote = std::make_unique<CRemoteControlXbox>();
    m_remote->Initialize();
  }
}

void CWinEventsWin10::UpdateWindowSize()
{
  auto size = DX::DeviceResources::Get()->GetOutputSize();

  CLog::LogF(LOGDEBUG, "window resize event {:f} x {:f} (as:{})", size.Width, size.Height,
             CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreen ? "true"
                                                                                         : "false");

  const bool isFullScreenMode = RunOnViewThread(
      []
      {
        auto appView = ApplicationView::GetForCurrentView();
        appView.SetDesiredBoundsMode(ApplicationViewBoundsMode::UseCoreWindow);
        return appView.IsFullScreenMode();
      });

  // seems app has lost FS mode it may occurs if an user use core window's button
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreen &&
      !isFullScreenMode)
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_fullScreen = false;

  XBMC_Event newEvent = {};
  newEvent.type = XBMC_VIDEORESIZE;
  newEvent.resize.width = size.Width;
  newEvent.resize.height = size.Height;
  newEvent.resize.scale = 1.0;
  if (g_application.GetRenderGUI() && !DX::Windowing()->IsAlteringWindow() &&
      newEvent.resize.width > 0 && newEvent.resize.height > 0)
    MessagePush(&newEvent);
}

void CWinEventsWin10::Notify(const Observable&, const ObservableMessage msg)
{
  if (msg == ObservableMessagePeripheralsChanged)
    m_peripheralsChanged = true;
}

bool CWinEventsWin10::HasJoystickPeripheral() const
{
  if (!CServiceBroker::IsServiceManagerUp())
    return false;

  return CServiceBroker::GetPeripherals().HasPeripheralWithFeature(FEATURE_JOYSTICK);
}

void CWinEventsWin10::TriggerGamepadScan()
{
  if (m_gamepadScanRequested && CServiceBroker::IsServiceManagerUp() &&
      m_gamepadScanRequested->exchange(false))
    CServiceBroker::GetPeripherals().TriggerDeviceScan(PERIPHERAL_BUS_ADDON);
}

void CWinEventsWin10::OnResize(float width, float height)
{
  CLog::LogF(LOGDEBUG, "window size changed.");
  m_logicalWidth = width;
  m_logicalHeight = height;
  m_bResized = true;

  if (m_sizeChanging)
    return;

  HandleWindowSizeChanged();
}

// Window event handlers.
void CWinEventsWin10::OnWindowSizeChanged(const CoreWindow&, const WindowSizeChangedEventArgs& args)
{
  const auto size = args.Size();
  m_pumpWork.push([this, size] { OnResize(size.Width, size.Height); });
}

void CWinEventsWin10::OnWindowResizeStarted(const CoreWindow& sender, const winrt::IInspectable&)
{
  CLog::LogF(LOGDEBUG, "window resize started.");
  const auto bounds = sender.Bounds();
  m_pumpWork.push(
      [this, bounds]
      {
        m_logicalPosX = bounds.X;
        m_logicalPosY = bounds.Y;
        m_sizeChanging = true;
      });
}

void CWinEventsWin10::OnWindowResizeCompleted(const CoreWindow& sender, const winrt::IInspectable&)
{
  CLog::LogF(LOGDEBUG, "window resize completed.");
  const auto bounds = sender.Bounds();
  m_pumpWork.push(
      [this, bounds]
      {
        m_sizeChanging = false;

        if (m_logicalPosX != bounds.X || m_logicalPosY != bounds.Y)
          m_bMoved = true;

        HandleWindowSizeChanged();
      });
}

void CWinEventsWin10::HandleWindowSizeChanged()
{
  CLog::LogF(LOGDEBUG, "window size/move handled.");
  if (m_bMoved)
  {
    // it will get position from CoreWindow
    DX::Windowing()->OnMove(0, 0);
  }
  if (m_bResized)
  {
    DX::Windowing()->OnResize(m_logicalWidth, m_logicalHeight);
    UpdateWindowSize();
  }
  m_bResized = false;
  m_bMoved = false;
}

void CWinEventsWin10::OnVisibilityChanged(const CoreWindow& sender, const VisibilityChangedEventArgs& args)
{
  m_pumpWork.push(
      [visible = args.Visible()]
      {
        bool active = g_application.GetRenderGUI();
        std::shared_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();
        if (appPort)
          appPort->SetRenderGUI(visible);

        if (g_application.GetRenderGUI() != active)
          DX::Windowing()->NotifyAppActiveChange(g_application.GetRenderGUI());
        CLog::LogF(LOGDEBUG, "window is {}", g_application.GetRenderGUI() ? "shown" : "hidden");
      });
}

void CWinEventsWin10::OnWindowActivationChanged(const CoreWindow& sender, const WindowActivatedEventArgs& args)
{
  m_pumpWork.push(
      [state = args.WindowActivationState()]
      {
        bool active = g_application.GetRenderGUI();
        if (state == CoreWindowActivationState::Deactivated)
        {
          std::shared_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();
          if (appPort)
            appPort->SetRenderGUI(DX::Windowing()->WindowedMode());
        }
        else if (state == CoreWindowActivationState::PointerActivated ||
                 state == CoreWindowActivationState::CodeActivated)
        {
          std::shared_ptr<CAppInboundProtocol> appPort = CServiceBroker::GetAppPort();
          if (appPort)
            appPort->SetRenderGUI(true);
        }
        if (g_application.GetRenderGUI() != active)
          DX::Windowing()->NotifyAppActiveChange(g_application.GetRenderGUI());

        if (CServiceBroker::IsLoggingUp())
          CLog::LogF(LOGDEBUG, "window is {}",
                     g_application.GetRenderGUI() ? "active" : "inactive");
      });
}

void CWinEventsWin10::OnWindowClosed(const CoreWindow& sender, const CoreWindowEventArgs& args)
{
  // the XBMC_QUIT handler checks whether the application is stopping already
  XBMC_Event newEvent = {};
  newEvent.type = XBMC_QUIT;
  MessagePush(&newEvent);
}

// The pointer is converted on the Kodi thread, which owns the DPI the conversion depends on.
void CWinEventsWin10::PushPointerEvent(XBMC_Event event, const winrt::Point position)
{
  m_pumpWork.push(
      [this, event, position]() mutable
      {
        const auto [x, y] = GetScreenPoint(position);
        if (event.type == XBMC_MOUSEMOTION)
        {
          event.motion.x = x;
          event.motion.y = y;
        }
        else
        {
          event.button.x = x;
          event.button.y = y;
        }
        MessagePush(&event);
      });
}

void CWinEventsWin10::OnPointerPressed(const CoreWindow&, const PointerEventArgs& args)
{
  XBMC_Event newEvent = {};

  PointerPoint point = args.CurrentPoint();

  if (point.PointerDevice().PointerDeviceType() == PointerDeviceType::Touch)
  {
    m_pumpWork.push(
        [raw = point.Position(), time = point.Timestamp()]
        {
          const auto [x, y] = GetScreenPoint(raw);
          CGenericTouchInputHandler::GetInstance().HandleTouchInput(TouchInputDown, x, y, time, 0,
                                                                    10);
        });
    return;
  }
  else
  {
    newEvent.type = XBMC_MOUSEBUTTONDOWN;
    if (point.PointerDevice().PointerDeviceType() == PointerDeviceType::Mouse)
    {
      if (point.Properties().IsLeftButtonPressed())
        newEvent.button.button = XBMC_BUTTON_LEFT;
      else if (point.Properties().IsMiddleButtonPressed())
        newEvent.button.button = XBMC_BUTTON_MIDDLE;
      else if (point.Properties().IsRightButtonPressed())
        newEvent.button.button = XBMC_BUTTON_RIGHT;
    }
    else if (point.PointerDevice().PointerDeviceType() == PointerDeviceType::Pen)
    {
      // pen
      // TODO
    }
  }
  PushPointerEvent(newEvent, point.Position());
}

void CWinEventsWin10::OnPointerMoved(const CoreWindow&, const PointerEventArgs& args)
{
  PointerPoint point = args.CurrentPoint();

  if (point.PointerDevice().PointerDeviceType() == PointerDeviceType::Touch)
  {
    if (point.IsInContact())
    {
      m_pumpWork.push(
          [raw = point.Position(), time = point.Timestamp()]
          {
            const auto [x, y] = GetScreenPoint(raw);
            CGenericTouchInputHandler::GetInstance().UpdateTouchPointer(0, x, y, time, 10.f);
            CGenericTouchInputHandler::GetInstance().HandleTouchInput(TouchInputMove, x, y, time, 0,
                                                                      10.f);
          });
    }
    return;
  }

  XBMC_Event newEvent = {};
  newEvent.type = XBMC_MOUSEMOTION;
  PushPointerEvent(newEvent, point.Position());
}

void CWinEventsWin10::OnPointerReleased(const CoreWindow&, const PointerEventArgs& args)
{
  PointerPoint point = args.CurrentPoint();

  if (point.PointerDevice().PointerDeviceType() == PointerDeviceType::Touch)
  {
    m_pumpWork.push(
        [raw = point.Position(), time = point.Timestamp()]
        {
          const auto [x, y] = GetScreenPoint(raw);
          CGenericTouchInputHandler::GetInstance().HandleTouchInput(TouchInputUp, x, y, time, 0,
                                                                    10);
        });
    return;
  }

  XBMC_Event newEvent = {};
  newEvent.type = XBMC_MOUSEBUTTONUP;

  if (point.Properties().PointerUpdateKind() == PointerUpdateKind::LeftButtonReleased)
    newEvent.button.button = XBMC_BUTTON_LEFT;
  else if (point.Properties().PointerUpdateKind() == PointerUpdateKind::MiddleButtonReleased)
    newEvent.button.button = XBMC_BUTTON_MIDDLE;
  else if (point.Properties().PointerUpdateKind() == PointerUpdateKind::RightButtonReleased)
    newEvent.button.button = XBMC_BUTTON_RIGHT;

  PushPointerEvent(newEvent, point.Position());
}

void CWinEventsWin10::OnPointerExited(const CoreWindow&, const PointerEventArgs& args)
{
  const PointerPoint& point = args.CurrentPoint();

  if (point.PointerDevice().PointerDeviceType() == PointerDeviceType::Touch)
  {
    m_pumpWork.push(
        [raw = point.Position(), time = point.Timestamp()]
        {
          const auto [x, y] = GetScreenPoint(raw);
          CGenericTouchInputHandler::GetInstance().HandleTouchInput(TouchInputAbort, x, y, time, 0,
                                                                    10);
        });
  }
}

void CWinEventsWin10::OnPointerWheelChanged(const CoreWindow&, const PointerEventArgs& args)
{
  XBMC_Event newEvent = {};
  newEvent.type = XBMC_MOUSEBUTTONDOWN;
  newEvent.button.button = args.CurrentPoint().Properties().MouseWheelDelta() > 0 ? XBMC_BUTTON_WHEELUP : XBMC_BUTTON_WHEELDOWN;
  const auto position = args.CurrentPoint().Position();
  PushPointerEvent(newEvent, position);
  newEvent.type = XBMC_MOUSEBUTTONUP;
  PushPointerEvent(newEvent, position);
}

void CWinEventsWin10::Kodi_KeyEvent(unsigned int vkey,
                                    uint32_t scancode,
                                    unsigned keycode,
                                    bool isDown)
{
  using State = CoreVirtualKeyStates;

  XBMC_keysym keysym = {};
  keysym.scancode = scancode;
  keysym.sym = KODI::WINDOWING::WINDOWS::VK_keymap[vkey];
  keysym.unicode = keycode;

  auto window = CoreWindow::GetForCurrentThread();

  uint16_t mod = (uint16_t)XBMCKMOD_NONE;
  // If left control and right alt are down this usually means that AltGr is down
  if ((window.GetKeyState(VirtualKey::LeftControl) & State::Down) == State::Down
    && (window.GetKeyState(VirtualKey::RightMenu) & State::Down) == State::Down)
  {
    mod |= XBMCKMOD_MODE;
    mod |= XBMCKMOD_MODE;
  }
  else
  {
    if ((window.GetKeyState(VirtualKey::LeftControl) & State::Down) == State::Down)
      mod |= XBMCKMOD_LCTRL;
    if ((window.GetKeyState(VirtualKey::RightMenu) & State::Down) == State::Down)
      mod |= XBMCKMOD_RALT;
  }

  // Check the remaining modifiers
  if ((window.GetKeyState(VirtualKey::LeftShift) & State::Down) == State::Down)
    mod |= XBMCKMOD_LSHIFT;
  if ((window.GetKeyState(VirtualKey::RightShift) & State::Down) == State::Down)
    mod |= XBMCKMOD_RSHIFT;
  if ((window.GetKeyState(VirtualKey::RightControl) & State::Down) == State::Down)
    mod |= XBMCKMOD_RCTRL;
  if ((window.GetKeyState(VirtualKey::LeftMenu) & State::Down) == State::Down)
    mod |= XBMCKMOD_LALT;
  if ((window.GetKeyState(VirtualKey::LeftWindows) & State::Down) == State::Down)
    mod |= XBMCKMOD_LSUPER;
  if ((window.GetKeyState(VirtualKey::RightWindows) & State::Down) == State::Down)
    mod |= XBMCKMOD_LSUPER;

  keysym.mod = static_cast<XBMCMod>(mod);

  XBMC_Event newEvent = {};
  newEvent.type = isDown ? XBMC_KEYDOWN : XBMC_KEYUP;
  newEvent.key.keysym = keysym;
  // behind the pointer events queued before it
  m_pumpWork.push([this, newEvent]() mutable { MessagePush(&newEvent); });
}

void CWinEventsWin10::OnAcceleratorKeyActivated(const CoreDispatcher& sender,
                                                const AcceleratorKeyEventArgs& args)
{
  static auto lockedState = CoreVirtualKeyStates::Locked;
  static VirtualKey keyStore = VirtualKey::None;

  // skip if device is remote control
  if (m_remote && m_remote->IsRemoteDevice(args.DeviceId().c_str()))
    return;

  // Xbox fallback when no joystick peripheral is registered.
  if (CSysInfo::GetWindowsDeviceFamily() == CSysInfo::WindowsDeviceFamily::Xbox && m_remote &&
      (args.EventType() == CoreAcceleratorKeyEventType::KeyDown ||
       args.EventType() == CoreAcceleratorKeyEventType::SystemKeyDown ||
       args.EventType() == CoreAcceleratorKeyEventType::KeyUp ||
       args.EventType() == CoreAcceleratorKeyEventType::SystemKeyUp) &&
      CRemoteControlXbox::IsMappedGamepadVirtualKey(args.VirtualKey()) && !m_hasJoystickPeripheral)
  {
    if ((!args.KeyStatus().WasKeyDown || args.KeyStatus().IsKeyReleased) &&
        m_gamepadInputScanTimeout.IsTimePast())
    {
      m_gamepadInputScanTimeout.Set(std::chrono::seconds(5));
      m_gamepadScanRequested->store(true);
    }
    m_remote->HandleAcceleratorKey(sender, args);
    return;
  }

  bool isDown = false;
  unsigned keyCode = 0;
  unsigned vk = static_cast<unsigned>(args.VirtualKey());

  auto window = CoreWindow::GetForCurrentThread();
  bool numLockLocked = ((window.GetKeyState(VirtualKey::NumberKeyLock) & lockedState) == lockedState);

  switch (args.EventType())
  {
  case CoreAcceleratorKeyEventType::KeyDown:
  case CoreAcceleratorKeyEventType::SystemKeyDown:
  {
    if ( (vk == 0x08) // VK_BACK
      || (vk == 0x09) // VK_TAB
      || (vk == 0x0C) // VK_CLEAR
      || (vk == 0x0D) // VK_RETURN
      || (vk == 0x1B) // VK_ESCAPE
      || (vk == 0x20) // VK_SPACE
      || (vk >= 0x30 && vk <= 0x39) // numeric keys
      || (vk >= 0x41 && vk <= 0x5A) // alphabetic keys
      || (vk >= 0x60 && vk <= 0x69 && numLockLocked) // keypad numeric (if numlock is on)
      || (vk >= 0x6A && vk <= 0x6F) // keypad keys except numeric
      || (vk >= 0x92 && vk <= 0x96) // OEM specific
      || (vk >= 0xBA && vk <= 0xC0) // OEM specific
      || (vk >= 0xDB && vk <= 0xDF) // OEM specific
      || (vk >= 0xE1 && vk <= 0xF5 && vk != 0xE5 && vk != 0xE7 && vk != 0xE8) // OEM specific
      )
    {
      // store this for character events, because VirtualKey is key code on character event.
      keyStore = args.VirtualKey();
      return;
    }
    isDown = true;
    break;
  }
  case CoreAcceleratorKeyEventType::KeyUp:
  case CoreAcceleratorKeyEventType::SystemKeyUp:
    break;
  case CoreAcceleratorKeyEventType::Character:
  case CoreAcceleratorKeyEventType::SystemCharacter:
  case CoreAcceleratorKeyEventType::UnicodeCharacter:
  case CoreAcceleratorKeyEventType::DeadCharacter:
  case CoreAcceleratorKeyEventType::SystemDeadCharacter:
  {
    // VirtualKey is KeyCode
    keyCode = static_cast<unsigned>(args.VirtualKey());
    // rewrite vk with stored value
    vk = static_cast<unsigned>(keyStore);
    // reset stored value
    keyStore = VirtualKey::None;
    isDown = true;
  }
  default:
    break;
  }

  Kodi_KeyEvent(vk, args.KeyStatus().ScanCode, keyCode, isDown);
  args.Handled(true);
}

// DisplayInformation event handlers.
void CWinEventsWin10::OnDpiChanged(const DisplayInformation& sender, const winrt::IInspectable&)
{
  // Note: The value for LogicalDpi retrieved here may not match the effective DPI of the app
  // if it is being scaled for high resolution devices. Once the DPI is set on DeviceResources,
  // you should always retrieve it using the GetDpi method.
  // See DeviceResources.cpp for more details.
  //critical_section::scoped_lock lock(m_deviceResources->GetCriticalSection());
  m_pumpWork.push(
      [dpi = sender.LogicalDpi()]
      {
        RECT resizeRect = {0, 0, 0, 0};
        DX::Windowing()->DPIChanged(dpi, resizeRect);
        CGenericTouchInputHandler::GetInstance().SetScreenDPI(DX::DisplayMetrics::Dpi100);
      });
}

void CWinEventsWin10::OnOrientationChanged(const DisplayInformation&, const winrt::IInspectable&)
{
  //critical_section::scoped_lock lock(m_deviceResources->GetCriticalSection());
  //m_deviceResources->SetCurrentOrientation(sender->CurrentOrientation);

  //auto size = DX::DeviceResources::Get()->GetOutputSize();
  //UpdateWindowSize(size.Width, size.Height);
}

void CWinEventsWin10::OnDisplayContentsInvalidated(const DisplayInformation&, const winrt::IInspectable&)
{
  CLog::LogF(LOGDEBUG, "on event");
  m_pumpWork.push([] { DX::DeviceResources::Get()->ValidateDevice(); });
}

void CWinEventsWin10::OnBackRequested(const winrt::IInspectable&, const BackRequestedEventArgs& args)
{
  // handle this only on windows mobile
  if (CSysInfo::GetWindowsDeviceFamily() == CSysInfo::WindowsDeviceFamily::Mobile)
  {
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                                               static_cast<void*>(new CAction(ACTION_NAV_BACK)));
  }
  args.Handled(true);
}

void CWinEventsWin10::OnSystemMediaButtonPressed(const SystemMediaTransportControls&, const SystemMediaTransportControlsButtonPressedEventArgs& args)
{
  int action = ACTION_NONE;
  switch (args.Button())
  {
  case SystemMediaTransportControlsButton::ChannelDown:
    action = ACTION_CHANNEL_DOWN;
    break;
  case SystemMediaTransportControlsButton::ChannelUp:
    action = ACTION_CHANNEL_UP;
    break;
  case SystemMediaTransportControlsButton::FastForward:
    action = ACTION_PLAYER_FORWARD;
    break;
  case SystemMediaTransportControlsButton::Rewind:
    action = ACTION_PLAYER_REWIND;
    break;
  case SystemMediaTransportControlsButton::Next:
    action = ACTION_NEXT_ITEM;
    break;
  case SystemMediaTransportControlsButton::Previous:
    action = ACTION_PREV_ITEM;
    break;
  case SystemMediaTransportControlsButton::Pause:
  case SystemMediaTransportControlsButton::Play:
    action = ACTION_PLAYER_PLAYPAUSE;
    break;
  case SystemMediaTransportControlsButton::Stop:
    action = ACTION_STOP;
    break;
  case SystemMediaTransportControlsButton::Record:
    action = ACTION_RECORD;
    break;
  default:
    break;
  }
  if (action != ACTION_NONE)
  {
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                                               static_cast<void*>(new CAction(action)));
  }
}

void CWinEventsWin10::OnPlayerEvent(const ANNOUNCEMENT::PlayerEvent& event)
{
  namespace PLAYER = ANNOUNCEMENT::EVENT::PLAYER;
  double speed = 1.0;
  bool changed = false;
  MediaPlaybackStatus status = MediaPlaybackStatus::Changing;

  if (const auto* play = std::get_if<PLAYER::Play>(&event))
  {
    changed = true;
    speed = play->speed;
    status = MediaPlaybackStatus::Playing;
  }
  else if (std::holds_alternative<PLAYER::Resume>(event))
  {
    changed = true;
    status = MediaPlaybackStatus::Playing;
  }
  else if (std::holds_alternative<PLAYER::Stop>(event))
  {
    changed = true;
    status = MediaPlaybackStatus::Stopped;
  }
  else if (std::holds_alternative<PLAYER::Pause>(event))
  {
    changed = true;
    speed = 0.0;
    status = MediaPlaybackStatus::Paused;
  }
  else if (const auto* speedChanged = std::get_if<PLAYER::SpeedChanged>(&event))
  {
    changed = true;
    speed = speedChanged->speed;
    status = speed != 0.0 ? MediaPlaybackStatus::Playing : MediaPlaybackStatus::Paused;
  }

  if (changed)
  {
    try
    {
      auto dispatcher = CoreApplication::MainView().Dispatcher();
      if (dispatcher)
      {
        dispatcher.RunAsync(CoreDispatcherPriority::Normal,
                            DispatchedHandler(
                                [status, speed]
                                {
                                  auto smtc = SystemMediaTransportControls::GetForCurrentView();
                                  if (!smtc)
                                    return;

                                  smtc.PlaybackStatus(status);
                                  smtc.PlaybackRate(speed);
                                }));
      }
    }
    catch (const winrt::hresult_error&)
    {
    }
  }
}
