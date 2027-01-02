/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AndroidTouch.h"

#include "input/touch/generic/GenericTouchActionHandler.h"
#include "input/touch/generic/GenericTouchInputHandler.h"

#include "platform/android/activity/XBMCApp.h"

CAndroidTouch::CAndroidTouch()
{
  CGenericTouchInputHandler::GetInstance().RegisterHandler(&CGenericTouchActionHandler::GetInstance());
}

CAndroidTouch::~CAndroidTouch()
{
  CGenericTouchInputHandler::GetInstance().UnregisterHandler();
}

bool CAndroidTouch::onTouchEvent(AInputEvent* event)
{
  if (event == NULL)
    return false;

  size_t numPointers = AMotionEvent_getPointerCount(event);
  if (numPointers <= 0)
  {
    CXBMCApp::android_printf(" => aborting touch event because there are no active pointers");
    return false;
  }

  int32_t eventAction = AMotionEvent_getAction(event);
  int8_t touchAction = eventAction & AMOTION_EVENT_ACTION_MASK;
  size_t actionIndex = (eventAction & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                       AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
  const int32_t actionId = AMotionEvent_getPointerId(event, actionIndex);

  TouchInput touchEvent = TouchInputAbort;
  switch (touchAction)
  {
    case AMOTION_EVENT_ACTION_DOWN:
      m_pointerIds.clear();
      [[fallthrough]];
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
      m_pointerIds.push_back(actionId);
      touchEvent = TouchInputDown;
      break;

    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP:
      touchEvent = TouchInputUp;
      break;

    case AMOTION_EVENT_ACTION_MOVE:
      touchEvent = TouchInputMove;
      break;

    case AMOTION_EVENT_ACTION_OUTSIDE:
    case AMOTION_EVENT_ACTION_CANCEL:
    default:
      break;
  }

  // Android indexes pointers by id and a new pointer takes the lowest free id, so number them in
  // the order they went down.
  const auto numberOf = [this](int32_t id) -> size_t
  {
    for (size_t number = 0; number < m_pointerIds.size(); ++number)
    {
      if (m_pointerIds[number] == id)
        return number;
    }
    return CGenericTouchInputHandler::MAX_POINTERS;
  };

  float x = AMotionEvent_getX(event, actionIndex);
  float y = AMotionEvent_getY(event, actionIndex);
  int64_t time = AMotionEvent_getEventTime(event);

  // first update all touch pointers
  for (size_t index = 0; index < numPointers; index++)
  {
    const size_t number = numberOf(AMotionEvent_getPointerId(event, index));
    if (number < CGenericTouchInputHandler::MAX_POINTERS)
      CGenericTouchInputHandler::GetInstance().UpdateTouchPointer(
          number, AMotionEvent_getX(event, index), AMotionEvent_getY(event, index), time);
  }

  // let system know that we are starting a guesture
  if (touchEvent == TouchInputDown)
    CGenericTouchActionHandler::GetInstance().QuerySupportedGestures(x, y);

  // now send the event
  // A cancel carries no pointer index, and an abort resets every pointer
  const bool handled = CGenericTouchInputHandler::GetInstance().HandleTouchInput(
      touchEvent, x, y, time, touchEvent == TouchInputAbort ? 0 : numberOf(actionId));

  if (touchEvent == TouchInputUp)
    std::erase(m_pointerIds, actionId);
  else if (touchEvent == TouchInputAbort)
    m_pointerIds.clear();

  return handled;
}

void CAndroidTouch::setDPI(uint32_t dpi)
{
  if (dpi != 0)
  {
    m_dpi = dpi;

    CGenericTouchInputHandler::GetInstance().SetScreenDPI(m_dpi);
  }
}
