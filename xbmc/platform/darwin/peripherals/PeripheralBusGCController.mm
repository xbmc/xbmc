/*
 *  Copyright (C) 2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PeripheralBusGCController.h"

#include "ServiceBroker.h"
#include "addons/kodi-dev-kit/include/kodi/addon-instance/peripheral/PeripheralUtils.h"
#include "games/controllers/ControllerIDs.h"
#include "games/controllers/DefaultController.h"
#include "input/joysticks/interfaces/IButtonMap.h"
#include "peripherals/Peripherals.h"
#include "peripherals/bus/PeripheralBus.h"
#include "peripherals/devices/PeripheralJoystick.h"
#include "peripherals/events/EventLockHandle.h"
#include "threads/CriticalSection.h"
#include "utils/log.h"

#include "platform/darwin/peripherals/InputKey.h"
#import "platform/darwin/peripherals/PeripheralBusGCControllerManager.h"

#include <mutex>

#import <GameController/GameController.h>
#import <dispatch/dispatch.h>

#define JOYSTICK_PROVIDER_DARWIN_GCController "GCController"

struct PeripheralBusGCControllerWrapper
{
  CBPeripheralBusGCControllerManager* callbackClass;
  dispatch_source_t batteryTimer;
  dispatch_semaphore_t batteryTimerStopped{dispatch_semaphore_create(0)};
};

PERIPHERALS::CPeripheralBusGCController::CPeripheralBusGCController(CPeripherals& manager)
  : CPeripheralBus("PeripBusGCController", manager, PERIPHERAL_BUS_GCCONTROLLER)
{
  m_peripheralGCController = std::make_unique<PeripheralBusGCControllerWrapper>();
  m_peripheralGCController->callbackClass =
      [[CBPeripheralBusGCControllerManager alloc] initWithName:this];
  m_bNeedsPolling = false;

  // get all currently connected input devices
  m_scanResults = GetInputDevices();
}

PERIPHERALS::CPeripheralBusGCController::~CPeripheralBusGCController()
{
  Clear();
}

bool PERIPHERALS::CPeripheralBusGCController::InitializeProperties(CPeripheral& peripheral)
{
  // Returns true regardless, why is it necessary?
  if (!CPeripheralBus::InitializeProperties(peripheral))
    return false;

  if (peripheral.Type() != PERIPHERALS::PERIPHERAL_JOYSTICK)
  {
    CLog::Log(LOGWARNING, "CPeripheralBusGCController: invalid peripheral type: {}",
              PERIPHERALS::PeripheralTypeTranslator::TypeToString(peripheral.Type()));
    return false;
  }

  // deviceId will be our playerIndex
  int deviceId;
  if (!GetDeviceId(peripheral.Location(), deviceId))
  {
    CLog::Log(LOGWARNING,
              "CPeripheralBusGCController: failed to initialize properties for peripheral \"{}\"",
              peripheral.Location());
    return false;
  }

  CLog::Log(LOGDEBUG, "CPeripheralBusGCController: Initializing device \"{}\"",
            peripheral.DeviceName());

  auto& joystick = static_cast<CPeripheralJoystick&>(peripheral);

  joystick.SetRequestedPort(deviceId);
  joystick.SetProvider(JOYSTICK_PROVIDER_DARWIN_GCController);
  joystick.SetBattery([m_peripheralGCController->callbackClass.input_GC GetBattery:deviceId]);

  auto controllerType = [m_peripheralGCController->callbackClass GetControllerType:deviceId];

  switch (controllerType)
  {
    case GCCONTROLLER_TYPE::EXTENDED:
      // Extended Gamepad
      joystick.SetButtonCount([m_peripheralGCController->callbackClass
          GetControllerButtonCount:deviceId
                withControllerType:controllerType]);
      joystick.SetAxisCount([m_peripheralGCController->callbackClass
          GetControllerAxisCount:deviceId
              withControllerType:controllerType]);
      break;
    case GCCONTROLLER_TYPE::MICRO:
      // Micro Gamepad
      joystick.SetButtonCount([m_peripheralGCController->callbackClass
          GetControllerButtonCount:deviceId
                withControllerType:controllerType]);
      joystick.SetAxisCount([m_peripheralGCController->callbackClass
          GetControllerAxisCount:deviceId
              withControllerType:controllerType]);
      break;
    default:
      CLog::Log(LOGDEBUG, "CPeripheralBusGCController: Unknown Controller Type");
      return false;
  }

  CLog::Log(LOGDEBUG, "CPeripheralBusGCController: Device has {} buttons and {} axes",
            joystick.ButtonCount(), joystick.AxisCount());

  return true;
}

bool PERIPHERALS::CPeripheralBusGCController::InitializeButtonMap(
    const CPeripheral& peripheral, KODI::JOYSTICK::IButtonMap& buttonMap) const
{
  using namespace KODI::JOYSTICK;
  using Layout = KODI::GAME::CDefaultController;

  if (peripheral.Type() != PERIPHERAL_JOYSTICK ||
      buttonMap.ControllerID() != KODI::GAME::DEFAULT_CONTROLLER_ID)
    return false;

  const int player = static_cast<const CPeripheralJoystick&>(peripheral).RequestedPort();
  GCController* controller =
      [m_peripheralGCController->callbackClass.input_GC controllerForDevice:player];
  const auto mapButton = [&](const char* name, auto button)
  { buttonMap.AddScalar(name, {PRIMITIVE_TYPE::BUTTON, static_cast<unsigned int>(button)}); };

  if (GCExtendedGamepad* gamepad = controller.extendedGamepad)
  {
    using Button = GCCONTROLLER_EXTENDED_GAMEPAD_BUTTON;
    using Axis = GCCONTROLLER_EXTENDED_GAMEPAD_AXIS;
    mapButton(Layout::FEATURE_UP, Button::UP);
    mapButton(Layout::FEATURE_DOWN, Button::DOWN);
    mapButton(Layout::FEATURE_LEFT, Button::LEFT);
    mapButton(Layout::FEATURE_RIGHT, Button::RIGHT);
    mapButton(Layout::FEATURE_A, Button::A);
    mapButton(Layout::FEATURE_B, Button::B);
    mapButton(Layout::FEATURE_X, Button::X);
    mapButton(Layout::FEATURE_Y, Button::Y);
    mapButton(Layout::FEATURE_LEFT_BUMPER, Button::LEFTSHOULDER);
    mapButton(Layout::FEATURE_RIGHT_BUMPER, Button::RIGHTSHOULDER);
    mapButton(Layout::FEATURE_START, Button::MENU);
    if (@available(iOS 12.1, tvOS 12.1, macOS 10.14.1, *))
    {
      if (gamepad.leftThumbstickButton)
        mapButton(Layout::FEATURE_LEFT_THUMB, Button::LEFTTHUMBSTICKBUTTON);
      if (gamepad.rightThumbstickButton)
        mapButton(Layout::FEATURE_RIGHT_THUMB, Button::RIGHTTHUMBSTICKBUTTON);
    }
    if (@available(iOS 13.0, tvOS 13.0, macOS 10.15, *))
    {
      if (gamepad.buttonOptions)
        mapButton(Layout::FEATURE_BACK, Button::OPTION);
    }
    if (@available(iOS 14.0, tvOS 14.0, macOS 11.0, *))
    {
      if (gamepad.buttonHome)
        mapButton(Layout::FEATURE_GUIDE, Button::HOME);
    }

    const auto semiaxis = [](Axis axis, SEMIAXIS_DIRECTION direction)
    { return CDriverPrimitive{static_cast<unsigned int>(axis), 0, direction, 1}; };
    buttonMap.AddScalar(Layout::FEATURE_LEFT_TRIGGER,
                        semiaxis(Axis::LEFTTRIGGER, SEMIAXIS_DIRECTION::POSITIVE));
    buttonMap.AddScalar(Layout::FEATURE_RIGHT_TRIGGER,
                        semiaxis(Axis::RIGHTTRIGGER, SEMIAXIS_DIRECTION::POSITIVE));
    const auto mapStick = [&](const char* name, Axis x, Axis y)
    {
      buttonMap.AddAnalogStick(name, ANALOG_STICK_DIRECTION::UP,
                               semiaxis(y, SEMIAXIS_DIRECTION::POSITIVE));
      buttonMap.AddAnalogStick(name, ANALOG_STICK_DIRECTION::DOWN,
                               semiaxis(y, SEMIAXIS_DIRECTION::NEGATIVE));
      buttonMap.AddAnalogStick(name, ANALOG_STICK_DIRECTION::RIGHT,
                               semiaxis(x, SEMIAXIS_DIRECTION::POSITIVE));
      buttonMap.AddAnalogStick(name, ANALOG_STICK_DIRECTION::LEFT,
                               semiaxis(x, SEMIAXIS_DIRECTION::NEGATIVE));
    };
    mapStick(Layout::FEATURE_LEFT_STICK, Axis::LEFTTHUMB_X, Axis::LEFTTHUMB_Y);
    mapStick(Layout::FEATURE_RIGHT_STICK, Axis::RIGHTTHUMB_X, Axis::RIGHTTHUMB_Y);
  }
  else if (controller.microGamepad)
  {
    using Button = GCCONTROLLER_MICRO_GAMEPAD_BUTTON;
    mapButton(Layout::FEATURE_UP, Button::UP);
    mapButton(Layout::FEATURE_DOWN, Button::DOWN);
    mapButton(Layout::FEATURE_LEFT, Button::LEFT);
    mapButton(Layout::FEATURE_RIGHT, Button::RIGHT);
    mapButton(Layout::FEATURE_START, Button::MENU);
    mapButton(Layout::FEATURE_A, Button::A);
    mapButton(Layout::FEATURE_X, Button::X);
  }
  else
    return false;

  buttonMap.SaveButtonMap();
  return true;
}

void PERIPHERALS::CPeripheralBusGCController::Initialise(void)
{
  CPeripheralBus::Initialise();
  TriggerDeviceScan();

  if (@available(iOS 14.0, tvOS 14.0, macOS 11.0, *))
  {
    auto& timer = m_peripheralGCController->batteryTimer;
    if (timer)
      return;

    constexpr int64_t interval = 5 * NSEC_PER_SEC;
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, DISPATCH_TARGET_QUEUE_DEFAULT);
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, interval), interval,
                              NSEC_PER_SEC / 2);
    dispatch_source_set_event_handler(timer, ^{
      RefreshBatteries();
    });
    const auto stopped = m_peripheralGCController->batteryTimerStopped;
    dispatch_source_set_cancel_handler(timer, ^{
      dispatch_semaphore_signal(stopped);
    });
    dispatch_activate(timer);
  }
}

void PERIPHERALS::CPeripheralBusGCController::Clear()
{
  auto& timer = m_peripheralGCController->batteryTimer;
  if (timer)
  {
    // Cancellation completes after any in-flight refresh has returned.
    dispatch_source_cancel(timer);
    dispatch_semaphore_wait(m_peripheralGCController->batteryTimerStopped, DISPATCH_TIME_FOREVER);
    timer = nil;
  }

  CPeripheralBus::Clear();
}

bool PERIPHERALS::CPeripheralBusGCController::PerformDeviceScan(PeripheralScanResults& results)
{
  std::unique_lock lock(m_critSectionResults);
  results = m_scanResults;

  return true;
}

void PERIPHERALS::CPeripheralBusGCController::RefreshBatteries()
{
  if ([m_peripheralGCController->callbackClass.input_GC UpdateBatteries:*this])
  {
    // Input callbacks can also notify peripheral observers while holding the event lock.
    const auto eventLock = m_manager.RegisterEventLock();
    m_manager.SetChanged();
    m_manager.NotifyObservers(ObservableMessagePeripheralsChanged);
  }
}

void PERIPHERALS::CPeripheralBusGCController::SetScanResults(
    const PERIPHERALS::PeripheralScanResults& resScanResults)
{
  std::unique_lock lock(m_critSectionResults);
  m_scanResults = resScanResults;
}

void PERIPHERALS::CPeripheralBusGCController::GetEvents(
    std::vector<kodi::addon::PeripheralEvent>& events)
{
  std::unique_lock lock(m_critSectionStates);
  std::vector<kodi::addon::PeripheralEvent> digitalEvents;
  digitalEvents = [m_peripheralGCController->callbackClass GetButtonEvents];

  std::vector<kodi::addon::PeripheralEvent> axisEvents;
  axisEvents = [m_peripheralGCController->callbackClass GetAxisEvents];

  events.reserve(digitalEvents.size() + axisEvents.size()); // preallocate memory
  events.insert(events.end(), digitalEvents.begin(), digitalEvents.end());
  events.insert(events.end(), axisEvents.begin(), axisEvents.end());
}

bool PERIPHERALS::CPeripheralBusGCController::GetDeviceId(const std::string& deviceLocation,
                                                          int& deviceId)
{
  if (deviceLocation.empty() ||
      !StringUtils::StartsWith(deviceLocation, getDeviceLocationPrefix()) ||
      deviceLocation.size() <= getDeviceLocationPrefix().size())
    return false;

  std::string strDeviceId = deviceLocation.substr(getDeviceLocationPrefix().size());
  if (!StringUtils::IsNaturalNumber(strDeviceId))
    return false;

  deviceId = static_cast<int>(strtol(strDeviceId.c_str(), nullptr, 10));
  return true;
}

void PERIPHERALS::CPeripheralBusGCController::ProcessEvents()
{
  std::vector<kodi::addon::PeripheralEvent> events;
  {
    std::unique_lock lock(m_critSectionStates);

    //! @todo Multiple controller event processing
    GetEvents(events);
  }

  for (const auto& event : events)
  {
    PeripheralPtr device = GetPeripheral(GetDeviceLocation(event.PeripheralIndex()));
    if (!device || device->Type() != PERIPHERAL_JOYSTICK)
      continue;

    auto joystick = static_cast<CPeripheralJoystick*>(device.get());
    switch (event.Type())
    {
      case PERIPHERAL_EVENT_TYPE_DRIVER_BUTTON:
      {
        const bool bPressed = (event.ButtonState() == JOYSTICK_STATE_BUTTON_PRESSED);
        joystick->OnButtonMotion(event.DriverIndex(), bPressed);
        break;
      }
      case PERIPHERAL_EVENT_TYPE_DRIVER_AXIS:
      {
        joystick->OnAxisMotion(event.DriverIndex(), event.AxisState());
        break;
      }
      default:
        break;
    }
  }
  const auto samples = [m_peripheralGCController->callbackClass.input_GC TakeMotionSamples];
  PeripheralVector joysticks;
  GetPeripheralsWithFeature(joysticks, FEATURE_JOYSTICK);
  for (const auto& device : joysticks)
  {
    auto& joystick = static_cast<CPeripheralJoystick&>(*device);
    const auto sample = samples.find(joystick.RequestedPort());
    if (sample != samples.end())
    {
      for (unsigned int axis = 0; axis < sample->second.size(); ++axis)
        joystick.OnMotion(axis, sample->second[axis]);
    }
    joystick.OnInputFrame();
  }
}

std::string PERIPHERALS::CPeripheralBusGCController::GetDeviceLocation(int deviceId)
{
  return [m_peripheralGCController->callbackClass GetDeviceLocation:deviceId];
}

PERIPHERALS::PeripheralScanResults PERIPHERALS::CPeripheralBusGCController::GetInputDevices()
{
  CLog::Log(LOGINFO, "CPeripheralBusGCController: scanning for input devices...");

  return [m_peripheralGCController->callbackClass GetInputDevices];
}

void PERIPHERALS::CPeripheralBusGCController::callOnDeviceAdded(const std::string& strLocation)
{
  OnDeviceAdded(strLocation);
}

void PERIPHERALS::CPeripheralBusGCController::callOnDeviceRemoved(const std::string& strLocation)
{
  OnDeviceRemoved(strLocation);
}
