/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "input/touch/ITouchActionHandler.h"
#include "input/touch/generic/GenericTouchInputHandler.h"

#include <cmath>
#include <numbers>

#include <gtest/gtest.h>

namespace
{
class CGestureRecorder : public ITouchActionHandler
{
public:
  bool OnTouchGestureStart(float x, float y) override
  {
    ++gestureStarts;
    return true;
  }
  void OnRotate(float centerX, float centerY, float angle) override { this->angle = angle; }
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

  int gestureStarts = 0;
  float angle = 0.0f;
  int swipes = 0;
  TouchMoveDirection swipeDirection = TouchMoveDirectionNone;
  int32_t swipePointers = 0;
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
