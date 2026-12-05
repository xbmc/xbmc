/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "input/touch/ITouchActionHandler.h"
#include "input/touch/generic/GenericTouchPinchDetector.h"

#include <gtest/gtest.h>

namespace
{
class CZoomRecorder : public ITouchActionHandler
{
public:
  void OnZoomPinch(float centerX, float centerY, float zoomFactor) override { zoom = zoomFactor; }

  float zoom = 0.0f;
};

Pointer Down(float x, float y)
{
  Pointer pointer;
  pointer.down.x = x;
  pointer.down.y = y;
  pointer.down.time = 0;
  pointer.current.copy(pointer.down);
  pointer.last.copy(pointer.down);
  return pointer;
}

Pointer MovedTo(Pointer pointer, float x, float y)
{
  pointer.last.copy(pointer.current);
  pointer.current.x = x;
  pointer.current.y = y;
  pointer.current.time = 1;
  pointer.moving = true;
  return pointer;
}
} // namespace

// Moves of several pointers are reported as an update of each followed by one move.
TEST(TestGenericTouchPinchDetector, FollowsEveryUpdatedPointer)
{
  CZoomRecorder recorder;
  CGenericTouchPinchDetector detector(&recorder, 160.0f);

  const Pointer first = Down(100, 100);
  const Pointer second = Down(200, 100);
  detector.OnTouchDown(0, first);
  detector.OnTouchDown(1, second);

  // both fingers move right by the same amount, keeping their distance
  const Pointer firstMoved = MovedTo(first, 120, 100);
  const Pointer secondMoved = MovedTo(second, 220, 100);
  detector.OnTouchUpdate(0, firstMoved);
  detector.OnTouchUpdate(1, secondMoved);
  detector.OnTouchMove(0, firstMoved);

  EXPECT_FLOAT_EQ(recorder.zoom, 1.0f);
}

TEST(TestGenericTouchPinchDetector, ZoomsWithTheDistance)
{
  CZoomRecorder recorder;
  CGenericTouchPinchDetector detector(&recorder, 160.0f);

  const Pointer first = Down(100, 100);
  const Pointer second = Down(200, 100);
  detector.OnTouchDown(0, first);
  detector.OnTouchDown(1, second);

  // the fingers spread from 100 to 150 apart
  const Pointer firstMoved = MovedTo(first, 75, 100);
  const Pointer secondMoved = MovedTo(second, 225, 100);
  detector.OnTouchUpdate(0, firstMoved);
  detector.OnTouchUpdate(1, secondMoved);
  detector.OnTouchMove(0, firstMoved);

  EXPECT_FLOAT_EQ(recorder.zoom, 1.5f);
}
