/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "input/touch/generic/GenericTouchInputHandler.h"
#include "utils/Geometry.h"

#include <cstdint>
#include <map>

#include <libinput.h>

struct libinput_event_touch;
struct libinput_device;

class CLibInputTouch
{
public:
  CLibInputTouch();
  void ProcessTouchDown(libinput_event_touch *e);
  void ProcessTouchMotion(libinput_event_touch *e);
  void ProcessTouchUp(libinput_event_touch *e);
  void ProcessTouchCancel(libinput_event_touch *e);
  void ProcessTouchFrame(libinput_event_touch *e);

  void TouchDown(int32_t slot, const CPoint& position);
  void TouchMotion(int32_t slot, const CPoint& position);
  void TouchUp(int32_t slot);
  void TouchCancel(uint64_t nanotime);
  void TouchFrame(uint64_t nanotime);

private:
  struct TouchPoint
  {
    TouchInput event = TouchInputUnchanged;
    CPoint position;
    // The generic handler expects the pointers that are down to be numbered 0, 1, ...
    int32_t pointer = -1;
    // The handler does not track this finger or has no pointer number for it: it stays out of
    // the gesture until it lifts
    bool ignored = false;
  };

  // by libinput seat slot
  std::map<int32_t, TouchPoint> m_points;
};
