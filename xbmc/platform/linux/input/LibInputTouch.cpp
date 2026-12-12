/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LibInputTouch.h"

#include "ServiceBroker.h"
#include "input/touch/generic/GenericTouchActionHandler.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

static inline CPoint GetPos(libinput_event_touch *e)
{
  const double x = libinput_event_touch_get_x_transformed(e, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth());
  const double y = libinput_event_touch_get_y_transformed(e, CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());

  CLog::Log(LOGDEBUG, "CLibInputTouch::{} - x: {:f} y: {:f}", __FUNCTION__, x, y);

  return CPoint(x, y);
}

CLibInputTouch::CLibInputTouch()
{
  CGenericTouchInputHandler::GetInstance().RegisterHandler(&CGenericTouchActionHandler::GetInstance());
}

void CLibInputTouch::ProcessTouchDown(libinput_event_touch* e)
{
  TouchDown(libinput_event_touch_get_seat_slot(e), GetPos(e));
}

void CLibInputTouch::ProcessTouchMotion(libinput_event_touch* e)
{
  TouchMotion(libinput_event_touch_get_seat_slot(e), GetPos(e));
}

void CLibInputTouch::ProcessTouchUp(libinput_event_touch* e)
{
  TouchUp(libinput_event_touch_get_seat_slot(e));
}

void CLibInputTouch::ProcessTouchCancel(libinput_event_touch* e)
{
  TouchCancel(libinput_event_touch_get_time_usec(e) * 1000LL);
}

void CLibInputTouch::ProcessTouchFrame(libinput_event_touch* e)
{
  TouchFrame(libinput_event_touch_get_time_usec(e) * 1000LL);
}

void CLibInputTouch::TouchDown(int32_t slot, const CPoint& position)
{
  TouchPoint& point = m_points[slot];
  point.position = position;
  point.event = TouchInputDown;
  CLog::Log(LOGDEBUG, "CLibInputTouch::{} - touch input down", __FUNCTION__);
}

void CLibInputTouch::TouchMotion(int32_t slot, const CPoint& position)
{
  auto it = m_points.find(slot);
  if (it == m_points.end())
    return;

  TouchPoint& point = it->second;
  point.position = position;
  if (point.event != TouchInputDown)
    point.event = TouchInputMove;
  CLog::Log(LOGDEBUG, "CLibInputTouch::{} - touch input move", __FUNCTION__);
}

void CLibInputTouch::TouchUp(int32_t slot)
{
  auto it = m_points.find(slot);
  if (it == m_points.end())
    return;

  it->second.event = TouchInputUp;
  CLog::Log(LOGDEBUG, "CLibInputTouch::{} - touch input up", __FUNCTION__);
}

void CLibInputTouch::TouchCancel(uint64_t nanotime)
{
  CLog::Log(LOGDEBUG, "CLibInputTouch::{} - touch input cancel", __FUNCTION__);
  // the abort ends the gesture and every pointer
  if (!m_points.empty())
    CGenericTouchInputHandler::GetInstance().HandleTouchInput(TouchInputAbort, 0, 0, nanotime, 0);
  m_points.clear();
}

void CLibInputTouch::TouchFrame(uint64_t nanotime)
{
  auto& handler = CGenericTouchInputHandler::GetInstance();

  // the handler expects every pointer that is down to be updated before an event is handled
  for (auto& point : m_points)
  {
    if (point.second.pointer >= 0 && !point.second.ignored &&
        !handler.UpdateTouchPointer(point.second.pointer, point.second.position.x,
                                    point.second.position.y, nanotime))
      point.second.ignored = true;
  }

  // Lifted pointers first. The generic handler moves the pointers after a lifted one down a
  // number, so their numbers have to follow.
  for (auto it = m_points.begin(); it != m_points.end();)
  {
    const TouchPoint& point = it->second;
    if (point.event != TouchInputUp)
    {
      ++it;
      continue;
    }

    if (point.pointer >= 0 && !point.ignored)
    {
      handler.HandleTouchInput(TouchInputUp, point.position.x, point.position.y, nanotime,
                               point.pointer);
      for (auto& other : m_points)
      {
        if (!other.second.ignored && other.second.pointer > point.pointer)
          --other.second.pointer;
      }
    }
    it = m_points.erase(it);
  }

  int32_t pointers = 0;
  for (const auto& point : m_points)
  {
    if (point.second.pointer >= 0 && !point.second.ignored)
      ++pointers;
  }
  for (auto& point : m_points)
  {
    if (point.second.pointer >= 0 || point.second.ignored)
      continue;

    if (pointers < CGenericTouchInputHandler::MAX_POINTERS)
      point.second.pointer = pointers++;
    else
      point.second.ignored = true;
  }

  for (auto& point : m_points)
  {
    if (!point.second.ignored &&
        (point.second.event == TouchInputDown || point.second.event == TouchInputMove))
    {
      CLog::Log(LOGDEBUG, "CLibInputTouch::{} - touch input frame: event {}, pointer {}",
                __FUNCTION__, point.second.event, point.second.pointer);
      handler.HandleTouchInput(point.second.event, point.second.position.x, point.second.position.y,
                               nanotime, point.second.pointer);
    }
    point.second.event = TouchInputUnchanged;
  }
}
