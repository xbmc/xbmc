/*
 *  Copyright (C) 2015-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GameClientJoystick.h"

#include "GameClientInput.h"
#include "GameClientStickMouse.h"
#include "GameClientTopology.h"
#include "games/addons/GameClient.h"
#include "games/controllers/Controller.h"
#include "games/ports/input/PortInput.h"
#include "input/joysticks/interfaces/IInputReceiver.h"
#include "peripherals/devices/Peripheral.h"
#include "utils/log.h"

#include <assert.h>

using namespace KODI;
using namespace GAME;

CGameClientJoystick::CGameClientJoystick(CGameClient& gameClient,
                                         const std::string& portAddress,
                                         const ControllerPtr& controller)
  : m_gameClient(gameClient),
    m_portAddress(portAddress),
    m_controller(controller),
    m_stickMouse(std::make_unique<CGameClientStickMouse>(gameClient)),
    m_portInput(new CPortInput(this, m_stickMouse.get()))
{
  assert(m_controller.get() != NULL);
}

CGameClientJoystick::~CGameClientJoystick() = default;

void CGameClientJoystick::RegisterInput(JOYSTICK::IInputProvider* inputProvider)
{
  m_portInput->RegisterInput(inputProvider);
}

void CGameClientJoystick::UnregisterInput(JOYSTICK::IInputProvider* inputProvider)
{
  std::lock_guard<std::mutex> lock(m_rumbleMutex);

  // A motor runs until it is told to stop, so a game that closes mid-rumble
  // would leave the controller vibrating
  if (inputProvider != nullptr)
    StopMotors();
  m_activeMotors.clear();

  m_portInput->UnregisterInput(inputProvider);

  // The joystick outlives its controller, so a mouse button held when the
  // controller goes would stay down in the game
  m_stickMouse->ReleaseButtons();
}

void CGameClientJoystick::EnableRumble(bool bEnabled)
{
  std::lock_guard<std::mutex> lock(m_rumbleMutex);

  m_bRumbleEnabled = bEnabled;
  if (!bEnabled)
    StopMotors();
}

void CGameClientJoystick::StopMotors()
{
  JOYSTICK::IInputReceiver* receiver = InputReceiver();
  if (receiver != nullptr)
  {
    // A motor that won't stop is kept, so the next stop tries it again
    std::erase_if(m_activeMotors, [receiver](const std::string& motor)
                  { return receiver->SetRumbleState(motor, 0.0f); });
  }
}

std::string CGameClientJoystick::ControllerID(void) const
{
  return m_controller->ID();
}

bool CGameClientJoystick::HasFeature(const std::string& feature) const
{
  return m_gameClient.Input().HasFeature(m_controller->ID(), feature);
}

bool CGameClientJoystick::AcceptsInput(const std::string& feature) const
{
  return m_gameClient.Input().AcceptsInput();
}

bool CGameClientJoystick::OnButtonPress(const std::string& feature, bool bPressed)
{
  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_DIGITAL_BUTTON;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = feature.c_str();
  event.digital_button.pressed = bPressed;

  return m_gameClient.Input().InputEvent(event);
}

bool CGameClientJoystick::OnButtonMotion(const std::string& feature,
                                         float magnitude,
                                         unsigned int motionTimeMs)
{
  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_ANALOG_BUTTON;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = feature.c_str();
  event.analog_button.magnitude = magnitude;

  return m_gameClient.Input().InputEvent(event);
}

bool CGameClientJoystick::OnAnalogStickMotion(const std::string& feature,
                                              float x,
                                              float y,
                                              unsigned int motionTimeMs)
{
  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_ANALOG_STICK;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = feature.c_str();
  event.analog_stick.x = x;
  event.analog_stick.y = y;

  return m_gameClient.Input().InputEvent(event);
}

bool CGameClientJoystick::OnAccelerometerMotion(const std::string& feature,
                                                float x,
                                                float y,
                                                float z)
{
  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_ACCELEROMETER;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = feature.c_str();
  event.accelerometer.x = x;
  event.accelerometer.y = y;
  event.accelerometer.z = z;

  return m_gameClient.Input().InputEvent(event);
}

bool CGameClientJoystick::OnMotion(const JOYSTICK::MotionState& state)
{
  if (!m_gameClient.Input().AcceptsInput())
    return false;

  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_MOTION;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = "";
  event.motion.accel_x = state.accelerometer[0];
  event.motion.accel_y = state.accelerometer[1];
  event.motion.accel_z = state.accelerometer[2];
  event.motion.gyro_x = state.gyroscope[0];
  event.motion.gyro_y = state.gyroscope[1];
  event.motion.gyro_z = state.gyroscope[2];

  return m_gameClient.Input().InputEvent(event);
}

bool CGameClientJoystick::OnWheelMotion(const std::string& feature,
                                        float position,
                                        unsigned int motionTimeMs)
{
  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_AXIS;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = feature.c_str();
  event.axis.position = position;

  return m_gameClient.Input().InputEvent(event);
}

bool CGameClientJoystick::OnThrottleMotion(const std::string& feature,
                                           float position,
                                           unsigned int motionTimeMs)
{
  game_input_event event;

  std::string controllerId = m_controller->ID();

  event.type = GAME_INPUT_EVENT_AXIS;
  event.controller_id = controllerId.c_str();
  event.port_type = GAME_PORT_CONTROLLER;
  event.port_address = m_portAddress.c_str();
  event.feature_name = feature.c_str();
  event.axis.position = position;

  return m_gameClient.Input().InputEvent(event);
}

std::string CGameClientJoystick::GetControllerAddress() const
{
  return CGameClientTopology::MakeAddress(m_portAddress, m_controller->ID());
}

std::string CGameClientJoystick::GetSourceLocation() const
{
  if (m_sourcePeripheral)
    return m_sourcePeripheral->FileLocation();

  return "";
}

float CGameClientJoystick::GetActivation() const
{
  return m_portInput->GetActivation();
}

void CGameClientJoystick::SetSource(PERIPHERALS::PeripheralPtr sourcePeripheral)
{
  m_sourcePeripheral = std::move(sourcePeripheral);
}

void CGameClientJoystick::ClearSource()
{
  m_sourcePeripheral.reset();
}

JOYSTICK::IInputReceiver* CGameClientJoystick::InputReceiver(void)
{
  // Answer with the port's receiver, not this handler's. CPortInput is what
  // registers with the peripheral, so it is what the peripheral attaches its
  // receiver to; this class sits behind it and is never given one, so every
  // motor event a game produced was dropped, for every core.
  return m_portInput ? m_portInput->InputReceiver() : nullptr;
}

bool CGameClientJoystick::SetRumble(const std::string& feature, float magnitude)
{
  std::lock_guard<std::mutex> lock(m_rumbleMutex);

  // A frame that was still running when the game paused can ask for rumble
  // after the motors were stopped
  if (!m_bRumbleEnabled && magnitude > 0.0f)
    return false;

  bool bHandled = false;

  JOYSTICK::IInputReceiver* receiver = InputReceiver();

  if (receiver != nullptr)
    bHandled = receiver->SetRumbleState(feature, magnitude);

  if (bHandled)
  {
    if (magnitude > 0.0f)
      m_activeMotors.insert(feature);
    else
      m_activeMotors.erase(feature);
  }

  // Report the first motor event, and the first that fails, once each. A game
  // asking for rumble and not producing any is otherwise entirely silent: the
  // request is well-formed the whole way down and simply stops, either because
  // no receiver was attached to this handler or because the peripheral's button
  // map has no motor of that name for the connected device.
  // Only a non-zero magnitude says anything: a game stopping a motor it never
  // started is accepted just as readily, and reporting that as success is what
  // made an unconnected chain look connected.
  const bool bMeaningful = (magnitude > 0.0f);

  // A flag each, rather than one shared between the failures. The two failures
  // are not the same event and the harmless one comes first: a game that asks
  // before its port is wired would otherwise spend the only flag, and the
  // warning that names a real gap in the button map would never be printed.
  if (bMeaningful)
  {
    if (bHandled)
    {
      if (!m_bLoggedRumble)
      {
        CLog::Log(LOGDEBUG, "GAME: Rumble \"{}\" at {:0.2f} accepted by the peripheral", feature,
                  magnitude);
        m_bLoggedRumble = true;
      }
    }
    else if (receiver != nullptr)
    {
      // The chain is connected and the request was still turned down, which
      // means the button map has no motor of that name for this device
      if (!m_bLoggedRumbleFailure)
      {
        CLog::Log(LOGWARNING, "GAME: Rumble \"{}\" went nowhere, the peripheral would not take it",
                  feature);
        m_bLoggedRumbleFailure = true;
      }
    }
    else
    {
      // Ports are wired up after the client starts, so a game that asks this
      // early is told no and asks again once there is somewhere to send it.
      // Reporting that as a warning described a broken chain that then worked.
      if (!m_bLoggedRumbleUnwired)
      {
        CLog::Log(LOGDEBUG, "GAME: Rumble \"{}\" arrived before the port had a receiver", feature);
        m_bLoggedRumbleUnwired = true;
      }
    }
  }

  return bHandled;
}
