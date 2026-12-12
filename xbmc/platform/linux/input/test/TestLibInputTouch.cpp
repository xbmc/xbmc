/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "input/touch/ITouchActionHandler.h"
#include "input/touch/generic/GenericTouchInputHandler.h"

#include "platform/linux/input/LibInputTouch.h"

#include <gtest/gtest.h>

namespace
{
constexpr uint64_t FRAME = 16'000'000; // nanoseconds

class CGestureRecorder : public ITouchActionHandler
{
public:
  bool OnMultiTouchDown(float x, float y, int32_t pointer) override
  {
    ++multiTouchDowns;
    return true;
  }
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
  }
  void OnTap(float x, float y, int32_t pointers) override
  {
    ++taps;
    tapPointers = pointers;
  }

  int multiTouchDowns = 0;
  int swipes = 0;
  int taps = 0;
  int32_t tapPointers = 0;
};

class TestLibInputTouch : public ::testing::Test
{
protected:
  // CLibInputTouch registers the action handler, so the recorder takes its place
  void SetUp() override { m_handler.RegisterHandler(&m_recorder); }
  void TearDown() override
  {
    m_handler.HandleTouchInput(TouchInputAbort, 0, 0, 0);
    m_handler.UnregisterHandler();
  }

  CLibInputTouch m_touch;
  CGenericTouchInputHandler& m_handler = CGenericTouchInputHandler::GetInstance();
  CGestureRecorder m_recorder;
};
} // namespace

TEST_F(TestLibInputTouch, TwoFingerTapLiftingTheFirstFingerFirst)
{
  m_touch.TouchDown(0, CPoint(400, 500));
  m_touch.TouchDown(1, CPoint(600, 500));
  m_touch.TouchFrame(0);

  m_touch.TouchUp(0);
  m_touch.TouchFrame(FRAME);
  m_touch.TouchUp(1);
  m_touch.TouchFrame(2 * FRAME);

  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);
}

// libinput gives a new finger the lowest free slot, which can be the lifted first finger's.
TEST_F(TestLibInputTouch, NewFingerJoinsTheHeldOne)
{
  m_touch.TouchDown(0, CPoint(400, 500));
  m_touch.TouchDown(1, CPoint(600, 500));
  m_touch.TouchFrame(0);
  m_touch.TouchUp(0);
  m_touch.TouchFrame(FRAME);

  m_touch.TouchDown(0, CPoint(400, 500));
  m_touch.TouchFrame(2 * FRAME);

  EXPECT_EQ(m_recorder.multiTouchDowns, 2);

  m_touch.TouchUp(0);
  m_touch.TouchFrame(3 * FRAME);
  m_touch.TouchUp(1);
  m_touch.TouchFrame(4 * FRAME);

  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);
}

// The other finger's move in the frame where one finger lifts has to reach the gesture first.
TEST_F(TestLibInputTouch, MoveInTheFrameOfALiftCountsForTheSwipe)
{
  m_touch.TouchDown(0, CPoint(100, 400));
  m_touch.TouchDown(1, CPoint(100, 600));
  m_touch.TouchFrame(0);

  for (int step = 1; step <= 10; ++step)
  {
    const float x = 100.0f + 40.0f * static_cast<float>(step);
    m_touch.TouchMotion(0, CPoint(x, 400));
    m_touch.TouchMotion(1, CPoint(x, 600));
    m_touch.TouchFrame(step * FRAME);
  }

  // the first finger turns back as the second one lifts, so it is no swipe to the right
  m_touch.TouchMotion(0, CPoint(400, 400));
  m_touch.TouchUp(1);
  m_touch.TouchFrame(11 * FRAME);
  m_touch.TouchUp(0);
  m_touch.TouchFrame(12 * FRAME);

  EXPECT_EQ(m_recorder.swipes, 0);
}

// libinput can report a finger's last move and its lift in the same frame.
TEST_F(TestLibInputTouch, MoveInTheFrameOfItsOwnLiftCountsForTheSwipe)
{
  m_touch.TouchDown(0, CPoint(100, 400));
  m_touch.TouchFrame(0);

  for (int step = 1; step <= 10; ++step)
  {
    m_touch.TouchMotion(0, CPoint(100.0f + 40.0f * static_cast<float>(step), 400));
    m_touch.TouchFrame(step * FRAME);
  }

  // the finger turns back as it lifts, so it is no swipe to the right
  m_touch.TouchMotion(0, CPoint(300, 400));
  m_touch.TouchUp(0);
  m_touch.TouchFrame(11 * FRAME);

  EXPECT_EQ(m_recorder.swipes, 0);
}

// A third finger gets no pointer number, so it can't take one from the next tap.
TEST_F(TestLibInputTouch, TapWhileAThirdFingerRests)
{
  m_touch.TouchDown(0, CPoint(400, 500));
  m_touch.TouchDown(1, CPoint(600, 500));
  m_touch.TouchFrame(0);
  m_touch.TouchDown(2, CPoint(800, 500));
  m_touch.TouchFrame(FRAME);

  m_touch.TouchUp(0);
  m_touch.TouchFrame(2 * FRAME);
  m_touch.TouchUp(1);
  m_touch.TouchFrame(3 * FRAME);
  EXPECT_EQ(m_recorder.taps, 1);
  EXPECT_EQ(m_recorder.tapPointers, 2);

  m_touch.TouchDown(0, CPoint(400, 500));
  m_touch.TouchFrame(4 * FRAME);
  m_touch.TouchUp(0);
  m_touch.TouchFrame(5 * FRAME);

  EXPECT_EQ(m_recorder.taps, 2);
  EXPECT_EQ(m_recorder.tapPointers, 1);
}
