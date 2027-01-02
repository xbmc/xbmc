/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "input/touch/ITouchActionHandler.h"
#include "input/touch/generic/GenericTouchInputHandler.h"

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <numbers>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
class CGestureRecorder : public ITouchActionHandler
{
public:
  bool OnMultiTouchDown(float x, float y, int32_t pointer) override
  {
    ++multiTouchDowns;
    return true;
  }
  bool OnTouchGestureStart(float x, float y) override
  {
    ++gestureStarts;
    return true;
  }
  void OnRotate(float centerX, float centerY, float angle) override { this->angle = angle; }
  void OnZoomPinch(float centerX, float centerY, float zoomFactor) override { zoom = zoomFactor; }
  void OnSwipe(TouchMoveDirection direction,
               float xDown,
               float yDown,
               float xUp,
               float yUp,
               float velocityX,
               float velocityY,
               int32_t pointers) override
  {
    ++swipes;
    swipeDirection = direction;
    swipePointers = pointers;
  }
  // runs on the hold timer thread
  void OnLongPress(float x, float y, int32_t pointers) override
  {
    std::lock_guard lock(m_longPressMutex);
    ++longPresses;
    longPressPointers = pointers;
    longPressX = x;
    m_longPressed.notify_all();
  }
  bool WaitForLongPress(std::chrono::milliseconds timeout)
  {
    std::unique_lock lock(m_longPressMutex);
    return m_longPressed.wait_for(lock, timeout, [this] { return longPresses > 0; });
  }
  void OnTap(float x, float y, int32_t pointers) override
  {
    ++taps;
    tapPointers = pointers;
    tapX = x;
    tapY = y;
  }

  int gestureStarts = 0;
  int multiTouchDowns = 0;
  float angle = 0.0f;
  float zoom = 0.0f;
  int swipes = 0;
  TouchMoveDirection swipeDirection = TouchMoveDirectionNone;
  int32_t swipePointers = 0;
  int longPresses = 0;
  int32_t longPressPointers = 0;
  float longPressX = 0.0f;
  std::mutex m_longPressMutex;
  std::condition_variable m_longPressed;
  int taps = 0;
  int32_t tapPointers = 0;
  float tapX = 0.0f;
  float tapY = 0.0f;
};

class TestGenericTouchInputHandler : public ::testing::Test
{
protected:
  void SetUp() override { m_handler.RegisterHandler(&m_recorder); }
  void TearDown() override
  {
    m_handler.HandleTouchInput(TouchInputAbort, 0, 0, 0);
    m_handler.UnregisterHandler();
  }

  CGenericTouchInputHandler& m_handler = CGenericTouchInputHandler::GetInstance();
  CGestureRecorder m_recorder;
};
} // namespace

// Platforms update every pointer of a move and then handle it once, for the first pointer.
TEST_F(TestGenericTouchInputHandler, RotatesAroundAStillFirstPointer)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 500, 500, 0, 0);
  m_handler.HandleTouchInput(TouchInputDown, 900, 500, 0, 1);

  // the second pointer circles the first, which is held still, by 90 degrees, far enough in each
  // step to count as moving
  for (int step = 1; step <= 18; ++step)
  {
    const float angle = static_cast<float>(step) * 5.0f * std::numbers::pi_v<float> / 180.0f;
    m_handler.UpdateTouchPointer(0, 500, 500, step * frame);
    m_handler.UpdateTouchPointer(1, 500 + 400 * std::cos(angle), 500 + 400 * std::sin(angle),
                                 step * frame);
    m_handler.HandleTouchInput(TouchInputMove, 500, 500, step * frame, 0);
  }

  EXPECT_EQ(m_recorder.gestureStarts, 1);
  EXPECT_NEAR(m_recorder.angle, 90.0f, 0.5f);
}

// A pointer that goes down while another one pans is ignored, but platforms keep updating it.
TEST_F(TestGenericTouchInputHandler, IgnoredPointerDoesNotStopASwipe)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 500, 0, 0);

  for (int step = 1; step <= 12; ++step)
  {
    const float x = 100.0f + 10.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 500, step * frame);
    if (step == 4)
      m_handler.HandleTouchInput(TouchInputDown, 300, 800, step * frame, 1);
    else if (step > 4)
      m_handler.UpdateTouchPointer(1, 300, 800, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 500, step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 220, 500, 12 * frame, 0);

  EXPECT_EQ(m_recorder.swipes, 1);
  EXPECT_EQ(m_recorder.swipeDirection, TouchMoveDirectionRight);
  EXPECT_EQ(m_recorder.swipePointers, 1);
}

// Lifting the second finger and putting it down again starts a new gesture with the first finger.
TEST_F(TestGenericTouchInputHandler, NewGestureIgnoresMovementOfThePreviousOne)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 500, 0, 0);
  m_handler.HandleTouchInput(TouchInputDown, 300, 500, 0, 1);

  // the first finger moves, so the first gesture goes ahead
  for (int step = 1; step <= 6; ++step)
  {
    m_handler.UpdateTouchPointer(0, 100.0f + 20.0f * static_cast<float>(step), 500, step * frame);
    m_handler.UpdateTouchPointer(1, 300, 500, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, 100.0f + 20.0f * static_cast<float>(step), 500,
                               step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 300, 500, 7 * frame, 1);

  // a tap with the second finger, which moves a little, while the first is held still
  m_handler.HandleTouchInput(TouchInputDown, 300, 500, 8 * frame, 1);
  m_handler.UpdateTouchPointer(0, 220, 500, 9 * frame);
  m_handler.UpdateTouchPointer(1, 305, 500, 9 * frame);
  m_handler.HandleTouchInput(TouchInputMove, 305, 500, 9 * frame, 1);
  m_handler.HandleTouchInput(TouchInputUp, 305, 500, 10 * frame, 1);
  m_handler.HandleTouchInput(TouchInputUp, 220, 500, 10 * frame, 0);

  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);
}

// Platforms like libinput only update the pointers that moved, so the held finger gets no update.
TEST_F(TestGenericTouchInputHandler, NewGestureZoomsFromWhereThePointersAre)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 500, 0, 0);
  m_handler.HandleTouchInput(TouchInputDown, 300, 500, 0, 1);

  for (int step = 1; step <= 6; ++step)
  {
    m_handler.UpdateTouchPointer(0, 100.0f + 20.0f * static_cast<float>(step), 500, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, 100.0f + 20.0f * static_cast<float>(step), 500,
                               step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 300, 500, 7 * frame, 1);

  // the new gesture spreads the fingers from 80 to 120 apart
  m_handler.HandleTouchInput(TouchInputDown, 300, 500, 8 * frame, 1);
  m_handler.UpdateTouchPointer(1, 340, 500, 9 * frame);
  m_handler.HandleTouchInput(TouchInputMove, 340, 500, 9 * frame, 1);

  EXPECT_FLOAT_EQ(m_recorder.zoom, 1.5f);
}

// A held finger can be past the left or top edge of the window when the new gesture starts.
TEST_F(TestGenericTouchInputHandler, NewGestureKeepsAHeldPointerPastTheEdge)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 500, 0, 0);
  m_handler.HandleTouchInput(TouchInputDown, 300, 500, 0, 1);

  // the first finger moves past the left edge
  for (int step = 1; step <= 10; ++step)
  {
    m_handler.UpdateTouchPointer(0, 100.0f - 20.0f * static_cast<float>(step), 500, step * frame);
    m_handler.UpdateTouchPointer(1, 300, 500, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, 100.0f - 20.0f * static_cast<float>(step), 500,
                               step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 300, 500, 11 * frame, 1);

  // a two-finger tap, which moves a little, while the first finger is held still
  m_handler.HandleTouchInput(TouchInputDown, 300, 500, 12 * frame, 1);
  m_handler.UpdateTouchPointer(0, -100, 500, 13 * frame);
  m_handler.UpdateTouchPointer(1, 305, 500, 13 * frame);
  m_handler.HandleTouchInput(TouchInputMove, 305, 500, 13 * frame, 1);
  m_handler.HandleTouchInput(TouchInputUp, 305, 500, 14 * frame, 1);
  m_handler.HandleTouchInput(TouchInputUp, -100, 500, 14 * frame, 0);

  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);
}

// Android resamples touch positions, so the last move of a fast swipe can overshoot where the
// finger stops, and the update before the lift then steps back a little.
TEST_F(TestGenericTouchInputHandler, SwipeSurvivesASmallStepBackAtTheEnd)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.UpdateTouchPointer(0, 1000, 500, 0);
  m_handler.HandleTouchInput(TouchInputDown, 1000, 500, 0, 0);

  for (int step = 1; step <= 6; ++step)
  {
    // the last move overshoots the end at x = 400 by 30 pixels
    const float x = step < 6 ? 1000.0f - 120.0f * static_cast<float>(step) : 370.0f;
    m_handler.UpdateTouchPointer(0, x, 500, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 500, step * frame, 0);
  }
  m_handler.UpdateTouchPointer(0, 400, 500, 7 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 400, 500, 7 * frame, 0);

  EXPECT_EQ(m_recorder.swipes, 1);
  EXPECT_EQ(m_recorder.swipeDirection, TouchMoveDirectionLeft);
}

// The furthest point reached counts even before the pointer has moved far enough to be moving.
TEST_F(TestGenericTouchInputHandler, SwipeThatTurnsBackAfterASmallMoveIsNoSwipe)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 1000, 500, 0, 0);

  // 20 pixels left, which is too little to be moving, then right by 41 and left by 121
  const float xs[] = {980, 1021, 900};
  for (int step = 1; step <= 3; ++step)
  {
    m_handler.UpdateTouchPointer(0, xs[step - 1], 500, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, xs[step - 1], 500, step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 900, 500, 4 * frame, 0);

  EXPECT_EQ(m_recorder.swipes, 0);
}

TEST_F(TestGenericTouchInputHandler, SwipeThatTurnsBackIsNoSwipe)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 1000, 500, 0, 0);

  // left by 600 pixels, then back right by 200
  const float xs[] = {880, 760, 640, 520, 400, 500, 600};
  for (int step = 1; step <= 7; ++step)
  {
    m_handler.UpdateTouchPointer(0, xs[step - 1], 500, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, xs[step - 1], 500, step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 600, 500, 8 * frame, 0);

  EXPECT_EQ(m_recorder.swipes, 0);
}

// The first pointer lifted is reset before the second one lifts and the tap is reported.
TEST_F(TestGenericTouchInputHandler, TwoFingerTapIsBetweenTheFingers)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  for (const int32_t first : {1, 0})
  {
    m_handler.HandleTouchInput(TouchInputDown, -100, 300, 0, 0);
    m_handler.HandleTouchInput(TouchInputDown, 300, 500, 0, 1);
    m_handler.HandleTouchInput(TouchInputUp, first == 0 ? -100 : 300, first == 0 ? 300 : 500, frame,
                               first);
    // after the first pointer is lifted, the one still down is pointer 0
    m_handler.HandleTouchInput(TouchInputUp, first == 0 ? 300 : -100, first == 0 ? 500 : 300,
                               2 * frame, 0);

    EXPECT_EQ(m_recorder.tapPointers, 2) << "first lifted " << first;
    EXPECT_FLOAT_EQ(m_recorder.tapX, 100.0f) << "first lifted " << first;
    EXPECT_FLOAT_EQ(m_recorder.tapY, 400.0f) << "first lifted " << first;
  }
  EXPECT_EQ(m_recorder.taps, 2);
}

// A finger that rests on the screen during a one-finger pan is ignored. Platforms number it 0 once
// the panning finger lifts, and a new finger then joins it.
TEST_F(TestGenericTouchInputHandler, RestingFingerJoinsANewFingerAfterAPan)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 300, 0, 0);
  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 300, step * frame);
    if (step == 3)
      m_handler.HandleTouchInput(TouchInputDown, 900, 800, step * frame, 1);
    else if (step > 3)
      m_handler.UpdateTouchPointer(1, 900, 800, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 300, step * frame, 0);
  }
  m_handler.UpdateTouchPointer(1, 900, 800, 11 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 500, 300, 11 * frame, 0);
  EXPECT_EQ(m_recorder.gestureStarts, 1);

  // the resting finger is now pointer 0, and a new finger taps next to it
  m_handler.UpdateTouchPointer(0, 900, 800, 12 * frame);
  m_handler.HandleTouchInput(TouchInputDown, 1100, 800, 12 * frame, 1);
  m_handler.UpdateTouchPointer(0, 900, 800, 13 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 1100, 800, 13 * frame, 1);
  m_handler.HandleTouchInput(TouchInputUp, 900, 800, 14 * frame, 0);

  EXPECT_EQ(m_recorder.multiTouchDowns, 1);
  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);
}

// The resting finger moves before a new finger joins it, so the tap is between where they are.
TEST_F(TestGenericTouchInputHandler, TwoFingerTapAfterTheRestingFingerMovedIsBetweenTheFingers)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 300, 0, 0);
  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 300, step * frame);
    if (step == 3)
      m_handler.HandleTouchInput(TouchInputDown, 900, 800, step * frame, 1);
    else if (step > 3)
      m_handler.UpdateTouchPointer(1, 900, 800, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 300, step * frame, 0);
  }
  m_handler.UpdateTouchPointer(1, 900, 800, 11 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 500, 300, 11 * frame, 0);

  // the resting finger is now pointer 0 and moves before a new finger goes down next to it
  m_handler.UpdateTouchPointer(0, 1000, 800, 12 * frame);
  m_handler.HandleTouchInput(TouchInputMove, 1000, 800, 12 * frame, 0);
  m_handler.UpdateTouchPointer(0, 1000, 800, 13 * frame);
  m_handler.HandleTouchInput(TouchInputDown, 1400, 800, 13 * frame, 1);
  m_handler.UpdateTouchPointer(0, 1000, 800, 14 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 1400, 800, 14 * frame, 1);
  m_handler.HandleTouchInput(TouchInputUp, 1000, 800, 15 * frame, 0);

  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);
  EXPECT_FLOAT_EQ(m_recorder.tapX, 1200.0f);
  EXPECT_FLOAT_EQ(m_recorder.tapY, 800.0f);
}

// The movement of a held finger is no swipe of the gesture another finger starts.
TEST_F(TestGenericTouchInputHandler, HeldFingerMovementIsNoSwipeOfTheNextGesture)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 300, 0, 0);
  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 300, step * frame);
    if (step == 3)
      m_handler.HandleTouchInput(TouchInputDown, 900, 800, step * frame, 1);
    else if (step > 3)
      m_handler.UpdateTouchPointer(1, 900, 800, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 300, step * frame, 0);
  }
  m_handler.UpdateTouchPointer(1, 900, 800, 11 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 500, 300, 11 * frame, 0);
  const int swipes = m_recorder.swipes;

  // the resting finger is now pointer 0 and moves to the right after being held
  m_handler.UpdateTouchPointer(0, 900, 800, 50 * frame);
  m_handler.UpdateTouchPointer(0, 1000, 800, 60 * frame);
  m_handler.HandleTouchInput(TouchInputMove, 1000, 800, 60 * frame, 0);

  // another finger joins it, and the held one lifts a frame later without moving
  m_handler.UpdateTouchPointer(0, 1000, 800, 61 * frame);
  m_handler.HandleTouchInput(TouchInputDown, 1400, 800, 61 * frame, 1);
  m_handler.UpdateTouchPointer(0, 1000, 800, 62 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 1000, 800, 62 * frame, 0);

  EXPECT_EQ(m_recorder.swipes, swipes);
}

//! Disabled because it waits for the real 500 ms hold timer, which makes it slow and
//! timing dependent. The tap position test above covers the same state. To run it, pass
//! --gtest_also_run_disabled_tests.
TEST_F(TestGenericTouchInputHandler, DISABLED_TwoFingerLongPressAfterTheRestingFingerMoved)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 300, 0, 0);
  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 300, step * frame);
    if (step == 3)
      m_handler.HandleTouchInput(TouchInputDown, 900, 800, step * frame, 1);
    else if (step > 3)
      m_handler.UpdateTouchPointer(1, 900, 800, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 300, step * frame, 0);
  }
  m_handler.UpdateTouchPointer(1, 900, 800, 11 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 500, 300, 11 * frame, 0);

  // the resting finger is now pointer 0 and moves before a new finger goes down next to it
  m_handler.UpdateTouchPointer(0, 1000, 800, 12 * frame);
  m_handler.HandleTouchInput(TouchInputMove, 1000, 800, 12 * frame, 0);
  m_handler.UpdateTouchPointer(0, 1000, 800, 13 * frame);
  m_handler.HandleTouchInput(TouchInputDown, 1400, 800, 13 * frame, 1);

  ASSERT_TRUE(m_recorder.WaitForLongPress(2s));
  EXPECT_EQ(m_recorder.longPresses, 1);
  EXPECT_EQ(m_recorder.longPressPointers, 2);
  EXPECT_FLOAT_EQ(m_recorder.longPressX, 1200.0f);
}

// The resting finger lifting on its own is no tap.
TEST_F(TestGenericTouchInputHandler, RestingFingerLiftedAfterAPanIsNoTap)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 300, 0, 0);
  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 300, step * frame);
    if (step == 3)
      m_handler.HandleTouchInput(TouchInputDown, 900, 800, step * frame, 1);
    m_handler.HandleTouchInput(TouchInputMove, x, 300, step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 500, 300, 11 * frame, 0);
  m_handler.HandleTouchInput(TouchInputUp, 900, 800, 12 * frame, 0);

  EXPECT_EQ(m_recorder.gestureStarts, 1);
  EXPECT_EQ(m_recorder.taps, 0);
}

// Android numbers pointers by their id, and a new finger takes the lowest free one, so after the
// panning finger lifts a new finger can go down as pointer 0 while the resting finger is still down.
TEST_F(TestGenericTouchInputHandler, NewPrimaryPointerAfterAPanWithAFingerResting)
{
  constexpr int64_t frame = 16'000'000; // nanoseconds
  m_handler.HandleTouchInput(TouchInputDown, 100, 300, 0, 0);
  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_handler.UpdateTouchPointer(0, x, 300, step * frame);
    if (step == 3)
      m_handler.HandleTouchInput(TouchInputDown, 900, 800, step * frame, 1);
    else if (step > 3)
      m_handler.UpdateTouchPointer(1, 900, 800, step * frame);
    m_handler.HandleTouchInput(TouchInputMove, x, 300, step * frame, 0);
  }
  m_handler.HandleTouchInput(TouchInputUp, 500, 300, 11 * frame, 0);
  const int swipes = m_recorder.swipes;

  // the new finger goes down as pointer 0 and the resting one is now pointer 1, and Android updates
  // every pointer before each event
  m_handler.UpdateTouchPointer(0, 1100, 800, 12 * frame);
  m_handler.UpdateTouchPointer(1, 900, 800, 12 * frame);
  m_handler.HandleTouchInput(TouchInputDown, 1100, 800, 12 * frame, 0);
  m_handler.UpdateTouchPointer(0, 1100, 800, 13 * frame);
  m_handler.UpdateTouchPointer(1, 900, 800, 13 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 1100, 800, 13 * frame, 0);
  m_handler.UpdateTouchPointer(0, 900, 800, 14 * frame);
  m_handler.HandleTouchInput(TouchInputUp, 900, 800, 14 * frame, 0);

  // a tap by the new finger, with nothing left over from the pan
  EXPECT_EQ(m_recorder.swipes, swipes);
  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 1);
}
